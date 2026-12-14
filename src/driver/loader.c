/* loader.c - the module loader (driver/loader.h has the rules; §3.1, §4.9,
 * decision (b)).
 *
 * Load order is a FIFO over AstProgram.modules: the root first, then for
 * each module in order its active imports in source order. A module is
 * parsed and comptime_apply'd the moment its identity is first seen, so the
 * whole traversal is one loop with no recursion (10^4-module chains and
 * cycles cost one pass). Identities are interned strings in a Map, so a
 * module reached through different spellings, symlinks or `..` is loaded
 * exactly once; every output depends only on the load order, never on hash
 * order.
 */
#if !defined(_POSIX_C_SOURCE) || _POSIX_C_SOURCE < 200809L
#  undef _POSIX_C_SOURCE
#  define _POSIX_C_SOURCE 200809L
#endif

#include "driver/loader.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include "compiler.h"
#include "driver/rtcache.h"
#include "emit/mangle.h"
#include "front/parse.h"
#include "sema/comptime.h"
#include "util/map.h"
#include "util/path.h"
#include "util/vec.h"

#define MODULE_EXT ".arnoldc"
#define STD_PREFIX "std/"

typedef struct Loader {
    Compiler *c;
    AstProgram *prog;
    Map by_id;            /* interned identity -> AstModule* */
    const char **natural; /* vec parallel to prog->modules: natural mangle paths */
    const char *std_dir;  /* $ARNOLDC_STD or NULL (embedded) */
    const char *cwd;      /* getcwd once (NULL if unknown): relative paths are
                             made absolute before realpath, whose own getcwd
                             reads the directory on macOS (10^4 modules in one
                             directory made that quadratic) */
} Loader;

/* One resolved candidate. */
typedef struct Hit {
    const char *identity; /* realpath, or the virtual "std/..." path */
    const char *load;     /* the path to read (NULL: embedded) */
    const char *display;  /* SourceFile.path */
    const EmbeddedFile *embedded;
    bool is_std;
} Hit;

/* The outcome of trying one candidate. */
typedef enum Try { TRY_MISSING, TRY_DIR, TRY_FOUND, TRY_UNREADABLE } Try;

static bool ends_with(const char *s, const char *suf) {
    size_t n = strlen(s), m = strlen(suf);
    return n >= m && memcmp(s + n - m, suf, m) == 0;
}

static bool starts_with(const char *s, const char *pre) { return strncmp(s, pre, strlen(pre)) == 0; }

/* `dir/f` normalised for display when that names the same file (a '..'
 * through a symlink keeps the joined spelling). */
static const char *display_join(Compiler *c, const char *dir, const char *f) {
    char *joined = path_join(&c->arena, dir, f);
    char *norm = path_normalize(&c->arena, joined);
    if (strcmp(norm, joined) == 0) return joined;
    if (path_same_file(norm, joined)) return norm;
    return joined;
}

/* Try a file candidate. TRY_UNREADABLE sets *why (a static phrase or
 * strerror text). */
static Try try_file(Loader *ld, const char *path, Hit *hit, const char **why) {
    int err = 0;
    PathKind k = path_kind(path, &err);
    if (k == PATH_KIND_NONE) {
        if (err == ENOENT || err == ENOTDIR || err == ENAMETOOLONG || err == ELOOP) return TRY_MISSING;
        *why = strerror(err);
        return TRY_UNREADABLE;
    }
    if (k == PATH_KIND_DIR) return TRY_DIR;
    if (k == PATH_KIND_OTHER) {
        *why = "not a regular file";
        return TRY_UNREADABLE;
    }
    if (access(path, R_OK) != 0) {
        *why = strerror(errno);
        return TRY_UNREADABLE;
    }
    hit->identity = path_realpath(&ld->c->arena, ld->cwd && !path_is_absolute(path)
                                                     ? path_join(&ld->c->scratch, ld->cwd, path)
                                                     : path);
    if (!hit->identity) {
        *why = strerror(errno);
        return TRY_UNREADABLE;
    }
    hit->load = path;
    hit->embedded = NULL;
    hit->is_std = false;
    return TRY_FOUND;
}

