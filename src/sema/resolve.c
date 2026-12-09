/* resolve.c - pass 1: collect every method and the main block before any
 * body is checked, so calls may target methods declared later (1.x stored
 * every method signature first, RootNode.storeMethodSignatures).
 *
 *   - the first IT'S SHOWTIME becomes m->main; each later one is E0204
 *     (1.x produced a class file that failed to load);
 *   - each method gets a SYM_FUNC (index = its position in m->decls); a
 *     second method with the same name is E0203 (1.x: invalid class file)
 *     and stays out of the function namespace, but keeps its own symbol so
 *     its body is still checked;
 *   - no main: a void method named `main` is the entry point (W0505, as
 *     1.x); otherwise W0504 (t1: the program exits 1, as 1.x did);
 *   - --std=t1: a method named `main` next to IT'S SHOWTIME is E0203.
 */
#include "sema/sema_internal.h"
#include "util/vec.h"

Symbol *sema_lookup_func(const Sema *s, StrId name) {
    if (!name) return NULL;
    return (Symbol *)map_get(&s->funcs, name);
}

static void collect_main(Sema *s, Decl *d) {
    AstModule *m = s->m;
    d->func.sym = NULL;
    if (m->main) {
        Diagnostic *dg = diag_report(&s->c->diag, DIAG_E0204, d->func.open_span, "MORE THAN ONE IT'S SHOWTIME");
        diag_primary_label(&s->c->diag, dg, "second main");
        diag_label(&s->c->diag, dg, m->main->func.open_span, "first `IT'S SHOWTIME` here");
        diag_help(&s->c->diag, dg, "a program has exactly one `IT'S SHOWTIME` block; turn the others into methods");
        return;
    }
    m->main = d;
}

static void collect_func(Sema *s, Decl *d, uint32_t index) {
    FuncDecl *f = &d->func;
    Symbol *sym, *prev;
    sym = ARENA_NEW(&s->c->arena, Symbol);
    sym->kind = SYM_FUNC;
    sym->name = f->name.name;
    sym->decl_span = f->name.span;
    sym->index = index;
    sym->scope_id = 0;
    sym->owner = d;
    f->sym = sym;
    if (!f->name.name) return; /* only after a parse error */
    prev = sema_lookup_func(s, f->name.name);
    if (prev) {
        Diagnostic *dg = diag_report(&s->c->diag, DIAG_E0203, f->name.span, "DUPLICATE METHOD: %s", f->name.name);
        diag_primary_label(&s->c->diag, dg, "second method named `%s`", f->name.name);
        diag_note(&s->c->diag, dg, prev->decl_span, "`%s` first declared here", f->name.name);
        diag_help(&s->c->diag, dg, "methods cannot be overloaded; rename one of them");
        return;
    }
    map_put(&s->funcs, f->name.name, sym);
}

/* No IT'S SHOWTIME. 1.x compiled every method named `main` with the JVM
 * signature main(String[]) (SymbolTable.getMethodDescription), so a void
 * method `main` was the program's entry point: it becomes m->legacy_entry
 * (W0505), in both dialects. Otherwise the program has no entry: W0504, the
 * executable does nothing in the default dialect; under --std=t1 it exits 1
 * like `java X` ("Main method not found"), or, for a value-returning `main`
 * (an IRETURN in a void JVM method), like the VerifyError the class got. */
static void resolve_entry(Sema *s) {
    AstModule *m = s->m;
    Symbol *fn = sema_lookup_func(s, intern_cstr(&s->c->strs, "main"));
    Diagnostic *dg;
    if (fn && !fn->owner->func.returns_value) {
        m->legacy_entry = fn->owner;
        dg = diag_report(&s->c->diag, DIAG_W0505, fn->decl_span,
                         "no `IT'S SHOWTIME`: method `main` is the entry point (ArnoldC 1.x behaviour)");
        diag_primary_label(&s->c->diag, dg, "the program starts here");
        if (vec_len(fn->owner->func.params) > 0)
            diag_note(&s->c->diag, dg, span_none(), "its parameters start at 0");
        diag_help(&s->c->diag, dg, "write the program's main block as `IT'S SHOWTIME` ... `YOU HAVE BEEN TERMINATED`");
        return;
    }
    if (vec_len(m->decls) == 0) return;
    if (s->d.t1) {
        dg = diag_report(&s->c->diag, DIAG_W0504, m->decls[0]->func.open_span,
                         "no `IT'S SHOWTIME`: under --std=t1 the program exits with status 1, as ArnoldC 1.x did");
        diag_help(&s->c->diag, dg, "add `IT'S SHOWTIME` ... `YOU HAVE BEEN TERMINATED`");
        m->load_failure = fn ? "VerifyError: method `main` returns a value, but 1.x declared every `main` as "
                               "`void main(String[])`"
                             : "Main method not found (the program has no `IT'S SHOWTIME`)";
        m->load_failure_span = fn ? fn->decl_span : m->decls[0]->func.open_span;
        return;
    }
    dg = diag_report(&s->c->diag, DIAG_W0504, m->decls[0]->func.open_span,
                     "no `IT'S SHOWTIME`: the program does nothing");
    if (fn) diag_note(&s->c->diag, dg, fn->decl_span, "method `main` returns a value, so it is not an entry point");
    diag_help(&s->c->diag, dg, "add `IT'S SHOWTIME` ... `YOU HAVE BEEN TERMINATED`");
}

/* --std=t1: a method named `main` next to IT'S SHOWTIME. 1.x emitted both as
 * the JVM method main(String[]), a duplicate the JVM rejected when loading
 * the class, so t1 reports it like any duplicate method (E0203). The
 * default dialect mangles a user method `main` like any other name. */
static void check_main_clash(Sema *s) {
    Symbol *fn = sema_lookup_func(s, intern_cstr(&s->c->strs, "main"));
    Diagnostic *dg;
    if (!s->d.t1 || !s->m->main || !fn) return;
    dg = diag_report(&s->c->diag, DIAG_E0203, fn->decl_span, "DUPLICATE METHOD: main");
    diag_primary_label(&s->c->diag, dg, "a method named `main`");
    diag_note(&s->c->diag, dg, s->m->main->func.open_span,
              "ArnoldC 1.x compiled `IT'S SHOWTIME` as the JVM method main(String[]) as well, and the class failed "
              "to load");
    diag_help(&s->c->diag, dg, "rename the method; the default dialect accepts a method named `main`");
}

void sema_collect(Sema *s) {
    AstModule *m = s->m;
    size_t i;
    m->main = NULL;
    m->legacy_entry = NULL;
    m->load_failure = NULL;
    m->load_failure_span = span_none();
    for (i = 0; i < vec_len(m->decls); i++) {
        Decl *d = m->decls[i];
        d->func.locals = NULL;
        d->func.implicit_return = false;
        if (d->kind == DECL_MAIN) collect_main(s, d);
        else collect_func(s, d, (uint32_t)i);
    }
    if (m->main) check_main_clash(s);
    else resolve_entry(s);
}
