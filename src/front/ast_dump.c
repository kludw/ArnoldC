/* ast_dump.c - deterministic S-expression dump of the AST (--emit=ast).
 *
 * M2 node forms (the AST-golden contract):
 *   (int 42) (int -2147483648) (int 255 hex) (int 10 bin) (char 65)
 *   (paren E)                  once per pair of parentheses (Expr.parens)
 *   (unary neg E) (binary add L R)
 *   (ternary C T E)            IF IT BLEEDS C WE CAN KILL IT T BULLSHIT E
 *   (cast (type i64) E)        I'M A COP YOU IDIOT(i64, E)
 *   (@min (type i8))           intrinsics, by source name
 *   (conv E)                   sema-inserted conversion (after sema only)
 *   (type i64)                 a type name; (type i64 BIG_MISTAKE) for an alias phrase
 *   (assign @l:c one-line T V) (assign @l:c compound-add T V)
 *   (assign @l:c inc T) / (assign @l:c dec T)
 *   (if @l:c else-if C ...)    the else-if arm inside the outer (else ...)
 *
 * M3 forms (globals and constants are printed among the functions in
 * source order):
 *   (float 1.5) (float -0) (float 1500) (float 1e+300)  the shortest
 *                              %.Ng text that reads back as the same double
 *                              (exponent form only from 1e17 or below 1e-4)
 *   (call paren (name f) A B)  a call, as a statement or inside an expression
 *   (global @l:c g (type i64) INIT) / (const @l:c K INIT)   top level
 *   (const @l:c K (type u8) INIT)                           local constant
 *   (func @l:c f (params (a (type i64)) b) (returns (type i64)) compact)
 *   (main @l:c (returns (type i32)) ...)
 *   (while @l:c (label outer) C (step (assign @l:c inc (name i))) ...)
 *   (for @l:c (label l) i (type u8) (from A) (until B) (by S) ...)
 *   (do-while @l:c (label l) C ...)   C is the DO IT AGAIN condition
 *   (break @l:c) (break @l:c outer) (continue @l:c) (continue @l:c outer)
 *   (switch @l:c V
 *     (case @l:c A B ...)
 *     (default @l:c ...))
 *   (exit @l:c) (exit @l:c CODE)
 *
 * M4 forms:
 *   (ptr T) (ptr POINT_BLANK T)          *T / POINT BLANK T
 *   (array N T) (array PHASED_PLASMA_RIFLE_IN_THE N T)   [N]T, N the size
 *                              expression as written
 *   (slice T)                  []T
 *   (qual const T) (qual volatile T) (qual const volatile T)
 *   (qual const EVERYTHING_FREEZES T)    a qualifier run (one node)
 *   (unary addr E) (unary deref E)       & / SARAH CONNOR, * / OPEN YOUR MIND
 *   (index B I) (slice B LO HI)          `_` for an omitted slice bound
 *   (member B name) (brace E ...) (zero) (sizeof T) (alloc T) (alloc T N)
 *   (free @l:c TARGET)
 *   (main @l:c (params (args (slice (type str)))) (returns (type i32)) ...)
 *
 * M5 forms (type declarations are printed among the functions and globals
 * in source order; their members one per line):
 *   (struct @l:c Point packed (align E)        `packed` / `(align E)`: the
 *     (field @l:c x (type i32))                attribute lines before it
 *     (field @l:c y (align E) (type i32))
 *     (anon union @l:c                         a nameless member
 *       (field @l:c a (type u8))))
 *   (union @l:c U ...)  (opaque struct @l:c FILE)  (opaque union @l:c H)
 *   (enum @l:c Mood (type u8)                  the base, when written
 *     (member @l:c CHILL)
 *     (member @l:c BULLSHIT (int 3)))
 *   (typedef @l:c Cb (fn ((type i32)) (type void)))
 *   (fn (P1 P2 ...) R)                         a function type
 *   (global @l:c g (align E) (type i64))  (decl @l:c x (align E) (type i32))
 *   (brace Point E ...)  (brace Point (named x E) (named y E))  (brace (named x E))
 *   (call paren CALLEE A ...)                  CALLEE any expression
 *   (@align_of (type T))  (@offset_of (type T) inner.x)
 *
 * M6 forms (imports, externs and compile-time ifs are printed among the
 * other top-level declarations in source order; the items of a
 * compile-time if only inside it, never twice even after comptime.c merged
 * the taken arm):
 *   (import @l:c "std/libc/stdio")  (import @l:c "net/proto" (as p))
 *   (extern @l:c printf (link "c") (params (fmt (ptr (qual const (type
 *     c_char)))) ...) (returns (type c_int)))   `...`: variadic
 *   (extern-var @l:c environ (ptr (ptr (type c_char))))
 *   (func @l:c f (export) ...)  (func @l:c f (export "c_name") ...)
 *   (func @l:c f (inline) (noreturn) ...)  (extern @l:c exit (noreturn) ...)
 *     (M9: after the export / link items)
 *   (func @l:c f (params (fmt T) ...) ... compact)   a variadic definition
 *   (fn ((type i32) ...) (type c_int))             a variadic fn type
 *   (type q.T)  (brace q.T (named x E))  (name q.f) (the last after sema)
 *   (@va_arg (type i32)) (@va_rest) (@os) (@arch) (@debug)
 *   (@flag (string "N")) (@has_flag (string "N"))
 *   (comptime-if @l:c
 *     (arm @l:c COND
 *       ITEM ...)
 *     (arm @l:c COND ...)                       a BULLSHIT BECAUSE arm
 *     (else @l:c ...))                          the final BULLSHIT arm
 *   Nested compile-time ifs recurse (at most MAX_BLOCK_DEPTH levels: the
 *   parser's E0111).
 *
 * Declarations and statements get one line each, indented by two spaces per
 * level and tagged with "@line:col" of their span start; expressions are
 * printed inline after their statement. The module is named by the basename
 * of its path so goldens do not depend on where the test runner lives:
 *
 *     (module "hello.arnoldc"
 *       (main @1:1
 *         (print @2:1 (string "hello world"))))
 */
