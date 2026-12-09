/* emit_c.c - LIR -> portable C11 text (see emit.h for the TU layout).
 *
 * Naming (mangle.h): functions a_<...> / MANGLE_MAIN_FUNC, locals and
 * params v_<name>, temps a_t<N>, labels a_L<N> (after "a_" a mangled global
 * always has a digit or "__", so these never collide). Every generated
 * function is `static AR_UNUSED` and every local/temp is zero-initialised
 * and `(void)`-referenced, so the TU is clean under
 * -std=c11 -Wall -Wextra -Wpedantic -Werror. Each LIR statement is preceded
 * by `#line N "file"` pointing back at the .arnoldc source.
 *
 * Arithmetic follows §2: + - * are computed in uint64_t and converted back
 * (wrapping, no signed overflow even without -fwrapv); / % << >> go through
 * the ar_div_/ar_mod_/ar_shl_/ar_shr_ helpers of arnold_rt_api.h.
 */
#include "emit/emit.h"

#include <inttypes.h>
#include <string.h>

#include "compiler.h"
#include "driver/rtcache.h"
#include "emit/mangle.h"

/* Keep every C string literal under the C11 minimum limit (4095 bytes),
 * which -Wpedantic enforces through -Woverlength-strings. */
#define EMIT_MAX_STRING_CHUNK 4000

const char *ltype_c_name(LType t) {
    switch (t) {
    case LT_VOID: return "void";
    case LT_BOOL: return "bool";
    case LT_I8: return "int8_t";
    case LT_I16: return "int16_t";
    case LT_I32: return "int32_t";
    case LT_I64: return "int64_t";
    case LT_U8: return "uint8_t";
    case LT_U16: return "uint16_t";
    case LT_U32: return "uint32_t";
    case LT_U64: return "uint64_t";
    case LT_F32: return "float";
    case LT_F64: return "double";
    case LT_PTR: return "void *";
    case LT_COUNT_: break;
    }
    return "void";
}

typedef struct Emitter {
    Compiler *c;
    const LProgram *p;
    StrBuf *out;
    const char *file_lit; /* escaped body of the #line file name */
    bool ok;
} Emitter;

static void ice(Emitter *E, Span span, const char *what) {
    Diagnostic *d = diag_report(&E->c->diag, DIAG_E0699, span, "C emission: %s", what);
    diag_help(&E->c->diag, d, "this is a compiler bug; please report it with the source file");
    E->ok = false;
}

static unsigned type_bits(LType t) {
    switch (t) {
    case LT_BOOL: case LT_I8: case LT_U8: return 8;
    case LT_I16: case LT_U16: return 16;
    case LT_I32: case LT_U32: case LT_F32: return 32;
    default: return 64;
    }
}

static void line_directive(Emitter *E, Span s) {
    LineCol lc;
    if (span_is_none(s) || !E->p->src || s.file != E->p->src->id) return;
    lc = source_line_col(E->p->src, s.lo);
    strbuf_printf(E->out, "#line %u \"%s\"\n", (unsigned)lc.line, E->file_lit);
}

static const char *func_c_name(Emitter *E, const LFunc *f) {
    if (f->is_main) return MANGLE_MAIN_FUNC;
    return mangle_global(&E->c->arena, E->p->module_path, f->name ? f->name : "");
}

/* v_<name> for the first local of a name; a_l<id>_<name> for later
 * same-named locals (sibling block scopes, LVar.dup > 0) and a_l<id> for
 * unnamed ones. After "a_l" + digits nothing else generated can follow. */
static const char *local_c_name(Emitter *E, const LFunc *f, LLocalId id) {
    if (id < vec_len(f->locals) && f->locals[id].name) {
        if (f->locals[id].dup == 0) return mangle_local(&E->c->arena, f->locals[id].name);
        return arena_printf(&E->c->arena, "a_l%u_%s", (unsigned)id, f->locals[id].name);
    }
    return arena_printf(&E->c->arena, "a_l%u", (unsigned)id);
}