/* Try the std module `vpath` ("std/libc/stdio.arnoldc", normalised). */
static Try try_std(Loader *ld, const char *vpath, Hit *hit, const char **why, const char **tried) {
    Compiler *c = ld->c;
    if (ld->std_dir) {
        const char *file = path_join(&c->arena, ld->std_dir, vpath + strlen(STD_PREFIX));
        Try t = try_file(ld, file, hit, why);
        *tried = file;
        if (t != TRY_FOUND) return t;
        hit->load = file;
    } else {
        const EmbeddedFile *ef = embedded_find(arena_printf(&c->scratch, "lib/%s", vpath));
        *tried = arena_printf(&c->arena, "<embedded> %s", vpath);
        if (!ef) return TRY_MISSING;
        hit->load = NULL;
        hit->embedded = ef;
    }
    hit->identity = vpath;
    hit->display = vpath;
    hit->is_std = true;
    return TRY_FOUND;
}

/* `std/...` path normalised, or NULL when it escapes std/ ("std/../x"). */
static const char *std_virtual(Compiler *c, const char *p) {
    char *n = path_normalize(&c->arena, p);
    return starts_with(n, STD_PREFIX) && n[strlen(STD_PREFIX)] ? n : NULL;
}

/* A standard-library module planned for M7 (§3.2 lib/std: io str mem math
 * os fs vec map arena), as a normalised "std/...arnoldc" path. */
static bool is_m7_std(const char *vpath) {
    static const char *const m7[] = {"io", "str", "mem", "math", "os", "fs", "vec", "map", "arena"};
    size_t i, n;
    const char *name = vpath + strlen(STD_PREFIX);
    n = strlen(name);
    if (n > strlen(MODULE_EXT) && strcmp(name + n - strlen(MODULE_EXT), MODULE_EXT) == 0) n -= strlen(MODULE_EXT);
    for (i = 0; i < sizeof m7 / sizeof m7[0]; i++)
        if (strlen(m7[i]) == n && strncmp(name, m7[i], n) == 0) return true;
    return false;
}

static void note_tried(Compiler *c, StrBuf *sb, const char *what) {
    if (sb->len) strbuf_puts(sb, ", ");
    strbuf_printf(sb, "`%s`", what);
    (void)c;
}

/* Resolve the import `imp` of module m (driver/loader.h RESOLUTION). True
 * with *hit filled; false after reporting E0600 / E0601. */