#include "front/ast.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "util/path.h"
#include "util/vec.h"

typedef struct Dumper {
    const SourceFile *src;
    StrBuf *out;
    bool no_spans; /* M8: AST_DUMP_NO_SPANS */
} Dumper;

/* Indentation stops growing past this depth, so the dump of a long
 * else-if chain (each arm nests one level deeper in the AST) stays linear
 * in its size; real nesting is bounded far below it by E0111 anyway. */
#define DUMP_MAX_INDENT 200

static void newline_indent(Dumper *d, int depth) {
    strbuf_push(d->out, '\n');
    strbuf_repeat(d->out, ' ', (size_t)(depth > DUMP_MAX_INDENT ? DUMP_MAX_INDENT : depth) * 2);
}

/* An else block that holds exactly one else-if arm (parse.c's shape). */
static const Stmt *else_if_arm(const Stmt *s) {
    const Block *b = &s->if_.else_block;
    if (!s->if_.has_else || vec_len(b->stmts) != 1) return NULL;
    return b->stmts[0]->kind == STMT_IF && b->stmts[0]->if_.is_else_if ? b->stmts[0] : NULL;
}

static void pos(Dumper *d, Span s) {
    if (d->no_spans) return; /* M8: --no-spans */
    if (span_is_none(s) || !d->src || s.file != d->src->id) {
        strbuf_puts(d->out, " @?");
        return;
    }
    {
        LineCol lc = source_line_col(d->src, s.lo);
        strbuf_printf(d->out, " @%u:%u", (unsigned)lc.line, (unsigned)lc.col);
    }
}

static void quoted(Dumper *d, const char *s, size_t len) {
    strbuf_push(d->out, '"');
    strbuf_append_escaped(d->out, s, len, ESC_SHOW);
    strbuf_push(d->out, '"');
}

static void ident(Dumper *d, Ident id) {
    if (id.name) strbuf_append(d->out, id.name, intern_len(id.name));
    else strbuf_puts(d->out, "<none>");
}

static void dump_expr(Dumper *d, const Expr *e);

/* M4: a TypeExpr chain is a list (ast.h), dumped with a loop:
 *   (ptr [POINT_BLANK] T)  (array [PHASED_PLASMA_RIFLE_IN_THE] <size> T)
 *   (slice T)  (qual const|volatile|const volatile [EVERYTHING_FREEZES] T)
 *   (type name [ALIAS]) */
static void dump_type(Dumper *d, const TypeExpr *t) {
    size_t closers = 0;
    for (;;) {
        if (!t) {
            strbuf_puts(d->out, "(type <none>)");
            break;
        }
        if (t->kind == TYPEX_NAME) {
            strbuf_puts(d->out, "(type ");
            if (t->qualifier.name) { /* M6: `q.T` */
                ident(d, t->qualifier);
                strbuf_push(d->out, '.');
            }
            ident(d, t->name);
            if (t->alias != TK_NONE) strbuf_printf(d->out, " %s", token_kind_name(t->alias));
            strbuf_push(d->out, ')');
            break;
        }
        switch (t->kind) {
        case TYPEX_PTR:
            strbuf_puts(d->out, "(ptr ");
            break;
        case TYPEX_ARRAY:
            strbuf_puts(d->out, "(array ");
            break;
        case TYPEX_SLICE:
            strbuf_puts(d->out, "(slice ");
            break;
        case TYPEX_QUAL:
            strbuf_printf(d->out, "(qual %s ",
                          t->qual.quals == (TQ_CONST | TQ_VOLATILE) ? "const volatile"
                          : t->qual.quals == TQ_VOLATILE            ? "volatile"
                                                                    : "const");
            break;
        case TYPEX_FN: {
            /* M5: (fn (P1 P2 ...) R); parameter lists nest at most
             * MAX_EXPR_DEPTH deep (the parser), the result is the loop */
            size_t i;
            strbuf_puts(d->out, "(fn (");
            for (i = 0; i < vec_len(t->fn.params); i++) {
                if (i) strbuf_push(d->out, ' ');
                dump_type(d, t->fn.params[i]); /* nesting bounded by the parser */
            }
            if (t->fn.variadic) strbuf_puts(d->out, " ..."); /* M6 */
            strbuf_puts(d->out, ") ");
            break;
        }
        case TYPEX_NAME:
            break;
        }
        if (t->alias != TK_NONE) strbuf_printf(d->out, "%s ", token_kind_name(t->alias));
        closers++;
        switch (t->kind) {
        case TYPEX_PTR:
            t = t->ptr.pointee;
            break;
        case TYPEX_ARRAY:
            dump_expr(d, t->array.size);
            strbuf_push(d->out, ' ');
            t = t->array.elem;
            break;
        case TYPEX_SLICE:
            t = t->slice.elem;
            break;
        case TYPEX_QUAL:
            t = t->qual.base;
            break;
        case TYPEX_FN:
            t = t->fn.result;
            break;
        case TYPEX_NAME:
            break;
        }
    }
    while (closers--) strbuf_push(d->out, ')');
}

static void dump_expr_inner(Dumper *d, const Expr *e);

