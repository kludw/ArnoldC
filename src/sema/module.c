/* module.c - modules, qualifiers and privacy (module.h). Owner: sema (P2).
 *
 *   pass 0   module_check_imports: qualifiers per file (E0604, E0602 with an
 *            `AS` fix-it, W0612, W0613) and IT'S SHOWTIME in an imported
 *            module (E0606);
 *   pass 1q  sema_qualify_program: every `q.name` of every module (an
 *            unparenthesised EXPR_NAME q directly followed by `.`, q one of
 *            the file's qualifiers) is resolved in q's module and the
 *            EXPR_MEMBER rewritten in place into an EXPR_NAME with
 *            `qualifier` and `sym` (sema.h S61); every TYPEX_NAME `q.T`
 *            gets its SYM_TYPE (E0608 unknown, E0607 private, E0305 for a
 *            q that is no qualifier). Untaken compile-time arms are never
 *            walked (they are not in the module's vecs).
 * Walks recurse only where the parser bounds the nesting (expressions:
 * MAX_EXPR_DEPTH; blocks: MAX_BLOCK_DEPTH; anonymous members:
 * MAX_ANON_DEPTH); type chains are loops. Modules are visited in load
 * order, declarations in source order, so diagnostics are deterministic.
 */
#include "sema/module.h"

#include <string.h>

#include "compiler.h"
#include "diag/suggest.h"
#include "sema/sema_internal.h"
#include "util/strbuf.h"
#include "util/vec.h"