static bool resolve(Loader *ld, const AstModule *m, const ImportDecl *imp, Hit *hit) {
    Compiler *c = ld->c;
    const char *p = imp->path ? imp->path : "";
    size_t plen = imp->path ? intern_len(imp->path) : 0;
    const char *f, *why = NULL, *env, *bad_path = NULL;
    StrBuf tried;
    Diagnostic *d;
    Try t;
    size_t i;
    memset(hit, 0, sizeof *hit);
    strbuf_init(&tried, &c->scratch);
    if (plen == 0 || strlen(p) != plen) {
        d = diag_report(&c->diag, DIAG_E0600, imp->path_span, plen == 0 ? "module path is empty" : "module path contains a NUL byte");
        diag_primary_label(&c->diag, d, "not a module path");
        diag_help(&c->diag, d, "name the module's file, e.g. COME WITH ME IF YOU WANT TO LIVE \"net/proto\"");
        return false;
    }
    f = ends_with(p, MODULE_EXT) ? p : arena_printf(&c->arena, "%s%s", p, MODULE_EXT);

#define TRY_RESULT(tried_path)                                                                                         \
    do {                                                                                                               \
        if (t == TRY_FOUND) return true;                                                                               \
        if (t == TRY_UNREADABLE) {                                                                                     \
            bad_path = (tried_path);                                                                                   \
            goto unreadable;                                                                                           \
        }                                                                                                              \
        note_tried(c, &tried, t == TRY_DIR ? arena_printf(&c->scratch, "%s (a directory)", (tried_path)) : (tried_path)); \
    } while (0)

    /* M6 review: `std/...` names the standard library and nothing else - the
     * embedded copy or $ARNOLDC_STD - never a file that happens to sit at
     * DIR/std/... next to the importer or under -I / $ARNOLDC_PATH (that
     * copy would not be std: no ar_ exemption, E0623 in std/libc/stdio) */
    if (!path_is_absolute(f) && starts_with(f, STD_PREFIX) && std_virtual(c, f)) {
        const char *tp = NULL;
        t = try_std(ld, std_virtual(c, f), hit, &why, &tp);
        TRY_RESULT(tp);
        goto not_found;
    }
    /* a. relative to the importing module's directory (an absolute path:
     * as is, and only here) */
    if (path_is_absolute(f)) {
        const char *disp = path_normalize(&c->arena, f);
        hit->display = disp;
        t = try_file(ld, f, hit, &why);
        hit->display = disp;
        TRY_RESULT(f);
    } else if (m->is_std) {
        const char *vdir = path_dirname(&c->arena, m->canon_path ? m->canon_path : STD_PREFIX "x");
        const char *v = std_virtual(c, path_join(&c->arena, vdir, f));
        if (v) {
            const char *tp = NULL;
            t = try_std(ld, v, hit, &why, &tp);
            TRY_RESULT(tp);
        }
    } else {
        const char *dir = path_dirname(&c->arena, m->src && m->src->path ? m->src->path : ".");
        const char *cand = path_join(&c->arena, dir, f);
        t = try_file(ld, cand, hit, &why);
        if (t == TRY_FOUND) hit->display = display_join(c, dir, f);
        TRY_RESULT(cand);
    }
    if (!path_is_absolute(f)) {
        /* b. -I directories, in order */
        for (i = 0; i < c->opts.ninclude_dirs; i++) {
            const char *dir = c->opts.include_dirs[i];
            const char *cand = path_join(&c->arena, dir, f);
            t = try_file(ld, cand, hit, &why);
            if (t == TRY_FOUND) hit->display = display_join(c, dir, f);
            TRY_RESULT(cand);
        }
        /* c. $ARNOLDC_PATH entries, in order (empty entries skipped) */
        env = getenv("ARNOLDC_PATH");
        while (env && *env) {
            const char *colon = strchr(env, ':');
            size_t n = colon ? (size_t)(colon - env) : strlen(env);
            if (n) {
                const char *dir = arena_strndup(&c->arena, env, n);
                const char *cand = path_join(&c->arena, dir, f);
                t = try_file(ld, cand, hit, &why);
                if (t == TRY_FOUND) hit->display = display_join(c, dir, f);
                TRY_RESULT(cand);
            }
            if (!colon) break;
            env = colon + 1;
        }
        /* d. the std module */
        if (starts_with(f, STD_PREFIX)) {
            const char *v = std_virtual(c, f);
            if (v) {
                const char *tp = NULL;
                t = try_std(ld, v, hit, &why, &tp);
                TRY_RESULT(tp);
            }
        }
    }
#undef TRY_RESULT
not_found:
    if (starts_with(f, STD_PREFIX) && std_virtual(c, f) && is_m7_std(std_virtual(c, f))) {
        /* the planned standard library (§8 M7): not a typo, not yet there */
        d = diag_report(&c->diag, DIAG_E0199, imp->path_span, "module `%s` is not supported yet (milestone M7)", p);
        diag_primary_label(&c->diag, d, "the standard library beyond std/libc arrives in M7");
        diag_note(&c->diag, d, span_none(), "M6 ships std/libc/stdio, std/libc/stdlib, std/libc/string, "
                                            "std/libc/math and std/libc/errno");
        diag_help(&c->diag, d, "use the C library through std/libc for now, e.g. COME WITH ME IF YOU WANT TO LIVE "
                               "\"std/libc/stdio\"");
        return false;
    }
    d = diag_report(&c->diag, DIAG_E0600, imp->path_span, "module `%s` not found", p);
    diag_primary_label(&c->diag, d, "no such module");
    diag_note(&c->diag, d, span_none(), "searched, in order: %s", tried.len ? strbuf_cstr(&tried) : "nothing");
    if (!starts_with(f, STD_PREFIX))
        diag_help(&c->diag, d, "paths are relative to the importing file; add a search directory with -I DIR or $ARNOLDC_PATH");
    return false;

unreadable:
    d = diag_report(&c->diag, DIAG_E0601, imp->path_span, "cannot read module `%s`: %s", p, why ? why : "unknown error");
    diag_primary_label(&c->diag, d, "found here, but unreadable");
    diag_note(&c->diag, d, span_none(), "the file: `%s`", bad_path ? bad_path : f);
    return false;
}

