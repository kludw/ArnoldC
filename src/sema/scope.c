/* scope.c - Scope / Symbol tables (see scope.h). */
#include "sema/scope.h"

Scope *scope_new(Arena *a, ScopeKind kind, Scope *parent, uint32_t id) {
    Scope *s = ARENA_NEW(a, Scope);
    s->kind = kind;
    s->id = id;
    s->parent = parent;
    map_init(&s->names, a);
    return s;
}

Symbol *scope_lookup_local(const Scope *s, StrId name) {
    return (Symbol *)map_get(&s->names, name);
}

/* Innermost scope outwards up to the function scope, then the module scope
 * (M3: globals and constants). Never another function's locals: a function
 * scope's parent is the module scope. */
Symbol *scope_lookup_value(const Scope *s, StrId name) {
    for (; s; s = s->parent) {
        Symbol *sym = scope_lookup_local(s, name);
        if (sym) return sym;
        if (s->kind == SCOPE_FUNC) {
            const Scope *m = s->parent;
            while (m && m->kind != SCOPE_MODULE) m = m->parent;
            return m ? scope_lookup_local(m, name) : NULL;
        }
    }
    return NULL;
}

Symbol *scope_insert(Scope *s, Symbol *sym) {
    Symbol *prev = scope_lookup_local(s, sym->name);
    if (prev) return prev;
    map_put(&s->names, sym->name, sym);
    return NULL;
}