/* The shortest %.Ng (N = 1..17) text of v that strtod reads back exactly:
 * deterministic on glibc and macOS (both print correctly rounded). */
static void dump_double(Dumper *d, double v) {
    char buf[40];
    int prec;
    const char *ex;
    for (prec = 1; prec <= 17; prec++) {
        snprintf(buf, sizeof buf, "%.*g", prec, v);
        if (strtod(buf, NULL) == v) break;
    }
    /* %g switches to an exponent once the exponent reaches the precision:
     * print integral values below 1e17 in full (1500, not 1.5e+03) */
    ex = strchr(buf, 'e');
    if (ex) {
        int x = atoi(ex + 1);
        if (x >= 0 && x < 17) snprintf(buf, sizeof buf, "%.*g", x + 1 > prec ? x + 1 : prec, v);
    }
    strbuf_puts(d->out, buf);
}

static void dump_label(Dumper *d, const LoopInfo *li) {
    if (!li->label.name) return;
    strbuf_puts(d->out, " (label ");
    ident(d, li->label);
    strbuf_push(d->out, ')');
}

/* One "(paren ...)" per pair of parentheses around e. */
static void dump_expr(Dumper *d, const Expr *e) {
    unsigned i;
    if (!e) {
        strbuf_puts(d->out, "(null)");
        return;
    }
    for (i = 0; i < e->parens; i++) strbuf_puts(d->out, "(paren ");
    dump_expr_inner(d, e);
    for (i = 0; i < e->parens; i++) strbuf_push(d->out, ')');
}

static void dump_expr_inner(Dumper *d, const Expr *e) {
    size_t i;
    switch (e->kind) {
    case EXPR_ERROR:
        strbuf_puts(d->out, "(error)");
        break;
    case EXPR_FLOAT:
        strbuf_puts(d->out, "(float ");
        dump_double(d, e->float_lit.value);
        strbuf_push(d->out, ')');
        break;
    case EXPR_INT:
        if (e->int_lit.form == INTLIT_CHAR) {
            strbuf_printf(d->out, "(char %llu)", (unsigned long long)e->int_lit.magnitude);
            break;
        }
        strbuf_printf(d->out, "(int %s%llu%s)", e->int_lit.negative ? "-" : "",
                      (unsigned long long)e->int_lit.magnitude,
                      e->int_lit.form == INTLIT_HEX ? " hex" : e->int_lit.form == INTLIT_BIN ? " bin" : "");
        break;
    case EXPR_BOOL:
        strbuf_puts(d->out, e->bool_lit.value ? "(bool true)" : "(bool false)");
        break;
    case EXPR_STRING:
        strbuf_puts(d->out, "(string ");
        quoted(d, e->str_lit.bytes ? e->str_lit.bytes : "", e->str_lit.len);
        strbuf_push(d->out, ')');
        break;
    case EXPR_NAME:
        strbuf_puts(d->out, "(name ");
        if (e->qualifier.name) { /* M6 [sema]: a rewritten `q.name` */
            ident(d, e->qualifier);
            strbuf_push(d->out, '.');
        }
        ident(d, e->name);
        strbuf_push(d->out, ')');
        break;
    case EXPR_UNARY:
        strbuf_printf(d->out, "(unary %s ", unop_name(e->unary.op));
        dump_expr(d, e->unary.operand);
        strbuf_push(d->out, ')');
        break;
    case EXPR_BINARY:
        strbuf_printf(d->out, "(binary %s ", binop_name(e->binary.op));
        dump_expr(d, e->binary.lhs);
        strbuf_push(d->out, ' ');
        dump_expr(d, e->binary.rhs);
        strbuf_push(d->out, ')');
        break;
    case EXPR_CHAIN:
        strbuf_puts(d->out, "(chain ");
        dump_expr(d, e->chain.init);
        for (i = 0; i < vec_len(e->chain.steps); i++) {
            strbuf_printf(d->out, " (%s ", binop_name(e->chain.steps[i].op));
            dump_expr(d, e->chain.steps[i].operand);
            strbuf_push(d->out, ')');
        }
        strbuf_push(d->out, ')');
        break;
    case EXPR_CALL:
        strbuf_puts(d->out, e->call.form == CALL_LEGACY ? "(call legacy " : "(call paren ");
        if (e->call.resplit) strbuf_puts(d->out, "resplit ");
        dump_expr(d, e->call.callee);
        for (i = 0; i < vec_len(e->call.args); i++) {
            strbuf_push(d->out, ' ');
            dump_expr(d, e->call.args[i]);
        }
        strbuf_push(d->out, ')');
        break;
    case EXPR_READ_INT:
        strbuf_puts(d->out, "(read-int)");
        break;
    case EXPR_TERNARY:
        strbuf_puts(d->out, "(ternary ");
        dump_expr(d, e->ternary.cond);
        strbuf_push(d->out, ' ');
        dump_expr(d, e->ternary.then_);
        strbuf_push(d->out, ' ');
        dump_expr(d, e->ternary.else_);
        strbuf_push(d->out, ')');
        break;
    case EXPR_CAST:
        strbuf_puts(d->out, "(cast ");
        dump_type(d, e->cast.to);
        strbuf_push(d->out, ' ');
        dump_expr(d, e->cast.operand);
        strbuf_push(d->out, ')');
        break;
    case EXPR_INTRINSIC:
        strbuf_puts(d->out, "(@");
        if (e->intrinsic.name) strbuf_append(d->out, e->intrinsic.name, intern_len(e->intrinsic.name));
        if (e->intrinsic.type_arg) {
            strbuf_push(d->out, ' ');
            dump_type(d, e->intrinsic.type_arg);
        }
        for (i = 0; i < vec_len(e->intrinsic.path); i++) { /* M5: @offset_of */
            strbuf_push(d->out, i ? '.' : ' ');
            ident(d, e->intrinsic.path[i]);
        }
        for (i = 0; i < vec_len(e->intrinsic.args); i++) {
            strbuf_push(d->out, ' ');
            dump_expr(d, e->intrinsic.args[i]);
        }
        strbuf_push(d->out, ')');
        break;
    case EXPR_CONV:
        strbuf_puts(d->out, "(conv ");
        dump_expr(d, e->conv.operand);
        strbuf_push(d->out, ')');
        break;
    /* M4 */
    case EXPR_INDEX:
        strbuf_puts(d->out, "(index ");
        dump_expr(d, e->index.base);
        strbuf_push(d->out, ' ');
        dump_expr(d, e->index.index);
        strbuf_push(d->out, ')');
        break;
    case EXPR_SLICE:
        strbuf_puts(d->out, "(slice ");
        dump_expr(d, e->slice.base);
        strbuf_push(d->out, ' ');
        if (e->slice.lo) dump_expr(d, e->slice.lo);
        else strbuf_puts(d->out, "_");
        strbuf_push(d->out, ' ');
        if (e->slice.hi) dump_expr(d, e->slice.hi);
        else strbuf_puts(d->out, "_");
        strbuf_push(d->out, ')');
        break;
    case EXPR_MEMBER:
        strbuf_puts(d->out, "(member ");
        dump_expr(d, e->member.base);
        strbuf_push(d->out, ' ');
        ident(d, e->member.name);
        strbuf_push(d->out, ')');
        break;
    case EXPR_BRACE:
        strbuf_puts(d->out, "(brace");
        if (e->brace.type) { /* M5: `T{...}` */
            strbuf_push(d->out, ' ');
            if (e->brace.type->kind == TYPEX_NAME) {
                if (e->brace.type->qualifier.name) { /* M6: `q.T{...}` */
                    ident(d, e->brace.type->qualifier);
                    strbuf_push(d->out, '.');
                }
                ident(d, e->brace.type->name);
            } else {
                dump_type(d, e->brace.type);
            }
        }
        for (i = 0; i < vec_len(e->brace.elems); i++) {
            strbuf_push(d->out, ' ');
            if (e->brace.names && i < vec_len(e->brace.names)) { /* M5: named element */
                strbuf_puts(d->out, "(named ");
                ident(d, e->brace.names[i]);
                strbuf_push(d->out, ' ');
                dump_expr(d, e->brace.elems[i]);
                strbuf_push(d->out, ')');
            } else {
                dump_expr(d, e->brace.elems[i]);
            }
        }
        strbuf_push(d->out, ')');
        break;
    case EXPR_ZERO:
        strbuf_puts(d->out, "(zero)");
        break;
    case EXPR_SIZEOF:
        strbuf_puts(d->out, "(sizeof ");
        dump_type(d, e->sizeof_.type);
        strbuf_push(d->out, ')');
        break;
    case EXPR_ALLOC:
        strbuf_puts(d->out, "(alloc ");
        dump_type(d, e->alloc.type);
        if (e->alloc.count) {
            strbuf_push(d->out, ' ');
            dump_expr(d, e->alloc.count);
        }
        strbuf_push(d->out, ')');
        break;
    case EXPR_FORIN_ELEM: /* M7: sema only (never in an --emit=ast dump) */
        strbuf_puts(d->out, "(forin-elem)");
        break;
    }
}

