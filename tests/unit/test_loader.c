/* test_loader.c - unit tests for src/driver/loader.c (driver/loader.h, §4.9,
 * decision (b)): search order (importing file's directory, -I, then
 * $ARNOLDC_PATH, then std), include-once through different spellings,
 * '..' and symlinks, directories named like modules, unreadable files,
 * missing modules (E0600 listing every searched location), cycles and
 * self-imports, a 10,000-module chain (no recursion), deterministic load
 * order and injective mangle paths, display paths, and the embedded std /
 * ARNOLDC_STD. Only the loader, the parser and comptime run (no sema).
 * Everything happens in a private temp directory. */
#if !defined(_POSIX_C_SOURCE) || _POSIX_C_SOURCE < 200809L
#undef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#if !defined(_XOPEN_SOURCE) || _XOPEN_SOURCE < 700
#undef _XOPEN_SOURCE
#define _XOPEN_SOURCE 700 /* realpath on glibc */
#endif
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE /* mkdtemp */
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "compiler.h"
#include "driver/loader.h"
#include "util/path.h"
#include "util/vec.h"

typedef struct TestState {
    int checks;
    int failures;
} TestState;

#define CHECK(ts, cond)                                                              \
    do {                                                                             \
        (ts)->checks++;                                                              \
        if (!(cond)) {                                                               \
            (ts)->failures++;                                                        \
            fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
        }                                                                            \
    } while (0)

#define CHECK_STR(ts, got, want)                                                                         \
    do {                                                                                                 \
        const char *g_ = (got), *w_ = (want);                                                            \
        (ts)->checks++;                                                                                  \
        if (!g_ || strcmp(g_, w_) != 0) {                                                                \
            (ts)->failures++;                                                                            \
            fprintf(stderr, "%s:%d: CHECK_STR failed: got \"%s\", want \"%s\"\n", __FILE__, __LINE__, \
                    g_ ? g_ : "(null)", w_);                                                             \
        }                                                                                                \
    } while (0)

static const char *g_dir; /* the private test directory (set once in main) */

static void put(const char *rel, const char *text) {
    char path[4096];
    FILE *f;
    snprintf(path, sizeof path, "%s/%s", g_dir, rel);
    {
        /* mkdir -p of the parent */
        char *slash = strrchr(path, '/');
        if (slash) {
            char *p;
            *slash = '\0';
            for (p = path + strlen(g_dir) + 1; *p; p++)
                if (*p == '/') {
                    *p = '\0';
                    mkdir(path, 0755);
                    *p = '/';
                }
            mkdir(path, 0755);
            *slash = '/';
        }
    }
    f = fopen(path, "wb");
    if (!f) {
        perror(path);
        return;
    }
    fputs(text, f);
    fclose(f);
}

static const char *in_dir(Arena *a, const char *rel) { return arena_printf(a, "%s/%s", g_dir, rel); }

static void new_compiler(Compiler *c, const char **incs, size_t ninc) {
    Options o;
    options_init(&o);
    o.plain = true;
    o.color = COLOR_NEVER;
    o.error_limit = 0;
    o.include_dirs = incs;
    o.ninclude_dirs = ninc;
    compiler_init(c, &o);
}

static size_t count_code(const Compiler *c, DiagCode code) {
    size_t i, n = 0;
    for (i = 0; i < vec_len(c->diag.diags); i++)
        if (c->diag.diags[i]->code == code) n++;
    return n;
}

static const Diagnostic *first_code(const Compiler *c, DiagCode code) {
    size_t i;
    for (i = 0; i < vec_len(c->diag.diags); i++)
        if (c->diag.diags[i]->code == code) return c->diag.diags[i];
    return NULL;
}

static bool note_has(const Diagnostic *d, const char *what) {
    size_t i;
    for (i = 0; d && i < vec_len(d->notes); i++)
        if (d->notes[i].msg && strstr(d->notes[i].msg, what)) return true;
    return false;
}

static AstModule *find_module(AstProgram *p, const char *mangle) {
    size_t i;
    for (i = 0; p && i < vec_len(p->modules); i++)
        if (p->modules[i]->mangle_path && strcmp(p->modules[i]->mangle_path, mangle) == 0) return p->modules[i];
    return NULL;
}

#define MAIN_SRC "IT'S SHOWTIME\nYOU HAVE BEEN TERMINATED\n"

