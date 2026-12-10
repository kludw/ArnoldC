/* rtcache.c - embedded runtime lookup and the compiled-runtime cache (§2).
 *
 * The runtime object is named arnold_rt-<key>.o, where key hashes everything
 * that affects the object: compiler version, the embedded runtime text, cc
 * path + `--version` + target, the sanitizer set ($ARNOLDC_SANITIZE), -g, -O
 * and the full runtime compile command line. It is compiled into a mkstemp
 * file in the cache directory and published with rename(2); a process that
 * finds the object already published discards its own copy. Readers never see
 * a partial object because the final name only ever appears through rename.
 */
#if !defined(_POSIX_C_SOURCE) || _POSIX_C_SOURCE < 200809L
#  undef _POSIX_C_SOURCE
#  define _POSIX_C_SOURCE 200809L
#endif
#ifndef _DARWIN_C_SOURCE
#  define _DARWIN_C_SOURCE 1
#endif

#include "driver/rtcache.h"

#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#include "compiler.h"
#include "util/map.h"
#include "util/path.h"
#include "util/vec.h"

#define RT_SOURCE_NAME "runtime/arnold_rt.c"
#define RT_API_NAME "runtime/arnold_rt_api.h"

const EmbeddedFile *embedded_find(const char *name) {
    size_t i;
    for (i = 0; i < embedded_files_count; i++)
        if (embedded_files[i].name && strcmp(embedded_files[i].name, name) == 0) return &embedded_files[i];
    return NULL;
}

/* ---- cache directory ------------------------------------------------------------ */

static bool dir_writable(Compiler *c, const char *dir) {
    return path_mkdir_p(&c->scratch, dir, false) && access(dir, W_OK | X_OK) == 0;
}

const char *rtcache_dir(Compiler *c) {
    const char *xdg = getenv("XDG_CACHE_HOME");
    const char *home = getenv("HOME");
    const char *dir;
    /* XDG: a relative XDG_CACHE_HOME is invalid and ignored. */
    if (xdg && xdg[0] == '/') {
        dir = path_join(&c->arena, xdg, "arnoldc");
        return dir_writable(c, dir) ? dir : NULL;
    }
    if (!home || home[0] != '/') return NULL;
#if defined(__APPLE__)
    dir = path_join(&c->arena, home, "Library/Caches/arnoldc");
#else
    dir = path_join(&c->arena, home, ".cache/arnoldc");
#endif
    return dir_writable(c, dir) ? dir : NULL;
}

/* ---- key ----------------------------------------------------------------------- */

static const char *sanitizer_set(void) {
    const char *s = getenv("ARNOLDC_SANITIZE");
    return s ? s : "";
}

/* `cc <flags> -c <src> -o <out>` for the runtime (NULL-terminated vec). */
static const char **rt_compile_argv(Compiler *c, const CcInfo *cc, const char *src, const char *out) {
    const char **v = NULL;
    const char *san = sanitizer_set();
    vec_push(&c->arena, v, cc->path);
    vec_push(&c->arena, v, "-std=c11");
    vec_push(&c->arena, v, "-fwrapv");
    vec_push(&c->arena, v, "-fno-strict-aliasing");
    /* the same floating-point model as the program (cc.c, cc_link_argv) */
    vec_push(&c->arena, v, "-ffp-contract=off");
    vec_push(&c->arena, v, "-frounding-math");
    vec_push(&c->arena, v, "-fno-delete-null-pointer-checks");
    vec_push(&c->arena, v, arena_printf(&c->arena, "-O%d", c->opts.opt_level));
    if (c->opts.debug_info) vec_push(&c->arena, v, "-g");
    if (*san) {
        vec_push(&c->arena, v, arena_printf(&c->arena, "-fsanitize=%s", san));
        vec_push(&c->arena, v, "-DAR_RT_SANITIZED=1");
    }
    vec_push(&c->arena, v, "-c");
    vec_push(&c->arena, v, path_for_argv(&c->arena, src));
    vec_push(&c->arena, v, "-o");
    vec_push(&c->arena, v, path_for_argv(&c->arena, out));
    vec_push(&c->arena, v, (const char *)NULL);
    return v;
}

