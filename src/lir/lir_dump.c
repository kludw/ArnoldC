/* lir_dump.c - deterministic text form of LIR (--emit=lir).
 *
 *     func main() void                        ; 1:1
 *       print_str "hello world"               ; 2:1
 *       print_newline                         ; 2:1
 *       return                                ; 3:1
 *
 * Functions are separated by a blank line. Instructions are indented by two
 * spaces and followed by "; line:col" of their span (padded to a fixed
 * column). Temps print as %tN, locals as $name ($name#k for the k-th
 * redeclaration, LVar.dup), labels as LN, integer constants as
 * (<type> <value>), operators as (<op> <type> a [b]), conversions as
 * (conv <type> a). Prints to stderr (DILLON! YOU SON OF A BITCH) carry the
 * word `stderr` after the instruction name (print_int stderr $x); stdout is
 * the default and is not marked, so M1 dumps are unchanged.
 *
 * M3: float constants print as (f64 0.1) / (f32 0.1) in the shortest form
 * that reads back exactly (C's %g layout; nan, inf, -inf, -0), globals as
 * @name; a program with globals starts with one line per global
 *     global i32 @g = (i32 5)                 ; 1:1
 *     const f64 @PI = (f64 3.14159)           ; 2:1
 * (no "= ..." when zero-initialised) and a blank line. New instructions:
 *     print_float [stderr] <expr>     set @g = <expr>     exit <expr>
 *     switch <expr> [<k> -> L3, <k> -> L4] default L5
 *
 * M4: pointer and aggregate values are named by their sema type wherever
 * an LType would print ("temp %t3 *i32", "local [3]i32 $a", "func f([]u8
 * $s) str", "(conv *void %t1)"). Forms:
 *     (addr $x) (addr @g) (addr %t2)   (elems p)   (ptradd p i) (ptrsub p i)
 *     (load p) (load volatile p)       (field ptr s) (field len s)
 *     (slice []T p n)  (zero T)  (strlit T "...")  (array T e1 e2 ...)
 *     store [volatile] p = v    check index i n    check slice lo hi n
 *     check null p    alloc %t = T [n]    free p    print_ptr [stderr] p
 *     print_bytes [stderr] s
 * A ptradd that may meet a null slice buffer prints as (ptradd? p i).
 *
 * M5: (fieldaddr p .x +8) and (fieldaddr p .x +8 unaligned) (the field's
 * offset from the record p points to), (field v .x) for a field of a
 * record value, (record T .x=e1 .y=e2) in field order, (func @f) for a
 * function used as a value, (load unaligned p) / store unaligned p = v
 * inside an @packed record, call %t = *(e)(args) through a function value,
 * check fn e; fn values print their type (temp %t3 fn(i32) i32).
 *
 * M7: a STAY HERE static is `local static i32 $calls = (i32 5)` (no "= ..."
 * when zero), a panic with a run-time message prints it after the kind and
 * the constant text: `panic assert "x > 0" %t5`, `panic explicit %t2`.
 * Defer copies, gotos (jump), labels and for-in loops are ordinary
 * instructions.
 */
#include "lir/lir.h"
#include "sema/types.h" /* M4: type_name of sty */

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define LIR_DUMP_COMMENT_COL 40

const char *ltype_name(LType t) {
    switch (t) {
    case LT_VOID: return "void";
    case LT_BOOL: return "bool";
    case LT_I8: return "i8";
    case LT_I16: return "i16";
    case LT_I32: return "i32";
    case LT_I64: return "i64";
    case LT_ISIZE: return "isize";
    case LT_U8: return "u8";
    case LT_U16: return "u16";
    case LT_U32: return "u32";
    case LT_U64: return "u64";
    case LT_USIZE: return "usize";
    case LT_F32: return "f32";
    case LT_F64: return "f64";
    case LT_PTR: return "ptr";
    case LT_AGG: return "agg"; /* M4: the dump prints sty where it matters */
    case LT_FN: return "fn";   /* M5 */
    case LT_VA_LIST: return "va_list"; /* M6 */
    case LT_COUNT_: break;
    }
    return "?";
}

