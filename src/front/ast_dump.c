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

#include <string.h>

#include "util/path.h"
#include "util/vec.h"

typedef struct Dumper {
    const SourceFile *src;
    StrBuf *out;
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

static void dump_type(Dumper *d, const TypeExpr *t) {
    if (!t) {
        strbuf_puts(d->out, "(type <none>)");
        return;
    }
    switch (t->kind) {
    case TYPEX_NAME:
        strbuf_puts(d->out, "(type ");
        ident(d, t->name);
        if (t->alias != TK_NONE) strbuf_printf(d->out, " %s", token_kind_name(t->alias));
        strbuf_push(d->out, ')');
        break;
    }
}

static void dump_expr_inner(Dumper *d, const Expr *e);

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
    }
}

static void dump_stmt(Dumper *d, const Stmt *s, int depth);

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
        strbuf_puts(d->out, "(decl");
        pos(d, s->span);
        strbuf_push(d->out, ' ');
        ident(d, s->decl.name);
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
        strbuf_push(d->out, ' ');
        dump_expr(d, s->while_.cond);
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
    }
}

static void dump_decl(Dumper *d, const Decl *decl, int depth) {
    const FuncDecl *f = &decl->func;
    size_t i;
    switch (decl->kind) {
    case DECL_MAIN:
        strbuf_puts(d->out, "(main");
        pos(d, f->open_span);
        break;
    case DECL_FUNC:
        strbuf_puts(d->out, "(func");
        pos(d, f->open_span);
        strbuf_push(d->out, ' ');
        ident(d, f->name);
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
        strbuf_push(d->out, ')');
        if (f->returns_value) {
            strbuf_puts(d->out, " (returns");
            if (f->ret_type) {
                strbuf_push(d->out, ' ');
                dump_type(d, f->ret_type);
            }
            strbuf_push(d->out, ')');
        }
        if (f->legacy_header) strbuf_puts(d->out, " legacy");
        break;
    }
    dump_block_stmts(d, &f->body, depth + 1);
    strbuf_push(d->out, ')');
}

void ast_dump(const AstModule *m, StrBuf *out) {
    Dumper d;
    size_t i;
    d.src = m->src;
    d.out = out;
    strbuf_puts(out, "(module ");
    if (m->src && m->src->path) {
        const char *base = path_basename(m->src->path);
        quoted(&d, base, strlen(base));
    } else {
        strbuf_puts(out, "\"<input>\"");
    }
    for (i = 0; i < vec_len(m->decls); i++) {
        newline_indent(&d, 1);
        dump_decl(&d, m->decls[i], 1);
    }
    strbuf_puts(out, ")\n");
}
