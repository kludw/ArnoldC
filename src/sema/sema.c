/* sema.c - sema_check: drives the passes described in sema.h.
 *
 *   1. collect (resolve.c)     methods into the function namespace, main,
 *                              E0203 / E0204 / W0504; M3: signatures,
 *                              globals and constants into the module scope
 *   1b. globals (resolve.c)    M3: constants in dependency order, then
 *                              global initialisers; M4: global types first
 *                              where declared (two nodes per global)
 *                              M5: one graph with the records, enums and
 *                              typedefs (and the signatures of functions
 *                              used as values): sema.h "M5 PASSES"
 *   1c. signatures (resolve.c) M4: every FuncSig, after the constants
 *   2. bodies (check_stmt.c)   per function in decl order
 *   3. flow (flow.c)           implicit `return 1` + W0502, M3: E0501 and
 *                              W0507, per function right after its body (so
 *                              its diagnostics follow the body's own)
 *   4. t1 load (flow.c)        --std=t1 without errors: the 1.x verdict
 * M7: pass 1x (consteval.c) checks the top-level TRUST ME assertions after
 * 1e, before the bodies.
 * M6 (sema.h "M6 PASSES"): sema_check_program runs these over a whole
 * program: 0 imports (module.c), 1a collect every module, 1q qualified
 * names (module.c), 1b ONE graph for the program, 1c / 1e signatures,
 * externs and exports, 2 / 3 bodies and flow in AstProgram.funcs order;
 * sema_check(c, m) is the one-module program (ast_program_single).
 * Types (M2): the TypeTable is the Compiler's (types_get), shared with
 * lowering through Expr.type / Symbol.type.
 */
#include <string.h>

#include "sema/module.h"
#include "sema/sema_internal.h"
#include "util/vec.h"

const char *sema_func_name(const Decl *d) {
    if (d->kind == DECL_MAIN || !d->func.name.name) return "IT'S SHOWTIME";
    return d->func.name.name;
}

void sema_set_module(Sema *s, AstModule *m) {
    ModSema *ms;
    if (!m) return;
    s->m = m;
    if (!m->scope) {
        m->scope = scope_new(&s->c->arena, SCOPE_MODULE, NULL, 0);
        map_init(&m->funcs, &s->c->arena);
    }
    if (!m->qualifiers.arena) map_init(&m->qualifiers, &s->c->arena);
    s->module_scope = m->scope;
    s->funcs = &m->funcs;
    ms = s->mods && m->index < vec_len(s->p->modules) && s->p->modules[m->index] == m ? &s->mods[m->index] : NULL;
    if (ms) {
        s->types = &ms->types;
        s->unknown_types = &ms->unknown_types;
        s->undeclared_bases = &ms->undeclared_bases;
    }
}

/* Sema state for program p (every module gets its scope, function
 * namespace and ModSema; the root is the current module). */
