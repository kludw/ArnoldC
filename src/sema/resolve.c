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
 *
 * M3:
 *   - every function (and main) gets a FuncSig built from its header
 *     (sema.h PASSES 1): untyped parameters i32, bare GIVE THESE PEOPLE AIR
 *     i32, none or `void` TY_VOID; `void` as a parameter type E0307; main's
 *     GIVE type must be i32 (E0309). `legacy`: a multi-line header with
 *     every parameter untyped and no return type written (main: no GIVE
 *     line).
 *   - every top-level HEY CHRISTMAS TREE / ICE TO SEE YOU gets a SYM_GLOBAL
 *     / SYM_CONST in the module scope (E0201 for two with one name, W0205
 *     next to a function of that name), so top-level names are
 *     order-independent.
 *   - pass 1b (sema_check_globals): every top-level declaration after the
 *     constants its initialiser mentions, otherwise in source order (an
 *     iterative depth-first search over the names each initialiser
 *     mentions; a cycle between constants is E0213); a global's
 *     initialiser is a constant expression too.
 *
 * M5:
 *   - every record, enum and typedef gets a SYM_TYPE (Sema.types, and the
 *     module scope unless it clashes with a method), BEFORE the globals:
 *     E0214 for the second top-level declaration of a name in source order,
 *     E0220 for builtin type names and `fn`, E0317 for an enum base that is
 *     not a builtin integer type;
 *   - pass 1b is one dependency graph over globals, records, enums,
 *     typedefs and the signatures of functions used as values ("pass 1b"
 *     below; sema.h "M5 PASSES"); cycles are E0213 / E0320 / E0314;
 *   - FuncSig.fn_type for every DECL_FUNC.
 */
#include <string.h>

#include "front/lexer.h"
#include "front/parse.h"
#include "sema/sema_internal.h"
#include "util/vec.h"

Symbol *sema_lookup_func(const Sema *s, StrId name) {
    if (!name) return NULL;
    return (Symbol *)map_get(&s->funcs, name);
}

