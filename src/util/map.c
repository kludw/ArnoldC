/* map.c - open-addressing hash map with 64-bit keys. */
#include "util/map.h"

#include <string.h>

uint64_t hash_mix64(uint64_t x) {
    /* splitmix64 finaliser */
    x ^= x >> 30;
    x *= 0xbf58476d1ce4e5b9ULL;
    x ^= x >> 27;
    x *= 0x94d049bb133111ebULL;
    x ^= x >> 31;
    return x;
}

uint64_t hash_bytes(const void *data, size_t len) {
    const unsigned char *p = (const unsigned char *)data;
    uint64_t h = 0xcbf29ce484222325ULL;
    size_t i;
    for (i = 0; i < len; i++) {
        h ^= p[i];
        h *= 0x100000001b3ULL;
    }
    return hash_mix64(h ^ (uint64_t)len);
}

uint64_t hash_combine(uint64_t seed, uint64_t value) {
    return hash_mix64(seed ^ (value + 0x9e3779b97f4a7c15ULL + (seed << 6) + (seed >> 2)));
}

void map_init(Map *m, Arena *arena) {
    memset(m, 0, sizeof *m);
    m->arena = arena;
}

static size_t map_find_slot(const uint64_t *keys, size_t cap, uint64_t key) {
    size_t mask = cap - 1;
    size_t i = (size_t)hash_mix64(key) & mask;
    while (keys[i] != 0 && keys[i] != key) i = (i + 1) & mask;
    return i;
}

static void map_grow(Map *m) {
    size_t ncap = m->cap ? m->cap * 2 : 16;
    uint64_t *nkeys = ARENA_NEW_ARRAY(m->arena, uint64_t, ncap);
    void **nvals = ARENA_NEW_ARRAY(m->arena, void *, ncap);
    size_t i;
    for (i = 0; i < m->cap; i++) {
        if (m->keys[i] != 0) {
            size_t j = map_find_slot(nkeys, ncap, m->keys[i]);
            nkeys[j] = m->keys[i];
            nvals[j] = m->vals[i];
        }
    }
    m->keys = nkeys;
    m->vals = nvals;
    m->cap = ncap;
}

bool map_get_u64(const Map *m, uint64_t key, void **out) {
    size_t i;
    if (key == 0) {
        if (m->has_zero && out) *out = m->zero_val;
        return m->has_zero;
    }
    if (m->cap == 0) return false;
    i = map_find_slot(m->keys, m->cap, key);
    if (m->keys[i] == 0) return false;
    if (out) *out = m->vals[i];
    return true;
}

void *map_put_u64(Map *m, uint64_t key, void *val) {
    size_t i;
    void *prev;
    if (key == 0) {
        prev = m->has_zero ? m->zero_val : NULL;
        if (!m->has_zero) m->len++;
        m->has_zero = true;
        m->zero_val = val;
        return prev;
    }
    /* keep load factor <= 0.7 (non-zero keys live in the table) */
    if ((m->len + 1) * 10 > m->cap * 7) map_grow(m);
    i = map_find_slot(m->keys, m->cap, key);
    if (m->keys[i] == key) {
        prev = m->vals[i];
        m->vals[i] = val;
        return prev;
    }
    m->keys[i] = key;
    m->vals[i] = val;
    m->len++;
    return NULL;
}

static uint64_t ptr_key(const void *p) { return (uint64_t)(uintptr_t)p; }

void *map_get(const Map *m, const void *key) {
    void *v = NULL;
    map_get_u64(m, ptr_key(key), &v);
    return v;
}
bool map_get_ex(const Map *m, const void *key, void **out) { return map_get_u64(m, ptr_key(key), out); }
bool map_has(const Map *m, const void *key) { return map_get_u64(m, ptr_key(key), NULL); }
void *map_put(Map *m, const void *key, void *val) { return map_put_u64(m, ptr_key(key), val); }

bool map_next(const Map *m, size_t *iter, uint64_t *key, void **val) {
    /* iter 0 = the zero key (if any), then slots 1..cap */
    while (*iter <= m->cap) {
        size_t it = (*iter)++;
        if (it == 0) {
            if (m->has_zero) {
                if (key) *key = 0;
                if (val) *val = m->zero_val;
                return true;
            }
            continue;
        }
        if (m->keys[it - 1] != 0) {
            if (key) *key = m->keys[it - 1];
            if (val) *val = m->vals[it - 1];
            return true;
        }
    }
    return false;
}