typedef struct LDumper {
    const LProgram *p;
    StrBuf *out;
} LDumper;

/* A function's name in the dump; M6: a function of a module other than the
 * root is qualified by its mangling path ("net/proto::send"), externs and
 * exports by nothing (their C name is the name). */
static const char *func_display_name(const LDumper *d, const LFunc *f) {
    const char *root = d->p->ast && d->p->ast->root && d->p->ast->root->mangle_path ? d->p->ast->root->mangle_path : "";
    if (f->is_main) return "main";
    if (f->linkage == LLINK_STATIC && f->module_path && *f->module_path && strcmp(f->module_path, root) != 0 && f->name)
        return arena_printf(d->out->arena, "%s::%s", f->module_path, f->name);
    return f->name ? f->name : "?";
}

/* M4: the name of a value's type: the sema type of a pointer / aggregate,
 * else the LType. */
static const char *vt_name(LType t, const struct Type *sty) {
    if ((t == LT_PTR || t == LT_AGG || t == LT_FN) && sty) return type_name(sty);
    if (sty && type_is_c_int(type_unqual(sty))) return type_name(type_unqual(sty)); /* M6: c_long */
    return ltype_name(t);
}

static void dump_imm(StrBuf *out, LType t, uint64_t bits) {
    unsigned w = ltype_bits(t);
    if (t == LT_BOOL) {
        strbuf_puts(out, bits ? "true" : "false");
    } else if (ltype_is_signed(t)) {
        uint64_t m = w == 64 ? bits : (bits & ((UINT64_C(1) << w) - 1));
        int64_t v;
        if (w < 64 && (m >> (w - 1)) & 1) m |= ~((UINT64_C(1) << w) - 1);
        memcpy(&v, &m, sizeof v);
        strbuf_printf(out, "%" PRId64, v);
    } else if (ltype_is_unsigned(t)) {
        uint64_t m = w == 64 ? bits : (bits & ((UINT64_C(1) << w) - 1));
        strbuf_printf(out, "%" PRIu64, m);
    } else {
        strbuf_printf(out, "0x%" PRIx64, bits);
    }
}

/* A float constant in the shortest %g form that reads back exactly. */
static void dump_float(StrBuf *out, LType t, double v) {
    char buf[40];
    int n;
    uint64_t bits;
    memcpy(&bits, &v, sizeof bits);
    if (v != v) {
        strbuf_puts(out, "nan");
        return;
    }
    if (v > 1.7976931348623157e308 || v < -1.7976931348623157e308) {
        strbuf_puts(out, v < 0 ? "-inf" : "inf");
        return;
    }
    if (v == 0.0) {
        strbuf_puts(out, bits >> 63 ? "-0" : "0");
        return;
    }
    for (n = 1; n <= 17; n++) {
        snprintf(buf, sizeof buf, "%.*g", n, v);
        if (t == LT_F32 ? (double)strtof(buf, NULL) == v : strtod(buf, NULL) == v) break;
    }
    strbuf_puts(out, buf);
}

static void dump_local_name(LDumper *d, const LFunc *f, LLocalId id) {
    if (id < vec_len(f->locals) && f->locals[id].name && f->locals[id].dup)
        strbuf_printf(d->out, "$%s#%u", f->locals[id].name, (unsigned)f->locals[id].dup);
    else if (id < vec_len(f->locals) && f->locals[id].name)
        strbuf_printf(d->out, "$%s", f->locals[id].name);
    else
        strbuf_printf(d->out, "$%u", (unsigned)id);
}