/* Read a source file through the scratch arena (sized by fstat, grown for
 * files that change or lie about their size) and add it to the source map:
 * source_load's 64 KiB first buffer per file would cost 640 MiB of arena
 * for a 10^4-module program. NULL with *err set on failure. */
static SourceFile *read_source(Compiler *c, const char *path, int *err) {
    FILE *fp;
    struct stat st;
    ArenaMark mark;
    char *buf;
    size_t len = 0, cap;
    SourceFile *f;
    *err = 0;
    if (stat(path, &st) == 0 && S_ISDIR(st.st_mode)) {
        *err = EISDIR;
        return NULL;
    }
    fp = fopen(path, "rb");
    if (!fp) {
        *err = errno ? errno : ENOENT;
        return NULL;
    }
    if (fstat(fileno(fp), &st) != 0 || !S_ISREG(st.st_mode)) {
        fclose(fp);
        return source_load(&c->sources, path, err); /* pipes etc.: the general reader */
    }
    if ((uint64_t)st.st_size >= (uint64_t)UINT32_MAX - 1) {
        fclose(fp);
        *err = EFBIG;
        return NULL;
    }
    mark = arena_mark(&c->scratch);
    cap = (size_t)st.st_size + 1;
    buf = (char *)arena_alloc(&c->scratch, cap);
    for (;;) {
        size_t n = fread(buf + len, 1, cap - len, fp);
        len += n;
        if (len < cap) {
            if (n == 0 || feof(fp)) break;
            continue;
        }
        if (cap >= (size_t)UINT32_MAX / 2) {
            fclose(fp);
            arena_reset_to(&c->scratch, mark);
            *err = EFBIG;
            return NULL;
        }
        buf = (char *)arena_realloc(&c->scratch, buf, cap, cap * 2);
        cap *= 2;
    }
    if (ferror(fp)) {
        *err = errno ? errno : EIO;
        fclose(fp);
        arena_reset_to(&c->scratch, mark);
        return NULL;
    }
    fclose(fp);
    f = source_add(&c->sources, path, buf, len);
    arena_reset_to(&c->scratch, mark);
    return f;
}

/* Read and parse a resolved module, comptime-apply it and append it. NULL
 * after E0601. */
static AstModule *load_module(Loader *ld, const Hit *hit, Decl *from) {
    Compiler *c = ld->c;
    SourceFile *src;
    AstModule *m;
    int err = 0;
    if (hit->embedded) {
        src = source_add(&c->sources, hit->display, hit->embedded->data, hit->embedded->len);
    } else {
        src = read_source(c, hit->load, &err);
        if (!src) {
            Diagnostic *d = diag_report(&c->diag, DIAG_E0601, from ? from->import_.path_span : span_none(),
                                        "cannot read module `%s`: %s", hit->display ? hit->display : hit->load,
                                        strerror(err ? err : EIO));
            diag_primary_label(&c->diag, d, "imported here");
            return NULL;
        }
        if (hit->display) src->path = hit->display;
    }
    m = parse_imported_module(c, src);
    m->canon_path = hit->identity;
    m->is_std = hit->is_std;
    m->is_root = false;
    m->imported_from = from;
    m->index = (uint32_t)vec_len(ld->prog->modules);
    vec_push(&c->arena, ld->prog->modules, m);
    map_put(&ld->by_id, compiler_intern(c, hit->identity, strlen(hit->identity)), m);
    (void)comptime_apply(c, m, compiler_build_config(c));
    return m;
}