static void dump_stmt(Dumper *d, const Stmt *s, int depth);

/* M5: the layout attributes written before a declaration (" packed",
 * " (align E)"). */
static void dump_attrs(Dumper *d, const LayoutAttrs *a) {
    if (a->packed) strbuf_puts(d->out, " packed");
    if (a->align) {
        strbuf_puts(d->out, " (align ");
        dump_expr(d, a->align);
        strbuf_push(d->out, ')');
    }
}

/* Children of a block, each on its own line at depth. */
static void dump_block_stmts(Dumper *d, const Block *b, int depth) {
    size_t i;
    for (i = 0; i < vec_len(b->stmts); i++) {
        newline_indent(d, depth);
        dump_stmt(d, b->stmts[i], depth);
    }
}

static void dump_stmt(Dumper *d, const Stmt *s, int depth) {
    size_t i;
    switch (s->kind) {
    case STMT_ERROR:
        strbuf_puts(d->out, "(error");
        pos(d, s->span);
        strbuf_push(d->out, ')');
        break;
    case STMT_DECL:
        strbuf_puts(d->out, s->decl.is_const ? "(const" : "(decl");
        pos(d, s->span);
        if (s->decl.is_static) strbuf_puts(d->out, " static"); /* M7 */
        strbuf_push(d->out, ' ');
        ident(d, s->decl.name);
        dump_attrs(d, &s->decl.attrs);
        if (s->decl.type) {
            strbuf_push(d->out, ' ');
            dump_type(d, s->decl.type);
        }
        if (s->decl.init) {
            strbuf_push(d->out, ' ');
            dump_expr(d, s->decl.init);
        }
        strbuf_push(d->out, ')');
        break;
    case STMT_ASSIGN:
        strbuf_puts(d->out, "(assign");
        pos(d, s->span);
        switch (s->assign.form) {
        case ASSIGN_CHAIN: strbuf_puts(d->out, " chain "); break;
        case ASSIGN_ONE_LINE: strbuf_puts(d->out, " one-line "); break;
        case ASSIGN_COMPOUND: strbuf_printf(d->out, " compound-%s ", binop_name(s->assign.op)); break;
        case ASSIGN_INC: strbuf_puts(d->out, " inc "); break;
        case ASSIGN_DEC: strbuf_puts(d->out, " dec "); break;
        }
        dump_expr(d, s->assign.target);
        if (s->assign.form != ASSIGN_INC && s->assign.form != ASSIGN_DEC) {
            strbuf_push(d->out, ' ');
            dump_expr(d, s->assign.value);
        }
        strbuf_push(d->out, ')');
        break;
    case STMT_PRINT:
        strbuf_puts(d->out, "(print");
        pos(d, s->span);
        if (s->print.kind == PRINT_NO_NEWLINE) strbuf_puts(d->out, " no-newline");
        else if (s->print.kind == PRINT_STDERR) strbuf_puts(d->out, " stderr");
        for (i = 0; i < vec_len(s->print.args); i++) {
            strbuf_push(d->out, ' ');
            dump_expr(d, s->print.args[i]);
        }
        strbuf_push(d->out, ')');
        break;
    case STMT_IF: {
        /* an else-if chain is walked iteratively (it may be very long),
         * printing each arm nested in the previous one's else, as the AST
         * holds it; the pending `))` are written at the end */
        const Stmt *arm = s;
        size_t open = 0;
        int dep = depth;
        for (;;) {
            const Stmt *next;
            strbuf_puts(d->out, "(if");
            pos(d, arm->span);
            if (arm->if_.is_else_if) strbuf_puts(d->out, " else-if");
            strbuf_push(d->out, ' ');
            dump_expr(d, arm->if_.cond);
            newline_indent(d, dep + 1);
            strbuf_puts(d->out, "(then");
            dump_block_stmts(d, &arm->if_.then_block, dep + 2);
            strbuf_push(d->out, ')');
            if (!arm->if_.has_else) break;
            newline_indent(d, dep + 1);
            strbuf_puts(d->out, "(else");
            pos(d, arm->if_.else_span);
            next = else_if_arm(arm);
            if (!next) {
                dump_block_stmts(d, &arm->if_.else_block, dep + 2);
                strbuf_push(d->out, ')');
                break;
            }
            newline_indent(d, dep + 2);
            open++;
            arm = next;
            dep += 2;
        }
        strbuf_push(d->out, ')');
        for (i = 0; i < open; i++) strbuf_puts(d->out, "))");
        break;
    }
    case STMT_WHILE:
        strbuf_puts(d->out, "(while");
        pos(d, s->span);
        dump_label(d, &s->while_.loop);
        strbuf_push(d->out, ' ');
        dump_expr(d, s->while_.cond);
        if (s->while_.step) {
            strbuf_puts(d->out, " (step ");
            dump_stmt(d, s->while_.step, depth);
            strbuf_push(d->out, ')');
        }
        dump_block_stmts(d, &s->while_.body, depth + 1);
        strbuf_push(d->out, ')');
        break;
    case STMT_CALL:
        strbuf_puts(d->out, "(call-stmt");
        pos(d, s->span);
        if (s->call.target) {
            strbuf_puts(d->out, " (target ");
            dump_expr(d, s->call.target);
            strbuf_push(d->out, ')');
        }
        strbuf_push(d->out, ' ');
        dump_expr(d, s->call.call);
        strbuf_push(d->out, ')');
        break;
    case STMT_RETURN:
        strbuf_puts(d->out, "(return");
        pos(d, s->span);
        if (s->ret.value) {
            strbuf_push(d->out, ' ');
            dump_expr(d, s->ret.value);
        }
        strbuf_push(d->out, ')');
        break;
    case STMT_FOR:
        strbuf_puts(d->out, "(for");
        pos(d, s->span);
        dump_label(d, &s->for_.loop);
        strbuf_push(d->out, ' ');
        ident(d, s->for_.var);
        if (s->for_.type) {
            strbuf_push(d->out, ' ');
            dump_type(d, s->for_.type);
        }
        strbuf_puts(d->out, " (from ");
        dump_expr(d, s->for_.from);
        strbuf_puts(d->out, ") (until ");
        dump_expr(d, s->for_.until);
        strbuf_push(d->out, ')');
        if (s->for_.by) {
            strbuf_puts(d->out, " (by ");
            dump_expr(d, s->for_.by);
            strbuf_push(d->out, ')');
        }
        dump_block_stmts(d, &s->for_.body, depth + 1);
        strbuf_push(d->out, ')');
        break;
    case STMT_DO_WHILE:
        strbuf_puts(d->out, "(do-while");
        pos(d, s->span);
        dump_label(d, &s->do_.loop);
        strbuf_push(d->out, ' ');
        dump_expr(d, s->do_.cond);
        dump_block_stmts(d, &s->do_.body, depth + 1);
        strbuf_push(d->out, ')');
        break;
    case STMT_BREAK:
    case STMT_CONTINUE:
        strbuf_puts(d->out, s->kind == STMT_BREAK ? "(break" : "(continue");
        pos(d, s->span);
        if (s->jump.label.name) {
            strbuf_push(d->out, ' ');
            ident(d, s->jump.label);
        }
        strbuf_push(d->out, ')');
        break;
    case STMT_SWITCH:
        strbuf_puts(d->out, "(switch");
        pos(d, s->span);
        strbuf_push(d->out, ' ');
        dump_expr(d, s->switch_.value);
        for (i = 0; i < vec_len(s->switch_.cases); i++) {
            const SwitchCase *c = &s->switch_.cases[i];
            size_t j;
            newline_indent(d, depth + 1);
            strbuf_puts(d->out, c->is_default ? "(default" : "(case");
            pos(d, c->span);
            for (j = 0; j < vec_len(c->values); j++) {
                strbuf_push(d->out, ' ');
                dump_expr(d, c->values[j]);
            }
            dump_block_stmts(d, &c->body, depth + 2);
            strbuf_push(d->out, ')');
        }
        strbuf_push(d->out, ')');
        break;
    case STMT_EXIT:
        strbuf_puts(d->out, "(exit");
        pos(d, s->span);
        if (s->exit_.code) {
            strbuf_push(d->out, ' ');
            dump_expr(d, s->exit_.code);
        }
        strbuf_push(d->out, ')');
        break;
    case STMT_FREE: /* M4 */
        strbuf_puts(d->out, "(free");
        pos(d, s->span);
        strbuf_push(d->out, ' ');
        dump_expr(d, s->free_.target);
        strbuf_push(d->out, ')');
        break;
    /* M7 (contract dump forms; P1 owns the final text and the goldens) */
    case STMT_DEFER:
        strbuf_puts(d->out, "(defer");
        pos(d, s->span);
        if (s->defer.body) { /* one simple statement: no recursion depth */
            strbuf_push(d->out, ' ');
            dump_stmt(d, s->defer.body, depth);
        }
        strbuf_push(d->out, ')');
        break;
    case STMT_ASSERT:
        strbuf_puts(d->out, "(assert");
        pos(d, s->span);
        strbuf_push(d->out, ' ');
        if (s->assert_.cond_text) quoted(d, s->assert_.cond_text, intern_len(s->assert_.cond_text));
        strbuf_push(d->out, ' ');
        dump_expr(d, s->assert_.cond);
        if (s->assert_.msg) {
            strbuf_push(d->out, ' ');
            dump_expr(d, s->assert_.msg);
        }
        strbuf_push(d->out, ')');
        break;
    case STMT_PANIC:
        strbuf_puts(d->out, "(panic");
        pos(d, s->span);
        if (s->panic.msg) {
            strbuf_push(d->out, ' ');
            dump_expr(d, s->panic.msg);
        }
        strbuf_push(d->out, ')');
        break;
    case STMT_GOTO:
        strbuf_puts(d->out, "(goto");
        pos(d, s->span);
        strbuf_push(d->out, ' ');
        ident(d, s->goto_.label);
        strbuf_push(d->out, ')');
        break;
    case STMT_LABEL:
        strbuf_puts(d->out, "(label");
        pos(d, s->span);
        strbuf_push(d->out, ' ');
        ident(d, s->label.name);
        strbuf_push(d->out, ')');
        break;
    case STMT_FOR_IN:
        strbuf_puts(d->out, "(for-in");
        pos(d, s->span);
        dump_label(d, &s->for_in.loop);
        if (s->for_in.index.name) {
            strbuf_puts(d->out, " (index ");
            ident(d, s->for_in.index);
            strbuf_push(d->out, ')');
        }
        strbuf_puts(d->out, s->for_in.by_ptr ? " (ptr " : " ");
        ident(d, s->for_in.elem);
        if (s->for_in.by_ptr) strbuf_push(d->out, ')');
        if (s->for_in.type) {
            strbuf_push(d->out, ' ');
            dump_type(d, s->for_in.type);
        }
        strbuf_puts(d->out, " (in ");
        dump_expr(d, s->for_in.source);
        strbuf_push(d->out, ')');
        dump_block_stmts(d, &s->for_in.body, depth + 1);
        strbuf_push(d->out, ')');
        break;
    }
}

