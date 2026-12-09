/* sema.c - sema_check: drives the passes described in sema.h.
 *
 *   1. collect (resolve.c)     methods into the function namespace, main,
 *                              E0203 / E0204 / W0504
 *   2. bodies (check_stmt.c)   per function in decl order
 *   3. flow (flow.c)           implicit `return 1` + W0502, per function
 *                              right after its body (so its warning follows
 *                              the body's own diagnostics)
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
    map_init(&s.funcs, &c->arena);
    s.module_scope = scope_new(&c->arena, SCOPE_MODULE, NULL, 0);
    s.next_scope_id = 1;
    s.next_block_id = 1;

    sema_collect(&s);
    for (i = 0; i < vec_len(m->decls) && !sema_stop(&s); i++) {
        sema_check_func(&s, m->decls[i]);
        sema_flow_func(&s, m->decls[i]);
    }
    if (c->diag.error_count == errors_before) sema_legacy_verify(&s);
    return c->diag.error_count == errors_before;
}
