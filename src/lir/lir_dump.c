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
 */
#include "lir/lir.h"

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
    case LT_COUNT_: break;
    }
    return "?";
}

typedef struct LDumper {
    const LProgram *p;
    StrBuf *out;
} LDumper;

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
        strbuf_printf(d->out, "(conv %s ", ltype_name(e->type));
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
    }
}

static const char *panic_kind_name(int kind) {
    static const char *const names[] = {"explicit", "div_zero",  "bad_input", "bounds",
                                        "null",     "assert",    "oom",       "zero_step",
                                        "signal",   "mod_zero",  "legacy_load"};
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

static const char *func_display_name(const LFunc *f) {
    if (f->is_main) return "main";
    return f->name ? f->name : "?";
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
        strbuf_puts(d->out, s->call.callee ? func_display_name(s->call.callee) : "?");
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
    }
    comment_pos(d, line_start, s->span);
    strbuf_push(d->out, '\n');
}

static void dump_func(LDumper *d, const LFunc *f) {
    size_t line_start = d->out->len;
    size_t i;
    strbuf_printf(d->out, "func %s(", func_display_name(f));
    for (i = 0; i < f->nparams && i < vec_len(f->locals); i++) {
        if (i) strbuf_puts(d->out, ", ");
        strbuf_printf(d->out, "%s ", ltype_name(f->locals[i].type));
        dump_local_name(d, f, (LLocalId)i);
    }
    strbuf_printf(d->out, ") %s", ltype_name(f->ret));
    comment_pos(d, line_start, f->span);
    strbuf_push(d->out, '\n');
    for (i = f->nparams; i < vec_len(f->locals); i++) {
        line_start = d->out->len;
        strbuf_printf(d->out, "  local %s ", ltype_name(f->locals[i].type));
        dump_local_name(d, f, (LLocalId)i);
        comment_pos(d, line_start, f->locals[i].span);
        strbuf_push(d->out, '\n');
    }
    for (i = 1; i < vec_len(f->temp_types); i++)
        strbuf_printf(d->out, "  temp %%t%u %s\n", (unsigned)i, ltype_name(f->temp_types[i]));
    for (i = 0; i < vec_len(f->body); i++) dump_stmt(d, f, f->body[i]);
}

static void dump_globals(LDumper *d) {
    size_t i;
    for (i = 0; i < vec_len(d->p->globals); i++) {
        const LGlobal *g = &d->p->globals[i];
        size_t line_start = d->out->len;
        strbuf_printf(d->out, "%s %s @%s", g->is_const ? "const" : "global", ltype_name(g->type),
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
    if (p->legacy_entry) strbuf_printf(out, "\nentry %s\n", func_display_name(p->legacy_entry));
    if (p->load_failure) {
        strbuf_puts(out, "\nload-failure \"");
        strbuf_append_escaped(out, p->load_failure, intern_len(p->load_failure), ESC_SHOW);
        strbuf_puts(out, "\"\n");
    }
}
