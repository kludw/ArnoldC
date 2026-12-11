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
 * Types (M2): the TypeTable is the Compiler's (types_get), shared with
 * lowering through Expr.type / Symbol.type.
 */
#include <string.h>

#include "sema/sema_internal.h"
#include "util/vec.h"

const char *sema_func_name(const Decl *d) {
    if (d->kind == DECL_MAIN || !d->func.name.name) return "IT'S SHOWTIME";
    return d->func.name.name;
}

bool sema_check(Compiler *c, AstModule *m) {
    Sema s;
    uint32_t errors_before = c->diag.error_count;
    size_t i;

    memset(&s, 0, sizeof s);
    s.c = c;
    s.m = m;
    s.d = compiler_dialect(c);
    s.tt = types_get(c);
    s.t_int = type_scalar(s.tt, TY_I32);
    s.t_bool = type_scalar(s.tt, TY_BOOL);
    s.t_poison = type_scalar(s.tt, TY_POISON);
    s.t_uint = type_scalar(s.tt, TY_UNTYPED_INT);
    s.t_ubool = type_scalar(s.tt, TY_UNTYPED_BOOL);
    s.t_ustr = type_scalar(s.tt, TY_UNTYPED_STR);
    s.t_ufloat = type_scalar(s.tt, TY_UNTYPED_FLOAT);
    s.t_void = type_scalar(s.tt, TY_VOID);
    s.t_f64 = type_scalar(s.tt, TY_F64);
    s.t_usize = type_scalar(s.tt, TY_USIZE);
    s.t_isize = type_scalar(s.tt, TY_ISIZE);
    s.t_u8 = type_scalar(s.tt, TY_U8);
    s.t_str = type_str(c);
    s.t_uzero = type_scalar(s.tt, TY_UNTYPED_ZERO);
    s.t1_guard = s.d.t1 && c->diag.error_count == 0;
    map_init(&s.funcs, &c->arena);
    s.module_scope = scope_new(&c->arena, SCOPE_MODULE, NULL, 0);
    s.next_scope_id = 1;
    s.next_block_id = 1;
    map_init(&s.labels, &c->arena);
    map_init(&s.types, &c->arena);      /* M5 */
    map_init(&s.arr_counts, &c->arena);
    map_init(&s.bad_enums, &c->arena);
    map_init(&s.unknown_types, &c->arena);
    map_init(&s.undeclared_bases, &c->arena);

    sema_collect(&s);
    if (!sema_stop(&s)) sema_check_globals(&s);
    sema_build_sigs(&s); /* M4: after the constants (`a: [N]i32` parameters) */
    for (i = 0; i < vec_len(m->decls) && !sema_stop(&s); i++) {
        sema_check_func(&s, m->decls[i]);
        sema_flow_func(&s, m->decls[i]);
    }
    if (c->diag.error_count == errors_before) sema_legacy_verify(&s);
    return c->diag.error_count == errors_before;
}