/* Integer constant of type t from its bits. */
static void emit_imm(Emitter *E, LType t, uint64_t bits) {
    unsigned w = type_bits(t);
    uint64_t mask = w == 64 ? UINT64_MAX : ((UINT64_C(1) << w) - 1);
    uint64_t m = bits & mask;
    if (t == LT_BOOL) {
        strbuf_puts(E->out, m ? "true" : "false");
    } else if (ltype_is_signed(t)) {
        int64_t v;
        if (w < 64 && ((m >> (w - 1)) & 1)) m |= ~mask;
        memcpy(&v, &m, sizeof v);
        if (v == INT64_MIN)
            strbuf_printf(E->out, "((%s)(-INT64_MAX - 1))", ltype_c_name(t));
        else
            strbuf_printf(E->out, "((%s)%" PRId64 "LL)", ltype_c_name(t), v);
    } else if (ltype_is_unsigned(t)) {
        strbuf_printf(E->out, "((%s)%" PRIu64 "ULL)", ltype_c_name(t), m);
    } else if (t == LT_PTR && bits == 0) {
        strbuf_puts(E->out, "((void *)0)");
    } else {
        ice(E, span_none(), "unsupported constant type");
        strbuf_puts(E->out, "0");
    }
}

static void emit_expr(Emitter *E, const LFunc *f, const LExpr *e);

/* A truth value: bool as is, anything else as `(x != 0)`. */
static void emit_truth(Emitter *E, const LFunc *f, const LExpr *e) {
    if (e && e->type == LT_BOOL) {
        emit_expr(E, f, e);
        return;
    }
    strbuf_push(E->out, '(');
    emit_expr(E, f, e);
    strbuf_puts(E->out, " != 0)");
}

static void emit_binary(Emitter *E, const LFunc *f, const LExpr *e) {
    LType t = e->type;
    const char *sym = binop_c_symbol(e->bin.op);
    switch (e->bin.op) {
    case BIN_ADD: case BIN_SUB: case BIN_MUL:
        if (ltype_is_int(t)) {
            strbuf_printf(E->out, "((%s)((uint64_t)", ltype_c_name(t));
            emit_expr(E, f, e->bin.a);
            strbuf_printf(E->out, " %s (uint64_t)", sym);
            emit_expr(E, f, e->bin.b);
            strbuf_puts(E->out, "))");
            return;
        }
        break;
    case BIN_DIV: case BIN_MOD:
        if (ltype_is_int(t)) {
            strbuf_printf(E->out, "ar_%s_%s(", e->bin.op == BIN_DIV ? "div" : "mod", ltype_name(t));
            emit_expr(E, f, e->bin.a);
            strbuf_puts(E->out, ", ");
            emit_expr(E, f, e->bin.b);
            strbuf_puts(E->out, ", __FILE__, __LINE__)");
            return;
        }
        if (e->bin.op == BIN_MOD) {
            ice(E, span_none(), "float `%` is not supported yet");
            return;
        }
        break;
    case BIN_SHL: case BIN_SHR:
        if (!ltype_is_int(t)) {
            ice(E, span_none(), "shift of a non-integer type");
            return;
        }
        strbuf_printf(E->out, "ar_%s_%s(", e->bin.op == BIN_SHL ? "shl" : "shr", ltype_name(t));
        emit_expr(E, f, e->bin.a);
        strbuf_puts(E->out, ", (uint64_t)");
        emit_expr(E, f, e->bin.b);
        strbuf_push(E->out, ')');
        return;
    case BIN_BITAND: case BIN_BITOR: case BIN_BITXOR:
        strbuf_printf(E->out, "((%s)(", ltype_c_name(t));
        emit_expr(E, f, e->bin.a);
        strbuf_printf(E->out, " %s ", sym);
        emit_expr(E, f, e->bin.b);
        strbuf_puts(E->out, "))");
        return;
    case BIN_LAND: case BIN_LOR:
        /* Integer operands (legacy KNOCK KNOCK over ints) are tested with
         * `!= 0`: clang's -Wconstant-logical-operand rejects `x && 5`. */
        strbuf_push(E->out, '(');
        emit_truth(E, f, e->bin.a);
        strbuf_printf(E->out, " %s ", sym);
        emit_truth(E, f, e->bin.b);
        strbuf_push(E->out, ')');
        return;
    case BIN_EQ: case BIN_NE: case BIN_LT: case BIN_LE: case BIN_GT: case BIN_GE:
        break;
    case BIN_NONE: case BIN_COUNT_:
        ice(E, span_none(), "invalid binary operator");
        return;
    }
    /* plain C operator (floats, comparisons, logical) */
    strbuf_push(E->out, '(');
    emit_expr(E, f, e->bin.a);
    strbuf_printf(E->out, " %s ", sym);
    emit_expr(E, f, e->bin.b);
    strbuf_push(E->out, ')');
}