static void test_search_order(TestState *ts) {
    Compiler c;
    const char *incs[2];
    AstProgram *p;
    AstModule *m;
    /* relative beats -I beats $ARNOLDC_PATH */
    put("so/main.arnoldc", "COME WITH ME IF YOU WANT TO LIVE \"rel\"\nCOME WITH ME IF YOU WANT TO LIVE \"inc\"\n"
                           "COME WITH ME IF YOU WANT TO LIVE \"env\"\n" MAIN_SRC);
    put("so/rel.arnoldc", "LISTEN TO ME VERY CAREFULLY from_rel()\nHASTA LA VISTA, BABY\n");
    put("so/i1/rel.arnoldc", "LISTEN TO ME VERY CAREFULLY from_i1_rel()\nHASTA LA VISTA, BABY\n");
    put("so/i1/inc.arnoldc", "LISTEN TO ME VERY CAREFULLY from_i1()\nHASTA LA VISTA, BABY\n");
    put("so/i2/inc.arnoldc", "LISTEN TO ME VERY CAREFULLY from_i2()\nHASTA LA VISTA, BABY\n");
    put("so/i2/env.arnoldc", "LISTEN TO ME VERY CAREFULLY from_i2_env()\nHASTA LA VISTA, BABY\n");
    put("so/e1/env.arnoldc", "LISTEN TO ME VERY CAREFULLY from_e1()\nHASTA LA VISTA, BABY\n");
    put("so/e1/only_env.arnoldc", "LISTEN TO ME VERY CAREFULLY only_env()\nHASTA LA VISTA, BABY\n");
    {
        Arena a;
        arena_init(&a, 0);
        incs[0] = in_dir(&a, "so/i1");
        incs[1] = in_dir(&a, "so/i2");
        setenv("ARNOLDC_PATH", in_dir(&a, "so/e1"), 1);
        new_compiler(&c, incs, 2);
        p = loader_load_program(&c, in_dir(&c.arena, "so/main.arnoldc"));
        CHECK(ts, p && vec_len(p->modules) == 4 && count_code(&c, DIAG_E0600) == 0);
        m = find_module(p, "rel");
        CHECK(ts, m && m->decls && strcmp(m->decls[0]->func.name.name, "from_rel") == 0);
        m = find_module(p, "inc");
        CHECK(ts, m && m->decls && strcmp(m->decls[0]->func.name.name, "from_i1") == 0);
        m = find_module(p, "env");
        CHECK(ts, m && m->decls && strcmp(m->decls[0]->func.name.name, "from_i2_env") == 0); /* -I before env */
        CHECK(ts, p && p->modules[0]->is_root && p->modules[1]->imported_from == p->modules[0]->imports[0]);
        CHECK(ts, p && p->modules[0]->imports[0]->import_.target == p->modules[1]);
        compiler_free(&c);
        /* without the -I dirs, $ARNOLDC_PATH is searched (empty entries skipped) */
        setenv("ARNOLDC_PATH", arena_printf(&a, "::%s:", in_dir(&a, "so/e1")), 1);
        put("so/main2.arnoldc", "COME WITH ME IF YOU WANT TO LIVE \"only_env\"\n" MAIN_SRC);
        new_compiler(&c, NULL, 0);
        p = loader_load_program(&c, in_dir(&c.arena, "so/main2.arnoldc"));
        CHECK(ts, p && vec_len(p->modules) == 2 && !diag_has_errors(&c.diag));
        compiler_free(&c);
        unsetenv("ARNOLDC_PATH");
        arena_free(&a);
    }
}