static void dump_params(Dumper *d, const FuncDecl *f) {
    size_t i;
    strbuf_puts(d->out, " (params");
    for (i = 0; i < vec_len(f->params); i++) {
        strbuf_push(d->out, ' ');
        if (f->params[i].type) {
            strbuf_push(d->out, '(');
            ident(d, f->params[i].name);
            strbuf_push(d->out, ' ');
            dump_type(d, f->params[i].type);
            strbuf_push(d->out, ')');
        } else {
            ident(d, f->params[i].name);
        }
    }
    if (f->variadic) strbuf_puts(d->out, " ..."); /* M6 */
    strbuf_push(d->out, ')');
}

/* M6: the FFI attribute lines before a declaration: " (export)",
 * " (export \"c_name\")", " (link \"m\")" per @link line; M9: " (inline)",
 * " (noreturn)". */
static void dump_ffi(Dumper *d, const FfiAttrs *f) {
    size_t i;
    if (f->export_) {
        strbuf_puts(d->out, " (export");
        if (f->export_name) {
            strbuf_push(d->out, ' ');
            quoted(d, f->export_name, intern_len(f->export_name));
        }
        strbuf_push(d->out, ')');
    }
    for (i = 0; i < vec_len(f->links); i++) {
        strbuf_puts(d->out, " (link ");
        quoted(d, f->links[i], intern_len(f->links[i]));
        strbuf_push(d->out, ')');
    }
    if (f->inline_) strbuf_puts(d->out, " (inline)");     /* M9 */
    if (f->noreturn) strbuf_puts(d->out, " (noreturn)"); /* M9 */
}