static void emit_expr(Emitter *E, const LFunc *f, const LExpr *e) {
    if (!e) {
        ice(E, span_none(), "missing expression");
        strbuf_puts(E->out, "0");
        return;
    }
    switch (e->kind) {
    case LE_INT:
        emit_imm(E, e->type, e->imm);
        return;
    case LE_TEMP:
        strbuf_printf(E->out, "a_t%u", (unsigned)e->temp);
        return;
    case LE_LOCAL:
        strbuf_puts(E->out, local_c_name(E, f, e->local));
        return;
    case LE_UNARY:
        switch (e->un.op) {
        case UN_NEG:
            if (ltype_is_int(e->type)) {
                strbuf_printf(E->out, "((%s)(0u - (uint64_t)", ltype_c_name(e->type));
                emit_expr(E, f, e->un.a);
                strbuf_puts(E->out, "))");
            } else {
                strbuf_puts(E->out, "(-");
                emit_expr(E, f, e->un.a);
                strbuf_push(E->out, ')');
            }
            return;
        case UN_NOT:
            strbuf_puts(E->out, "(!");
            emit_expr(E, f, e->un.a);
            strbuf_push(E->out, ')');
            return;
        case UN_BITNOT:
            strbuf_printf(E->out, "((%s)~", ltype_c_name(e->type));
            emit_expr(E, f, e->un.a);
            strbuf_push(E->out, ')');
            return;
        default:
            ice(E, span_none(), "unsupported unary operator");
            strbuf_puts(E->out, "0");
            return;
        }
    case LE_BINARY:
        emit_binary(E, f, e);
        return;
    case LE_CONV:
        if (e->type == LT_BOOL) {
            strbuf_puts(E->out, "((");
            emit_expr(E, f, e->conv.a);
            strbuf_puts(E->out, ") != 0)");
        } else {
            strbuf_printf(E->out, "((%s)(", ltype_c_name(e->type));
            emit_expr(E, f, e->conv.a);
            strbuf_puts(E->out, "))");
        }
        return;
    }
}

static void emit_print_str(Emitter *E, const LStmt *s) {
    const char *b = s->print_str.bytes ? s->print_str.bytes : "";
    size_t len = s->print_str.len, off = 0;
    do {
        size_t n = len - off > EMIT_MAX_STRING_CHUNK ? EMIT_MAX_STRING_CHUNK : len - off;
        strbuf_puts(E->out, "    ar_print_str(\"");
        strbuf_append_escaped(E->out, b + off, n, ESC_C);
        strbuf_printf(E->out, "\", %zu);\n", n);
        off += n;
    } while (off < len);
}

