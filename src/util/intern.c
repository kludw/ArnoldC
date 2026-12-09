/* intern.c - string interning; StrIds compare by pointer. */
#include "util/intern.h"

#include <string.h>

#include "util/map.h"

typedef struct InternHdr {
    size_t len;
    char str[]; /* NUL-terminated */
} InternHdr;

void interner_init(Interner *in, Arena *arena) {
    in->arena = arena;
    in->cap = 256;
    in->len = 0;
    in->slots = ARENA_NEW_ARRAY(arena, StrId, in->cap);
    in->hashes = ARENA_NEW_ARRAY(arena, uint64_t, in->cap);
}

size_t intern_len(StrId s) {
    const InternHdr *h = (const InternHdr *)(const void *)(s - offsetof(InternHdr, str));
    return h->len;
}

static void intern_grow(Interner *in) {
    size_t ncap = in->cap * 2, i;
    StrId *nslots = ARENA_NEW_ARRAY(in->arena, StrId, ncap);
    uint64_t *nhashes = ARENA_NEW_ARRAY(in->arena, uint64_t, ncap);
    for (i = 0; i < in->cap; i++) {
        if (in->slots[i]) {
            size_t j = (size_t)in->hashes[i] & (ncap - 1);
            while (nslots[j]) j = (j + 1) & (ncap - 1);
            nslots[j] = in->slots[i];
            nhashes[j] = in->hashes[i];
        }
    }
    in->slots = nslots;
    in->hashes = nhashes;
    in->cap = ncap;
}

StrId intern(Interner *in, const char *s, size_t len) {
    uint64_t h = hash_bytes(s, len);
    size_t i;
    InternHdr *hdr;
    if ((in->len + 1) * 4 > in->cap * 3) intern_grow(in);
    i = (size_t)h & (in->cap - 1);
    while (in->slots[i]) {
        if (in->hashes[i] == h && intern_len(in->slots[i]) == len &&
            (len == 0 || memcmp(in->slots[i], s, len) == 0))
            return in->slots[i];
        i = (i + 1) & (in->cap - 1);
    }
    hdr = (InternHdr *)arena_alloc_aligned(in->arena, sizeof(InternHdr) + len + 1, sizeof(size_t));
    hdr->len = len;
    if (len) memcpy(hdr->str, s, len);
    hdr->str[len] = '\0';
    in->slots[i] = hdr->str;
    in->hashes[i] = h;
    in->len++;
    return hdr->str;
}

StrId intern_cstr(Interner *in, const char *s) { return intern(in, s, strlen(s)); }
