/* arena.c - chunked bump allocator. */
#include "util/arena.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct ArenaChunk {
    ArenaChunk *prev; /* older chunk */
    size_t cap;       /* usable bytes after the header */
    size_t used;
    size_t last;      /* offset of the most recent allocation (for realloc) */
};

#define ARENA_ALIGN (sizeof(max_align_t) > 16 ? sizeof(max_align_t) : 16)
#define ALIGN_UP(x, a) (((x) + ((a) - 1)) & ~((size_t)(a) - 1))
#define CHUNK_HDR ALIGN_UP(sizeof(ArenaChunk), ARENA_ALIGN)

static unsigned char *chunk_data(ArenaChunk *c) { return (unsigned char *)c + CHUNK_HDR; }

static void arena_oom(size_t size) {
    fprintf(stderr, "arnoldc: fatal: out of memory (allocating %zu bytes)\n", size);
    abort();
}

void arena_init(Arena *a, size_t chunk_size) {
    a->head = NULL;
    a->chunk_size = chunk_size ? chunk_size : ARENA_DEFAULT_CHUNK;
    a->total_allocated = 0;
}

void arena_free(Arena *a) {
    ArenaChunk *c = a->head;
    while (c) {
        ArenaChunk *prev = c->prev;
        free(c);
        c = prev;
    }
    a->head = NULL;
    a->total_allocated = 0;
}

static ArenaChunk *arena_new_chunk(Arena *a, size_t min_bytes) {
    size_t cap = a->chunk_size;
    ArenaChunk *c;
    if (min_bytes > SIZE_MAX - CHUNK_HDR - a->chunk_size) arena_oom(min_bytes);
    if (cap < min_bytes) cap = min_bytes + a->chunk_size / 2;
    c = (ArenaChunk *)malloc(CHUNK_HDR + cap);
    if (!c) arena_oom(min_bytes);
    c->prev = a->head;
    c->cap = cap;
    c->used = 0;
    c->last = 0;
    a->head = c;
    return c;
}

void *arena_alloc_aligned(Arena *a, size_t size, size_t align) {
    ArenaChunk *c = a->head;
    size_t off;
    if (align < 1) align = 1;
    if (size == 0) size = 1;
    if (c) {
        uintptr_t base = (uintptr_t)chunk_data(c);
        off = (size_t)(ALIGN_UP(base + c->used, align) - base);
        if (off <= c->cap && size <= c->cap - off) goto have;
    }
    c = arena_new_chunk(a, size + align);
    {
        uintptr_t base = (uintptr_t)chunk_data(c);
        off = (size_t)(ALIGN_UP(base, align) - base);
    }
have:
    c->last = off;
    c->used = off + size;
    a->total_allocated += size;
    memset(chunk_data(c) + off, 0, size);
    return chunk_data(c) + off;
}

void *arena_alloc(Arena *a, size_t size) { return arena_alloc_aligned(a, size, ARENA_ALIGN); }

void *arena_realloc(Arena *a, void *old, size_t old_size, size_t new_size) {
    ArenaChunk *c = a->head;
    void *p;
    if (!old) return arena_alloc(a, new_size);
    if (new_size <= old_size) return old;
    /* Extend in place when `old` is the newest allocation of the head chunk. */
    if (c && (unsigned char *)old == chunk_data(c) + c->last && c->last + old_size == c->used &&
        new_size <= c->cap - c->last) {
        memset((unsigned char *)old + old_size, 0, new_size - old_size);
        a->total_allocated += new_size - old_size;
        c->used = c->last + new_size;
        return old;
    }
    p = arena_alloc(a, new_size);
    memcpy(p, old, old_size);
    return p;
}

void *arena_memdup(Arena *a, const void *p, size_t n) {
    void *q = arena_alloc_aligned(a, n, 1);
    if (n) memcpy(q, p, n);
    return q;
}

char *arena_strndup(Arena *a, const char *s, size_t n) {
    char *q = (char *)arena_alloc_aligned(a, n + 1, 1);
    if (n) memcpy(q, s, n);
    q[n] = '\0';
    return q;
}

char *arena_strdup(Arena *a, const char *s) { return arena_strndup(a, s, strlen(s)); }

char *arena_vprintf(Arena *a, const char *fmt, va_list ap) {
    va_list ap2;
    int n;
    char *buf;
    char small[256];
    /* M9 (perf): short results (names, labels: nearly all) are formatted
     * once, into a stack buffer, and copied; longer ones are measured
     * first, as before */
    va_copy(ap2, ap);
    n = vsnprintf(small, sizeof small, fmt, ap2);
    va_end(ap2);
    if (n < 0) return arena_strdup(a, "");
    if ((size_t)n < sizeof small) return arena_strndup(a, small, (size_t)n);
    buf = (char *)arena_alloc_aligned(a, (size_t)n + 1, 1);
    vsnprintf(buf, (size_t)n + 1, fmt, ap);
    return buf;
}

char *arena_printf(Arena *a, const char *fmt, ...) {
    va_list ap;
    char *s;
    va_start(ap, fmt);
    s = arena_vprintf(a, fmt, ap);
    va_end(ap);
    return s;
}

ArenaMark arena_mark(const Arena *a) {
    ArenaMark m;
    m.chunk = a->head;
    m.used = a->head ? a->head->used : 0;
    return m;
}

void arena_reset_to(Arena *a, ArenaMark m) {
    while (a->head && a->head != m.chunk) {
        ArenaChunk *prev = a->head->prev;
        free(a->head);
        a->head = prev;
    }
    if (a->head) {
        a->head->used = m.used;
        a->head->last = m.used; /* nothing extendable in place any more */
    }
}