static void dump_returns(Dumper *d, const FuncDecl *f) {
    if (!f->returns_value) return;
    strbuf_puts(d->out, " (returns");
    if (f->ret_type) {
        strbuf_push(d->out, ' ');
        dump_type(d, f->ret_type);
    }
    strbuf_push(d->out, ')');
}

/* M5: a record body, one member per line at `depth` (anonymous members
 * recurse: at most MAX_ANON_DEPTH levels, parse_expr.h). */
static void dump_record(Dumper *d, const RecordDecl *r, int depth) {
    size_t i;
    if (r->opaque) strbuf_puts(d->out, "opaque ");
    strbuf_puts(d->out, r->is_union ? "union" : "struct");
    if (r->name.name) {
        pos(d, r->open_span);
        strbuf_push(d->out, ' ');
        ident(d, r->name);
    } else {
        pos(d, r->open_span);
    }
    dump_attrs(d, &r->attrs);
    for (i = 0; i < vec_len(r->fields); i++) {
        const FieldDecl *f = &r->fields[i];
        newline_indent(d, depth + 1);
        if (f->anon) {
            strbuf_puts(d->out, "(anon ");
            dump_record(d, f->anon, depth + 1);
            strbuf_push(d->out, ')');
            continue;
        }
        strbuf_puts(d->out, "(field");
        pos(d, f->span);
        strbuf_push(d->out, ' ');
        ident(d, f->name);
        dump_attrs(d, &f->attrs);
        strbuf_push(d->out, ' ');
        dump_type(d, f->type);
        strbuf_push(d->out, ')');
    }
}