static void sema_init(Sema *s, Compiler *c, AstProgram *p) {
    size_t i, nm = vec_len(p->modules);
    uint32_t fb = 0, gb = 0, tb = 0, xb = 0;
    memset(s, 0, sizeof *s);
    s->c = c;
    s->p = p;
    s->d = compiler_dialect(c);
    s->tt = types_get(c);
    s->t_int = type_scalar(s->tt, TY_I32);
    s->t_bool = type_scalar(s->tt, TY_BOOL);
    s->t_poison = type_scalar(s->tt, TY_POISON);
    s->t_uint = type_scalar(s->tt, TY_UNTYPED_INT);
    s->t_ubool = type_scalar(s->tt, TY_UNTYPED_BOOL);
    s->t_ustr = type_scalar(s->tt, TY_UNTYPED_STR);
    s->t_ufloat = type_scalar(s->tt, TY_UNTYPED_FLOAT);
    s->t_void = type_scalar(s->tt, TY_VOID);
    s->t_f64 = type_scalar(s->tt, TY_F64);
    s->t_usize = type_scalar(s->tt, TY_USIZE);
    s->t_isize = type_scalar(s->tt, TY_ISIZE);
    s->t_u8 = type_scalar(s->tt, TY_U8);
    s->t_str = type_str(c);
    s->t_uzero = type_scalar(s->tt, TY_UNTYPED_ZERO);
    s->t_cint = type_scalar(s->tt, TY_C_INT);
    s->t_clong = type_scalar(s->tt, TY_C_LONG);
    s->t_cchar = type_scalar(s->tt, TY_C_CHAR);
    s->t_vlist = type_scalar(s->tt, TY_C_VA_LIST);
    s->build = compiler_build_config(c);
    s->t1_guard = s->d.t1 && c->diag.error_count == 0;
    s->next_scope_id = 1;
    s->next_block_id = 1;
    map_init(&s->labels, &c->arena);
    map_init(&s->arr_counts, &c->arena);
    map_init(&s->bad_enums, &c->arena);
    s->mods = nm ? ARENA_NEW_ARRAY(&c->arena, ModSema, nm) : NULL;
    for (i = 0; i < nm; i++) {
        AstModule *m = p->modules[i];
        ModSema *ms = &s->mods[i];
        memset(ms, 0, sizeof *ms);
        m->index = (uint32_t)i;
        m->scope = scope_new(&c->arena, SCOPE_MODULE, NULL, 0);
        map_init(&m->funcs, &c->arena);
        map_init(&m->qualifiers, &c->arena);
        map_init(&ms->types, &c->arena);
        map_init(&ms->unknown_types, &c->arena);
        map_init(&ms->undeclared_bases, &c->arena);
        ms->fbase = fb;
        ms->gbase = gb;
        ms->tbase = tb;
        ms->xbase = xb;
        fb += (uint32_t)vec_len(m->decls);
        gb += (uint32_t)vec_len(m->globals);
        tb += (uint32_t)vec_len(m->types);
        xb += (uint32_t)vec_len(m->externs);
    }
    if (p->root) sema_set_module(s, p->root);
}

bool sema_check(Compiler *c, AstModule *m) { return sema_check_program(c, ast_program_single(&c->arena, m)); }

/* M6 (sema.h "M6 PASSES"). */
bool sema_check_program(Compiler *c, AstProgram *p) {
    Sema s;
    uint32_t errors_before = c->diag.error_count;
    size_t i;
    if (!p || !p->root || vec_len(p->modules) == 0) return false;
    ast_program_index(&c->arena, p); /* the program-wide vecs = Symbol.index (scope.h "M6") */
    sema_init(&s, c, p);
    /* 0: imports and qualifiers */
    (void)module_check_imports(c, p);
    /* 1a: every module's declarations */
    sema_collect(&s);
    /* 1q: qualified names */
    if (!sema_stop(&s)) sema_qualify_program(&s);
    /* 1b: the declaration graph of the whole program */
    if (!sema_stop(&s)) sema_check_globals(&s);
    /* 1c / 1e: signatures (M4: after the constants), externs, exports */
    sema_build_sigs(&s);
    if (!sema_stop(&s)) sema_check_ffi(&s);
    /* 1x (M7): static assertions, after every layout and constant */
    if (!sema_stop(&s)) sema_check_static_asserts(&s);
    /* 2 / 3: bodies and flow, in AstProgram.funcs order */
    for (i = 0; i < vec_len(p->funcs) && !sema_stop(&s); i++) {
        Decl *d = p->funcs[i];
        sema_set_module(&s, sema_decl_module(&s, d));
        sema_check_func(&s, d);
        sema_flow_func(&s, d);
    }
    /* 4: --std=t1 (always one module) */
    sema_set_module(&s, p->root);
    if (c->diag.error_count == errors_before && vec_len(p->modules) == 1) sema_legacy_verify(&s);
    return c->diag.error_count == errors_before;
}
