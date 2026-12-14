/* path.c - POSIX path helpers. */
#if !defined(_POSIX_C_SOURCE) || _POSIX_C_SOURCE < 200809L
#undef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
/* M6: realpath(3) is XSI on glibc. */
#if !defined(_XOPEN_SOURCE) || _XOPEN_SOURCE < 700
#undef _XOPEN_SOURCE
#define _XOPEN_SOURCE 700
#endif

#include "util/path.h"

#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>

#include "util/vec.h"

bool path_is_absolute(const char *p) { return p[0] == '/'; }

const char *path_for_argv(Arena *a, const char *p) {
    if (path_is_absolute(p)) return p;
    if (p[0] == '-' || !strchr(p, '/')) return arena_printf(a, "./%s", p);
    return p;
}

char *path_join(Arena *a, const char *dir, const char *rel) {
    size_t dl;
    if (path_is_absolute(rel) || dir[0] == '\0') return arena_strdup(a, rel);
    if (rel[0] == '\0') return arena_strdup(a, dir);
    dl = strlen(dir);
    if (dir[dl - 1] == '/') return arena_printf(a, "%s%s", dir, rel);
    return arena_printf(a, "%s/%s", dir, rel);
}

char *path_normalize(Arena *a, const char *p) {
    bool abs = path_is_absolute(p);
    const char **parts = NULL; /* component start pointers */
    size_t *lens = NULL;
    const char *s = p;
    size_t i, total = 0;
    char *out, *w;
    while (*s) {
        const char *start;
        size_t n;
        while (*s == '/') s++;
        if (!*s) break;
        start = s;
        while (*s && *s != '/') s++;
        n = (size_t)(s - start);
        if (n == 1 && start[0] == '.') continue;
        if (n == 2 && start[0] == '.' && start[1] == '.') {
            size_t k = vec_len(parts);
            if (k > 0 && !(lens[k - 1] == 2 && parts[k - 1][0] == '.' && parts[k - 1][1] == '.')) {
                (void)vec_pop(parts);
                (void)vec_pop(lens);
                continue;
            }
            if (abs) continue; /* "/.." is "/" */
        }
        vec_push(a, parts, start);
        vec_push(a, lens, n);
    }
    for (i = 0; i < vec_len(parts); i++) total += lens[i] + 1;
    if (vec_len(parts) == 0) return arena_strdup(a, abs ? "/" : ".");
    out = w = (char *)arena_alloc(a, total + 2);
    for (i = 0; i < vec_len(parts); i++) {
        if (i > 0 || abs) *w++ = '/';
        memcpy(w, parts[i], lens[i]);
        w += lens[i];
    }
    *w = '\0';
    return out;
}

const char *path_basename(const char *p) {
    const char *slash = strrchr(p, '/');
    return slash ? slash + 1 : p;
}

char *path_dirname(Arena *a, const char *p) {
    const char *slash = strrchr(p, '/');
    if (!slash) return arena_strdup(a, ".");
    if (slash == p) return arena_strdup(a, "/");
    return arena_strndup(a, p, (size_t)(slash - p));
}

const char *path_extension(const char *p) {
    const char *base = path_basename(p);
    const char *dot = strrchr(base, '.');
    if (!dot || dot == base) return p + strlen(p);
    return dot;
}

bool path_has_extension(const char *p, const char *ext) { return strcmp(path_extension(p), ext) == 0; }

char *path_strip_extension(Arena *a, const char *p) {
    const char *ext = path_extension(p);
    return arena_strndup(a, p, (size_t)(ext - p));
}

bool path_same_file(const char *a, const char *b) {
    struct stat sa, sb;
    if (stat(a, &sa) != 0 || stat(b, &sb) != 0) return false;
    return sa.st_dev == sb.st_dev && sa.st_ino == sb.st_ino;
}

bool path_exists(const char *p) {
    struct stat st;
    return stat(p, &st) == 0;
}

bool path_is_dir(const char *p) {
    struct stat st;
    return stat(p, &st) == 0 && S_ISDIR(st.st_mode);
}

bool path_mkdir_p(Arena *a, const char *p, bool private_) {
    char *buf = arena_strdup(a, p);
    char *s = buf;
    mode_t mode = private_ ? 0700 : 0755;
    if (*s == '/') s++;
    for (;; s++) {
        if (*s == '/' || *s == '\0') {
            char saved = *s;
            *s = '\0';
            if (buf[0] && mkdir(buf, mode) != 0 && errno != EEXIST) return false;
            *s = saved;
            if (saved == '\0') break;
        }
    }
    return path_is_dir(p);
}

/* ---- M6 ---------------------------------------------------------------------- */

char *path_realpath(Arena *a, const char *p) {
    /* realpath(p, NULL) allocates (POSIX.1-2008): no PATH_MAX buffer, so
     * paths longer than PATH_MAX are fine where the OS allows them */
    char *r = realpath(p, NULL);
    char *out;
    if (!r) return NULL;
    out = arena_strdup(a, r);
    free(r);
    return out;
}

PathKind path_kind(const char *p, int *err) {
    struct stat st;
    if (err) *err = 0;
    if (stat(p, &st) != 0) {
        if (err) *err = errno;
        return PATH_KIND_NONE;
    }
    if (S_ISREG(st.st_mode)) return PATH_KIND_FILE;
    if (S_ISDIR(st.st_mode)) return PATH_KIND_DIR;
    return PATH_KIND_OTHER;
}