static void dump_decl(Dumper *d, const Decl *decl, int depth) {
    const FuncDecl *f = &decl->func;
    switch (decl->kind) {
    case DECL_MAIN:
        strbuf_puts(d->out, "(main");
        pos(d, f->open_span);
        if (vec_len(f->params) > 0) dump_params(d, f); /* M4: args: []str */
        dump_returns(d, f);                            /* M3: GIVE THESE PEOPLE AIR i32 */
        break;
    case DECL_FUNC:
        strbuf_puts(d->out, "(func");
        pos(d, f->open_span);
        strbuf_push(d->out, ' ');
        ident(d, f->name);
        dump_ffi(d, &decl->ffi); /* M6: @export */
        dump_params(d, f);
        dump_returns(d, f);
        if (f->legacy_header) strbuf_puts(d->out, " legacy");
        if (f->header == FUNC_HEADER_COMPACT) strbuf_puts(d->out, " compact");
        break;
    case DECL_IMPORT: { /* M6 */
        const ImportDecl *im = &decl->import_;
        strbuf_puts(d->out, "(import");
        pos(d, im->kw_span);
        strbuf_push(d->out, ' ');
        quoted(d, im->path ? im->path : "", im->path ? intern_len(im->path) : 0);
        if (im->as_name.name) {
            strbuf_puts(d->out, " (as ");
            ident(d, im->as_name);
            strbuf_push(d->out, ')');
        }
        strbuf_push(d->out, ')');
        return;
    }
    case DECL_EXTERN_FUNC:
        strbuf_puts(d->out, "(extern");
        pos(d, decl->span);
        strbuf_push(d->out, ' ');
        ident(d, f->name);
        dump_ffi(d, &decl->ffi);
        dump_params(d, f);
        dump_returns(d, f);
        strbuf_push(d->out, ')');
        return;
    case DECL_EXTERN_VAR:
        strbuf_puts(d->out, "(extern-var");
        pos(d, decl->span);
        strbuf_push(d->out, ' ');
        ident(d, decl->var.name);
        dump_ffi(d, &decl->ffi);
        strbuf_push(d->out, ' ');
        dump_type(d, decl->var.type);
        strbuf_push(d->out, ')');
        return;
    case DECL_STATIC_ASSERT: /* M7 */
        strbuf_puts(d->out, "(static-assert");
        pos(d, decl->span);
        strbuf_push(d->out, ' ');
        if (decl->assert_.cond_text)
            quoted(d, decl->assert_.cond_text, intern_len(decl->assert_.cond_text));
        strbuf_push(d->out, ' ');
        dump_expr(d, decl->assert_.cond);
        if (decl->assert_.msg) {
            strbuf_push(d->out, ' ');
            dump_expr(d, decl->assert_.msg);
        }
        strbuf_push(d->out, ')');
        return;
    case DECL_COMPTIME_IF: {
        const ComptimeIf *ci = &decl->comptime_if;
        size_t i, j;
        strbuf_puts(d->out, "(comptime-if");
        pos(d, decl->span);
        for (i = 0; i < vec_len(ci->arms); i++) {
            const ComptimeArm *arm = &ci->arms[i];
            newline_indent(d, depth + 1);
            strbuf_puts(d->out, arm->cond ? "(arm" : "(else");
            pos(d, arm->kw_span);
            if (arm->cond) {
                strbuf_push(d->out, ' ');
                dump_expr(d, arm->cond);
            }
            for (j = 0; j < vec_len(arm->items); j++) {
                newline_indent(d, depth + 2);
                dump_decl(d, arm->items[j], depth + 2); /* nesting bounded by the parser (E0111) */
            }
            strbuf_push(d->out, ')');
        }
        strbuf_push(d->out, ')');
        return;
    }
    case DECL_RECORD:
        strbuf_push(d->out, '(');
        if (decl->record.opaque) {
            /* (opaque struct @l:c FILE): the position of the extern phrase */
            strbuf_puts(d->out, "opaque ");
            strbuf_puts(d->out, decl->record.is_union ? "union" : "struct");
            pos(d, decl->span);
            strbuf_push(d->out, ' ');
            ident(d, decl->record.name);
        } else {
            dump_record(d, &decl->record, depth);
        }
        strbuf_push(d->out, ')');
        return;
    case DECL_ENUM: {
        const EnumDecl *en = &decl->enum_;
        size_t i;
        strbuf_puts(d->out, "(enum");
        pos(d, decl->span);
        strbuf_push(d->out, ' ');
        ident(d, en->name);
        if (en->base) {
            strbuf_push(d->out, ' ');
            dump_type(d, en->base);
        }
        for (i = 0; i < vec_len(en->members); i++) {
            const EnumMember *m = &en->members[i];
            newline_indent(d, depth + 1);
            strbuf_puts(d->out, "(member");
            pos(d, m->span);
            strbuf_push(d->out, ' ');
            ident(d, m->name);
            if (m->value) {
                strbuf_push(d->out, ' ');
                dump_expr(d, m->value);
            }
            strbuf_push(d->out, ')');
        }
        strbuf_push(d->out, ')');
        return;
    }
    case DECL_TYPEDEF:
        strbuf_puts(d->out, "(typedef");
        pos(d, decl->span);
        strbuf_push(d->out, ' ');
        ident(d, decl->typedef_.name);
        strbuf_push(d->out, ' ');
        dump_type(d, decl->typedef_.target);
        strbuf_push(d->out, ')');
        return;
    case DECL_VAR: {
        /* M3: a top-level HEY CHRISTMAS TREE / IT CAN'T BE BARGAINED WITH (from
         * AstModule.globals, merged into source order by ast_dump) */
        const VarDecl *v = &decl->var;
        strbuf_puts(d->out, v->is_const ? "(const" : "(global");
        pos(d, decl->span);
        strbuf_push(d->out, ' ');
        ident(d, v->name);
        dump_attrs(d, &v->attrs);
        if (v->type) {
            strbuf_push(d->out, ' ');
            dump_type(d, v->type);
        }
        if (v->init) {
            strbuf_push(d->out, ' ');
            dump_expr(d, v->init);
        }
        strbuf_push(d->out, ')');
        return;
    }
    }
    dump_block_stmts(d, &f->body, depth + 1);
    strbuf_push(d->out, ')');
}