const char *loader_natural_mangle_path(Compiler *c, const char *import_spelling, bool is_root, const char *root_path) {
    char *n;
    if (is_root) {
        const char *base = path_basename(root_path ? root_path : "");
        char *stem = path_has_extension(base, MODULE_EXT) ? path_strip_extension(&c->arena, base)
                                                          : arena_strdup(&c->arena, base);
        if (!*stem || strcmp(stem, ".") == 0 || strcmp(stem, "..") == 0) return "prog";
        return stem;
    }
    n = path_normalize(&c->arena, import_spelling ? import_spelling : "");
    if (ends_with(n, MODULE_EXT)) n[strlen(n) - strlen(MODULE_EXT)] = '\0';
    while (n[0] == '/') n++;
    if (!*n || strcmp(n, ".") == 0) return "_";
    return n;
}

AstProgram *loader_load_program(Compiler *c, const char *root_path) {
    Loader ld;
    SourceFile *src;
    AstModule *root;
    size_t qi;
    int err = 0;
    const char **paths;
    memset(&ld, 0, sizeof ld);
    ld.c = c;
    ld.prog = ARENA_NEW(&c->arena, AstProgram);
    map_init(&ld.by_id, &c->arena);
    {
        char *cwd = getcwd(NULL, 0); /* POSIX.1-2008 allocating form */
        ld.cwd = cwd ? arena_strdup(&c->arena, cwd) : NULL;
        free(cwd);
    }
    ld.std_dir = getenv("ARNOLDC_STD");
    if (ld.std_dir && !*ld.std_dir) ld.std_dir = NULL;

    src = read_source(c, root_path, &err);
    if (!src) {
        diag_report(&c->diag, DIAG_E0630, span_none(), "cannot read `%s`: %s", root_path, strerror(err));
        return NULL;
    }
    root = parse_module(c, src);
    root->is_root = true;
    root->index = 0;
    root->canon_path = path_realpath(&c->arena, ld.cwd && !path_is_absolute(root_path)
                                                    ? path_join(&c->scratch, ld.cwd, root_path)
                                                    : root_path);
    if (!root->canon_path) root->canon_path = arena_strdup(&c->arena, root_path);
    vec_push(&c->arena, ld.prog->modules, root);
    ld.prog->root = root;
    vec_push(&c->arena, ld.natural, loader_natural_mangle_path(c, NULL, true, root_path));
    map_put(&ld.by_id, compiler_intern(c, root->canon_path, strlen(root->canon_path)), root);
    (void)comptime_apply(c, root, compiler_build_config(c));

    /* FIFO over modules in load order (no recursion) */
    for (qi = 0; qi < vec_len(ld.prog->modules); qi++) {
        AstModule *m = ld.prog->modules[qi];
        size_t k;
        for (k = 0; k < vec_len(m->imports); k++) {
            Decl *d = m->imports[k];
            ImportDecl *imp = &d->import_;
            AstModule *target;
            Hit hit;
            if (diag_should_stop(&c->diag)) goto done;
            if (d->kind != DECL_IMPORT) continue;
            if (!resolve(&ld, m, imp, &hit)) continue;
            target = (AstModule *)map_get(&ld.by_id, compiler_intern(c, hit.identity, strlen(hit.identity)));
            if (!target) {
                size_t before = vec_len(ld.prog->modules);
                target = load_module(&ld, &hit, d);
                if (!target) continue;
                if (vec_len(ld.prog->modules) != before + 1) continue; /* unreachable */
                vec_push(&c->arena, ld.natural,
                         hit.is_std ? loader_natural_mangle_path(c, hit.identity, false, NULL)
                                    : loader_natural_mangle_path(c, imp->path, false, NULL));
            }
            imp->target = target;
        }
    }
done:
    /* injective mangling paths (mangle.h "M6"), then the program index */
    paths = NULL;
    for (qi = 0; qi < vec_len(ld.prog->modules); qi++)
        vec_push(&c->arena, paths, qi < vec_len(ld.natural) ? ld.natural[qi] : "_");
    mangle_disambiguate_module_paths(&c->arena, paths, vec_len(paths));
    for (qi = 0; qi < vec_len(ld.prog->modules); qi++) ld.prog->modules[qi]->mangle_path = paths[qi];
    ast_program_index(&c->arena, ld.prog);
    return ld.prog;
}