static void dump_expr(LDumper *d, const LFunc *f, const LExpr *e) {
    if (!e) {
        strbuf_puts(d->out, "(null)");
        return;
    }
    switch (e->kind) {
    case LE_INT:
        strbuf_printf(d->out, "(%s ", ltype_name(e->type));
        dump_imm(d->out, e->type, e->imm);
        strbuf_push(d->out, ')');
        break;
    case LE_TEMP:
        strbuf_printf(d->out, "%%t%u", (unsigned)e->temp);
        break;
    case LE_LOCAL:
        dump_local_name(d, f, e->local);
        break;
    case LE_UNARY:
        strbuf_printf(d->out, "(%s %s ", unop_name(e->un.op), ltype_name(e->type));
        dump_expr(d, f, e->un.a);
        strbuf_push(d->out, ')');
        break;
    case LE_BINARY:
        strbuf_printf(d->out, "(%s %s ", binop_name(e->bin.op), ltype_name(e->type));
        dump_expr(d, f, e->bin.a);
        strbuf_push(d->out, ' ');
        dump_expr(d, f, e->bin.b);
        strbuf_push(d->out, ')');
        break;
    case LE_CONV:
        strbuf_printf(d->out, "(conv %s ", vt_name(e->type, e->sty));
        dump_expr(d, f, e->conv.a);
        strbuf_push(d->out, ')');
        break;
    case LE_FLOAT:
        strbuf_printf(d->out, "(%s ", ltype_name(e->type));
        dump_float(d->out, e->type, e->fimm);
        strbuf_push(d->out, ')');
        break;
    case LE_GLOBAL:
        if (e->global < vec_len(d->p->globals) && d->p->globals[e->global].name)
            strbuf_printf(d->out, "@%s", d->p->globals[e->global].name);
        else
            strbuf_printf(d->out, "@%u", (unsigned)e->global);
        break;
    /* M4 (forms listed in lir.h "DUMP"; P3 may refine them) */
    case LE_ADDR:
        strbuf_puts(d->out, "(addr ");
        if (e->addr.base == LADDR_TEMP) {
            strbuf_printf(d->out, "%%t%u", (unsigned)e->addr.id);
        } else if (e->addr.base == LADDR_GLOBAL) {
            if (e->addr.id < vec_len(d->p->globals) && d->p->globals[e->addr.id].name)
                strbuf_printf(d->out, "@%s", d->p->globals[e->addr.id].name);
            else
                strbuf_printf(d->out, "@%u", (unsigned)e->addr.id);
        } else {
            LExpr tmp;
            memset(&tmp, 0, sizeof tmp);
            tmp.kind = LE_LOCAL;
            tmp.local = e->addr.id;
            dump_expr(d, f, &tmp);
        }
        strbuf_push(d->out, ')');
        break;
    case LE_ARRAY_ELEMS:
        strbuf_puts(d->out, "(elems ");
        dump_expr(d, f, e->un.a);
        strbuf_push(d->out, ')');
        break;
    case LE_PTR_ADD:
        strbuf_puts(d->out, e->ptr_add.sub ? (e->ptr_add.nullable ? "(ptrsub? " : "(ptrsub ")
                                           : (e->ptr_add.nullable ? "(ptradd? " : "(ptradd "));
        dump_expr(d, f, e->ptr_add.p);
        strbuf_push(d->out, ' ');
        dump_expr(d, f, e->ptr_add.i);
        strbuf_push(d->out, ')');
        break;
    case LE_LOAD:
        strbuf_puts(d->out, e->load.volatile_ ? "(load volatile " : "(load ");
        if (e->load.unaligned) strbuf_puts(d->out, "unaligned "); /* M5 */
        dump_expr(d, f, e->load.p);
        strbuf_push(d->out, ')');
        break;
    case LE_FIELD:
        if (e->field.which == LFIELD_RECORD) { /* M5: (field %t .x) */
            strbuf_puts(d->out, "(field ");
            dump_expr(d, f, e->field.agg);
            strbuf_printf(d->out, " .%s)", e->field.rfield && e->field.rfield->name ? e->field.rfield->name : "?");
            break;
        }
        strbuf_puts(d->out, e->field.which == LFIELD_PTR ? "(field ptr " : "(field len ");
        dump_expr(d, f, e->field.agg);
        strbuf_push(d->out, ')');
        break;
    case LE_MAKE_SLICE:
        strbuf_printf(d->out, "(slice %s ", type_name(e->sty));
        dump_expr(d, f, e->make_slice.ptr);
        strbuf_push(d->out, ' ');
        dump_expr(d, f, e->make_slice.len);
        strbuf_push(d->out, ')');
        break;
    case LE_ZERO:
        strbuf_printf(d->out, "(zero %s)", e->sty ? type_name(e->sty) : ltype_name(e->type));
        break;
    case LE_STRLIT:
        strbuf_printf(d->out, "(strlit %s \"", type_name(e->sty));
        strbuf_append_escaped(d->out, e->strlit.bytes ? e->strlit.bytes : "", e->strlit.len, ESC_SHOW);
        strbuf_puts(d->out, "\")");
        break;
    case LE_ARRAY_LIT: {
        size_t i;
        strbuf_printf(d->out, "(array %s", type_name(e->sty));
        for (i = 0; i < vec_len(e->array_lit.elems); i++) {
            strbuf_push(d->out, ' ');
            dump_expr(d, f, e->array_lit.elems[i]);
        }
        strbuf_push(d->out, ')');
        break;
    }
    /* M5 */
    case LE_FIELD_ADDR:
        strbuf_puts(d->out, "(fieldaddr ");
        dump_expr(d, f, e->field_addr.p);
        strbuf_printf(d->out, " .%s +%llu%s)", e->field_addr.field && e->field_addr.field->name ? e->field_addr.field->name : "?",
                      (unsigned long long)e->field_addr.offset, e->field_addr.unaligned ? " unaligned" : "");
        break;
    case LE_RECORD_LIT: {
        size_t i;
        strbuf_printf(d->out, "(record %s", type_name(e->sty));
        for (i = 0; i < vec_len(e->record_lit.inits); i++) {
            const Field *fl = e->record_lit.inits[i].field;
            strbuf_printf(d->out, " .%s=", fl && fl->name ? fl->name : "_");
            dump_expr(d, f, e->record_lit.inits[i].value);
        }
        strbuf_push(d->out, ')');
        break;
    }
    case LE_FUNC:
        strbuf_printf(d->out, "(func @%s)", e->func.fn ? func_display_name(d, e->func.fn) : "?");
        break;
    case LE_VA_LIST: /* M6 */
        strbuf_printf(d->out, "(va_list #%u)", (unsigned)e->va.slot);
        break;
    }
}