static void emit_stmt(Emitter *E, const LFunc *f, const LStmt *s) {
    size_t i;
    line_directive(E, s->span);
    switch (s->kind) {
    case LS_PRINT_STR:
        emit_print_str(E, s);
        return;
    case LS_PRINT_INT: {
        LType t = s->print_int.value ? s->print_int.value->type : LT_I64;
        if (ltype_is_unsigned(t)) {
            strbuf_puts(E->out, "    ar_print_u64((uint64_t)");
        } else if (ltype_is_signed(t) || t == LT_BOOL) {
            strbuf_puts(E->out, "    ar_print_i64((int64_t)");
        } else {
            ice(E, s->span, "print_int of a non-integer type");
            return;
        }
        emit_expr(E, f, s->print_int.value);
        strbuf_puts(E->out, ");\n");
        return;
    }
    case LS_PRINT_NEWLINE:
        strbuf_puts(E->out, "    ar_print_newline();\n");
        return;
    case LS_RETURN:
        if (s->ret.value) {
            strbuf_puts(E->out, "    return ");
            emit_expr(E, f, s->ret.value);
            strbuf_puts(E->out, ";\n");
        } else {
            strbuf_puts(E->out, "    return;\n");
        }
        return;
    case LS_SET_TEMP:
        strbuf_printf(E->out, "    a_t%u = ", (unsigned)s->set_temp.dst);
        emit_expr(E, f, s->set_temp.value);
        strbuf_puts(E->out, ";\n");
        return;
    case LS_SET_LOCAL:
        strbuf_printf(E->out, "    %s = ", local_c_name(E, f, s->set_local.dst));
        emit_expr(E, f, s->set_local.value);
        strbuf_puts(E->out, ";\n");
        return;
    case LS_CALL:
        strbuf_puts(E->out, "    ");
        if (s->call.dst) strbuf_printf(E->out, "a_t%u = ", (unsigned)s->call.dst);
        if (!s->call.callee) {
            ice(E, s->span, "call without a callee");
            strbuf_puts(E->out, "0;\n");
            return;
        }
        strbuf_printf(E->out, "%s(", func_c_name(E, s->call.callee));
        for (i = 0; i < vec_len(s->call.args); i++) {
            if (i) strbuf_puts(E->out, ", ");
            emit_expr(E, f, s->call.args[i]);
        }
        strbuf_puts(E->out, ");\n");
        return;
    case LS_READ_INT:
        if (s->read_int.dst)
            strbuf_printf(E->out, "    a_t%u = ar_read_int(__FILE__, __LINE__);\n", (unsigned)s->read_int.dst);
        else
            strbuf_puts(E->out, "    (void)ar_read_int(__FILE__, __LINE__);\n");
        return;
    case LS_LABEL:
        strbuf_printf(E->out, "a_L%u:;\n", (unsigned)s->label);
        return;
    case LS_JUMP:
        strbuf_printf(E->out, "    goto a_L%u;\n", (unsigned)s->label);
        return;
    case LS_BRANCH:
        strbuf_puts(E->out, "    if (");
        emit_expr(E, f, s->branch.cond);
        strbuf_printf(E->out, ") goto a_L%u; else goto a_L%u;\n", (unsigned)s->branch.if_true,
                      (unsigned)s->branch.if_false);
        return;
    case LS_PANIC:
        strbuf_printf(E->out, "    ar_panic(%d, __FILE__, __LINE__, ", s->panic.kind);
        if (s->panic.msg) {
            strbuf_push(E->out, '"');
            strbuf_append_escaped(E->out, s->panic.msg, intern_len(s->panic.msg), ESC_C);
            strbuf_push(E->out, '"');
        } else {
            strbuf_puts(E->out, "(const char *)0");
        }
        strbuf_puts(E->out, ");\n");
        return;
    }
}

static void emit_signature(Emitter *E, const LFunc *f) {
    size_t i;
    strbuf_printf(E->out, "static AR_UNUSED %s %s(", ltype_c_name(f->ret), func_c_name(E, f));
    if (f->nparams == 0) {
        strbuf_puts(E->out, "void");
    } else {
        for (i = 0; i < f->nparams && i < vec_len(f->locals); i++) {
            if (i) strbuf_puts(E->out, ", ");
            strbuf_printf(E->out, "%s %s", ltype_c_name(f->locals[i].type), local_c_name(E, f, (LLocalId)i));
        }
    }
    strbuf_push(E->out, ')');
}

static void emit_func(Emitter *E, const LFunc *f) {
    size_t i;
    line_directive(E, f->span);
    emit_signature(E, f);
    strbuf_puts(E->out, " {\n");
    for (i = f->nparams; i < vec_len(f->locals); i++)
        strbuf_printf(E->out, "    %s %s = 0;\n", ltype_c_name(f->locals[i].type), local_c_name(E, f, (LLocalId)i));
    for (i = 1; i < vec_len(f->temp_types); i++)
        strbuf_printf(E->out, "    %s a_t%u = 0;\n", ltype_c_name(f->temp_types[i]), (unsigned)i);
    for (i = 0; i < vec_len(f->locals); i++)
        strbuf_printf(E->out, "    (void)%s;\n", local_c_name(E, f, (LLocalId)i));
    for (i = 1; i < vec_len(f->temp_types); i++) strbuf_printf(E->out, "    (void)a_t%u;\n", (unsigned)i);
    for (i = 0; i < vec_len(f->body); i++) emit_stmt(E, f, f->body[i]);
    strbuf_puts(E->out, "}\n\n");
}

