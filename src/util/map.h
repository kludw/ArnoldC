/* map.h - open-addressing hash map (linear probing, power-of-two capacity).
 *
 * Keys are 64-bit integers; the pointer API is for interned StrIds and other
 * canonical pointers, compared by identity. Values are `void *`. No deletion.
 * Storage comes from the arena given to map_init.
 */
#ifndef ARNOLDC_UTIL_MAP_H
#define ARNOLDC_UTIL_MAP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "util/arena.h"

typedef struct Map {
    Arena *arena;
    uint64_t *keys;   /* 0 marks an empty slot; key 0 lives in zero_val */
    void **vals;
    size_t cap;       /* 0 or a power of two */
    size_t len;       /* number of keys, including key 0 */
    bool has_zero;
    void *zero_val;
} Map;

void map_init(Map *m, Arena *arena);

/* Pointer-keyed API (key compared by address). */
void *map_get(const Map *m, const void *key);                 /* NULL if absent */
bool map_get_ex(const Map *m, const void *key, void **out);   /* distinguishes stored NULL */
void *map_put(Map *m, const void *key, void *val);            /* returns previous value or NULL */
bool map_has(const Map *m, const void *key);

/* Integer-keyed API (any uint64_t, 0 included). */
bool map_get_u64(const Map *m, uint64_t key, void **out);
void *map_put_u64(Map *m, uint64_t key, void *val);

static inline size_t map_len(const Map *m) { return m->len; }

/* Iterate: size_t it = 0; uint64_t k; void *v; while (map_next(m, &it, &k, &v)) ...
 * Order is unspecified (slot order); do not insert while iterating. */
bool map_next(const Map *m, size_t *iter, uint64_t *key, void **val);

/* Hashing helpers shared by the interner, hash-consing and the runtime cache
 * key. hash_bytes is FNV-1a 64 finished with a 64-bit mixer. */
uint64_t hash_bytes(const void *data, size_t len);
uint64_t hash_mix64(uint64_t x);
uint64_t hash_combine(uint64_t seed, uint64_t value);

#endif