static const char *panic_kind_name(int kind) {
    static const char *const names[] = {"explicit", "div_zero",  "bad_input", "bounds",
                                        "null",     "assert",    "oom",       "zero_step",
                                        "signal",   "mod_zero",  "legacy_load", "slice",
                                        "stack_overflow", "null_fn"};
    if (kind >= 0 && (size_t)kind < sizeof names / sizeof names[0]) return names[kind];
    return "?";
}

/* Pad the current line to the comment column and append "; line:col". */
static void comment_pos(LDumper *d, size_t line_start, Span s) {
    size_t used = d->out->len - line_start;
    if (span_is_none(s) || !d->p->src || s.file != d->p->src->id) return;
    if (used < LIR_DUMP_COMMENT_COL) strbuf_repeat(d->out, ' ', LIR_DUMP_COMMENT_COL - used);
    else strbuf_push(d->out, ' ');
    {
        LineCol lc = source_line_col(d->p->src, s.lo);
        strbuf_printf(d->out, "; %u:%u", (unsigned)lc.line, (unsigned)lc.col);
    }
}


static void dump_stmt(LDumper *d, const LFunc *f, const LStmt *s) {
    size_t line_start = d->out->len;
    size_t i;
    strbuf_puts(d->out, "  ");
    switch (s->kind) {
    case LS_PRINT_STR:
        strbuf_puts(d->out, s->print_str.stream == LPRINT_STDERR ? "print_str stderr \"" : "print_str \"");
        strbuf_append_escaped(d->out, s->print_str.bytes ? s->print_str.bytes : "", s->print_str.len, ESC_SHOW);
        strbuf_push(d->out, '"');
        break;
    case LS_PRINT_INT:
        strbuf_puts(d->out, s->print_int.stream == LPRINT_STDERR ? "print_int stderr " : "print_int ");
        dump_expr(d, f, s->print_int.value);
        break;
    case LS_PRINT_NEWLINE:
        strbuf_puts(d->out, s->print_nl.stream == LPRINT_STDERR ? "print_newline stderr" : "print_newline");
        break;
    case LS_RETURN:
        strbuf_puts(d->out, "return");
        if (s->ret.value) {
            strbuf_push(d->out, ' ');
            dump_expr(d, f, s->ret.value);
        }
        break;
    case LS_SET_TEMP:
        strbuf_printf(d->out, "set %%t%u = ", (unsigned)s->set_temp.dst);
        dump_expr(d, f, s->set_temp.value);
        break;
    case LS_SET_LOCAL:
        strbuf_puts(d->out, "set ");
        dump_local_name(d, f, s->set_local.dst);
        strbuf_puts(d->out, " = ");
        dump_expr(d, f, s->set_local.value);
        break;
    case LS_CALL:
        strbuf_puts(d->out, "call ");
        if (s->call.dst) strbuf_printf(d->out, "%%t%u = ", (unsigned)s->call.dst);
        if (s->call.callee_value) { /* M5: call %t = *(callee)(args) */
            strbuf_puts(d->out, "*(");
            dump_expr(d, f, s->call.callee_value);
            strbuf_push(d->out, ')');
        } else {
            strbuf_puts(d->out, s->call.callee ? func_display_name(d, s->call.callee) : "?");
        }
        strbuf_push(d->out, '(');
        for (i = 0; i < vec_len(s->call.args); i++) {
            if (i) strbuf_puts(d->out, ", ");
            dump_expr(d, f, s->call.args[i]);
        }
        strbuf_push(d->out, ')');
        break;
    case LS_READ_INT:
        if (s->read_int.dst) strbuf_printf(d->out, "read_int %%t%u", (unsigned)s->read_int.dst);
        else strbuf_puts(d->out, "read_int (discard)");
        break;
    case LS_LABEL:
        strbuf_printf(d->out, "L%u:", (unsigned)s->label);
        break;
    case LS_JUMP:
        strbuf_printf(d->out, "jump L%u", (unsigned)s->label);
        break;
    case LS_BRANCH:
        strbuf_puts(d->out, "branch ");
        dump_expr(d, f, s->branch.cond);
        strbuf_printf(d->out, " L%u L%u", (unsigned)s->branch.if_true, (unsigned)s->branch.if_false);
        break;
    case LS_PANIC:
        strbuf_printf(d->out, "panic %s", panic_kind_name(s->panic.kind));
        if (s->panic.msg) {
            strbuf_puts(d->out, " \"");
            strbuf_append_escaped(d->out, s->panic.msg, intern_len(s->panic.msg), ESC_SHOW);
            strbuf_push(d->out, '"');
        }
        if (s->panic.value) { /* M7: the run-time str message */
            strbuf_push(d->out, ' ');
            dump_expr(d, f, s->panic.value);
        }
        break;
    case LS_PRINT_FLOAT:
        strbuf_puts(d->out, s->print_float.stream == LPRINT_STDERR ? "print_float stderr " : "print_float ");
        dump_expr(d, f, s->print_float.value);
        break;
    case LS_SET_GLOBAL: {
        LExpr g;
        memset(&g, 0, sizeof g);
        g.kind = LE_GLOBAL;
        g.global = s->set_global.dst;
        strbuf_puts(d->out, "set ");
        dump_expr(d, f, &g);
        strbuf_puts(d->out, " = ");
        dump_expr(d, f, s->set_global.value);
        break;
    }
    case LS_SWITCH: {
        LType vt = s->sw.value ? s->sw.value->type : LT_I64;
        strbuf_puts(d->out, "switch ");
        dump_expr(d, f, s->sw.value);
        strbuf_puts(d->out, " [");
        for (i = 0; i < vec_len(s->sw.cases); i++) {
            if (i) strbuf_puts(d->out, ", ");
            dump_imm(d->out, vt, s->sw.cases[i].value);
            strbuf_printf(d->out, " -> L%u", (unsigned)s->sw.cases[i].target);
        }
        strbuf_printf(d->out, "] default L%u", (unsigned)s->sw.default_label);
        break;
    }
    case LS_EXIT:
        strbuf_puts(d->out, "exit ");
        dump_expr(d, f, s->exit_.code);
        break;
    /* M4 */
    case LS_STORE:
        strbuf_puts(d->out, s->store.volatile_ ? "store volatile " : "store ");
        if (s->store.unaligned) strbuf_puts(d->out, "unaligned "); /* M5 */
        dump_expr(d, f, s->store.ptr);
        strbuf_puts(d->out, " = ");
        dump_expr(d, f, s->store.value);
        break;
    case LS_CHECK:
        strbuf_puts(d->out, s->check.kind == LCHK_INDEX   ? "check index "
                            : s->check.kind == LCHK_SLICE ? "check slice "
                            : s->check.kind == LCHK_FN    ? "check fn "
                                                          : "check null ");
        dump_expr(d, f, s->check.a);
        if (s->check.b) {
            strbuf_push(d->out, ' ');
            dump_expr(d, f, s->check.b);
        }
        if (s->check.c) {
            strbuf_push(d->out, ' ');
            dump_expr(d, f, s->check.c);
        }
        break;
    case LS_ALLOC:
        strbuf_printf(d->out, "alloc %%t%u = %s", (unsigned)s->alloc.dst, type_name(s->alloc.elem));
        if (s->alloc.count) {
            strbuf_push(d->out, ' ');
            dump_expr(d, f, s->alloc.count);
        }
        break;
    case LS_FREE:
        strbuf_puts(d->out, "free ");
        dump_expr(d, f, s->free_.ptr);
        break;
    case LS_PRINT_PTR:
        strbuf_puts(d->out, s->print_ptr.stream == LPRINT_STDERR ? "print_ptr stderr " : "print_ptr ");
        dump_expr(d, f, s->print_ptr.value);
        break;
    case LS_PRINT_BYTES:
        strbuf_puts(d->out, s->print_bytes.stream == LPRINT_STDERR ? "print_bytes stderr " : "print_bytes ");
        dump_expr(d, f, s->print_bytes.value);
        break;
    /* M6 (lir.h "DUMP"; P3 may refine the text) */
    case LS_VA_START: strbuf_puts(d->out, "va_start"); break;
    case LS_VA_END: strbuf_puts(d->out, "va_end"); break;
    case LS_VA_ARG:
        strbuf_printf(d->out, "set %%t%u = va_arg %s", (unsigned)s->va.dst,
                      s->va.dst < vec_len(f->temp_types)
                          ? vt_name(f->temp_types[s->va.dst], s->va.dst < vec_len(f->temp_stys) ? f->temp_stys[s->va.dst] : NULL)
                          : "?");
        break;
    case LS_VA_COPY: strbuf_printf(d->out, "va_copy #%u", (unsigned)s->va.slot); break;
    case LS_VA_END_COPY: strbuf_printf(d->out, "va_end #%u", (unsigned)s->va.slot); break;
    }
    comment_pos(d, line_start, s->span);
    strbuf_push(d->out, '\n');
}

