/* arena.h - chunked bump allocator (§2: arenas only, never freed individually).
 *
 * Every allocation the compiler makes comes from an Arena owned (directly or
 * indirectly) by the Compiler context. Allocations are zero-filled and aligned
 * for any object type (max_align_t). Out of memory is fatal (message + abort),
 * so arena functions never return NULL.
 */
#ifndef ARNOLDC_UTIL_ARENA_H
#define ARNOLDC_UTIL_ARENA_H

#include <stdarg.h>
#include <stddef.h>

/* printf-format checking where the compiler supports it (no-op otherwise). */
#ifndef AC_PRINTF
#  if defined(__GNUC__) || defined(__clang__)
#    define AC_PRINTF(fmt_idx, first_arg) __attribute__((format(printf, fmt_idx, first_arg)))
#  else
#    define AC_PRINTF(fmt_idx, first_arg)
#  endif
#endif

typedef struct ArenaChunk ArenaChunk;

typedef struct Arena {
    ArenaChunk *head;       /* newest chunk; allocation happens here */
    size_t chunk_size;      /* default capacity of new chunks */
    size_t total_allocated; /* bytes handed out (statistics only) */
} Arena;

/* A position in an arena that can be rewound to (scratch allocations). */
typedef struct ArenaMark {
    ArenaChunk *chunk;
    size_t used;
} ArenaMark;

#define ARENA_DEFAULT_CHUNK ((size_t)64 * 1024)

/* chunk_size 0 selects ARENA_DEFAULT_CHUNK. No memory is reserved until the
 * first allocation. */
void arena_init(Arena *a, size_t chunk_size);
/* Release every chunk. Only for Compiler teardown and tests. */
void arena_free(Arena *a);

/* Zeroed, max_align_t-aligned memory. size 0 returns a valid unique pointer. */
void *arena_alloc(Arena *a, size_t size);
/* Zeroed memory with explicit alignment (power of two). */
void *arena_alloc_aligned(Arena *a, size_t size, size_t align);
/* Grow (or shrink) a block. Extends in place when `old` is the most recent
 * allocation and fits; otherwise copies. old may be NULL (then = alloc).
 * Bytes beyond old_size are zeroed. */
void *arena_realloc(Arena *a, void *old, size_t old_size, size_t new_size);

char *arena_strdup(Arena *a, const char *s);
char *arena_strndup(Arena *a, const char *s, size_t n); /* always NUL-terminates */
void *arena_memdup(Arena *a, const void *p, size_t n);
char *arena_printf(Arena *a, const char *fmt, ...) AC_PRINTF(2, 3);
char *arena_vprintf(Arena *a, const char *fmt, va_list ap) AC_PRINTF(2, 0);

/* Scratch support: everything allocated after arena_mark is released by
 * arena_reset_to (chunks created after the mark are freed). */
ArenaMark arena_mark(const Arena *a);
void arena_reset_to(Arena *a, ArenaMark m);

#define ARENA_NEW(a, T) ((T *)arena_alloc((a), sizeof(T)))
#define ARENA_NEW_ARRAY(a, T, n) ((T *)arena_alloc((a), sizeof(T) * (size_t)(n)))

#endif