void sema_warn_shadows_func(Sema *s, const Ident *name, const char *what) {
    Symbol *fn = sema_lookup_func(s, name->name);
    Diagnostic *dg;
    if (!fn) return;
    dg = diag_report(&s->c->diag, DIAG_W0205, name->span, "`%s` has the same name as a method", name->name);
    diag_primary_label(&s->c->diag, dg, "%s", what);
    diag_note(&s->c->diag, dg, fn->decl_span, "method `%s` declared here", name->name);
    diag_help(&s->c->diag, dg,
              "methods and variables live in separate namespaces: the legacy call `DO IT NOW %s a b` still "
              "calls the method, but the parenthesised call `%s(...)` uses normal scoping and refers to this "
              "declaration; rename one of them to avoid confusion",
              name->name, name->name);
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

/* ---- M3: signatures ------------------------------------------------------------------- */

static void t1_reject_decl(Sema *s, Span span, const char *what) {
    Diagnostic *dg = diag_report(&s->c->diag, DIAG_E0109, span, "%s is not part of ArnoldC 1.x (--std=t1)", what);
    diag_primary_label(&s->c->diag, dg, "not available under --std=t1");
    diag_help(&s->c->diag, dg, "the default dialect accepts it");
}

/* M4: `I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE args: []str` after
 * IT'S SHOWTIME (sema.h S40): the type must be []str (E0339), optionally
 * with a top-level qualifier like any parameter (`args: const []str`). */
static const Type *main_param_type(Sema *s, Param *p) {
    const Type *want = type_slice(s->c, s->t_str), *t;
    Diagnostic *dg;
    if (!p->type) {
        dg = diag_report(&s->c->diag, DIAG_E0339, p->name.span,
                         "the arguments of `IT'S SHOWTIME` must be declared `%s: []str`",
                         p->name.name ? p->name.name : "args");
        diag_primary_label(&s->c->diag, dg, "no type written");
        diag_help(&s->c->diag, dg, "write `I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE %s: []str`",
                  p->name.name ? p->name.name : "args");
        return s->t_poison;
    }
    /* a parameter like any other: a top-level `const` / `volatile` is allowed */
    t = sema_object_type(s, p->type, "a parameter");
    if (type_is_poison(t) || type_unqual(t) == want) return t;
    dg = diag_report(&s->c->diag, DIAG_E0339, p->type->span,
                     "the arguments of `IT'S SHOWTIME` must be `[]str`, not `%s`", type_name(t));
    diag_primary_label(&s->c->diag, dg, "this is `%s`", type_name(t));
    diag_note(&s->c->diag, dg, span_none(),
              "the program's arguments arrive as one `[]str`; element 0 is the program path, like C's argv");
    diag_help(&s->c->diag, dg, "write `%s: []str`", p->name.name ? p->name.name : "args");
    return s->t_poison;
}

void sema_build_sig(Sema *s, Decl *d) {
    FuncDecl *f = &d->func;
    FuncSig *sig;
    if (f->sig) return; /* M5: built on demand already (a function value in a global initialiser) */
    sig = ARENA_NEW(&s->c->arena, FuncSig);
    size_t i, n = vec_len(f->params);
    const Type **ps = n ? ARENA_NEW_ARRAY(&s->c->arena, const Type *, n) : NULL;
    bool typed = false;
    for (i = 0; i < n; i++) {
        Param *p = &f->params[i];
        if (d->kind == DECL_MAIN) {
            ps[i] = main_param_type(s, p); /* M4 (S40) */
        } else if (p->type) {
            typed = true;
            if (s->t1_guard) t1_reject_decl(s, p->type->span, "a typed parameter");
            /* M4: a parameter is an object: `const T` / `volatile T` allowed */
            ps[i] = sema_object_type(s, p->type, "a parameter");
        } else {
            ps[i] = s->t_int;
        }
    }
    sig->params = ps;
    sig->nparams = (uint32_t)n;
    if (!f->returns_value) {
        sig->ret = s->t_void;
    } else if (!f->ret_type) {
        sig->ret = s->t_int; /* bare GIVE THESE PEOPLE AIR: int */
    } else {
        const Type *t = sema_type_expr_in(s, f->ret_type, "a return type");
        if (s->t1_guard) t1_reject_decl(s, f->ret_type->span, "a typed result");
        if (t && type_is_opaque(t)) { /* M5 */
            sema_report_opaque(s, f->ret_type->span, t, "a return type");
            t = NULL;
        } else if (t && type_is_record(t) && !type_record_complete(t)) {
            t = NULL; /* a record in error: reported */
        }
        sig->ret = t ? t : s->t_poison;
    }
    if (d->kind == DECL_MAIN) {
        if (s->t1_guard && f->returns_value) t1_reject_decl(s, f->returns_span, "`GIVE THESE PEOPLE AIR` in `IT'S SHOWTIME`");
        if (f->returns_value && !type_is_poison(sig->ret) && sig->ret != s->t_int) {
            Diagnostic *dg = diag_report(&s->c->diag, DIAG_E0309, f->ret_type ? f->ret_type->span : f->returns_span,
                                         "`IT'S SHOWTIME` can only `GIVE THESE PEOPLE AIR i32`, not `%s`",
                                         type_name(sig->ret));
            diag_primary_label(&s->c->diag, dg, "the program's exit status is an `i32`");
            diag_help(&s->c->diag, dg, "write `GIVE THESE PEOPLE AIR i32` (or drop the line: the program exits 0)");
            sig->ret = s->t_int;
        }
        sig->legacy = !f->returns_value;
    } else {
        sig->legacy = f->header != FUNC_HEADER_COMPACT && !typed && !f->ret_type;
    }
    /* M5: the type of this function's values (main is never one) */
    if (d->kind == DECL_FUNC && !type_is_poison(sig->ret)) {
        bool ok = true;
        const Type **ps = n ? ARENA_NEW_ARRAY(&s->c->arena, const Type *, n) : NULL;
        for (i = 0; i < n; i++) {
            ps[i] = type_unqual(sig->params[i]);
            if (!ps[i] || type_is_poison(ps[i])) ok = false;
        }
        sig->fn_type = ok ? type_fn(s->c, ps, (uint32_t)n, sig->ret) : NULL;
    }
    f->sig = sig;
    if (f->sym) f->sym->sig = sig;
}

void sema_build_sigs(Sema *s) {
    size_t i;
    Scope *saved = s->scope;
    s->scope = s->module_scope; /* array sizes in parameter types see the constants */
    s->fn = NULL;
    for (i = 0; i < vec_len(s->m->decls); i++) sema_build_sig(s, s->m->decls[i]);
    s->scope = saved;
}

/* ---- M3: globals and constants -------------------------------------------------------- */

/* ---- M5: type declarations (pass 1a) ------------------------------------------------- */

static const char *describe_sym(const Symbol *sym) {
    const Decl *d = sym->owner;
    if (sym->kind == SYM_FUNC) return "a method";
    if (sym->kind == SYM_CONST) return "a constant";
    if (sym->kind == SYM_GLOBAL) return "a global variable";
    if (sym->kind == SYM_TYPE && d) {
        if (d->kind == DECL_ENUM) return "an enum";
        if (d->kind == DECL_TYPEDEF) return "a typedef";
        if (d->kind == DECL_RECORD) return d->record.is_union ? "a union" : "a record";
    }
    return "a declaration";
}

static Ident prev_ident(const Symbol *sym) {
    Ident id;
    id.name = sym->name;
    id.span = sym->decl_span;
    return id;
}

/* E0214 at the second declaration `second` of a top-level name; `first` is
 * where the first one is, described as `what`. */
static void report_dup_top(Sema *s, const Ident *second, bool second_is_type, Span first, const char *what) {
    Diagnostic *dg = second_is_type
                         ? diag_report(&s->c->diag, DIAG_E0214, second->span, "DUPLICATE TYPE: `%s` is already declared",
                                       second->name)
                         : diag_report(&s->c->diag, DIAG_E0214, second->span, "`%s` is already declared as %s",
                                       second->name, what);
    diag_primary_label(&s->c->diag, dg, "second top-level declaration of `%s`", second->name);
    diag_note(&s->c->diag, dg, first, "`%s` is first declared here (%s)", second->name, what);
    diag_help(&s->c->diag, dg, "records, enums and typedefs share one namespace with methods, globals and constants; "
                               "rename one of them");
}

static Ident type_decl_name(const Decl *d) {
    switch (d->kind) {
    case DECL_RECORD: return d->record.name;
    case DECL_ENUM: return d->enum_.name;
    case DECL_TYPEDEF: return d->typedef_.name;
    default: {
        Ident none;
        none.name = NULL;
        none.span = d->span;
        return none;
    }
    }
}

/* The builtin type a typedef chain starting at the name `nm` ends in
 * (`Byte: u8`, `B2: Byte`), or NULL (another kind of type, a cycle, an
 * unknown name; *cycle: an alias cycle, E0314 elsewhere). Bounded by the
 * number of type declarations (iterative). */
static const Type *builtin_through_aliases(Sema *s, StrId nm, bool *cycle) {
    size_t steps;
    *cycle = false;
    for (steps = 0; nm && steps <= vec_len(s->m->types); steps++) {
        const Type *t = type_lookup(s->tt, nm);
        Symbol *sym;
        const Decl *d;
        if (t) return t;
        sym = sema_lookup_type(s, nm);
        d = sym && sym->index < vec_len(s->m->types) ? s->m->types[sym->index] : NULL;
        if (!d || d->kind != DECL_TYPEDEF || !d->typedef_.target || d->typedef_.target->kind != TYPEX_NAME) return NULL;
        nm = d->typedef_.target->name.name;
    }
    *cycle = nm != NULL;
    return NULL;
}

/* An enum's base type (E0317: an integer type, M5 decision (e): also
 * through typedefs, which are transparent; resolved here, before the
 * typedefs, by following the alias chain to its builtin name). */
static const Type *enum_base(Sema *s, EnumDecl *ed) {
    TypeExpr *b = ed->base;
    const Type *t;
    Diagnostic *dg;
    bool cycle = false;
    if (!b) return s->t_int;
    t = b->kind == TYPEX_NAME && b->name.name ? builtin_through_aliases(s, b->name.name, &cycle) : NULL;
    if (cycle) return s->t_int; /* the alias cycle is E0314: one error */
    if (t && type_is_integer(t)) {
        b->type = t;
        return t;
    }
    dg = diag_report(&s->c->diag, DIAG_E0317, b->span, "the base type of enum `%s` must be an integer type, not `%s`",
                     ed->name.name ? ed->name.name : "?", sema_span_text(s, b->span));
    if (t && b->kind == TYPEX_NAME && !type_lookup(s->tt, b->name.name))
        diag_primary_label(&s->c->diag, dg, "`%s` is `%s`, not an integer type", sema_span_text(s, b->span),
                           type_name(t));
    else
        diag_primary_label(&s->c->diag, dg, "not an integer type");
    diag_help(&s->c->diag, dg, "write one of i8 i16 i32 i64 isize u8 u16 u32 u64 usize (`CRUSH YOUR ENEMIES %s: u8`), "
                               "or leave it out for i32",
              ed->name.name ? ed->name.name : "E");
    return s->t_int; /* go on with i32: one error */
}

static void collect_types(Sema *s) {
    AstModule *m = s->m;
    size_t j, k = vec_len(m->types);
    StrId fn_word = intern_cstr(&s->c->strs, "fn");
    s->tshape = k ? ARENA_NEW_ARRAY(&s->c->arena, const Type *, k) : NULL;
    for (j = 0; j < k; j++) {
        Decl *d = m->types[j];
        Ident name = type_decl_name(d);
        Symbol *sym = ARENA_NEW(&s->c->arena, Symbol), *prev;
        Symbol *fn;
        s->tshape[j] = NULL;
        if (s->t1_guard)
            t1_reject_decl(s, d->span, d->kind == DECL_ENUM ? "an enum" : d->kind == DECL_TYPEDEF ? "a typedef"
                                                                                                  : "a record");
        sym->kind = SYM_TYPE;
        sym->name = name.name;
        sym->decl_span = name.span;
        sym->index = (uint32_t)j;
        sym->scope_id = 0;
        sym->owner = d;
        if (d->kind == DECL_RECORD) {
            RecordDecl *r = &d->record;
            Type *t = type_record_new(s->c, r->is_union ? TY_UNION : TY_STRUCT, name.name, r->opaque, NULL, name.span);
            t->rec->decl = r;
            r->type = t;
            r->sym = sym;
            sym->type = t;
        } else if (d->kind == DECL_ENUM) {
            EnumDecl *ed = &d->enum_;
            Type *t = type_enum_new(s->c, name.name, s->t_int, name.span); /* base: below */
            t->enm->decl = ed;
            ed->type = t;
            ed->sym = sym;
            sym->type = t;
        } else {
            d->typedef_.sym = sym;
            sym->type = NULL; /* resolved in dependency order (TD) */
        }
        if (!name.name) continue; /* only after a parse error */
        if (type_lookup(s->tt, name.name) || name.name == fn_word) {
            Diagnostic *dg = diag_report(&s->c->diag, DIAG_E0220, name.span, "`%s` is a builtin type name", name.name);
            diag_primary_label(&s->c->diag, dg, "cannot declare a type named `%s`", name.name);
            diag_help(&s->c->diag, dg, "builtin type names (i8 ... usize, int, bool, f32, f64, str, void) and `fn` are "
                                       "reserved; choose another name");
            continue;
        }
        {
            /* names type position can never spell: the qualifier words,
             * the soft keywords (read as keyword tokens there) and the
             * type names of later milestones (E0199 there) */
            const char *later = parse_type_name_is_later(name.name);
            bool qual = strcmp(name.name, "const") == 0 || strcmp(name.name, "volatile") == 0;
            if (qual || later || keyword_word_is_soft(name.name)) {
                Diagnostic *dg = diag_report(&s->c->diag, DIAG_E0220, name.span, "`%s` cannot name a type",
                                             name.name);
                diag_primary_label(&s->c->diag, dg, "%s",
                                   qual    ? "a qualifier word at the start of a type"
                                   : later ? "reserved for a later milestone's type"
                                           : "a keyword at the start of a statement");
                if (later) diag_note(&s->c->diag, dg, span_none(), "`%s` is one of the %s", name.name, later);
                diag_help(&s->c->diag, dg, "a type named `%s` could never be written in a type; choose another name",
                          name.name);
                continue;
            }
        }
        prev = sema_lookup_type(s, name.name);
        if (prev) {
            report_dup_top(s, &name, true, prev->decl_span, describe_sym(prev));
            continue;
        }
        map_put(&s->types, name.name, sym);
        fn = sema_lookup_func(s, name.name);
        if (fn) {
            /* the type keeps type position, the method keeps calls */
            if (fn->decl_span.lo < name.span.lo) report_dup_top(s, &name, true, fn->decl_span, "a method");
            else report_dup_top(s, &(Ident){fn->name, fn->decl_span}, false, name.span, describe_sym(sym));
            continue;
        }
        scope_insert(s->module_scope, sym);
    }
    /* every type name is known now: the enum bases (through typedefs
     * declared anywhere) */
    for (j = 0; j < k; j++) {
        Decl *d = m->types[j];
        if (d->kind == DECL_ENUM && d->enum_.type)
            type_enum_set_base((Type *)d->enum_.type, enum_base(s, &d->enum_));
    }
}

static void collect_globals(Sema *s) {
    AstModule *m = s->m;
    size_t i;
    for (i = 0; i < vec_len(m->globals); i++) {
        Decl *g = m->globals[i];
        VarDecl *v = &g->var;
        Symbol *sym, *prev;
        if (g->kind != DECL_VAR) continue;
        if (s->t1_guard)
            t1_reject_decl(s, g->span, v->is_const ? "`ICE TO SEE YOU`" : "a global variable (top-level `HEY CHRISTMAS TREE`)");
        sym = ARENA_NEW(&s->c->arena, Symbol);
        sym->kind = v->is_const ? SYM_CONST : SYM_GLOBAL;
        sym->name = v->name.name;
        sym->decl_span = v->name.span;
        sym->index = (uint32_t)i;
        sym->scope_id = 0;
        sym->owner = g;
        sym->var = v;
        v->sym = sym;
        if (!v->name.name) continue; /* only after a parse error */
        prev = scope_lookup_local(s->module_scope, v->name.name);
        if (!prev) prev = sema_lookup_type(s, v->name.name); /* M5: a type kept out of the value namespace */
        if (prev && prev->kind == SYM_TYPE) {
            /* M5: one top-level namespace; the second in source order is E0214 */
            if (prev->decl_span.lo < v->name.span.lo) {
                report_dup_top(s, &v->name, false, prev->decl_span, describe_sym(prev));
                continue;
            }
            Ident pi = prev_ident(prev);
            report_dup_top(s, &pi, true, v->name.span, v->is_const ? "a constant" : "a global variable");
            map_put(&s->module_scope->names, v->name.name, sym); /* the value wins the value namespace */
            sema_warn_shadows_func(s, &v->name, v->is_const ? "constant declared here" : "global variable declared here");
            continue;
        }
        if (prev) {
            Diagnostic *dg = diag_report(&s->c->diag, DIAG_E0201, v->name.span, "DUPLICATE VARIABLE: %s", v->name.name);
            diag_note(&s->c->diag, dg, prev->decl_span, "`%s` first declared here", v->name.name);
            continue;
        }
        scope_insert(s->module_scope, sym);
        sema_warn_shadows_func(s, &v->name, v->is_const ? "constant declared here" : "global variable declared here");
    }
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
    collect_types(s); /* M5: before globals, so a clash is E0214 in source order */
    collect_globals(s);
}

/* ---- pass 1b: top-level declarations in dependency order ------------------------
 *
 * M3: constants before the declarations that mention them. M4: also global
 * variables, because an initialiser or a type may need a global's TYPE
 * (`&g`, `g.len`, `s: []i32 YOU SET US UP g`). M5: also the user types and
 * the signatures of functions used as values, all in ONE graph:
 *   D(i) = i            global / constant i: the whole declaration;
 *   T(i) = n + i        only the declared TYPE of a global written `g: T`;
 *   P(j) = B + 3j       type j: a record laid out (REC), an enum's members
 *                       folded (ENM), a typedef resolved (TD);
 *   A(j) = B + 3j + 1   record: every field's full type (RF); typedef: its
 *                       SHAPE (TC, check_decl.c "SHAPES");
 *   C(j) = B + 3j + 2   typedef: resolved and every record it holds by value
 *                       has its fields' full types (TR);
 *   F(q) = B + 3k + q   function q's signature (only when a global
 *                       initialiser names it as a value);
 * with B = 2n, k types, n globals. A mention is an edge to the node whose
 * processing it needs (type_walk below explains the modes): a record's
 * layout needs only the shapes of its fields (by-value names), so pointers,
 * slices and fn types never make an edge there, and `Link: *Node` with
 * Node's field `next: Link` is no cycle. A strongly connected component of
 * several nodes, or a node mentioning itself, is a cycle: E0213 when a
 * global, constant, enum or function is on it, else E0320 when a record is
 * (a by-value containment cycle), else E0314 when a typedef is (an alias
 * cycle); its members are poison. Everything is iterative: explicit stacks,
 * 10^4-long chains of typedefs, records or constants cost no recursion. */

typedef struct ConstRef {
    uint32_t index; /* node id (see above) */
    Span span;
    const char *why; /* M5: what makes the edge ("field `b`"), for cycle notes; NULL for a plain mention */
    bool size_dep;   /* M5: a type named inside an expression (an array length, PUMPING IRON, @align ...):
                        the declaration needs that type's size or value, it does not contain it */
} ConstRef;

/* add_ref's duplicate filter: stamp[x] == gen when node x is already in
 * the edge list being built (each list is built in one stretch, starting
 * empty, so a new generation starts whenever the list is empty): linear in
 * the mentions, however many distinct names one declaration has. */
typedef struct EdgeDedup {
    uint32_t *stamp; /* per node */
    uint32_t gen;
} EdgeDedup;

/* Graph layout (see above). */
typedef struct Graph {
    size_t n;   /* globals */
    size_t k;   /* types */
    size_t f;   /* decls (functions) */
    uint32_t base_t;
    uint32_t base_f;
    size_t total;
    EdgeDedup *dd;
} Graph;

static uint32_t node_p(const Graph *g, size_t j) { return (uint32_t)(g->base_t + 3u * j); }
static uint32_t node_a(const Graph *g, size_t j) { return (uint32_t)(g->base_t + 3u * j + 1u); }
static uint32_t node_c(const Graph *g, size_t j) { return (uint32_t)(g->base_t + 3u * j + 2u); }

static void add_ref(Arena *a, EdgeDedup *dd, ConstRef **refs, uint32_t node, Span span, const char *why,
                    bool size_dep) {
    ConstRef r;
    if (vec_len(*refs) == 0) dd->gen++;
    if (dd->stamp[node] == dd->gen) return;
    dd->stamp[node] = dd->gen;
    r.index = node;
    r.span = span;
    r.why = why;
    r.size_dep = size_dep;
    vec_push(a, *refs, r);
}

/* How a type expression is walked for its dependencies (M5):
 *   W_SHAPE     a record field's layout / a typedef's shape (TC): names in
 *               BY-VALUE position only (the root, array elements; never
 *               under a pointer, slice or fn type): records -> REC (laid
 *               out), typedefs -> TC (shape known);
 *   W_RESOLVE   a typedef's target (TD) / a field's full type (RF): every
 *               typedef named anywhere -> TD; a type that must be COMPLETE
 *               (an array or slice element, a fn type's parameter or
 *               result, also under a pointer) -> REC / TC;
 *   W_CONSUMER  every other use (globals, function signatures, casts,
 *               PUMPING IRON, composite literals ...): as W_RESOLVE, and in
 *               by-value position records -> RF, typedefs -> TR (their
 *               fields' types are needed: literals, &g.x);
 *   W_BYVAL     the by-value part only, records -> RF, typedefs -> TR (RF
 *               and TR propagate through by-value members). */
typedef enum WalkMode { W_SHAPE, W_RESOLVE, W_CONSUMER, W_BYVAL } WalkMode;

typedef struct WItem {
    TypeExpr *te;   /* a type expression, or */
    Expr *e;        /* an expression */
    uint8_t mode;
    bool byval;     /* still in by-value position */
    bool needs;     /* the type here must be complete (under an array) */
    bool from_expr; /* a type named inside an expression (ConstRef.size_dep) */
} WItem;

/* An enum that the typedef chain starting at type j names directly
 * (`T: Mood`, `U: T`), or (size_t)-1: `T.MEMBER` through a typedef. */
static size_t alias_enum(Sema *s, size_t j) {
    size_t steps;
    for (steps = 0; steps <= vec_len(s->m->types); steps++) {
        const Decl *d = s->m->types[j];
        const TypeExpr *t;
        Symbol *sym;
        if (d->kind == DECL_ENUM) return j;
        if (d->kind != DECL_TYPEDEF) return (size_t)-1;
        t = d->typedef_.target;
        if (!t || t->kind != TYPEX_NAME || type_lookup(s->tt, t->name.name)) return (size_t)-1;
        sym = sema_lookup_type(s, t->name.name);
        if (!sym) return (size_t)-1;
        j = sym->index;
    }
    return (size_t)-1; /* an alias cycle (E0314) */
}

/* The module-scope declarations mentioned by name anywhere in a type
 * expression and / or an expression (array sizes, PUMPING IRON / cast /
 * allocation types included), each once with the span of its first
 * mention, mapped to graph nodes; walked with explicit stacks (types are
 * chains). `self_enum`: the enum whose member values are walked (its own
 * member names are not dependencies); `why` labels the edges. */
static void deps_walk(Sema *s, const Graph *g, TypeExpr *te0, WalkMode mode0, Expr *root, size_t self_enum,
                      const char *why, ConstRef **refs) {
    Arena *a = &s->c->arena;
    WItem *stack = NULL;
    size_t i;
    if (root) {
        WItem it;
        memset(&it, 0, sizeof it);
        it.e = root;
        vec_push(a, stack, it);
    }
    if (te0) {
        WItem it;
        memset(&it, 0, sizeof it);
        it.te = te0;
        it.mode = (uint8_t)mode0;
        it.byval = true;
        it.needs = mode0 != W_RESOLVE;
        vec_push(a, stack, it);
    }
    while (vec_len(stack)) {
        WItem it = vec_pop(stack);
        Expr *e;
        if (it.te) {
            TypeExpr *te = it.te;
            WalkMode mode = (WalkMode)it.mode;
            bool byval = it.byval, needs = it.needs, fx = it.from_expr;
            while (te) {
                switch (te->kind) {
                case TYPEX_NAME: {
                    Symbol *sym = type_lookup(s->tt, te->name.name) ? NULL : sema_lookup_type(s, te->name.name);
                    const Decl *d = sym ? sema_type_decl(s, sym) : NULL;
                    size_t j = sym ? sym->index : 0;
                    if (d && d->kind == DECL_TYPEDEF) {
                        if (mode == W_SHAPE) add_ref(a, g->dd, refs, node_a(g, j), te->span, why, fx);
                        else if (mode == W_BYVAL) add_ref(a, g->dd, refs, node_c(g, j), te->span, why, fx);
                        else {
                            add_ref(a, g->dd, refs, node_p(g, j), te->span, why, fx);
                            if (mode == W_CONSUMER && byval) add_ref(a, g->dd, refs, node_c(g, j), te->span, why, fx);
                            else if (needs) add_ref(a, g->dd, refs, node_a(g, j), te->span, why, fx);
                        }
                    } else if (d && d->kind == DECL_RECORD) {
                        if (mode == W_SHAPE) add_ref(a, g->dd, refs, node_p(g, j), te->span, why, fx);
                        else if (mode == W_BYVAL) add_ref(a, g->dd, refs, node_a(g, j), te->span, why, fx);
                        else if (mode == W_CONSUMER && byval) add_ref(a, g->dd, refs, node_a(g, j), te->span, why, fx);
                        else if (needs) add_ref(a, g->dd, refs, node_p(g, j), te->span, why, fx);
                    }
                    te = NULL;
                    break;
                }
                case TYPEX_QUAL:
                    te = te->qual.base;
                    break;
                case TYPEX_ARRAY:
                    if (te->array.size) {
                        WItem x;
                        memset(&x, 0, sizeof x);
                        x.e = te->array.size;
                        vec_push(a, stack, x);
                    }
                    needs = true;
                    te = te->array.elem;
                    break;
                case TYPEX_PTR:
                case TYPEX_SLICE:
                    if (mode == W_SHAPE || mode == W_BYVAL) {
                        te = NULL;
                        break;
                    }
                    /* a slice's element must be complete when the slice
                     * type is built (sema_type_expr_in, elem_ok), as an
                     * array's; a pointee need not be */
                    byval = false;
                    needs = te->kind == TYPEX_SLICE;
                    te = te->kind == TYPEX_PTR ? te->ptr.pointee : te->slice.elem;
                    break;
                case TYPEX_FN:
                    if (mode == W_SHAPE || mode == W_BYVAL) {
                        te = NULL;
                        break;
                    }
                    for (i = 0; i < vec_len(te->fn.params); i++) {
                        WItem x;
                        memset(&x, 0, sizeof x);
                        x.te = te->fn.params[i];
                        x.mode = (uint8_t)mode;
                        x.needs = true; /* fn_type_of: complete parameters */
                        x.from_expr = fx;
                        vec_push(a, stack, x);
                    }
                    /* and a complete result (a record's layout only: a fn
                     * type never needs its records' field types) */
                    byval = false;
                    needs = true;
                    te = te->fn.result;
                    break;
                }
            }
            continue;
        }
        e = it.e;
        if (!e) continue;
#define PUSH_E(x)                         \
    do {                                  \
        WItem x_;                         \
        memset(&x_, 0, sizeof x_);        \
        x_.e = (x);                       \
        if (x_.e) vec_push(a, stack, x_); \
    } while (0)
#define PUSH_TM(x, m)                      \
    do {                                   \
        WItem x_;                          \
        memset(&x_, 0, sizeof x_);         \
        x_.te = (x);                       \
        x_.mode = (uint8_t)(m);            \
        x_.byval = x_.needs = true;        \
        x_.from_expr = true;               \
        if (x_.te) vec_push(a, stack, x_); \
    } while (0)
#define PUSH_T(x) PUSH_TM(x, W_CONSUMER)
        switch (e->kind) {
        case EXPR_NAME: {
            Symbol *sym = e->name.name ? scope_lookup_local(s->module_scope, e->name.name) : NULL;
            uint32_t node;
            if (!sym && self_enum != (size_t)-1) {
                /* an earlier member of the enum being folded: no edge */
                const EnumDecl *ed = &s->m->types[self_enum]->enum_;
                bool own = false;
                for (i = 0; i < vec_len(ed->members) && !own; i++) own = ed->members[i].name.name == e->name.name;
                if (own) break;
            }
            if (!sym) {
                /* M5: a function used as a value needs its signature */
                Symbol *fn = sema_lookup_func(s, e->name.name);
                if (fn && fn->owner && fn->owner->kind == DECL_FUNC)
                    add_ref(a, g->dd, refs, (uint32_t)(g->base_f + fn->index), e->span, why, true);
                break;
            }
            if (sym->kind != SYM_CONST && sym->kind != SYM_GLOBAL) break;
            node = sym->kind == SYM_GLOBAL && sym->var && sym->var->type ? (uint32_t)(g->n + sym->index) : sym->index;
            add_ref(a, g->dd, refs, node, e->span, why, true);
            break;
        }
        case EXPR_UNARY:
            PUSH_E(e->unary.operand);
            break;
        case EXPR_BINARY:
            PUSH_E(e->binary.rhs);
            PUSH_E(e->binary.lhs);
            break;
        case EXPR_TERNARY:
            PUSH_E(e->ternary.else_);
            PUSH_E(e->ternary.then_);
            PUSH_E(e->ternary.cond);
            break;
        case EXPR_CAST:
            PUSH_E(e->cast.operand);
            PUSH_T(e->cast.to);
            break;
        case EXPR_CONV:
            PUSH_E(e->conv.operand);
            break;
        case EXPR_CALL:
            for (i = vec_len(e->call.args); i-- > 0;) PUSH_E(e->call.args[i]);
            PUSH_E(e->call.callee);
            break;
        case EXPR_INTRINSIC:
            /* @align_of / @offset_of (like PUMPING IRON below) need the
             * type laid out (REC, a typedef resolved with its shape), not
             * its records' full field types: `p: *[PUMPING IRON(T)]u8` in
             * T itself is no cycle */
            PUSH_TM(e->intrinsic.type_arg, W_RESOLVE);
            for (i = vec_len(e->intrinsic.args); i-- > 0;) PUSH_E(e->intrinsic.args[i]);
            break;
        /* M4 */
        case EXPR_INDEX:
            PUSH_E(e->index.index);
            PUSH_E(e->index.base);
            break;
        case EXPR_SLICE:
            PUSH_E(e->slice.hi);
            PUSH_E(e->slice.lo);
            PUSH_E(e->slice.base);
            break;
        case EXPR_MEMBER: {
            /* M5: `Enum.MEMBER` needs the enum's members folded */
            const Expr *b = e->member.base;
            Symbol *sym = b && b->kind == EXPR_NAME && b->name.name && !b->parens
                              ? scope_lookup_local(s->module_scope, b->name.name)
                              : NULL;
            if (b && b->kind == EXPR_NAME && !b->parens && (!sym || sym->kind == SYM_TYPE))
                sym = sema_lookup_type(s, b->name.name);
            if (sym && sym->kind == SYM_TYPE) {
                size_t j = sym->index, en = alias_enum(s, j);
                if (s->m->types[j]->kind == DECL_TYPEDEF) add_ref(a, g->dd, refs, node_p(g, j), b->span, why, true);
                if (en != (size_t)-1 && en != self_enum) add_ref(a, g->dd, refs, node_p(g, en), b->span, why, true);
                break;
            }
            PUSH_E(e->member.base);
            break;
        }
        case EXPR_BRACE:
            for (i = vec_len(e->brace.elems); i-- > 0;) PUSH_E(e->brace.elems[i]);
            PUSH_T(e->brace.type); /* M5: T{...} */
            break;
        case EXPR_SIZEOF:
            PUSH_TM(e->sizeof_.type, W_RESOLVE);
            break;
        case EXPR_ALLOC:
            PUSH_E(e->alloc.count);
            PUSH_T(e->alloc.type);
            break;
        default:
            break;
        }
#undef PUSH_E
#undef PUSH_T
#undef PUSH_TM
    }
}

/* Every edge of a record node: REC (shapes of its fields, @align
 * arguments) or RF (full field types, by-value members' RF). Anonymous
 * members are walked with an explicit stack. */
static ConstRef *record_deps(Sema *s, const Graph *g, Decl *d, bool full) {
    ConstRef *refs = NULL;
    RecordDecl **stack = NULL;
    Arena *a = &s->c->arena;
    if (d->record.opaque) return NULL;
    vec_push(a, stack, &d->record);
    if (!full && d->record.attrs.align)
        deps_walk(s, g, NULL, W_CONSUMER, d->record.attrs.align, (size_t)-1, "its `@align`", &refs);
    while (vec_len(stack)) {
        RecordDecl *r = vec_pop(stack);
        size_t i;
        for (i = 0; i < vec_len(r->fields); i++) {
            FieldDecl *fd = &r->fields[i];
            const char *why = fd->name.name ? arena_printf(a, "field `%s`", fd->name.name) : "an anonymous member";
            if (fd->anon) {
                vec_push(a, stack, fd->anon);
                continue;
            }
            if (!full) {
                if (fd->type) deps_walk(s, g, fd->type, W_SHAPE, NULL, (size_t)-1, why, &refs);
                if (fd->attrs.align) deps_walk(s, g, NULL, W_CONSUMER, fd->attrs.align, (size_t)-1, why, &refs);
            } else if (fd->type) {
                deps_walk(s, g, fd->type, W_RESOLVE, NULL, (size_t)-1, why, &refs);
                deps_walk(s, g, fd->type, W_BYVAL, NULL, (size_t)-1, why, &refs);
            }
        }
    }
    return refs;
}

/* Check one constant or global declaration at top level. A global with a
 * written type has it already (its T node, resolve_global_type). */
static void check_global_decl(Sema *s, Decl *g) {
    VarDecl *v = &g->var;
    Symbol *sym = v->sym;
    const Type *T = NULL;
    Target t;
    bool bad = false;
    if (v->type) {
        if (!v->is_const && sym && sym->type) T = sym->type; /* resolved by its T node */
        else if (v->is_const) T = sema_value_type(s, v->type, "a constant");
        else T = sema_object_type(s, v->type, "a global variable");
        bad = type_is_poison(T);
    }
    if (v->is_const && T && !bad && !sema_scalar_t(T)) { /* M5: enums are scalar constants */
        /* M4: constants stay scalar */
        Diagnostic *dg = diag_report(&s->c->diag, DIAG_E0199, v->type->span,
                                     "constants of type `%s` are not supported yet", type_name(T));
        diag_primary_label(&s->c->diag, dg, "`ICE TO SEE YOU` holds a bool, an integer or a float");
        diag_help(&s->c->diag, dg, "use a global: `HEY CHRISTMAS TREE %s: %s YOU SET US UP ...`",
                  v->name.name ? v->name.name : "x", type_name(T));
        T = s->t_poison;
        bad = true;
    }
    memset(&t, 0, sizeof t);
    t.kind = TGT_INIT;
    t.type = T ? type_unqual(T) : NULL;
    t.span = v->type ? v->type->span : v->name.span;
    t.sym = NULL;
    if (v->init && !bad) {
        const Type *it = sema_const_expr(s, &v->init, T ? &t : NULL);
        if (!T || type_is_poison(it)) T = it;
        if (v->is_const && !v->type && !type_is_poison(T) && !sema_scalar_t(T)) {
            Diagnostic *dg = diag_report(&s->c->diag, DIAG_E0199, v->init->span,
                                         "constants of type `%s` are not supported yet", type_name(T));
            diag_primary_label(&s->c->diag, dg, "this is `%s`", type_name(T));
            diag_help(&s->c->diag, dg, "use a global: `HEY CHRISTMAS TREE %s YOU SET US UP ...`",
                      v->name.name ? v->name.name : "x");
            T = s->t_poison;
        }
    } else if (!T) {
        T = s->t_int; /* no type, no initialiser: int, zero */
    }
    if (sym) sym->type = T ? T : s->t_poison;
    /* M5: @align(n) on a global: at least its type's alignment */
    if (v->attrs.align && T && !type_is_poison(T))
        (void)sema_fold_align(s, &v->attrs, type_unqual(T)->align,
                              arena_printf(&s->c->arena, "`%s`", type_name(type_unqual(T))));
}

/* T(i): the written type of a global (an object type: `const` / `volatile`
 * allowed at the top). */
static void resolve_global_type(Sema *s, Decl *g) {
    VarDecl *v = &g->var;
    if (!v->sym || v->is_const || !v->type) return;
    v->sym->type = sema_object_type(s, v->type, "a global variable");
}

/* E0213 for one strongly connected component of the declaration graph
 * (cycle members marked by comp[] == cid), found when its root `u` is
 * finished: a breadth-first search from u inside the component finds a
 * shortest cycle through u, which the message names (at most CYCLE_SHOWN
 * names: one diagnostic per component however large, linear time overall).
 * `queue` and `parent` are scratch arrays of 2n entries; `seen` holds
 * stamps. Node x names the declaration x % n. */
#define CYCLE_SHOWN 8
static void report_const_cycle(Sema *s, ConstRef *const *edges, const uint32_t *comp, uint32_t cid, uint32_t u,
                               uint32_t *queue, uint32_t *parent, uint32_t *seen, size_t n) {
    AstModule *m = s->m;
    Arena *a = &s->c->arena;
    const VarDecl *head = &m->globals[u % n]->var;
    size_t qh = 0, qt = 0, k, len = 0;
    uint32_t last = u, x;
    Span at = head->name.span;
    bool found = false, all_const = true;
    StrBuf path;
    Diagnostic *dg;
    uint32_t *rev;
    queue[qt++] = u;
    seen[u] = cid;
    while (qh < qt && !found) {
        x = queue[qh++];
        for (k = 0; k < vec_len(edges[x]); k++) {
            uint32_t v = edges[x][k].index;
            if (v == u) {
                found = true;
                last = x;
                at = edges[x][k].span;
                break;
            }
            if (comp[v] == cid && seen[v] != cid) {
                seen[v] = cid;
                parent[v] = x;
                queue[qt++] = v;
            }
        }
    }
    if (last == u) {
        dg = diag_report(&s->c->diag, DIAG_E0213, at,
                         head->is_const ? "constant `%s` is defined in terms of itself"
                                        : "`%s` is defined in terms of itself",
                         head->name.name);
    } else {
        for (x = last, len = 1; x != u; x = parent[x]) len++;
        rev = ARENA_NEW_ARRAY(a, uint32_t, len);
        for (x = last, k = len; x != u; x = parent[x]) rev[--k] = x;
        rev[0] = u;
        for (k = 0; k < len; k++) all_const = all_const && m->globals[rev[k] % n]->var.is_const;
        strbuf_init(&path, a);
        for (k = 0; k < len; k++) {
            if (len > CYCLE_SHOWN && k == CYCLE_SHOWN - 2) {
                strbuf_printf(&path, "... (%zu more) -> ", len - (CYCLE_SHOWN - 1));
                k = len - 1;
            }
            strbuf_printf(&path, "%s -> ", m->globals[rev[k] % n]->var.name.name);
        }
        strbuf_puts(&path, head->name.name);
        dg = diag_report(&s->c->diag, DIAG_E0213, at,
                         all_const ? "constants defined in terms of each other: %s"
                                   : "declarations defined in terms of each other: %s",
                         strbuf_cstr(&path));
    }
    diag_primary_label(&s->c->diag, dg, "`%s` is needed to compute itself here", head->name.name);
    diag_note(&s->c->diag, dg, head->name.span, "`%s` declared here", head->name.name);
    diag_help(&s->c->diag, dg,
              all_const && head->is_const ? "a constant can only use constants whose values do not depend on it"
                                          : "a declaration can only use declarations whose types and values do not "
                                            "depend on it");
}

/* E0341: the global variables, in source order, must fit in
 * TYPE_MAX_STATIC_SIZE together (reported once, at the first global that
 * crosses it). */
static void check_static_size(Sema *s) {
    AstModule *m = s->m;
    uint64_t total = 0;
    size_t i;
    for (i = 0; i < vec_len(m->globals); i++) {
        const VarDecl *v = &m->globals[i]->var;
        const Type *t = v->sym && !v->is_const ? type_unqual(v->sym->type) : NULL;
        Diagnostic *dg;
        if (!t || type_is_poison(t)) continue;
        total += t->size; /* each at most TYPE_MAX_OBJECT_SIZE: no overflow */
        if (total <= TYPE_MAX_STATIC_SIZE) continue;
        dg = diag_report(&s->c->diag, DIAG_E0341, v->type ? v->type->span : v->name.span,
                         "global variables too large: `%s: %s` brings static storage to %llu bytes%s",
                         v->name.name ? v->name.name : "?", type_name(t), (unsigned long long)total,
                         t->size > TYPE_MAX_STATIC_SIZE ? "" : " (with the globals before it)");
        diag_primary_label(&s->c->diag, dg, "more than %llu bytes (1 GiB) of globals in total",
                           (unsigned long long)TYPE_MAX_STATIC_SIZE);
        diag_note(&s->c->diag, dg, span_none(),
                  "globals live in static storage, which the default code model of the targets addresses within "
                  "2 GiB (x86-64) or 4 GiB (arm64) together with the code");
        if (type_is_array(t))
            diag_help(&s->c->diag, dg, "allocate it on the heap: `REMEMBER IT FOR YOU WHOLESALE(%s, %llu)`",
                      type_name(t->elem), (unsigned long long)t->count);
        return;
    }
}

/* ---- M5: cycles through types ---------------------------------------------------------- */

/* Name, span and source position of a graph node (messages). */
static Ident node_ident(Sema *s, const Graph *g, uint32_t x) {
    Ident id;
    id.name = NULL;
    id.span = span_none();
    if (x < 2 * g->n) {
        id = s->m->globals[x % g->n]->var.name;
    } else if (x < g->base_f) {
        id = type_decl_name(s->m->types[(x - g->base_t) / 3u]);
    } else {
        id = s->m->decls[x - g->base_f]->func.name;
    }
    if (!id.name) id.name = intern_cstr(&s->c->strs, "?");
    return id;
}

typedef enum NodeKind { NK_GLOBAL, NK_REC, NK_RF, NK_ENUM, NK_TD, NK_TC, NK_TR, NK_FN } NodeKind;

static NodeKind node_kind(Sema *s, const Graph *g, uint32_t x) {
    const Decl *d;
    uint32_t sub;
    if (x < 2 * g->n) return NK_GLOBAL;
    if (x >= g->base_f) return NK_FN;
    d = s->m->types[(x - g->base_t) / 3u];
    sub = (x - g->base_t) % 3u;
    if (d->kind == DECL_RECORD) return sub == 0 ? NK_REC : NK_RF;
    if (d->kind == DECL_ENUM) return NK_ENUM;
    return sub == 0 ? NK_TD : sub == 1 ? NK_TC : NK_TR;
}

/* The shortest cycle through u inside component cid (breadth-first, linear
 * time): *path gets the nodes u -> ... (the last one leads back to u) and
 * *via the edge leaving each of them. `queue`, `parent`, `pedge` and `seen`
 * are scratch arrays of g->total entries. */
static size_t cycle_path(Sema *s, ConstRef *const *edges, const uint32_t *comp, uint32_t cid, uint32_t u,
                         uint32_t *queue, uint32_t *parent, const ConstRef **pedge, uint32_t *seen, uint32_t **path,
                         const ConstRef ***via) {
    Arena *a = &s->c->arena;
    size_t qh = 0, qt = 0, k, len;
    uint32_t last = u, x;
    const ConstRef *back = NULL;
    queue[qt++] = u;
    seen[u] = cid;
    while (qh < qt && !back) {
        x = queue[qh++];
        for (k = 0; k < vec_len(edges[x]); k++) {
            uint32_t v = edges[x][k].index;
            if (v == u) {
                back = &edges[x][k];
                last = x;
                break;
            }
            if (comp[v] == cid && seen[v] != cid) {
                seen[v] = cid;
                parent[v] = x;
                pedge[v] = &edges[x][k];
                queue[qt++] = v;
            }
        }
    }
    for (x = last, len = 1; x != u; x = parent[x]) len++;
    *path = ARENA_NEW_ARRAY(a, uint32_t, len);
    *via = ARENA_NEW_ARRAY(a, const ConstRef *, len);
    (*path)[len - 1] = last;
    (*via)[len - 1] = back;
    for (x = last, k = len - 1; x != u; x = parent[x]) {
        (*via)[k - 1] = pedge[x];
        (*path)[--k] = parent[x];
    }
    return len;
}

/* "A -> B -> A" for the first CYCLE_SHOWN names of a cycle (two nodes of
 * one declaration in a row, a record's layout and its field types, are
 * named once). */
static const char *cycle_text(Sema *s, const Graph *g, const uint32_t *path, size_t len) {
    StrBuf sb;
    size_t k;
    StrId prev = NULL;
    strbuf_init(&sb, &s->c->arena);
    for (k = 0; k < len; k++) {
        StrId nm;
        if (len > 8 && k == 6) {
            strbuf_printf(&sb, "... (%zu more) -> ", len - 7);
            k = len - 1;
            prev = NULL;
        }
        nm = node_ident(s, g, path[k]).name;
        if (nm == prev) continue;
        strbuf_printf(&sb, "%s -> ", nm);
        prev = nm;
    }
    strbuf_puts(&sb, node_ident(s, g, path[0]).name);
    return strbuf_cstr(&sb);
}

/* The type declaration index of node x, or (size_t)-1 (a global, a function). */
static size_t node_type_index(const Graph *g, uint32_t x) {
    if (x < g->base_t || x >= g->base_f) return (size_t)-1;
    return (x - g->base_t) / 3u;
}

/* A note for the edge r from `from` to `to` of a cycle through records:
 * containment ("`A` contains `B` by value (field `b`)") or a size
 * dependency ("field `buf` of `A` needs the size of `B`"). */
static void type_edge_note(Sema *s, const Graph *g, Diagnostic *dg, const ConstRef *r, uint32_t fromx, Ident from,
                           Ident to) {
    NodeKind tk = node_kind(s, g, r->index);
    if (r->size_dep && (tk == NK_RF || tk == NK_TR))
        diag_note(&s->c->diag, dg, r->span, "%s%s`%s` needs the field types of `%s`", r->why ? r->why : "",
                  r->why ? " of " : "", from.name, to.name);
    else if (node_kind(s, g, fromx) == NK_TC && !r->size_dep)
        diag_note(&s->c->diag, dg, r->span, "the alias `%s` holds `%s` by value", from.name, to.name);
    else if (r->size_dep && r->why)
        diag_note(&s->c->diag, dg, r->span, "%s of `%s` needs the size of `%s`", r->why, from.name, to.name);
    else if (r->size_dep || !r->why)
        diag_note(&s->c->diag, dg, r->span, "`%s` needs the size of `%s`", from.name, to.name);
    else if (strncmp(r->why, "field ", 6) == 0)
        diag_note(&s->c->diag, dg, r->span, "`%s` contains `%s` by value (%s)", from.name, to.name, r->why);
    else
        diag_note(&s->c->diag, dg, r->span, "`%s` needs the size of `%s` (%s)", from.name, to.name, r->why);
}

/* E0320 / E0314 / mixed E0213 for one cyclic component whose root is u
 * (decided by the kinds on it, see the header comment). A component of
 * only RF / TC / TR nodes is usually implied by a by-value or alias cycle
 * reported for the same types: false then, unless `force` (no such report
 * came: sema_check_globals asks again at the end), when it is E0213 like
 * any other declaration needing itself. `treported` marks the types of a
 * reported component. */
static bool report_type_cycle(Sema *s, const Graph *g, ConstRef *const *edges, const uint32_t *comp, uint32_t cid,
                              const uint32_t *members, size_t nmem, uint32_t *queue, uint32_t *parent,
                              const ConstRef **pedge, uint32_t *seen, bool force, bool *treported) {
    bool has_other = false, has_rec = false, has_td = false, size_dep = false;
    uint32_t root = UINT32_MAX, *path;
    const ConstRef **via;
    size_t i, len;
    NodeKind want;
    Diagnostic *dg;
    Ident rid;
    for (i = 0; i < nmem; i++) {
        NodeKind k = node_kind(s, g, members[i]);
        has_other = has_other || k == NK_GLOBAL || k == NK_ENUM || k == NK_FN;
        has_rec = has_rec || k == NK_REC;
        has_td = has_td || k == NK_TD;
    }
    if (!has_other && !has_rec && !has_td && !force) return false;
    want = has_other || (!has_rec && !has_td) ? NK_GLOBAL : has_rec ? NK_REC : NK_TD;
    /* the root: the first such declaration in source order (any node of a
     * forced component) */
    for (i = 0; i < nmem; i++) {
        NodeKind k = node_kind(s, g, members[i]);
        bool fits = !has_other && !has_rec && !has_td ? true
                    : want == NK_GLOBAL                ? (k == NK_GLOBAL || k == NK_ENUM || k == NK_FN)
                                                       : k == want;
        if (fits && (root == UINT32_MAX ||
                     node_ident(s, g, members[i]).span.lo < node_ident(s, g, root).span.lo))
            root = members[i];
    }
    for (i = 0; i < nmem; i++)
        if (node_type_index(g, members[i]) != (size_t)-1) treported[node_type_index(g, members[i])] = true;
    len = cycle_path(s, edges, comp, cid, root, queue, parent, pedge, seen, &path, &via);
    rid = node_ident(s, g, root);
    for (i = 0; i < len; i++) size_dep = size_dep || (via[i] && via[i]->size_dep);
    if (want == NK_REC && !size_dep) {
        if (len == 1 || (len == 2 && node_ident(s, g, path[1]).name == rid.name))
            dg = diag_report(&s->c->diag, DIAG_E0320, rid.span, "record `%s` contains itself by value", rid.name);
        else
            dg = diag_report(&s->c->diag, DIAG_E0320, rid.span, "records contain each other by value: %s",
                             cycle_text(s, g, path, len));
        diag_primary_label(&s->c->diag, dg, "`%s` would be infinitely large", rid.name);
        for (i = 0; i < len; i++) {
            const ConstRef *r = via[i];
            if (r)
                type_edge_note(s, g, dg, r, path[i], node_ident(s, g, path[i]), node_ident(s, g, path[(i + 1) % len]));
        }
        diag_help(&s->c->diag, dg, "hold one of them through a pointer, e.g. `HEY CHRISTMAS TREE next: *%s`",
                  node_ident(s, g, path[len > 1 ? 1 : 0]).name);
        return true;
    }
    if (want == NK_TD) {
        if (len == 1)
            dg = diag_report(&s->c->diag, DIAG_E0314, rid.span, "typedef `%s` is defined in terms of itself", rid.name);
        else
            dg = diag_report(&s->c->diag, DIAG_E0314, rid.span, "typedefs defined in terms of each other: %s",
                             cycle_text(s, g, path, len));
        diag_primary_label(&s->c->diag, dg, "`%s` never reaches a real type", rid.name);
        for (i = 0; i < len; i++) {
            const ConstRef *r = via[i];
            Ident from = node_ident(s, g, path[i]), to = node_ident(s, g, path[(i + 1) % len]);
            if (r) diag_note(&s->c->diag, dg, r->span, "the alias `%s` names `%s` here", from.name, to.name);
        }
        diag_help(&s->c->diag, dg, "an alias is just another name for its type; to build a recursive type, declare a "
                                   "record (`I'M A CYBERNETIC ORGANISM`) with a pointer field");
        return true;
    }
    {
        /* E0213: a value, an enum, a function signature or (M5) a size is
         * needed to compute itself */
        const char *txt = cycle_text(s, g, path, len);
        /* nodes of one declaration only (a record's layout and its field
         * types): "R -> R" */
        bool self = strcmp(txt, arena_printf(&s->c->arena, "%s -> %s", rid.name, rid.name)) == 0;
        Span at = via[len - 1] ? via[len - 1]->span : rid.span;
        if (len == 1 || self)
            dg = diag_report(&s->c->diag, DIAG_E0213, at, "`%s` is defined in terms of itself", rid.name);
        else
            dg = diag_report(&s->c->diag, DIAG_E0213, at, "declarations defined in terms of each other: %s", txt);
        diag_primary_label(&s->c->diag, dg, "`%s` is needed to compute itself here", rid.name);
        diag_note(&s->c->diag, dg, rid.span, "`%s` declared here", rid.name);
        if (want == NK_REC || size_dep)
            for (i = 0; i < len; i++) {
                const ConstRef *r = via[i];
                NodeKind k = node_kind(s, g, path[i]);
                if (r && (k == NK_REC || k == NK_RF || k == NK_TC))
                    type_edge_note(s, g, dg, r, path[i], node_ident(s, g, path[i]),
                                   node_ident(s, g, path[(i + 1) % len]));
            }
        diag_help(&s->c->diag, dg,
                  "a declaration can only use declarations whose types and values do not depend on it");
    }
    return true;
}

/* A node on a cycle: poison it (one cause, one error). */
static void poison_node(Sema *s, const Graph *g, uint32_t x) {
    Decl *d;
    if (x < 2 * g->n) {
        d = s->m->globals[x % g->n];
        if (d->var.sym) d->var.sym->type = s->t_poison;
        return;
    }
    if (x >= g->base_f) return; /* the signature is built later (sema_build_sigs) */
    d = s->m->types[(x - g->base_t) / 3u];
    switch (node_kind(s, g, x)) {
    case NK_REC:
    case NK_RF:
        sema_poison_record(s, d);
        break;
    case NK_ENUM:
        if (d->enum_.type && !d->enum_.type->enm->complete) {
            map_put(&s->bad_enums, d->enum_.type, (void *)d);
            type_enum_set_members((Type *)d->enum_.type, NULL, 0);
        }
        break;
    case NK_TD:
        d->typedef_.type = NULL;
        if (d->typedef_.sym) d->typedef_.sym->type = s->t_poison;
        break;
    case NK_TC:
        s->tshape[(x - g->base_t) / 3u] = NULL;
        break;
    default:
        break;
    }
}

static void process_node(Sema *s, const Graph *g, uint32_t x) {
    Decl *d;
    if (x < g->n) {
        check_global_decl(s, s->m->globals[x]);
        return;
    }
    if (x < 2 * g->n) {
        resolve_global_type(s, s->m->globals[x - g->n]);
        return;
    }
    if (x >= g->base_f) {
        sema_build_sig(s, s->m->decls[x - g->base_f]);
        return;
    }
    d = s->m->types[(x - g->base_t) / 3u];
    switch (node_kind(s, g, x)) {
    case NK_REC: sema_layout_record(s, d); break;
    case NK_RF: sema_finish_record(s, d); break;
    case NK_ENUM: sema_fold_enum(s, d); break;
    case NK_TD: sema_resolve_typedef(s, d); break;
    case NK_TC: sema_shape_typedef(s, d, (x - g->base_t) / 3u); break;
    default: break;
    }
}

void sema_check_globals(Sema *s) {
    AstModule *m = s->m;
    Arena *a = &s->c->arena;
    Graph gr;
    size_t n = vec_len(m->globals), nn, i, j;
    ConstRef **edges;
    uint32_t *idx, *low, *comp, *tstack, *queue, *parent, *seen;
    const ConstRef **pedge;
    size_t tlen = 0;
    uint32_t counter = 1, ncomp = 0;
    bool *on, *self, *cyclic;
    uint32_t *order = NULL, *starts = NULL;
    struct Frame {
        uint32_t node;
        uint32_t next;
    } *stack = NULL;
    Scope *saved_scope = s->scope;
    EdgeDedup dd;
    typedef struct Orphan {
        uint32_t cid;
        uint32_t *members;
        size_t n;
    } Orphan;
    Orphan *orphans = NULL;
    bool *treported;
    gr.n = n;
    gr.k = vec_len(m->types);
    gr.f = vec_len(m->decls);
    gr.base_t = (uint32_t)(2 * n);
    gr.base_f = (uint32_t)(2 * n + 3 * gr.k);
    gr.total = 2 * n + 3 * gr.k + gr.f;
    nn = gr.total;
    if (n == 0 && gr.k == 0) return;
    dd.stamp = ARENA_NEW_ARRAY(a, uint32_t, nn);
    dd.gen = 0;
    for (i = 0; i < nn; i++) dd.stamp[i] = 0;
    gr.dd = &dd;
    treported = ARENA_NEW_ARRAY(a, bool, gr.k ? gr.k : 1);
    for (i = 0; i < gr.k; i++) treported[i] = false;
    s->scope = s->module_scope;
    s->fn = NULL;
    vec_clear(s->blocks);
    edges = ARENA_NEW_ARRAY(a, ConstRef *, nn);
    idx = ARENA_NEW_ARRAY(a, uint32_t, nn);
    low = ARENA_NEW_ARRAY(a, uint32_t, nn);
    comp = ARENA_NEW_ARRAY(a, uint32_t, nn);
    tstack = ARENA_NEW_ARRAY(a, uint32_t, nn);
    queue = ARENA_NEW_ARRAY(a, uint32_t, nn);
    parent = ARENA_NEW_ARRAY(a, uint32_t, nn);
    pedge = ARENA_NEW_ARRAY(a, const ConstRef *, nn);
    seen = ARENA_NEW_ARRAY(a, uint32_t, nn);
    on = ARENA_NEW_ARRAY(a, bool, nn);
    self = ARENA_NEW_ARRAY(a, bool, nn);
    cyclic = ARENA_NEW_ARRAY(a, bool, nn);
    for (i = 0; i < nn; i++) {
        idx[i] = low[i] = comp[i] = seen[i] = 0;
        on[i] = self[i] = cyclic[i] = false;
        edges[i] = NULL;
        pedge[i] = NULL;
    }
    for (i = 0; i < n; i++) {
        Decl *g = m->globals[i];
        VarDecl *v = &g->var;
        bool entered = v->sym && v->name.name && scope_lookup_local(s->module_scope, v->name.name) == v->sym;
        bool typed_global = !v->is_const && v->type;
        if (!entered && v->is_const) continue; /* a duplicate constant: nobody can mention it */
        if (typed_global) {
            ConstRef self_t;
            deps_walk(s, &gr, v->type, W_CONSUMER, NULL, (size_t)-1, NULL, &edges[n + i]);
            if (v->attrs.align) deps_walk(s, &gr, NULL, W_CONSUMER, v->attrs.align, (size_t)-1, NULL, &edges[i]);
            deps_walk(s, &gr, NULL, W_CONSUMER, v->init, (size_t)-1, NULL, &edges[i]);
            self_t.index = (uint32_t)(n + i);
            self_t.span = v->type->span;
            self_t.why = NULL;
            self_t.size_dep = false;
            vec_push(a, edges[i], self_t); /* the type before the initialiser */
        } else {
            deps_walk(s, &gr, v->type, W_CONSUMER, v->init, (size_t)-1, NULL, &edges[i]);
            if (v->attrs.align) deps_walk(s, &gr, NULL, W_CONSUMER, v->attrs.align, (size_t)-1, NULL, &edges[i]);
        }
    }
    /* M5: the types */
    for (j = 0; j < gr.k; j++) {
        Decl *d = m->types[j];
        if (d->kind == DECL_RECORD) {
            ConstRef rec;
            edges[node_p(&gr, j)] = record_deps(s, &gr, d, false);
            edges[node_a(&gr, j)] = record_deps(s, &gr, d, true);
            rec.index = node_p(&gr, j);
            rec.span = d->record.name.span;
            rec.why = NULL;
            rec.size_dep = false;
            vec_push(a, edges[node_a(&gr, j)], rec);
            vec_push(a, starts, node_p(&gr, j));
            vec_push(a, starts, node_a(&gr, j));
        } else if (d->kind == DECL_ENUM) {
            size_t q;
            for (q = 0; q < vec_len(d->enum_.members); q++)
                deps_walk(s, &gr, NULL, W_CONSUMER, d->enum_.members[q].value, j,
                          arena_printf(a, "member `%s`", d->enum_.members[q].name.name ? d->enum_.members[q].name.name
                                                                                      : "?"),
                          &edges[node_p(&gr, j)]);
            vec_push(a, starts, node_p(&gr, j));
        } else {
            ConstRef td;
            deps_walk(s, &gr, d->typedef_.target, W_RESOLVE, NULL, (size_t)-1, NULL, &edges[node_p(&gr, j)]);
            deps_walk(s, &gr, d->typedef_.target, W_SHAPE, NULL, (size_t)-1, NULL, &edges[node_a(&gr, j)]);
            deps_walk(s, &gr, d->typedef_.target, W_BYVAL, NULL, (size_t)-1, NULL, &edges[node_c(&gr, j)]);
            td.index = node_p(&gr, j);
            td.span = d->typedef_.name.span;
            td.why = NULL;
            td.size_dep = false;
            vec_push(a, edges[node_c(&gr, j)], td);
            vec_push(a, starts, node_p(&gr, j));
        }
    }
    /* M5: the signatures of functions (reached only through function values) */
    for (j = 0; j < gr.f; j++) {
        Decl *d = m->decls[j];
        uint32_t x = (uint32_t)(gr.base_f + j);
        size_t q;
        if (d->kind != DECL_FUNC) continue;
        for (q = 0; q < vec_len(d->func.params); q++)
            deps_walk(s, &gr, d->func.params[q].type, W_CONSUMER, NULL, (size_t)-1, NULL, &edges[x]);
        deps_walk(s, &gr, d->func.ret_type, W_CONSUMER, NULL, (size_t)-1, NULL, &edges[x]);
    }
    /* the start order: types (source order), then every global's T node
     * right before its D node, in source order */
    for (i = 0; i < 2 * n; i++) vec_push(a, starts, (uint32_t)(i % 2 == 0 ? n + i / 2 : i / 2));
    /* Tarjan's strongly connected components, iteratively. The post-order
     * checks each node after the nodes it mentions, otherwise in the start
     * order. O(declarations + references). */
    for (i = 0; i < vec_len(starts); i++) {
        uint32_t start = starts[i];
        if (idx[start]) continue;
        {
            struct Frame f0;
            f0.node = start;
            f0.next = 0;
            vec_push(a, stack, f0);
            idx[start] = low[start] = counter++;
            tstack[tlen++] = start;
            on[start] = true;
        }
        while (vec_len(stack)) {
            struct Frame *top = &stack[vec_len(stack) - 1];
            uint32_t u = top->node;
            if (top->next < vec_len(edges[u])) {
                uint32_t v = edges[u][top->next++].index;
                if (idx[v] == 0) {
                    struct Frame f;
                    idx[v] = low[v] = counter++;
                    tstack[tlen++] = v;
                    on[v] = true;
                    f.node = v;
                    f.next = 0;
                    vec_push(a, stack, f);
                } else if (on[v]) {
                    if (idx[v] < low[u]) low[u] = idx[v];
                    if (v == u) self[u] = true;
                }
                continue;
            }
            (void)vec_pop(stack);
            vec_push(a, order, u);
            if (vec_len(stack) && low[u] < low[stack[vec_len(stack) - 1].node])
                low[stack[vec_len(stack) - 1].node] = low[u];
            if (low[u] == idx[u]) {
                /* u is the root of a component: the Tarjan stack down to u */
                uint32_t cid = ++ncomp, w;
                bool cycle = self[u] || tstack[tlen - 1] != u, all_globals = true;
                size_t from = tlen;
                do {
                    w = tstack[--tlen];
                    on[w] = false;
                    comp[w] = cid;
                    cyclic[w] = cycle;
                    all_globals = all_globals && w < 2 * n;
                } while (w != u);
                if (cycle && !sema_stop(s)) {
                    if (all_globals) {
                        report_const_cycle(s, edges, comp, cid, u, queue, parent, seen, n);
                    } else if (!report_type_cycle(s, &gr, edges, comp, cid, &tstack[tlen], from - tlen, queue, parent,
                                                  pedge, seen, false, treported)) {
                        /* decided after every other cycle is reported */
                        Orphan o;
                        o.cid = cid;
                        o.n = from - tlen;
                        o.members = ARENA_NEW_ARRAY(a, uint32_t, o.n);
                        memcpy(o.members, &tstack[tlen], o.n * sizeof *o.members);
                        vec_push(a, orphans, o);
                    }
                }
            }
        }
    }
    /* a cycle of field types / typedef shapes only, of types no other cycle
     * was reported for (`T{...}` in the length of an array behind a
     * pointer in T): reported now, never poisoned silently */
    for (i = 0; i < vec_len(orphans) && !sema_stop(s); i++) {
        const Orphan *o = &orphans[i];
        bool covered = false;
        for (j = 0; j < o->n && !covered; j++) {
            size_t ti = node_type_index(&gr, o->members[j]);
            covered = ti != (size_t)-1 && treported[ti];
        }
        if (!covered)
            (void)report_type_cycle(s, &gr, edges, comp, o->cid, o->members, o->n, queue, parent, pedge, seen, true,
                                    treported);
    }
    /* dependencies first; a declaration on a cycle is poison */
    for (i = 0; i < vec_len(order) && !sema_stop(s); i++) {
        uint32_t x = order[i];
        if (cyclic[x] || (x < n && cyclic[n + x])) {
            poison_node(s, &gr, x);
            continue;
        }
        process_node(s, &gr, x);
    }
    s->scope = saved_scope;
    check_static_size(s);
}