/* Source path for the header comment: printable ASCII only, and nothing
 * that could end the comment or form a trigraph. */
static void comment_safe(StrBuf *sb, const char *s) {
    for (; *s; s++) {
        unsigned char ch = (unsigned char)*s;
        bool ok = ch >= 0x20 && ch < 0x7f && ch != '*' && ch != '?' && ch != '\\';
        strbuf_push(sb, ok ? (char)ch : '_');
    }
}

bool emit_c_program_with_api(Compiler *c, const LProgram *p, const char *api_text, size_t api_len, StrBuf *out) {
    Emitter E;
    StrBuf lit;
    size_t i;
    const char *path = p->src && p->src->path ? p->src->path : "<input>";

    E.c = c;
    E.p = p;
    E.out = out;
    E.ok = true;
    strbuf_init(&lit, &c->arena);
    strbuf_append_escaped(&lit, path, strlen(path), ESC_C);
    E.file_lit = strbuf_cstr(&lit);

    strbuf_puts(out, "/* Generated by arnoldc " ARNOLDC_VERSION " from ");
    comment_safe(out, path);
    strbuf_puts(out, ". Do not edit. */\n\n");

    strbuf_append(out, api_text, api_len);
    if (api_len == 0 || api_text[api_len - 1] != '\n') strbuf_push(out, '\n');
    strbuf_puts(out, "\n/* ---- program ---- */\n\n");
    /* A method that always calls itself is a valid program (it ends with
     * the runtime's stack-overflow panic, like 1.x's StackOverflowError),
     * so the C compiler's -Winfinite-recursion must not reject it under
     * -Werror (§9 item 8). Only compilers known to have the warning are
     * told about it, so the pragma itself never warns. */
    strbuf_puts(out, "#if defined(__clang__)\n"
                     "#pragma clang diagnostic ignored \"-Winfinite-recursion\"\n"
                     "#elif defined(__GNUC__) && __GNUC__ >= 12\n"
                     "#pragma GCC diagnostic ignored \"-Winfinite-recursion\"\n"
                     "#endif\n\n");

    for (i = 0; i < vec_len(p->funcs); i++) {
        emit_signature(&E, p->funcs[i]);
        strbuf_puts(out, ";\n");
    }
    if (vec_len(p->funcs)) strbuf_push(out, '\n');
    for (i = 0; i < vec_len(p->funcs); i++) emit_func(&E, p->funcs[i]);

    if (p->main) line_directive(&E, p->main->span);
    else if (p->legacy_entry) line_directive(&E, p->legacy_entry->span);
    strbuf_puts(out, "int main(int argc, char **argv) {\n");
    strbuf_puts(out, "    ar_rt_init(argc, argv);\n");
    if (p->load_failure) {
        /* --std=t1: the 1.x JVM could not load or start this program */
        if (!span_is_none(p->load_failure_span)) line_directive(&E, p->load_failure_span);
        strbuf_puts(out, "    ar_panic(AR_PANIC_LEGACY_LOAD, __FILE__, __LINE__, \"");
        strbuf_append_escaped(out, p->load_failure, intern_len(p->load_failure), ESC_C);
        strbuf_puts(out, "\");\n");
    } else if (p->main) {
        strbuf_printf(out, "    %s();\n", MANGLE_MAIN_FUNC);
    } else if (p->legacy_entry) {
        /* no IT'S SHOWTIME: the method `main` is the entry point (1.x) */
        strbuf_printf(out, "    (void)%s(", func_c_name(&E, p->legacy_entry));
        for (i = 0; i < p->legacy_entry->nparams; i++) strbuf_puts(out, i ? ", 0" : "0");
        strbuf_puts(out, ");\n");
    }
    strbuf_puts(out, "    return 0;\n}\n");
    return E.ok;
}

bool emit_c_program(Compiler *c, const LProgram *p, StrBuf *out) {
    const EmbeddedFile *api = embedded_find("runtime/arnold_rt_api.h");
    if (!api) {
        Diagnostic *d = diag_report(&c->diag, DIAG_E0699, span_none(),
                                    "runtime header `runtime/arnold_rt_api.h` is not embedded in the compiler");
        diag_help(&c->diag, d, "rebuild arnoldc with `make`");
        return false;
    }
    return emit_c_program_with_api(c, p, api->data, api->len, out);
}
