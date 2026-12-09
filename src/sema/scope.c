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

Symbol *scope_lookup_value(const Scope *s, StrId name) {
    for (; s && s->kind != SCOPE_MODULE; s = s->parent) {
        Symbol *sym = scope_lookup_local(s, name);
        if (sym) return sym;
        if (s->kind == SCOPE_FUNC) break;
    }
    return NULL;
}

Symbol *scope_insert(Scope *s, Symbol *sym) {
    Symbol *prev = scope_lookup_local(s, sym->name);
    if (prev) return prev;
    map_put(&s->names, sym->name, sym);
    return NULL;
}