static uint64_t mix_str(uint64_t h, const char *s) {
    s = s ? s : "";
    return hash_combine(hash_combine(h, hash_bytes(s, strlen(s))), (uint64_t)strlen(s));
}

uint64_t rtcache_key(Compiler *c, const CcInfo *cc) {
    const EmbeddedFile *f;
    const char **argv;
    size_t i;
    uint64_t h = hash_bytes("arnoldc-rtcache-v1", 18);
    h = mix_str(h, ARNOLDC_VERSION);
    f = embedded_find(RT_SOURCE_NAME);
    h = hash_combine(h, f ? hash_bytes(f->data, f->len) : 0);
    f = embedded_find(RT_API_NAME);
    h = hash_combine(h, f ? hash_bytes(f->data, f->len) : 0);
    h = mix_str(h, cc->path);
    h = mix_str(h, cc->version_text);
    h = mix_str(h, cc->target);
    h = hash_combine(h, (uint64_t)cc->family);
    h = mix_str(h, sanitizer_set());
    h = hash_combine(h, c->opts.debug_info ? 1u : 0u);
    h = hash_combine(h, (uint64_t)c->opts.opt_level);
    /* Every flag of the actual command line (paths excluded). */
    argv = rt_compile_argv(c, cc, "SRC", "OUT");
    for (i = 1; argv[i]; i++) h = mix_str(h, argv[i]);
    return h;
}

/* ---- building -------------------------------------------------------------------- */

static bool write_file(const char *path, const char *data, size_t len) {
    FILE *f = fopen(path, "wb");
    bool ok;
    if (!f) return false;
    ok = fwrite(data, 1, len, f) == len;
    ok = (fclose(f) == 0) && ok;
    return ok;
}

static bool nonempty_file(const char *p) {
    struct stat st;
    return stat(p, &st) == 0 && S_ISREG(st.st_mode) && st.st_size > 0;
}

/* Write the embedded runtime sources into tmp_dir/rt/ (once per compilation;
 * the program's own files live in tmp_dir/out/, see driver.c).
 * Returns the path of arnold_rt.c or NULL (E0635 reported). */
static const char *materialize_sources(Compiler *c, const char *tmp_dir) {
    const EmbeddedFile *src = embedded_find(RT_SOURCE_NAME);
    const EmbeddedFile *api = embedded_find(RT_API_NAME);
    const char *dir = path_join(&c->arena, tmp_dir, "rt");
    const char *src_path = path_join(&c->arena, dir, "arnold_rt.c");
    const char *api_path = path_join(&c->arena, dir, "arnold_rt_api.h");
    if (!src || !api) {
        diag_report(&c->diag, DIAG_E0635, span_none(),
                    "runtime build failed: the runtime sources are not embedded in this arnoldc binary");
        return NULL;
    }
    if (nonempty_file(src_path) && nonempty_file(api_path)) return src_path;
    if (!path_mkdir_p(&c->scratch, dir, true) || !write_file(api_path, api->data, api->len) ||
        !write_file(src_path, src->data, src->len)) {
        diag_report(&c->diag, DIAG_E0635, span_none(), "runtime build failed: cannot write `%s`: %s",
                    src_path, strerror(errno));
        return NULL;
    }
    return src_path;
}

