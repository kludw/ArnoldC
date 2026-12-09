/* vec.h - type-safe stretchy buffers allocated from an Arena.
 *
 * A vec is a plain `T *` (NULL = empty vector) with a hidden header in front:
 *
 *     Stmt **stmts = NULL;
 *     vec_push(arena, stmts, s);
 *     for (size_t i = 0; i < vec_len(stmts); i++) use(stmts[i]);
 *
 * Growth reallocates inside the arena (old storage is simply abandoned), so
 * never keep a pointer into a vec across a push. Macros evaluate `v` more than
 * once: pass a plain lvalue.
 */
#ifndef ARNOLDC_UTIL_VEC_H
#define ARNOLDC_UTIL_VEC_H

#include <stddef.h>
#include <string.h>

#include "util/arena.h"

typedef struct VecHeader {
    size_t len;
    size_t cap;
} VecHeader;

/* Header size rounded up so the element array stays max_align_t-aligned. */
typedef union VecHeaderAligned {
    VecHeader h;
    max_align_t align_;
} VecHeaderAligned;

#define VEC__HDR_SIZE (sizeof(VecHeaderAligned))
#define vec__hdr(v) ((VecHeader *)(void *)((char *)(v) - VEC__HDR_SIZE))

static inline void *vec__grow(Arena *a, void *v, size_t elem_size, size_t min_cap) {
    size_t old_cap = v ? vec__hdr(v)->cap : 0;
    size_t len = v ? vec__hdr(v)->len : 0;
    size_t cap = old_cap ? old_cap * 2 : 8;
    char *mem;
    if (cap < min_cap) cap = min_cap;
    mem = (char *)arena_realloc(a, v ? (char *)v - VEC__HDR_SIZE : NULL,
                                v ? VEC__HDR_SIZE + old_cap * elem_size : 0,
                                VEC__HDR_SIZE + cap * elem_size);
    ((VecHeader *)(void *)mem)->len = len;
    ((VecHeader *)(void *)mem)->cap = cap;
    return mem + VEC__HDR_SIZE;
}

#define vec_len(v) ((v) ? vec__hdr(v)->len : (size_t)0)
#define vec_cap(v) ((v) ? vec__hdr(v)->cap : (size_t)0)
#define vec_empty(v) (vec_len(v) == 0)
/* Ensure room for n more elements. */
#define vec_reserve(arena, v, n) \
    ((vec_len(v) + (size_t)(n) > vec_cap(v)) \
         ? (void)((v) = vec__grow((arena), (v), sizeof(*(v)), vec_len(v) + (size_t)(n))) \
         : (void)0)
#define vec_push(arena, v, x) \
    (vec_reserve((arena), (v), 1), (v)[vec__hdr(v)->len++] = (x))
/* Append n elements copied from array p. */
#define vec_append(arena, v, p, n) \
    (vec_reserve((arena), (v), (n)), \
     memcpy((v) + vec__hdr(v)->len, (p), sizeof(*(v)) * (size_t)(n)), \
     vec__hdr(v)->len += (size_t)(n))
#define vec_pop(v) ((v)[--vec__hdr(v)->len])
#define vec_last(v) ((v)[vec__hdr(v)->len - 1])
#define vec_clear(v) ((v) ? (void)(vec__hdr(v)->len = 0) : (void)0)
/* Shrink to n elements (n <= len). */
#define vec_truncate(v, n) ((v) ? (void)(vec__hdr(v)->len = (size_t)(n)) : (void)0)

#endif
