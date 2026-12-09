/* intern.h - string interning.
 *
 * A StrId is the canonical `const char *` for a byte string: two StrIds are
 * equal iff the pointers are equal. Interned strings are NUL-terminated (they
 * may also contain embedded NULs; use intern_len for the true length) and
 * live as long as the interner's arena.
 */
#ifndef ARNOLDC_UTIL_INTERN_H
#define ARNOLDC_UTIL_INTERN_H

#include <stddef.h>
#include <stdint.h>

#include "util/arena.h"

typedef const char *StrId;

typedef struct Interner {
    Arena *arena;
    StrId *slots;     /* open addressing; NULL = empty */
    uint64_t *hashes; /* parallel to slots */
    size_t cap;       /* power of two */
    size_t len;
} Interner;

void interner_init(Interner *in, Arena *arena);
StrId intern(Interner *in, const char *s, size_t len);
StrId intern_cstr(Interner *in, const char *s);
/* Length in bytes of an interned string, O(1). s must be a StrId. */
size_t intern_len(StrId s);

#endif