static void dump_func(LDumper *d, const LFunc *f) {
    size_t line_start = d->out->len;
    size_t i;
    if (f->linkage == LLINK_EXTERN) {
        /* M6: `extern func printf(*const c_char, ...) c_int` (no body) */
        uint32_t k;
        strbuf_printf(d->out, "extern func %s(", func_display_name(d, f));
        for (k = 0; f->sig && k < f->sig->nparams; k++) {
            if (k) strbuf_puts(d->out, ", ");
            strbuf_puts(d->out, type_name(f->sig->params[k]));
        }
        if (f->variadic) strbuf_puts(d->out, f->sig && f->sig->nparams ? ", ..." : "...");
        strbuf_printf(d->out, ") %s", f->sig && f->sig->ret ? type_name(f->sig->ret) : "void");
        for (k = 0; k < vec_len(f->links); k++) strbuf_printf(d->out, " link \"%s\"", f->links[k]);
        if (f->noreturn) strbuf_puts(d->out, " noreturn"); /* M9 */
        comment_pos(d, line_start, f->span);
        strbuf_push(d->out, '\n');
        return;
    }
    strbuf_printf(d->out, "%s%s%sfunc %s(", f->linkage == LLINK_EXPORT ? "export " : "", f->inline_ ? "inline " : "",
                  f->noreturn ? "noreturn " : "", func_display_name(d, f)); /* M9: inline / noreturn */
    for (i = 0; i < f->nparams && i < vec_len(f->locals); i++) {
        if (i) strbuf_puts(d->out, ", ");
        strbuf_printf(d->out, "%s ", vt_name(f->locals[i].type, f->locals[i].sty));
        dump_local_name(d, f, (LLocalId)i);
    }
    if (f->variadic) strbuf_puts(d->out, f->nparams ? ", ..." : "..."); /* M6 */
    strbuf_printf(d->out, ") %s", vt_name(f->ret, f->ret_sty));
    if (f->linkage == LLINK_EXPORT && f->c_name && f->name && strcmp(f->c_name, f->name) != 0)
        strbuf_printf(d->out, " as \"%s\"", f->c_name);
    comment_pos(d, line_start, f->span);
    strbuf_push(d->out, '\n');
    for (i = f->nparams; i < vec_len(f->locals); i++) {
        line_start = d->out->len;
        strbuf_printf(d->out, "  local %s%s%s ", f->locals[i].is_static ? "static " : "",
                      (f->locals[i].quals & TQ_VOLATILE) ? "volatile " : "", vt_name(f->locals[i].type, f->locals[i].sty));
        dump_local_name(d, f, (LLocalId)i);
        if (f->locals[i].is_static && f->locals[i].init) { /* M7: STAY HERE */
            strbuf_puts(d->out, " = ");
            dump_expr(d, f, f->locals[i].init);
        }
        comment_pos(d, line_start, f->locals[i].span);
        strbuf_push(d->out, '\n');
    }
    for (i = 1; i < vec_len(f->temp_types); i++)
        strbuf_printf(d->out, "  temp %%t%u %s\n", (unsigned)i,
                      vt_name(f->temp_types[i], i < vec_len(f->temp_stys) ? f->temp_stys[i] : NULL));
    for (i = 0; i < vec_len(f->body); i++) dump_stmt(d, f, f->body[i]);
}