static bool ident_start(char ch) { return (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || ch == '_'; }
static bool ident_char(char ch) { return ident_start(ch) || (ch >= '0' && ch <= '9'); }

StrId module_import_qualifier(Compiler *c, const ImportDecl *imp) {
    const char *path, *last, *end, *p;
    size_t len;
    if (!imp) return NULL;
    if (imp->as_name.name) return imp->as_name.name;
    path = imp->path;
    if (!path || !*path) return NULL;
    len = strlen(path);
    end = path + len;
    if (len >= 8 && strcmp(end - 8, ".arnoldc") == 0) end -= 8;
    while (end > path && end[-1] == '/') end--; /* "a/b/" -> "a/b" */
    last = end;
    while (last > path && last[-1] != '/') last--;
    if (last == end || !ident_start(*last)) return NULL;
    for (p = last; p < end; p++)
        if (!ident_char(*p)) return NULL;
    return compiler_intern(c, last, (size_t)(end - last));
}

const Decl *module_find_qualifier(const AstModule *m, StrId q) {
    if (!m || !q || !m->qualifiers.arena) return NULL;
    return (const Decl *)map_get(&m->qualifiers, q);
}

StrId module_suggest_qualifier(Arena *a, const AstModule *m, StrId name) {
    StrId *cands = NULL;
    size_t i;
    if (!m || !name) return NULL;
    for (i = 0; i < vec_len(m->imports); i++) { /* source order: deterministic */
        const Decl *d = m->imports[i];
        if (d->kind == DECL_IMPORT && d->import_.qualifier && !d->import_.redundant &&
            module_find_qualifier(m, d->import_.qualifier) == d)
            vec_push(a, cands, d->import_.qualifier);
    }
    return vec_len(cands) ? suggest_name(name, cands, vec_len(cands)) : NULL;
}

/* ---- pass 0 ---------------------------------------------------------------------------- */

/* The import path as written, for messages. */
static const char *import_text(const ImportDecl *imp) { return imp->path ? imp->path : "?"; }

/* An identifier made from the bytes [b, e) ('_' for every other byte, a
 * leading '_' before a digit); NULL when nothing usable remains. */
static StrId sanitize_ident(Compiler *c, const char *b, const char *e) {
    StrBuf sb;
    const char *p;
    bool any = false;
    strbuf_init(&sb, &c->scratch);
    for (p = b; p < e; p++) {
        char ch = *p;
        if (!any && ch >= '0' && ch <= '9') strbuf_push(&sb, '_');
        if (ident_char(ch)) {
            strbuf_push(&sb, ch);
            any = true;
        } else if (any) {
            strbuf_push(&sb, '_');
        }
    }
    if (!any) return NULL;
    return compiler_intern(c, strbuf_cstr(&sb), strlen(strbuf_cstr(&sb)));
}

/* The last path component of an import without ".arnoldc" as [b, e). */
static void last_component(const char *path, const char **b, const char **e) {
    size_t len = strlen(path);
    const char *end = path + len, *last;
    if (len >= 8 && strcmp(end - 8, ".arnoldc") == 0) end -= 8;
    while (end > path && end[-1] == '/') end--;
    last = end;
    while (last > path && last[-1] != '/') last--;
    *b = last;
    *e = end;
}

/* A fresh qualifier for an import (E0602 / E0604 fix-its): the last two
 * path components joined by '_' ("std/libc/math" -> libc_math), else the
 * last one, made an identifier; a numeric suffix while it is taken. */
static StrId fresh_qualifier(Compiler *c, const AstModule *m, const ImportDecl *imp) {
    const char *b, *e, *pb;
    StrId q = NULL;
    unsigned k;
    if (!imp->path || !*imp->path) return compiler_intern(c, "m", 1);
    last_component(imp->path, &b, &e);
    pb = b;
    if (pb > imp->path) {
        pb--; /* the '/' */
        while (pb > imp->path && pb[-1] != '/') pb--;
        q = sanitize_ident(c, pb, e);
    }
    if (!q || module_find_qualifier(m, q)) q = sanitize_ident(c, b, e);
    if (!q) q = compiler_intern(c, "m", 1);
    for (k = 2; module_find_qualifier(m, q) && k < 1000; k++) {
        char *t = arena_printf(&c->arena, "%s%u", q, k);
        if (!module_find_qualifier(m, compiler_intern(c, t, strlen(t)))) {
            q = compiler_intern(c, t, strlen(t));
            break;
        }
    }
    return q;
}

/* Insert ` AS q` right after the path string (a fix-it), or replace the
 * written AS name. */
static void as_fixit(Compiler *c, Diagnostic *dg, const ImportDecl *imp, StrId q) {
    if (imp->as_name.name) {
        diag_fixit(&c->diag, dg, imp->as_name.span, q);
    } else {
        Span at = span_make(imp->path_span.file, imp->path_span.hi, imp->path_span.hi);
        diag_fixit(&c->diag, dg, at, arena_printf(&c->arena, " AS %s", q));
    }
}

static Span import_qual_span(const ImportDecl *imp) { return imp->as_name.name ? imp->as_name.span : imp->path_span; }

bool module_check_imports(Compiler *c, AstProgram *p) {
    uint32_t errs = c->diag.error_count;
    size_t i, j;
    for (i = 0; i < vec_len(p->modules); i++) {
        AstModule *m = p->modules[i];
        if (!m->qualifiers.arena) map_init(&m->qualifiers, &c->arena);
        for (j = 0; j < vec_len(m->imports); j++) {
            Decl *d = m->imports[j];
            ImportDecl *imp = &d->import_;
            StrId q;
            const Decl *prev;
            Diagnostic *dg;
            if (d->kind != DECL_IMPORT) continue;
            imp->redundant = false;
            if (!imp->target && c->diag.error_count == 0) {
                /* defensive: a program built without the loader (driver/loader.h
                 * reports E0600 itself), so sema never passes an unresolved import */
                dg = diag_report(&c->diag, DIAG_E0600, imp->path_span, "module \"%s\" was not loaded",
                                 import_text(imp));
                diag_primary_label(&c->diag, dg, "no module for this import");
            }
            q = module_import_qualifier(c, imp);
            imp->qualifier = q;
            if (!q) {
                const char *b = "", *e = "";
                StrId sug;
                if (imp->path) last_component(imp->path, &b, &e);
                dg = diag_report(&c->diag, DIAG_E0604, imp->path_span,
                                 "the import \"%s\" has no usable qualifier: `%.*s` is not an identifier",
                                 import_text(imp), (int)(e - b), b);
                diag_primary_label(&c->diag, dg, "its last path component names the module in `q.name`");
                sug = fresh_qualifier(c, m, imp);
                diag_help(&c->diag, dg, "give it a qualifier: `COME WITH ME IF YOU WANT TO LIVE \"%s\" AS %s`",
                          import_text(imp), sug);
                as_fixit(c, dg, imp, sug);
                continue;
            }
            if (imp->target == m) {
                dg = diag_report(&c->diag, DIAG_W0612, imp->path_span, "module \"%s\" imports itself",
                                 import_text(imp));
                diag_primary_label(&c->diag, dg, m->is_root ? "this is the file being compiled"
                                                            : "this is the importing file itself");
                diag_help(&c->diag, dg, "remove the line: a module sees its own declarations without a qualifier");
                imp->redundant = true;
            }
            prev = module_find_qualifier(m, q);
            if (prev) {
                if (prev->import_.target == imp->target) {
                    if (!imp->redundant) {
                        dg = diag_report(&c->diag, DIAG_W0613, imp->path_span,
                                         "module \"%s\" is already imported with the qualifier `%s`",
                                         import_text(imp), q);
                        diag_primary_label(&c->diag, dg, "a second import of the same module");
                        diag_note(&c->diag, dg, prev->import_.path_span, "first imported here");
                        diag_help(&c->diag, dg, "remove one of the two lines");
                    }
                    imp->redundant = true;
                    continue;
                }
                {
                    StrId sug = fresh_qualifier(c, m, imp);
                    dg = diag_report(&c->diag, DIAG_E0602, import_qual_span(imp),
                                     "two imports in this file have the qualifier `%s`", q);
                    diag_primary_label(&c->diag, dg, "\"%s\" would be `%s.name` too", import_text(imp), q);
                    diag_note(&c->diag, dg, import_qual_span(&prev->import_), "\"%s\" already has the qualifier `%s`",
                              import_text(&prev->import_), q);
                    diag_help(&c->diag, dg, "give one of them another qualifier: `COME WITH ME IF YOU WANT TO LIVE "
                                            "\"%s\" AS %s`",
                              import_text(imp), sug);
                    as_fixit(c, dg, imp, sug);
                }
                continue;
            }
            map_put(&m->qualifiers, q, d);
        }
        /* E0606: only the root may have IT'S SHOWTIME */
        if (!m->is_root && m != p->root) {
            for (j = 0; j < vec_len(m->decls); j++) {
                Decl *d = m->decls[j];
                Diagnostic *dg;
                if (d->kind != DECL_MAIN) continue;
                dg = diag_report(&c->diag, DIAG_E0606, d->func.open_span, "`IT'S SHOWTIME` in an imported module");
                diag_primary_label(&c->diag, dg, "only the file on the command line may have one");
                if (m->imported_from)
                    diag_note(&c->diag, dg, m->imported_from->import_.path_span, "%s is imported here",
                              m->src && m->src->path ? m->src->path : "this module");
                diag_help(&c->diag, dg, "turn it into a function (`LISTEN TO ME VERY CAREFULLY run`) and call it "
                                        "from the program's `IT'S SHOWTIME`");
            }
        }
    }
    return c->diag.error_count == errs;
}

/* ---- lookup ------------------------------------------------------------------------------- */

Symbol *module_lookup_qualified(const AstModule *from, const AstModule *target, StrId name, bool want_type,
                                bool *private_out) {
    Symbol *sym = NULL;
    if (private_out) *private_out = false;
    if (!target || !name) return NULL;
    if (target->scope) sym = scope_lookup_local(target->scope, name);
    if (want_type) {
        if (sym && sym->kind != SYM_TYPE) sym = NULL;
    } else if (!sym && target->funcs.arena) {
        sym = (Symbol *)map_get(&target->funcs, name);
    }
    if (sym && private_out) *private_out = module_name_is_private(name) && from != target;
    return sym;
}

/* ---- pass 1q --------------------------------------------------------------------------------- */

static DiagEngine *E(Sema *s) { return &s->c->diag; }

/* The public top-level names of module t (E0608 suggestions), in source
 * order: functions, externs, globals and constants, types. */
static StrId suggest_in(Sema *s, const AstModule *t, StrId name, bool want_type) {
    StrId *cands = NULL;
    size_t i;
    Arena *a = &s->c->scratch;
#define CAND(n)                                                       \
    do {                                                              \
        StrId n_ = (n);                                               \
        if (n_ && !module_name_is_private(n_)) vec_push(a, cands, n_); \
    } while (0)
    if (!want_type) {
        for (i = 0; i < vec_len(t->decls); i++)
            if (t->decls[i]->kind == DECL_FUNC) CAND(t->decls[i]->func.name.name);
        for (i = 0; i < vec_len(t->externs); i++)
            CAND(t->externs[i]->kind == DECL_EXTERN_FUNC ? t->externs[i]->func.name.name
                                                          : t->externs[i]->var.name.name);
        for (i = 0; i < vec_len(t->globals); i++) CAND(t->globals[i]->var.name.name);
    }
    for (i = 0; i < vec_len(t->types); i++) {
        const Decl *d = t->types[i];
        CAND(d->kind == DECL_RECORD ? d->record.name.name : d->kind == DECL_ENUM ? d->enum_.name.name
                                                                                  : d->typedef_.name.name);
    }
#undef CAND
    return suggest_name(name, cands, vec_len(cands));
}

static const char *sym_what(const Symbol *sym) {
    const Decl *d = sym->owner;
    switch (sym->kind) {
    case SYM_FUNC: return d && d->kind == DECL_EXTERN_FUNC ? "an extern function" : "a function";
    case SYM_CONST: return "a constant";
    case SYM_GLOBAL: return d && d->kind == DECL_EXTERN_VAR ? "an extern variable" : "a global variable";
    case SYM_TYPE: return "a type";
    default: return "a declaration";
    }
}

/* Resolve `q.name` (q the qualifier word, imp its import) in module
 * imp.target. NULL after an error (reported). */
static Symbol *resolve_qualified(Sema *s, const Ident *q, const Decl *imp, const Ident *name, bool want_type) {
    const AstModule *t = imp->import_.target;
    bool priv = false;
    Symbol *sym;
    Diagnostic *dg;
    if (!t || !name->name) return NULL; /* not found by the loader: E0600 reported */
    sym = module_lookup_qualified(s->m, t, name->name, want_type, &priv);
    if (!sym) {
        StrId sug = suggest_in(s, t, name->name, want_type);
        Symbol *other = want_type ? module_lookup_qualified(s->m, t, name->name, false, NULL) : NULL;
        dg = diag_report(E(s), DIAG_E0608, name->span, "module `%s` (\"%s\") has no %s named `%s`", q->name,
                         import_text(&imp->import_), want_type ? "type" : "top-level declaration", name->name);
        diag_primary_label(E(s), dg, "not declared in \"%s\"", import_text(&imp->import_));
        if (other)
            diag_note(E(s), dg, other->decl_span, "`%s.%s` is %s, not a type", q->name, name->name, sym_what(other));
        if (sug) diag_help(E(s), dg, "did you mean `%s.%s`?", q->name, sug);
        diag_note(E(s), dg, import_qual_span(&imp->import_), "`%s` is the qualifier of this import", q->name);
        return NULL;
    }
    if (priv) {
        dg = diag_report(E(s), DIAG_E0607, name->span, "`%s` is private to module `%s`", name->name, q->name);
        diag_primary_label(E(s), dg, "names starting with `_` are visible only inside their own module");
        diag_note(E(s), dg, sym->decl_span, "`%s` is declared here", name->name);
        diag_help(E(s), dg, "rename it without the leading `_` in \"%s\" to make it public",
                  import_text(&imp->import_));
        return NULL;
    }
    return sym;
}

static void q_expr(Sema *s, Expr *e);

/* A type chain (iterative): `q.T` names, array sizes, fn parameters. */
static void q_type(Sema *s, TypeExpr *te) {
    while (te) {
        switch (te->kind) {
        case TYPEX_NAME:
            if (te->qualifier.name && !te->sym) {
                const Decl *imp = module_find_qualifier(s->m, te->qualifier.name);
                if (!imp) {
                    Diagnostic *dg = diag_report(E(s), DIAG_E0305, te->span,
                                                 "unknown type `%s.%s`: no import of this file has the qualifier `%s`",
                                                 te->qualifier.name, te->name.name ? te->name.name : "?",
                                                 te->qualifier.name);
                    StrId sug = module_suggest_qualifier(&s->c->arena, s->m, te->qualifier.name);
                    diag_primary_label(E(s), dg, "`%s` is not a module qualifier here", te->qualifier.name);
                    if (sug) {
                        diag_help(E(s), dg, "did you mean the module qualifier `%s` (`%s.%s`)?", sug, sug,
                                  te->name.name ? te->name.name : "?");
                        diag_fixit(E(s), dg, te->qualifier.span, sug);
                    } else {
                        diag_help(E(s), dg, "import the module that declares it: `COME WITH ME IF YOU WANT TO LIVE "
                                            "\"path\" AS %s`",
                                  te->qualifier.name);
                    }
                } else {
                    te->sym = resolve_qualified(s, &te->qualifier, imp, &te->name, true);
                }
            }
            te = NULL;
            break;
        case TYPEX_PTR:
            te = te->ptr.pointee;
            break;
        case TYPEX_ARRAY:
            q_expr(s, te->array.size);
            te = te->array.elem;
            break;
        case TYPEX_SLICE:
            te = te->slice.elem;
            break;
        case TYPEX_QUAL:
            te = te->qual.base;
            break;
        case TYPEX_FN: {
            size_t i;
            for (i = 0; i < vec_len(te->fn.params); i++) q_type(s, te->fn.params[i]); /* bounded nesting */
            te = te->fn.result;
            break;
        }
        }
    }
}

/* `q.name` -> EXPR_NAME (in place); true when e was a qualified reference
 * (resolved or reported). */
static bool q_member(Sema *s, Expr *e) {
    Expr *b = e->member.base;
    const Decl *imp;
    Ident q, name;
    Span whole;
    Symbol *sym;
    if (!b || b->kind != EXPR_NAME || b->parens || b->qualifier.name || !b->name.name) return false;
    imp = module_find_qualifier(s->m, b->name.name);
    if (!imp) return false;
    q = b->name;
    name = e->member.name;
    whole = span_join(b->span, name.span);
    sym = resolve_qualified(s, &q, imp, &name, false);
    if (!sym) {
        e->kind = EXPR_ERROR;
        return true;
    }
    e->kind = EXPR_NAME;
    e->name = name;
    e->span = whole;
    e->qualifier = q;
    e->sym = sym;
    return true;
}

static void q_expr(Sema *s, Expr *e) {
    size_t i;
    if (!e) return;
    switch (e->kind) {
    case EXPR_UNARY:
        q_expr(s, e->unary.operand);
        break;
    case EXPR_BINARY:
        q_expr(s, e->binary.lhs);
        q_expr(s, e->binary.rhs);
        break;
    case EXPR_CHAIN:
        q_expr(s, e->chain.init);
        for (i = 0; i < vec_len(e->chain.steps); i++) q_expr(s, e->chain.steps[i].operand);
        break;
    case EXPR_CALL:
        q_expr(s, e->call.callee);
        for (i = 0; i < vec_len(e->call.args); i++) q_expr(s, e->call.args[i]);
        break;
    case EXPR_TERNARY:
        q_expr(s, e->ternary.cond);
        q_expr(s, e->ternary.then_);
        q_expr(s, e->ternary.else_);
        break;
    case EXPR_CAST:
        q_type(s, e->cast.to);
        q_expr(s, e->cast.operand);
        break;
    case EXPR_INTRINSIC:
        q_type(s, e->intrinsic.type_arg);
        for (i = 0; i < vec_len(e->intrinsic.args); i++) q_expr(s, e->intrinsic.args[i]);
        break;
    case EXPR_CONV:
        q_expr(s, e->conv.operand);
        break;
    case EXPR_INDEX:
        q_expr(s, e->index.base);
        q_expr(s, e->index.index);
        break;
    case EXPR_SLICE:
        q_expr(s, e->slice.base);
        q_expr(s, e->slice.lo);
        q_expr(s, e->slice.hi);
        break;
    case EXPR_MEMBER:
        if (!q_member(s, e)) q_expr(s, e->member.base);
        break;
    case EXPR_BRACE:
        q_type(s, e->brace.type);
        for (i = 0; i < vec_len(e->brace.elems); i++) q_expr(s, e->brace.elems[i]);
        break;
    case EXPR_SIZEOF:
        q_type(s, e->sizeof_.type);
        break;
    case EXPR_ALLOC:
        q_type(s, e->alloc.type);
        q_expr(s, e->alloc.count);
        break;
    default:
        break;
    }
}

static void q_block(Sema *s, Block *b);

static void q_stmt(Sema *s, Stmt *st) {
    size_t i;
    if (!st) return;
    switch (st->kind) {
    case STMT_DECL:
        q_type(s, st->decl.type);
        q_expr(s, st->decl.init);
        q_expr(s, st->decl.attrs.align);
        break;
    case STMT_ASSIGN:
        q_expr(s, st->assign.target);
        q_expr(s, st->assign.value);
        break;
    case STMT_PRINT:
        for (i = 0; i < vec_len(st->print.args); i++) q_expr(s, st->print.args[i]);
        break;
    case STMT_IF:
        q_expr(s, st->if_.cond);
        q_block(s, &st->if_.then_block);
        if (st->if_.has_else) q_block(s, &st->if_.else_block);
        break;
    case STMT_WHILE:
        q_expr(s, st->while_.cond);
        q_stmt(s, st->while_.step);
        q_block(s, &st->while_.body);
        break;
    case STMT_CALL:
        q_expr(s, st->call.target);
        q_expr(s, st->call.call);
        break;
    case STMT_RETURN:
        q_expr(s, st->ret.value);
        break;
    case STMT_FOR:
        q_type(s, st->for_.type);
        q_expr(s, st->for_.from);
        q_expr(s, st->for_.until);
        q_expr(s, st->for_.by);
        q_block(s, &st->for_.body);
        break;
    case STMT_DO_WHILE:
        q_block(s, &st->do_.body);
        q_expr(s, st->do_.cond);
        break;
    case STMT_SWITCH:
        q_expr(s, st->switch_.value);
        for (i = 0; i < vec_len(st->switch_.cases); i++) {
            SwitchCase *k = &st->switch_.cases[i];
            size_t j;
            for (j = 0; j < vec_len(k->values); j++) q_expr(s, k->values[j]);
            q_block(s, &k->body);
        }
        break;
    case STMT_EXIT:
        q_expr(s, st->exit_.code);
        break;
    case STMT_FREE:
        q_expr(s, st->free_.target);
        break;
    /* M7 */
    case STMT_DEFER:
        q_stmt(s, st->defer.body); /* one simple statement: never nests */
        break;
    case STMT_ASSERT:
        q_expr(s, st->assert_.cond);
        q_expr(s, st->assert_.msg);
        break;
    case STMT_PANIC:
        q_expr(s, st->panic.msg);
        break;
    case STMT_FOR_IN:
        q_type(s, st->for_in.type);
        q_expr(s, st->for_in.source);
        q_block(s, &st->for_in.body);
        break;
    default:
        break;
    }
}

/* Blocks nest at most MAX_BLOCK_DEPTH (parser): bounded recursion. */
static void q_block(Sema *s, Block *b) {
    size_t i;
    for (i = 0; i < vec_len(b->stmts); i++) q_stmt(s, b->stmts[i]);
}

static void q_record(Sema *s, RecordDecl *r) {
    /* anonymous members nest at most MAX_ANON_DEPTH */
    size_t i;
    q_expr(s, r->attrs.align);
    for (i = 0; i < vec_len(r->fields); i++) {
        FieldDecl *fd = &r->fields[i];
        if (fd->anon) q_record(s, fd->anon);
        q_type(s, fd->type);
        q_expr(s, fd->attrs.align);
    }
}

static void q_func(Sema *s, FuncDecl *f) {
    size_t i;
    for (i = 0; i < vec_len(f->params); i++) q_type(s, f->params[i].type);
    q_type(s, f->ret_type);
    q_block(s, &f->body);
}

void sema_qualify_program(Sema *s) {
    AstProgram *p = s->p;
    size_t i, j;
    for (i = 0; i < vec_len(p->modules) && !sema_stop(s); i++) {
        AstModule *m = p->modules[i];
        sema_set_module(s, m);
        for (j = 0; j < vec_len(m->types); j++) {
            Decl *d = m->types[j];
            if (d->kind == DECL_RECORD) q_record(s, &d->record);
            else if (d->kind == DECL_ENUM) {
                size_t k;
                q_type(s, d->enum_.base);
                for (k = 0; k < vec_len(d->enum_.members); k++) q_expr(s, d->enum_.members[k].value);
            } else if (d->kind == DECL_TYPEDEF) {
                q_type(s, d->typedef_.target);
            }
        }
        for (j = 0; j < vec_len(m->globals); j++) {
            VarDecl *v = &m->globals[j]->var;
            q_type(s, v->type);
            q_expr(s, v->init);
            q_expr(s, v->attrs.align);
        }
        for (j = 0; j < vec_len(m->externs); j++) {
            Decl *d = m->externs[j];
            if (d->kind == DECL_EXTERN_FUNC) q_func(s, &d->func);
            else q_type(s, d->var.type);
        }
        for (j = 0; j < vec_len(m->decls); j++) q_func(s, &m->decls[j]->func);
        for (j = 0; j < vec_len(m->static_asserts); j++) { /* M7: `TRUST ME q.K ...` */
            q_expr(s, m->static_asserts[j]->assert_.cond);
            q_expr(s, m->static_asserts[j]->assert_.msg);
        }
    }
    s->qualified = true;
    sema_set_module(s, p->root);
}

bool sema_report_qualifier_clash(Sema *s, const Ident *name, const char *what) {
    const Decl *imp = name && name->name ? module_find_qualifier(s->m, name->name) : NULL;
    Diagnostic *dg;
    if (!imp) return false;
    dg = diag_report(E(s), DIAG_E0603, name->span, "`%s` is the qualifier of an import in this file", name->name);
    diag_primary_label(E(s), dg, "%s named like a module qualifier", what);
    diag_note(E(s), dg, import_qual_span(&imp->import_), "`%s` names module \"%s\" here", name->name,
              import_text(&imp->import_));
    diag_help(E(s), dg, "`%s.name` would be ambiguous; rename the %s, or import the module with `AS` another name",
              name->name, what[0] == 'a' && what[1] == 'n' && what[2] == ' ' ? what + 3
                          : what[0] == 'a' && what[1] == ' '                  ? what + 2
                                                                               : what);
    return true;
}