/* M6: the source range of a top-level compile-time if (its BECAUSE
 * through its closer, or its last item when it was never closed). */
static void ctif_range(const Decl *ct, uint32_t *lo, uint32_t *hi) {
    const ComptimeIf *ci = &ct->comptime_if;
    *lo = ct->span.lo;
    *hi = ct->span.hi;
    if (!span_is_none(ci->end_span)) {
        *hi = ci->end_span.hi;
    } else if (vec_len(ci->arms) > 0) {
        const ComptimeArm *last = &vec_last(ci->arms);
        if (last->kw_span.hi > *hi) *hi = last->kw_span.hi;
        if (vec_len(last->items) > 0 && vec_last(last->items)->span.hi > *hi) *hi = vec_last(last->items)->span.hi;
    }
}

void ast_dump(const AstModule *m, StrBuf *out) { ast_dump_ex(m, out, 0); }

void ast_dump_ex(const AstModule *m, StrBuf *out, unsigned flags) {
    Dumper d;
    d.src = m->src;
    d.out = out;
    d.no_spans = (flags & AST_DUMP_NO_SPANS) != 0;
    strbuf_puts(out, "(module ");
    if (d.no_spans) {
        strbuf_puts(out, "\"\""); /* M8: no file name either */
    } else if (m->src && m->src->path) {
        const char *base = path_basename(m->src->path);
        quoted(&d, base, strlen(base));
    } else {
        strbuf_puts(out, "\"<input>\"");
    }
    {
        /* functions, (M3) globals / constants, (M5) type declarations and
         * (M6) imports, externs and compile-time ifs, merged by source
         * position. A declaration inside a top-level compile-time if (in
         * a module vec only after comptime.c merged its arm) is printed in
         * the compile-time if, not again here. */
        enum { NV = 7 };
        const Decl *const *vecs[NV];
        size_t pos_[NV] = {0, 0, 0, 0, 0, 0, 0}, len[NV], ct = 0;
        vecs[0] = (const Decl *const *)m->decls;
        vecs[1] = (const Decl *const *)m->globals;
        vecs[2] = (const Decl *const *)m->types;
        vecs[3] = (const Decl *const *)m->imports;
        vecs[4] = (const Decl *const *)m->externs;
        vecs[5] = (const Decl *const *)m->comptime_ifs;
        len[0] = vec_len(m->decls);
        len[1] = vec_len(m->globals);
        len[2] = vec_len(m->types);
        len[3] = vec_len(m->imports);
        len[4] = vec_len(m->externs);
        len[5] = vec_len(m->comptime_ifs);
        vecs[6] = (const Decl *const *)m->static_asserts; /* M7 */
        len[6] = vec_len(m->static_asserts);
        for (;;) {
            int best = -1, k;
            const Decl *dc;
            for (k = 0; k < NV; k++) {
                if (pos_[k] >= len[k]) continue;
                if (best < 0 || vecs[k][pos_[k]]->span.lo < vecs[best][pos_[best]]->span.lo) best = k;
            }
            if (best < 0) break;
            dc = vecs[best][pos_[best]++];
            if (dc->kind != DECL_COMPTIME_IF) {
                /* the compile-time ifs are sorted too: skip the ones that end
                 * before dc, then test whether dc lies in the next one */
                uint32_t lo = 0, hi = 0;
                bool inside = false;
                while (ct < len[5]) {
                    ctif_range(vecs[5][ct], &lo, &hi);
                    if (hi > dc->span.lo) break;
                    ct++;
                }
                if (ct < len[5]) inside = lo <= dc->span.lo && dc->span.lo < hi;
                if (inside) continue;
            }
            newline_indent(&d, 1);
            dump_decl(&d, dc, 1);
        }
    }
    strbuf_puts(out, ")\n");
}