static void dump_globals(LDumper *d) {
    size_t i;
    for (i = 0; i < vec_len(d->p->globals); i++) {
        const LGlobal *g = &d->p->globals[i];
        size_t line_start = d->out->len;
        strbuf_printf(d->out, "%s%s %s%s%s @%s", g->linkage == LLINK_EXTERN ? "extern " : "",
                      g->is_const ? "const" : "global", (g->quals & TQ_VOLATILE) ? "volatile " : "",
                      (g->linkage == LLINK_EXTERN && (g->quals & TQ_CONST)) ? "const " : "", vt_name(g->type, g->sty),
                      g->name ? g->name : "?");
        if (g->init) {
            strbuf_puts(d->out, " = ");
            dump_expr(d, NULL, g->init);
        }
        comment_pos(d, line_start, g->span);
        strbuf_push(d->out, '\n');
    }
    if (vec_len(d->p->globals)) strbuf_push(d->out, '\n');
}

void lir_dump(const LProgram *p, StrBuf *out) {
    LDumper d;
    size_t i;
    d.p = p;
    d.out = out;
    dump_globals(&d);
    for (i = 0; i < vec_len(p->funcs); i++) {
        if (i) strbuf_push(out, '\n');
        dump_func(&d, p->funcs[i]);
    }
    /* program-level annotations (only when present, so ordinary dumps are
     * unchanged): the 1.x entry method and the --std=t1 load failure */
    if (p->legacy_entry) strbuf_printf(out, "\nentry %s\n", func_display_name(&d, p->legacy_entry));
    if (p->load_failure) {
        strbuf_puts(out, "\nload-failure \"");
        strbuf_append_escaped(out, p->load_failure, intern_len(p->load_failure), ESC_SHOW);
        strbuf_puts(out, "\"\n");
    }
}