static bool compile_runtime(Compiler *c, const CcInfo *cc, const char *src, const char *out) {
    const char **argv = rt_compile_argv(c, cc, src, out);
    ProcResult r;
    Diagnostic *d;
    const char *s;
    size_t lines = 0;
    if (proc_run(c, argv, true, true, &r) && r.exited && r.exit_code == 0 && nonempty_file(out)) return true;
    if (!r.spawned) {
        diag_report(&c->diag, DIAG_E0635, span_none(), "runtime build failed: cannot start `%s`: %s",
                    cc->path, strerror(r.spawn_errno));
        return false;
    }
    d = diag_report(&c->diag, DIAG_E0635, span_none(), "runtime build failed: `%s` %s", cc->path,
                    r.exited ? arena_printf(&c->scratch, "exited with status %d", r.exit_code)
                             : arena_printf(&c->scratch, "was killed by signal %d", r.term_signal));
    for (s = r.err ? r.err : ""; *s && lines < 12; lines++) {
        const char *e = strchr(s, '\n');
        size_t n = e ? (size_t)(e - s) : strlen(s);
        diag_note(&c->diag, d, span_none(), "cc: %.*s", (int)n, s);
        if (!e) break;
        s = e + 1;
    }
    diag_help(&c->diag, d, "this is a bug in arnoldc or an unsupported C compiler; please report it");
    return false;
}

/* Remove `.arnold_rt-*.tmp-*` files older than an hour: leftovers of builds
 * that were SIGKILLed while compiling the runtime. Younger ones may belong to
 * a build that is still running. */
#define RT_STALE_TMP_SECS 3600
static void sweep_stale_tmp(Compiler *c, const char *dir) {
    DIR *d = opendir(dir);
    struct dirent *ent;
    time_t now = time(NULL);
    if (!d) return;
    while ((ent = readdir(d)) != NULL) {
        struct stat st;
        const char *p;
        if (strncmp(ent->d_name, ".arnold_rt-", 11) != 0 || !strstr(ent->d_name, ".tmp-")) continue;
        p = path_join(&c->scratch, dir, ent->d_name);
        if (lstat(p, &st) == 0 && S_ISREG(st.st_mode) && now - st.st_mtime > RT_STALE_TMP_SECS) unlink(p);
    }
    closedir(d);
}

const char *rtcache_runtime_object(Compiler *c, const CcInfo *cc, const char *tmp_dir) {
    uint64_t key = rtcache_key(c, cc);
    const char *name = arena_printf(&c->arena, "arnold_rt-%016llx.o", (unsigned long long)key);
    const char *dir = rtcache_dir(c);
    const char *src;

    if (dir) {
        const char *final_path = path_join(&c->arena, dir, name);
        char *tmp_path;
        int fd;
        if (nonempty_file(final_path)) return final_path; /* warm cache */
        if (!tmp_dir) return NULL;
        sweep_stale_tmp(c, dir);
        src = materialize_sources(c, tmp_dir);
        if (!src) return NULL;
        tmp_path = arena_printf(&c->arena, "%s/.%s.tmp-XXXXXX", dir, name);
        fd = mkstemp(tmp_path);
        if (fd >= 0) {
            close(fd);
            if (!compile_runtime(c, cc, src, tmp_path)) {
                unlink(tmp_path);
                return NULL;
            }
            if (nonempty_file(final_path)) {
                /* Lost the race: someone published first. Same key, same bytes. */
                unlink(tmp_path);
                return final_path;
            }
            if (rename(tmp_path, final_path) == 0) return final_path;
            unlink(tmp_path);
            if (nonempty_file(final_path)) return final_path;
        }
        /* The cache looked writable but is not usable: fall back below. */
    }

    if (!tmp_dir) return NULL;
    {
        const char *obj = path_join(&c->arena, tmp_dir, "rt/arnold_rt.o");
        diag_report(&c->diag, DIAG_W0638, span_none(),
                    "no writable runtime cache directory; building the runtime in the temp dir");
        /* Promoted by -Werror: fail now, before any cc runs or artifact exists. */
        if (diag_has_errors(&c->diag)) return NULL;
        if (nonempty_file(obj)) return obj;
        src = materialize_sources(c, tmp_dir);
        if (!src || !compile_runtime(c, cc, src, obj)) return NULL;
        return obj;
    }
}
