/* ast_dump.c - deterministic S-expression dump of the AST (--emit=ast).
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

static void newline_indent(Dumper *d, int depth) {
    strbuf_push(d->out, '\n');
    strbuf_repeat(d->out, ' ', (size_t)depth * 2);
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
        strbuf_push(d->out, ')');
        break;
    }
}

static void dump_expr(Dumper *d, const Expr *e) {
    size_t i;
    if (!e) {
        strbuf_puts(d->out, "(null)");
        return;
    }
    switch (e->kind) {
    case EXPR_ERROR:
        strbuf_puts(d->out, "(error)");
        break;
    case EXPR_INT:
        strbuf_printf(d->out, "(int %s%llu)", e->int_lit.negative ? "-" : "",
                      (unsigned long long)e->int_lit.magnitude);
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
        }
        dump_expr(d, s->assign.target);
        strbuf_push(d->out, ' ');
        dump_expr(d, s->assign.value);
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
    case STMT_IF:
        strbuf_puts(d->out, "(if");
        pos(d, s->span);
        strbuf_push(d->out, ' ');
        dump_expr(d, s->if_.cond);
        newline_indent(d, depth + 1);
        strbuf_puts(d->out, "(then");
        dump_block_stmts(d, &s->if_.then_block, depth + 2);
        strbuf_push(d->out, ')');
        if (s->if_.has_else) {
            newline_indent(d, depth + 1);
            strbuf_puts(d->out, "(else");
            pos(d, s->if_.else_span);
            dump_block_stmts(d, &s->if_.else_block, depth + 2);
            strbuf_push(d->out, ')');
        }
        strbuf_push(d->out, ')');
        break;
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