static void test_include_once(TestState *ts) {
    Compiler c;
    AstProgram *p;
    char target[4096], link[4096];
    put("once/main.arnoldc", "COME WITH ME IF YOU WANT TO LIVE \"lib/u\"\n"
                             "COME WITH ME IF YOU WANT TO LIVE \"lib/../lib/u.arnoldc\" AS u2\n"
                             "COME WITH ME IF YOU WANT TO LIVE \"./lib//u\" AS u3\n"
                             "COME WITH ME IF YOU WANT TO LIVE \"ln/u\" AS u4\n"
                             "COME WITH ME IF YOU WANT TO LIVE \"main\" AS self\n" MAIN_SRC);
    put("once/lib/u.arnoldc", "COME WITH ME IF YOU WANT TO LIVE \"../main\"\nLISTEN TO ME VERY CAREFULLY f()\nHASTA LA VISTA, BABY\n");
    snprintf(target, sizeof target, "%s/once/lib", g_dir);
    snprintf(link, sizeof link, "%s/once/ln", g_dir);
    CHECK(ts, symlink(target, link) == 0);
    new_compiler(&c, NULL, 0);
    p = loader_load_program(&c, in_dir(&c.arena, "once/main.arnoldc"));
    /* five spellings (one through a symlink, one the root itself), two modules */
    CHECK(ts, p && vec_len(p->modules) == 2 && !diag_has_errors(&c.diag));
    if (p && vec_len(p->modules) == 2) {
        size_t i;
        for (i = 0; i < 4; i++) CHECK(ts, p->modules[0]->imports[i]->import_.target == p->modules[1]);
        CHECK(ts, p->modules[0]->imports[4]->import_.target == p->modules[0]); /* self-import */
        CHECK(ts, p->modules[1]->imports[0]->import_.target == p->modules[0]); /* cycle */
        CHECK_STR(ts, p->modules[1]->mangle_path, "lib/u");
        CHECK_STR(ts, p->modules[0]->mangle_path, "main");
        /* display path: normalised relative to the root as given */
        CHECK(ts, strstr(p->modules[1]->src->path, "once/lib/u.arnoldc") != NULL);
        CHECK(ts, strstr(p->modules[1]->src->path, "..") == NULL);
    }
    compiler_free(&c);
}

static void test_errors(TestState *ts) {
    Compiler c;
    AstProgram *p;
    const Diagnostic *d;
    bool locked_readable;
    put("err/main.arnoldc", "COME WITH ME IF YOU WANT TO LIVE \"missing/mod\"\n"
                            "COME WITH ME IF YOU WANT TO LIVE \"adir\"\n"
                            "COME WITH ME IF YOU WANT TO LIVE \"locked\"\n"
                            "COME WITH ME IF YOU WANT TO LIVE \"\"\n"
                            "COME WITH ME IF YOU WANT TO LIVE \"ok\"\n" MAIN_SRC);
    put("err/adir.arnoldc/keep", "x");
    put("err/locked.arnoldc", "LISTEN TO ME VERY CAREFULLY f()\nHASTA LA VISTA, BABY\n");
    put("err/ok.arnoldc", "LISTEN TO ME VERY CAREFULLY g()\nHASTA LA VISTA, BABY\n");
    {
        char lp[4096];
        FILE *probe;
        snprintf(lp, sizeof lp, "%s/err/locked.arnoldc", g_dir);
        chmod(lp, 0);
        /* Whether a mode-0 file is unreadable depends on the environment,
         * not only on the uid: root can read it, and so can anyone on some
         * shared file systems (a docker virtiofs bind mount of TMPDIR). Probe
         * it instead of guessing; E0601 is expected only when it is locked. */
        probe = fopen(lp, "rb");
        locked_readable = probe != NULL;
        if (probe) fclose(probe);
    }
    new_compiler(&c, NULL, 0);
    p = loader_load_program(&c, in_dir(&c.arena, "err/main.arnoldc"));
    CHECK(ts, p != NULL);
    CHECK(ts, count_code(&c, DIAG_E0600) == 3);
    CHECK(ts, count_code(&c, DIAG_E0601) == (locked_readable ? 0 : 1));
    d = first_code(&c, DIAG_E0600);
    CHECK(ts, d && strstr(d->msg, "missing/mod") && note_has(d, "searched, in order") && note_has(d, "missing/mod.arnoldc"));
    CHECK(ts, p && find_module(p, "ok") != NULL); /* loading goes on after errors */
    compiler_free(&c);
    /* the root itself missing: NULL + E0630 */
    new_compiler(&c, NULL, 0);
    CHECK(ts, loader_load_program(&c, in_dir(&c.arena, "err/nope.arnoldc")) == NULL);
    CHECK(ts, count_code(&c, DIAG_E0630) == 1);
    compiler_free(&c);
}

static void test_long_chain(TestState *ts) {
    enum { N = 10000 };
    Compiler c;
    AstProgram *p;
    char rel[64], text[256];
    int i;
    for (i = 0; i < N; i++) {
        snprintf(rel, sizeof rel, "chain/m%d.arnoldc", i);
        /* each imports the next; the last imports the first (a cycle) */
        snprintf(text, sizeof text, "COME WITH ME IF YOU WANT TO LIVE \"m%d\"\nLISTEN TO ME VERY CAREFULLY f%d()\nHASTA LA VISTA, BABY\n",
                 (i + 1) % N, i);
        put(rel, text);
    }
    put("chain/root.arnoldc", "COME WITH ME IF YOU WANT TO LIVE \"m0\"\n" MAIN_SRC);
    new_compiler(&c, NULL, 0);
    p = loader_load_program(&c, in_dir(&c.arena, "chain/root.arnoldc"));
    CHECK(ts, p && vec_len(p->modules) == N + 1 && !diag_has_errors(&c.diag));
    CHECK(ts, p && vec_len(p->funcs) == N + 1);
    if (p && vec_len(p->modules) == N + 1) {
        CHECK_STR(ts, p->modules[1]->mangle_path, "m0");
        CHECK_STR(ts, p->modules[N]->mangle_path, "m9999");
        CHECK(ts, p->modules[N]->imports[0]->import_.target == p->modules[1]);
    }
    compiler_free(&c);
}

static void test_collisions_and_std(TestState *ts) {
    Compiler c;
    AstProgram *p;
    put("col/main.arnoldc", "COME WITH ME IF YOU WANT TO LIVE \"a/util\"\nCOME WITH ME IF YOU WANT TO LIVE \"b/x\"\n"
                            "COME WITH ME IF YOU WANT TO LIVE \"std/libc/stdio\"\n" MAIN_SRC);
    put("col/a/util.arnoldc", "COME WITH ME IF YOU WANT TO LIVE \"util2\"\n");
    put("col/a/util2.arnoldc", "COME WITH ME IF YOU WANT TO LIVE \"../main\" AS m\nCOME WITH ME IF YOU WANT TO LIVE \"helper\"\n");
    put("col/a/helper.arnoldc", "LISTEN TO ME VERY CAREFULLY ha()\nHASTA LA VISTA, BABY\n");
    put("col/b/helper.arnoldc", "LISTEN TO ME VERY CAREFULLY hb()\nHASTA LA VISTA, BABY\n");
    put("col/b/x.arnoldc", "COME WITH ME IF YOU WANT TO LIVE \"../main.arnoldc\" AS m\nCOME WITH ME IF YOU WANT TO LIVE \"util\"\n");
    put("col/b/util.arnoldc", "COME WITH ME IF YOU WANT TO LIVE \"../a/util2\"\nCOME WITH ME IF YOU WANT TO LIVE \"helper\"\n");
    new_compiler(&c, NULL, 0);
    p = loader_load_program(&c, in_dir(&c.arena, "col/main.arnoldc"));
    CHECK(ts, p && !diag_has_errors(&c.diag));
    if (p) {
        size_t i, j;
        /* every mangle path distinct; load order is deterministic */
        for (i = 0; i < vec_len(p->modules); i++)
            for (j = i + 1; j < vec_len(p->modules); j++)
                CHECK(ts, strcmp(p->modules[i]->mangle_path, p->modules[j]->mangle_path) != 0);
        CHECK(ts, find_module(p, "std/libc/stdio") && find_module(p, "std/libc/stdio")->is_std);
        CHECK(ts, find_module(p, "std/libc/stdio") &&
                      strcmp(find_module(p, "std/libc/stdio")->src->path, "std/libc/stdio.arnoldc") == 0);
        /* a/helper and b/helper are both spelled "helper": the later one
         * in load order gets "helper/." */
        CHECK(ts, find_module(p, "helper") && find_module(p, "helper/."));
        CHECK(ts, find_module(p, "helper") && find_module(p, "helper/.") &&
                      find_module(p, "helper")->index < find_module(p, "helper/.")->index);
        CHECK(ts, find_module(p, "util") && !find_module(p, "util")->is_std);
    }
    compiler_free(&c);
    /* ARNOLDC_STD overrides the embedded std; identity stays virtual */
    put("mystd/libc/stdio.arnoldc", "LISTEN TO ME VERY CAREFULLY overridden()\nHASTA LA VISTA, BABY\n");
    {
        Arena a;
        arena_init(&a, 0);
        setenv("ARNOLDC_STD", in_dir(&a, "mystd"), 1);
        new_compiler(&c, NULL, 0);
        p = loader_load_program(&c, in_dir(&c.arena, "col/main.arnoldc"));
        CHECK(ts, p && find_module(p, "std/libc/stdio") && find_module(p, "std/libc/stdio")->decls &&
                      strcmp(find_module(p, "std/libc/stdio")->decls[0]->func.name.name, "overridden") == 0);
        CHECK(ts, p && find_module(p, "std/libc/stdio") && strcmp(find_module(p, "std/libc/stdio")->canon_path,
                                                                 "std/libc/stdio.arnoldc") == 0);
        compiler_free(&c);
        unsetenv("ARNOLDC_STD");
        arena_free(&a);
    }
}

/* The embedded std/libc/math names its parameters as C does: atan2(y, x)
 * (the names show up in diagnostics, so swapped ones invite swapped
 * arguments; the prototypes themselves are `make test-headers`'). */
static void test_std_param_names(TestState *ts) {
    static const char *const want[][3] = {
        {"atan2", "y", "x"}, {"atan2f", "y", "x"}, {"pow", "x", "y"}, {"fmod", "x", "y"}, {"hypot", "x", "y"},
    };
    Compiler c;
    AstProgram *p;
    size_t w;
    put("stdnames/main.arnoldc", "COME WITH ME IF YOU WANT TO LIVE \"std/libc/math\"\n" MAIN_SRC);
    new_compiler(&c, NULL, 0);
    p = loader_load_program(&c, in_dir(&c.arena, "stdnames/main.arnoldc"));
    CHECK(ts, p && !diag_has_errors(&c.diag) && find_module(p, "std/libc/math"));
    for (w = 0; p && find_module(p, "std/libc/math") && w < sizeof want / sizeof want[0]; w++) {
        AstModule *m = find_module(p, "std/libc/math");
        const Decl *d = NULL;
        size_t i;
        for (i = 0; i < vec_len(m->externs); i++)
            if (m->externs[i]->kind == DECL_EXTERN_FUNC && strcmp(m->externs[i]->func.name.name, want[w][0]) == 0)
                d = m->externs[i];
        CHECK(ts, d && vec_len(d->func.params) == 2);
        if (d && vec_len(d->func.params) == 2) {
            CHECK_STR(ts, d->func.params[0].name.name, want[w][1]);
            CHECK_STR(ts, d->func.params[1].name.name, want[w][2]);
        }
    }
    compiler_free(&c);
}

static void test_natural_paths(TestState *ts) {
    Compiler c;
    new_compiler(&c, NULL, 0);
    CHECK_STR(ts, loader_natural_mangle_path(&c, NULL, true, "dir/hello.arnoldc"), "hello");
    CHECK_STR(ts, loader_natural_mangle_path(&c, NULL, true, "dir/.arnoldc"), ".arnoldc"); /* as program_stem */
    CHECK_STR(ts, loader_natural_mangle_path(&c, NULL, true, "dir/"), "prog");
    CHECK_STR(ts, loader_natural_mangle_path(&c, NULL, true, "x/.."), "prog");
    CHECK_STR(ts, loader_natural_mangle_path(&c, "./net//proto.arnoldc", false, NULL), "net/proto");
    CHECK_STR(ts, loader_natural_mangle_path(&c, "/abs/x", false, NULL), "abs/x");
    CHECK_STR(ts, loader_natural_mangle_path(&c, "../shared/util", false, NULL), "../shared/util");
    CHECK_STR(ts, loader_natural_mangle_path(&c, "std/libc/stdio.arnoldc", false, NULL), "std/libc/stdio");
    compiler_free(&c);
}

int main(void) {
    TestState ts = {0, 0};
    const char *tmpdir = getenv("TMPDIR");
    char path[1024], cmd[1200];
    char *real;
    snprintf(path, sizeof path, "%s/arnoldc-test-loader-XXXXXX", tmpdir && tmpdir[0] ? tmpdir : "/tmp");
    if (!mkdtemp(path)) {
        perror("mkdtemp");
        return 1;
    }
    real = realpath(path, NULL);
    g_dir = real ? real : path;
    unsetenv("ARNOLDC_PATH");
    unsetenv("ARNOLDC_STD");
    test_natural_paths(&ts);
    test_search_order(&ts);
    test_include_once(&ts);
    test_errors(&ts);
    test_long_chain(&ts);
    test_collisions_and_std(&ts);
    test_std_param_names(&ts);
    snprintf(cmd, sizeof cmd, "chmod -R u+rwx '%s' && rm -rf '%s'", g_dir, g_dir);
    if (ts.failures == 0 && system(cmd) != 0) fprintf(stderr, "warning: could not remove %s\n", g_dir);
    if (ts.failures) fprintf(stderr, "test_loader: test files kept in %s\n", g_dir);
    printf("test_loader: %d checks, %d failures\n", ts.checks, ts.failures);
    free(real);
    return ts.failures ? 1 : 0;
}
