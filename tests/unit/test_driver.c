/* test_driver.c - unit tests for src/driver (cc.c, rtcache.c, driver.c), the
 * embedded runtime (runtime/arnold_rt.c) and tools/embed.c's output.
 *
 * Covers: output-path rules (§2 File extension row), the private temp dir,
 * process spawning and capture, the cc probe and link argv, the runtime cache
 * key (stable and sensitive), the cache directory rules, atomic publish under
 * a parallel cold cache, the internal-compiler-error path (the .c is kept),
 * a hand-written "generated" C program linked against the cached runtime
 * (print, read-int grammar from a pipe, panics exit 1, SIGSEGV handler), and
 * driver_run end to end (`prog` -> `prog.out`, source intact).
 *
 * Everything runs inside a private directory; XDG_CACHE_HOME and TMPDIR are
 * pointed into it so the user's real cache is never touched. Needs a working
 * cc (clang or gcc), like the compiler itself.
 */
#if !defined(_POSIX_C_SOURCE) || _POSIX_C_SOURCE < 200809L
#undef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE /* mkdtemp */
#endif

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include "compiler.h"
#include "driver/cc.h"
#include "driver/driver.h"
#include "driver/rtcache.h"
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

#define CHECK_STR(ts, got, want)                                                              \
    do {                                                                                      \
        const char *g_ = (got), *w_ = (want);                                                 \
        (ts)->checks++;                                                                       \
        if (!g_ || strcmp(g_, w_) != 0) {                                                     \
            (ts)->failures++;                                                                 \
            fprintf(stderr, "%s:%d: CHECK_STR failed\n--- got ---\n%s\n--- want ---\n%s\n---\n", \
                    __FILE__, __LINE__, g_ ? g_ : "(null)", w_);                              \
        }                                                                                     \
    } while (0)

#define HELLO_SRC "IT'S SHOWTIME\nTALK TO THE HAND \"hello world\"\nYOU HAVE BEEN TERMINATED\n"

/* ---- helpers ---------------------------------------------------------------------- */

static void new_compiler(Compiler *c) {
    Options o;
    options_init(&o);
    o.color = COLOR_NEVER;
    compiler_init(c, &o);
}

static bool write_text(const char *path, const char *s) {
    FILE *f = fopen(path, "wb");
    bool ok;
    if (!f) return false;
    ok = fputs(s, f) >= 0;
    return (fclose(f) == 0) && ok;
}

static char *read_text(Arena *a, const char *path) {
    FILE *f = fopen(path, "rb");
    StrBuf sb;
    char buf[4096];
    size_t n;
    if (!f) return NULL;
    strbuf_init(&sb, a);
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) strbuf_append(&sb, buf, n);
    fclose(f);
    return strbuf_dup(&sb, a);
}

static bool has_diag(const Compiler *c, DiagCode code) {
    size_t i;
    for (i = 0; i < vec_len(c->diag.diags); i++)
        if (c->diag.diags[i]->code == code) return true;
    return false;
}

static size_t count_dir_entries(const char *dir, const char *prefix, const char *contains) {
    DIR *d = opendir(dir);
    struct dirent *e;
    size_t n = 0;
    if (!d) return 0;
    while ((e = readdir(d)) != NULL) {
        if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0) continue;
        if (prefix && strncmp(e->d_name, prefix, strlen(prefix)) != 0) continue;
        if (contains && !strstr(e->d_name, contains)) continue;
        n++;
    }
    closedir(d);
    return n;
}

/* Run `sh -c cmd`, capturing both streams. */
static ProcResult sh(Compiler *c, const char *cmd) {
    const char *argv[4];
    ProcResult r;
    argv[0] = "/bin/sh";
    argv[1] = "-c";
    argv[2] = cmd;
    argv[3] = NULL;
    proc_run(c, argv, true, true, &r);
    return r;
}

/* ---- embedded files --------------------------------------------------------------- */
static void test_embedded(TestState *ts) {
    const EmbeddedFile *api = embedded_find("runtime/arnold_rt_api.h");
    const EmbeddedFile *rt = embedded_find("runtime/arnold_rt.c");
    CHECK(ts, embedded_files_count >= 2);
    CHECK(ts, api != NULL);
    CHECK(ts, rt != NULL);
    CHECK(ts, embedded_find("runtime/nope.c") == NULL);
    if (api) {
        CHECK(ts, api->len == strlen(api->data));
        CHECK(ts, strstr(api->data, "ar_rt_init") != NULL);
        CHECK(ts, strstr(api->data, "#include <stdio.h>") == NULL);
    }
    if (rt) CHECK(ts, strstr(rt->data, "ar_read_int") != NULL);
}

/* ---- output paths ----------------------------------------------------------------- */
static void test_output_path(TestState *ts, const char *dir) {
    Compiler c;
    Arena a; /* paths outlive each Compiler */
    const char *in_ext, *in_plain, *out, *in_link, *in_dot;
    arena_init(&a, 0);
    new_compiler(&c);
    in_ext = path_join(&a, dir, "hitlist.arnoldc");
    in_plain = path_join(&a, dir, "prog");
    in_dot = path_join(&a, dir, ".arnoldc");
    write_text(in_ext, HELLO_SRC);
    write_text(in_plain, HELLO_SRC);

    CHECK_STR(ts, driver_output_path(&c, in_ext, NULL), path_join(&c.arena, dir, "hitlist"));
    CHECK_STR(ts, driver_output_path(&c, "hitlist.arnoldc", NULL), "hitlist");
    CHECK_STR(ts, driver_output_path(&c, "a.b/hitlist.arnoldc", NULL), "a.b/hitlist");
    /* No .arnoldc extension -> <input>.out (never the input itself). */
    CHECK_STR(ts, driver_output_path(&c, in_plain, NULL), arena_printf(&c.arena, "%s.out", in_plain));
    CHECK_STR(ts, driver_output_path(&c, "prog.txt", NULL), "prog.txt.out");
    CHECK_STR(ts, driver_output_path(&c, "hello.ARNOLDC", NULL), "hello.ARNOLDC.out");
    CHECK_STR(ts, driver_output_path(&c, in_dot, NULL), arena_printf(&c.arena, "%s.out", in_dot));
    CHECK(ts, !diag_has_errors(&c.diag));

    /* Explicit -o is used as given... */
    CHECK_STR(ts, driver_output_path(&c, in_ext, "elsewhere"), "elsewhere");
    CHECK(ts, !diag_has_errors(&c.diag));
    /* ...unless it names the input: textually, */
    CHECK(ts, driver_output_path(&c, in_plain, in_plain) == NULL);
    CHECK(ts, has_diag(&c, DIAG_E0632));
    compiler_free(&c);

    new_compiler(&c);
    /* after normalisation, */
    out = arena_printf(&c.arena, "%s/./sub/../prog", dir);
    CHECK(ts, driver_output_path(&c, in_plain, out) == NULL);
    CHECK(ts, has_diag(&c, DIAG_E0632));
    compiler_free(&c);

    new_compiler(&c);
    /* or through a hard link (same device + inode). */
    in_link = path_join(&c.arena, dir, "alias");
    unlink(in_link);
    if (link(in_plain, in_link) == 0) {
        CHECK(ts, driver_output_path(&c, in_plain, in_link) == NULL);
        CHECK(ts, has_diag(&c, DIAG_E0632));
    }
    compiler_free(&c);

    new_compiler(&c);
    /* A derived path that is the input itself (hard link `x` to `x.arnoldc`)
     * falls back to <input>.out. */
    {
        const char *src = path_join(&c.arena, dir, "twin.arnoldc");
        const char *twin = path_join(&c.arena, dir, "twin");
        write_text(src, HELLO_SRC);
        unlink(twin);
        if (link(src, twin) == 0)
            CHECK_STR(ts, driver_output_path(&c, src, NULL), arena_printf(&c.arena, "%s.out", src));
        unlink(twin);
    }
    CHECK(ts, !diag_has_errors(&c.diag));
    compiler_free(&c);
    arena_free(&a);
}

/* ---- temp dir --------------------------------------------------------------------- */
static void test_temp_dir(TestState *ts) {
    Compiler c;
    const char *t1, *t2;
    struct stat st;
    new_compiler(&c);
    t1 = driver_temp_dir(&c);
    t2 = driver_temp_dir(&c);
    CHECK(ts, t1 != NULL);
    CHECK(ts, t1 == t2);
    CHECK(ts, t1 && stat(t1, &st) == 0 && S_ISDIR(st.st_mode) && (st.st_mode & 0777) == 0700);
    if (t1) rmdir(t1);
    compiler_free(&c);
}

/* ---- processes -------------------------------------------------------------------- */
static void test_proc(TestState *ts) {
    Compiler c;
    ProcResult r;
    const char *bad[2];
    new_compiler(&c);
    r = sh(&c, "echo out; echo err >&2; exit 3");
    CHECK(ts, r.spawned && r.exited && r.exit_code == 3);
    CHECK_STR(ts, r.out, "out\n");
    CHECK_STR(ts, r.err, "err\n");
    CHECK(ts, proc_status(&r) == 3);

    /* Large output on both streams at once must not deadlock. */
    r = sh(&c, "i=0; while [ $i -lt 4000 ]; do echo 0123456789012345678901234567890123456789; "
               "echo abcdefghijabcdefghijabcdefghijabcdefghij >&2; i=$((i+1)); done");
    CHECK(ts, r.exited && r.exit_code == 0);
    CHECK(ts, r.out_len == 4000u * 41u);
    CHECK(ts, r.err_len == 4000u * 41u);

    r = sh(&c, "kill -TERM $$");
    CHECK(ts, r.spawned && !r.exited && r.term_signal == 15);
    CHECK(ts, proc_status(&r) == 128 + 15);

    bad[0] = "/nonexistent/arnoldc-no-such-program";
    bad[1] = NULL;
    /* POSIX lets posix_spawnp either fail or start a child that exits 127
     * (seen with glibc under emulation); both are fine. */
    {
        bool spawned = proc_run(&c, bad, true, true, &r);
        CHECK(ts, (!spawned && !r.spawned && r.spawn_errno != 0) ||
                      (spawned && r.exited && r.exit_code == 127));
        CHECK(ts, proc_status(&r) == 127);
    }
    compiler_free(&c);
}

/* ---- cc probe and argv ------------------------------------------------------------- */
static void test_cc_probe(TestState *ts) {
    Compiler c;
    CcInfo cc;
    const char **argv;
    size_t i, n;
    bool has_wrapv = false, has_std = false, has_lm = false, has_redecl = false, has_g = false, has_o2 = false;
    bool has_notail = false;
    new_compiler(&c);
    CHECK(ts, cc_probe(&c, &cc));
    CHECK(ts, cc.path && cc.path[0] == '/');
    CHECK(ts, cc.family == CC_CLANG || cc.family == CC_GCC);
    CHECK(ts, cc.version_text && cc.version_text[0]);
    CHECK(ts, cc.target && cc.target[0] && !strchr(cc.target, '\n'));
    CHECK(ts, !diag_has_errors(&c.diag));

    c.opts.opt_level = 2;
    c.opts.debug_info = true;
    argv = cc_link_argv(&c, &cc, "x.c", "rt.o", "x");
    for (n = 0; argv[n]; n++) {
        if (strcmp(argv[n], "-fwrapv") == 0) has_wrapv = true;
        if (strcmp(argv[n], "-std=c11") == 0) has_std = true;
        if (strcmp(argv[n], "-lm") == 0) has_lm = true;
        if (strcmp(argv[n], "-g") == 0) has_g = true;
        if (strcmp(argv[n], "-O2") == 0) has_o2 = true;
        if (strcmp(argv[n], "-fno-optimize-sibling-calls") == 0) has_notail = true;
        if (strcmp(argv[n], cc.family == CC_CLANG ? "-Wno-incompatible-library-redeclaration"
                                                  : "-Wno-builtin-declaration-mismatch") == 0)
            has_redecl = true;
    }
    CHECK(ts, has_wrapv && has_std && has_lm && has_g && has_o2 && has_redecl);
    CHECK(ts, has_notail); /* unbounded recursion must overflow, not loop */
    if (cc.family == CC_CLANG) { /* M5: a clang crash leaves no reproducer files */
        bool has_nocrash = false;
        for (n = 0; argv[n]; n++)
            if (strcmp(argv[n], "-fno-crash-diagnostics") == 0) has_nocrash = true;
        CHECK(ts, has_nocrash);
    }
    CHECK_STR(ts, argv[0], cc.path);
    CHECK(ts, n >= 3 && strcmp(argv[n - 2], "-o") == 0 && strcmp(argv[n - 1], "./x") == 0);
    /* User-derived paths never look like options or bare program names. */
    argv = cc_link_argv(&c, &cc, "-x.c", "/abs/rt.o", "-lfoo");
    for (n = 0; argv[n]; n++) CHECK(ts, strcmp(argv[n], "-x.c") != 0 && strcmp(argv[n], "-lfoo") != 0);
    CHECK(ts, n >= 3 && strcmp(argv[n - 1], "./-lfoo") == 0);
    CHECK(ts, n >= 5 && strcmp(argv[n - 5], "./-x.c") == 0 && strcmp(argv[n - 4], "/abs/rt.o") == 0);
    for (i = 0; argv[i]; i++)
        if (strcmp(argv[i], "-fno-strict-aliasing") == 0) break;
    CHECK(ts, argv[i] != NULL);
    compiler_free(&c);

    /* An explicit --cc that does not work is an error, with no fallback. */
    {
        Options o;
        options_init(&o);
        o.cc = "/nonexistent/arnoldc-no-cc";
        compiler_init(&c, &o);
        CHECK(ts, !cc_probe(&c, &cc));
        CHECK(ts, has_diag(&c, DIAG_E0633));
        compiler_free(&c);
    }
}

/* ---- cache key ---------------------------------------------------------------------- */
static void test_cache_key(TestState *ts) {
    Compiler c;
    CcInfo cc, cc2;
    uint64_t k0, k;
    const char *old_san = getenv("ARNOLDC_SANITIZE");
    new_compiler(&c);
    memset(&cc, 0, sizeof cc);
    cc.path = "/usr/bin/cc";
    cc.version_text = "clang version 17.0.0\nTarget: arm64-apple-darwin\n";
    cc.target = "arm64-apple-darwin24.0.0";
    cc.family = CC_CLANG;
    k0 = rtcache_key(&c, &cc);
    CHECK(ts, k0 == rtcache_key(&c, &cc)); /* stable */
    {
        Compiler c2;
        new_compiler(&c2);
        CHECK(ts, k0 == rtcache_key(&c2, &cc)); /* across compilers */
        compiler_free(&c2);
    }
    c.opts.opt_level = 2;
    k = rtcache_key(&c, &cc);
    CHECK(ts, k != k0);
    c.opts.opt_level = 0;
    c.opts.debug_info = true;
    CHECK(ts, rtcache_key(&c, &cc) != k0);
    CHECK(ts, rtcache_key(&c, &cc) != k);
    c.opts.debug_info = false;
    CHECK(ts, rtcache_key(&c, &cc) == k0);

    cc2 = cc;
    cc2.path = "/opt/homebrew/bin/gcc-14";
    CHECK(ts, rtcache_key(&c, &cc2) != k0);
    cc2 = cc;
    cc2.version_text = "clang version 18.1.0\nTarget: arm64-apple-darwin\n";
    CHECK(ts, rtcache_key(&c, &cc2) != k0);
    cc2 = cc;
    cc2.target = "x86_64-pc-linux-gnu";
    CHECK(ts, rtcache_key(&c, &cc2) != k0);

    /* M6: the environment the C compiler reads (rtcache.c RT_KEY_ENV);
     * set-but-empty differs from unset; realpath of cc too */
    {
        static const char *const vars[] = {"MACOSX_DEPLOYMENT_TARGET", "SDKROOT", "CPATH", "C_INCLUDE_PATH",
                                           "DEVELOPER_DIR", "CCC_OVERRIDE_OPTIONS", "GCC_EXEC_PREFIX"};
        size_t i;
        for (i = 0; i < sizeof vars / sizeof vars[0]; i++) {
            const char *old = getenv(vars[i]);
            char *saved = old ? strdup(old) : NULL;
            uint64_t k11, k12, kempty;
            unsetenv(vars[i]);
            k = rtcache_key(&c, &cc);
            setenv(vars[i], "11.0", 1);
            k11 = rtcache_key(&c, &cc);
            setenv(vars[i], "12.0", 1);
            k12 = rtcache_key(&c, &cc);
            setenv(vars[i], "", 1);
            kempty = rtcache_key(&c, &cc);
            CHECK(ts, k != k11 && k11 != k12 && k != kempty && k11 != kempty);
            if (saved) setenv(vars[i], saved, 1);
            else unsetenv(vars[i]);
            free(saved);
        }
        CHECK(ts, rtcache_key(&c, &cc) == k0);
        cc2 = cc;
        cc2.real_path = "/usr/bin/clang";
        CHECK(ts, rtcache_key(&c, &cc2) != rtcache_key(&c, &cc));
    }

    setenv("ARNOLDC_SANITIZE", "address", 1);
    CHECK(ts, rtcache_key(&c, &cc) != k0);
    if (old_san) setenv("ARNOLDC_SANITIZE", old_san, 1);
    else unsetenv("ARNOLDC_SANITIZE");
    CHECK(ts, rtcache_key(&c, &cc) == k0);
    compiler_free(&c);
}

/* ---- cache dir ----------------------------------------------------------------------- */
static void test_cache_dir(TestState *ts, const char *dir) {
    Compiler c;
    const char *xdg_saved, *home_saved, *xdg, *home, *got;
    new_compiler(&c);
    xdg_saved = arena_strdup(&c.arena, getenv("XDG_CACHE_HOME") ? getenv("XDG_CACHE_HOME") : "");
    home_saved = arena_strdup(&c.arena, getenv("HOME") ? getenv("HOME") : "");
    xdg = path_join(&c.arena, dir, "xdg-dirtest");
    home = path_join(&c.arena, dir, "home-dirtest");

    setenv("XDG_CACHE_HOME", xdg, 1);
    got = rtcache_dir(&c);
    CHECK_STR(ts, got, path_join(&c.arena, xdg, "arnoldc"));
    CHECK(ts, got && path_is_dir(got));

    /* A relative XDG_CACHE_HOME is ignored (XDG spec): HOME decides. */
    setenv("XDG_CACHE_HOME", "relative/cache", 1);
    setenv("HOME", home, 1);
    got = rtcache_dir(&c);
#if defined(__APPLE__)
    CHECK_STR(ts, got, path_join(&c.arena, home, "Library/Caches/arnoldc"));
#else
    CHECK_STR(ts, got, path_join(&c.arena, home, ".cache/arnoldc"));
#endif
    /* Nothing writable: NULL (the driver then builds in the temp dir). */
    setenv("XDG_CACHE_HOME", "/dev/null/not-a-dir", 1);
    CHECK(ts, rtcache_dir(&c) == NULL);

    if (*xdg_saved) setenv("XDG_CACHE_HOME", xdg_saved, 1);
    else unsetenv("XDG_CACHE_HOME");
    if (*home_saved) setenv("HOME", home_saved, 1);
    else unsetenv("HOME");
    compiler_free(&c);
}

/* ---- parallel cold cache --------------------------------------------------------------- */
#define NPAR 8
static void test_parallel_cold_cache(TestState *ts, const char *dir) {
    Compiler c;
    const char *saved, *xdg, *cache;
    pid_t pids[NPAR];
    int barrier[2];
    int i, ok = 0;
    const char *first = NULL;
    bool all_same = true;
    new_compiler(&c);
    saved = arena_strdup(&c.arena, getenv("XDG_CACHE_HOME") ? getenv("XDG_CACHE_HOME") : "");
    xdg = path_join(&c.arena, dir, "xdg-parallel");
    cache = path_join(&c.arena, xdg, "arnoldc");
    setenv("XDG_CACHE_HOME", xdg, 1);
    if (pipe(barrier) != 0) {
        CHECK(ts, !"pipe");
        compiler_free(&c);
        return;
    }
    fflush(stdout);
    fflush(stderr);
    for (i = 0; i < NPAR; i++) {
        pids[i] = fork();
        if (pids[i] == 0) {
            /* Child: wait for the starting gun, then `arnoldc --print-runtime`. */
            Options o;
            Compiler cc;
            char b;
            int st, fd;
            const char *outp = arena_printf(&c.arena, "%s/par-%d.txt", dir, i);
            close(barrier[1]);
            fd = open(outp, O_WRONLY | O_CREAT | O_TRUNC, 0644);
            if (fd < 0) _exit(90);
            dup2(fd, 1);
            close(fd);
            while (read(barrier[0], &b, 1) < 0 && errno == EINTR) {}
            options_init(&o);
            o.command = CMD_PRINT_RUNTIME;
            o.color = COLOR_NEVER;
            compiler_init(&cc, &o);
            st = driver_run(&cc);
            diag_flush(&cc.diag, stderr);
            compiler_free(&cc);
            fflush(stdout);
            _exit(st);
        }
    }
    close(barrier[0]);
    close(barrier[1]); /* all children start now */
    for (i = 0; i < NPAR; i++) {
        int st;
        if (pids[i] > 0 && waitpid(pids[i], &st, 0) == pids[i] && WIFEXITED(st) && WEXITSTATUS(st) == 0) ok++;
    }
    CHECK(ts, ok == NPAR);
    for (i = 0; i < NPAR; i++) {
        char *txt = read_text(&c.arena, arena_printf(&c.arena, "%s/par-%d.txt", dir, i));
        if (!txt) {
            all_same = false;
            continue;
        }
        if (!first) first = txt;
        else if (strcmp(first, txt) != 0) all_same = false;
    }
    CHECK(ts, all_same);
    CHECK(ts, first && strncmp(first, cache, strlen(cache)) == 0);
    /* M6: --print-runtime prints libarnold_rt.a in its key directory.
     * Exactly one published object and one archive directory, no
     * temporary files left behind. */
    CHECK(ts, first && strstr(first, "/libarnold_rt.a\n") != NULL);
    CHECK(ts, count_dir_entries(cache, "arnold_rt-", ".o") == 1);
    CHECK(ts, count_dir_entries(cache, "rt-", NULL) == 1);
    CHECK(ts, count_dir_entries(cache, NULL, NULL) == 2);
    if (first) {
        const char *ar = arena_strndup(&c.arena, first, strcspn(first, "\n"));
        CHECK(ts, count_dir_entries(path_dirname(&c.arena, ar), NULL, NULL) == 1);
    }

    /* The published archive is a valid runtime: link a program against it. */
    if (first) {
        const char *obj = arena_strndup(&c.arena, first, strcspn(first, "\n"));
        const char *csrc = path_join(&c.arena, dir, "par-main.c");
        const char *exe = path_join(&c.arena, dir, "par-main");
        const EmbeddedFile *api = embedded_find("runtime/arnold_rt_api.h");
        CcInfo cc;
        ProcResult r;
        StrBuf sb;
        strbuf_init(&sb, &c.arena);
        strbuf_append(&sb, api->data, api->len);
        strbuf_puts(&sb, "int main(int argc, char **argv) { ar_rt_init(argc, argv); "
                         "ar_print_str(\"cold\", 4); ar_print_newline(); return 0; }\n");
        write_text(csrc, strbuf_cstr(&sb));
        CHECK(ts, cc_probe(&c, &cc));
        CHECK(ts, cc_compile_and_link(&c, &cc, csrc, obj, exe));
        r = sh(&c, exe);
        CHECK_STR(ts, r.out, "cold\n");
    }

    if (*saved) setenv("XDG_CACHE_HOME", saved, 1);
    else unsetenv("XDG_CACHE_HOME");
    compiler_free(&c);
}

/* ---- the runtime, through a hand-written "generated" program ------------------------------ */
static const char RT_PROGRAM[] =
    "extern int fputs(const char *, void *);\n"
    "static int streq(const char *a, const char *b) { while (*a && *a == *b) { a++; b++; } return *a == *b; }\n"
    "static int num(const char *s) { int n = 0; while (*s >= '0' && *s <= '9') n = n * 10 + (*s++ - '0'); return n; }\n"
    "static int deep(int n) { volatile char pad[512]; pad[0] = (char)n; return deep(n + 1) + pad[0]; }\n"
    "static int rt_m4(int argc, char **argv);\n"
    "int main(int argc, char **argv) {\n"
    "    ar_rt_init(argc, argv);\n"
    "    if (argc < 2) return 2;\n"
    "    if (streq(argv[1], \"print\")) {\n"
    "        int *p = (int *)ar_alloc(10, sizeof(int), _Alignof(int), __FILE__, __LINE__, 0);\n"
    "        ar_print_str(\"hello world\", 11); ar_print_newline();\n"
    "        ar_print_i64(INT64_MIN); ar_print_newline();\n"
    "        ar_print_i64(-42); ar_print_newline();\n"
    "        ar_print_u64(UINT64_MAX); ar_print_newline();\n"
    "        ar_print_str(\"\", 0);\n"
    "        fputs(\"shim\\n\", ar_stdout());\n"
    "        *ar_errno_location() = 0;\n"
    "        ar_print_i64(p[9] + *ar_errno_location()); ar_print_newline();\n"
    "        ar_free(p);\n"
    "        return 0;\n"
    "    }\n"
    "    if (streq(argv[1], \"read\")) {\n"
    "        int i, n = num(argv[2]);\n"
    "        for (i = 0; i < n; i++) { ar_print_i64(ar_read_int(\"in.arnoldc\", 3, 0)); ar_print_newline(); }\n"
    "        return 0;\n"
    "    }\n"
    "    if (streq(argv[1], \"div\")) {\n"
    "        volatile int32_t z = 0;\n"
    "        ar_print_str(\"before\", 6);\n"
    "#line 22 \"score.arnoldc\"\n"
    "        return ar_div_i32(1, z, __FILE__, __LINE__, 31);\n"
    "    }\n"
    "    if (streq(argv[1], \"null\")) {\n"
    "        volatile int *volatile p = 0;\n"
    "        ar_print_str(\"before\\n\", 7);\n"
    "        *p = 1;\n"
    "        return 0;\n"
    "    }\n"
    "    if (streq(argv[1], \"stack\")) return deep(1);\n"
    "    if (streq(argv[1], \"oom\")) { ar_alloc(SIZE_MAX, 16, 8, \"big.arnoldc\", 5, 0); return 0; }\n"
    "    if (streq(argv[1], \"panic\")) ar_panic(AR_PANIC_EXPLICIT, \"p.arnoldc\", 9, 0, \"I'll be back\");\n"
    "    return rt_m4(argc, argv);\n"
    "}\n";

/* M4 (API 4): pointer / byte printing, main's args, counted allocation, the
 * access checks, the fault report kinds, the deep-array byte helpers. A
 * separate literal (C's 4095-byte string limit). */
static const char RT_PROGRAM_M4[] =
    "static int rt_m4(int argc, char **argv) {\n"
    "    if (streq(argv[1], \"nulloff\")) {\n"
    "        volatile int *volatile p = 0;\n"
    "        return p[1000];\n"
    "    }\n"
    "    if (streq(argv[1], \"segv\")) {\n"
    "        volatile int *volatile p = (int *)(uintptr_t)0x10;\n"
    "        p = (int *)((uintptr_t)p << 40);\n"
    "        return *p;\n"
    "    }\n"
    "    if (streq(argv[1], \"ptr\")) {\n"
    "        int x = 0;\n"
    "        ar_write_ptr(AR_STREAM_STDOUT, (void *)0); ar_print_newline();\n"
    "        ar_write_ptr(AR_STREAM_STDOUT, (void *)(uintptr_t)0x1234abcdu); ar_print_newline();\n"
    "        ar_write_ptr(AR_STREAM_STDOUT, (void *)(uintptr_t)0x10u); ar_print_newline();\n"
    "        ar_write_ptr(AR_STREAM_STDOUT, (void *)(uintptr_t)UINTPTR_MAX); ar_print_newline();\n"
    "        ar_write_ptr(AR_STREAM_STDERR, &x);\n"
    "        return 0;\n"
    "    }\n"
    "    if (streq(argv[1], \"bytes\")) {\n"
    "        ar_write_bytes(AR_STREAM_STDOUT, (const uint8_t *)\"a\\0b\", 3);\n"
    "        ar_write_bytes(AR_STREAM_STDOUT, (const uint8_t *)0, 0);\n"
    "        ar_write_bytes(AR_STREAM_STDERR, (const uint8_t *)\"err\", 3);\n"
    "        return 0;\n"
    "    }\n"
    "    if (streq(argv[1], \"args\")) {\n"
    "        ar_str_slice s = ar_args(), t = ar_args();\n"
    "        size_t i;\n"
    "        if (s.ptr != t.ptr || s.len != t.len || (int)s.len != argc) return 5;\n"
    "        for (i = 0; i < s.len; i++) {\n"
    "            ar_print_u64(s.ptr[i].len); ar_print_str(\":\", 1);\n"
    "            ar_print_str((const char *)s.ptr[i].ptr, s.ptr[i].len); ar_print_newline();\n"
    "        }\n"
    "        return 0;\n"
    "    }\n"
    "    if (streq(argv[1], \"alloc\")) {\n"
    "        int64_t *p = (int64_t *)ar_alloc_s(4, sizeof(int64_t), 8, \"h.arnoldc\", 1, 1);\n"
    "        int64_t *q = (int64_t *)ar_alloc_u(3, sizeof(int64_t), 8, \"h.arnoldc\", 1, 1);\n"
    "        ar_print_i64(p[3] + q[2]); ar_print_newline();\n"
    "        ar_print_i64(ar_alloc_s(0, 8, 8, \"h.arnoldc\", 1, 1) == 0); ar_print_newline();\n"
    "        ar_print_i64(ar_alloc_u(0, 8, 8, \"h.arnoldc\", 1, 1) == 0); ar_print_newline();\n"
    "        ar_free(p); ar_free(q); ar_free(0);\n"
    "        return 0;\n"
    "    }\n"
    "    if (streq(argv[1], \"allocneg\")) { ar_alloc_s(-1, 1, 1, \"h.arnoldc\", 7, 3); return 0; }\n"
    "    if (streq(argv[1], \"allocovf\")) { ar_alloc_u(UINT64_MAX / 2, 4, 4, \"h.arnoldc\", 8, 2); return 0; }\n"
    "    if (streq(argv[1], \"allocbig\")) { ar_alloc_s(INT64_MAX, 1, 1, \"h.arnoldc\", 9, 1); return 0; }\n"
    "    if (streq(argv[1], \"chkok\")) {\n"
    "        ar_chk_index_s(0, 1, \"c.arnoldc\", 1, 1); ar_chk_index_u(2, 3, \"c.arnoldc\", 1, 1);\n"
    "        ar_chk_slice(0, 0, 3, 0, 3, \"c.arnoldc\", 1, 1); ar_chk_slice(3, 0, 3, 0, 3, \"c.arnoldc\", 1, 1);\n"
    "        ar_chk_null(&argc, \"c.arnoldc\", 1, 1);\n"
    "        ar_print_str(\"ok\", 2);\n"
    "        return 0;\n"
    "    }\n"
    "    if (streq(argv[1], \"chkneg\")) { ar_chk_index_s(-1, 3, \"c.arnoldc\", 4, 9); return 0; }\n"
    "    if (streq(argv[1], \"chkhi\")) { ar_chk_index_u(UINT64_MAX, 3, \"c.arnoldc\", 5, 2); return 0; }\n"
    "    if (streq(argv[1], \"chkslice\")) {\n"
    "        ar_chk_slice((uint64_t)(int64_t)-2, 1, 1, 0, 4, \"c.arnoldc\", 6, 7); return 0;\n"
    "    }\n"
    "    if (streq(argv[1], \"chkslice2\")) { ar_chk_slice(3, 0, 2, 0, 4, \"c.arnoldc\", 6, 8); return 0; }\n"
    "    if (streq(argv[1], \"chkslice3\")) { ar_chk_slice(1, 0, 5, 1, 4, \"c.arnoldc\", 6, 9); return 0; }\n"
    "    if (streq(argv[1], \"chknull\")) { ar_print_str(\"x\", 1); ar_chk_null(0, \"c.arnoldc\", 7, 4); return 0; }\n"
    "    if (streq(argv[1], \"copy\")) {\n"
    "        int32_t a[4] = {1, 2, 3, 4}, b[4] = {0, 0, 0, 0};\n"
    "        ar_copy_bytes(b, a, sizeof a); ar_copy_bytes(a, a, sizeof a); ar_zero_bytes(a, 2 * sizeof a[0]);\n"
    "        ar_print_i64(b[0] * 1000 + b[3] * 100 + a[1] * 10 + a[2]); ar_print_newline();\n"
    "        return 0;\n"
    "    }\n"
    "    return 3;\n"
    "}\n";

static void test_runtime_program(TestState *ts, const char *dir) {
    Compiler c;
    CcInfo cc;
    const char *rt, *csrc, *exe, *tmp;
    const EmbeddedFile *api = embedded_find("runtime/arnold_rt_api.h");
    StrBuf sb;
    ProcResult r;
    new_compiler(&c);
    if (!cc_probe(&c, &cc)) {
        CHECK(ts, !"no C compiler");
        compiler_free(&c);
        return;
    }
    tmp = driver_temp_dir(&c);
    CHECK(ts, tmp != NULL);
    rt = rtcache_runtime_object(&c, &cc, tmp);
    CHECK(ts, rt != NULL);
    CHECK(ts, !diag_has_errors(&c.diag));
    /* Warm cache: the same object again. */
    CHECK_STR(ts, rtcache_runtime_object(&c, &cc, tmp), rt);
    if (!rt) {
        diag_flush(&c.diag, stderr);
        compiler_free(&c);
        return;
    }
    csrc = path_join(&c.arena, dir, "rtprog.c");
    exe = path_join(&c.arena, dir, "rtprog");
    strbuf_init(&sb, &c.arena);
    strbuf_append(&sb, api->data, api->len);
    strbuf_puts(&sb, RT_PROGRAM);
    strbuf_puts(&sb, RT_PROGRAM_M4);
    write_text(csrc, strbuf_cstr(&sb));
    CHECK(ts, cc_compile_and_link(&c, &cc, csrc, rt, exe));
    if (diag_has_errors(&c.diag)) diag_flush(&c.diag, stderr);

#define RUN(cmd) sh(&c, arena_printf(&c.arena, "cd '%s' && " cmd, dir))
    r = RUN("./rtprog print");
    CHECK(ts, r.exited && r.exit_code == 0);
    CHECK_STR(ts, r.out, "hello world\n-9223372036854775808\n-42\n18446744073709551615\nshim\n0\n");

    /* read-int grammar (§4.11): whitespace, sign, digits; no trailing newline;
     * the delimiter is not consumed. */
    r = RUN("printf '  12\\n-34 +5\\t2147483647\\n\\n-2147483648' | ./rtprog read 5");
    CHECK(ts, r.exited && r.exit_code == 0);
    CHECK_STR(ts, r.out, "12\n-34\n5\n2147483647\n-2147483648\n");
    r = RUN("printf '007\\r\\n' | ./rtprog read 1");
    CHECK_STR(ts, r.out, "7\n");
    CHECK(ts, r.exit_code == 0);
    r = RUN("printf '1 12x' | ./rtprog read 2");
    CHECK(ts, r.exited && r.exit_code == 1);
    CHECK_STR(ts, r.out, "1\n");
    CHECK(ts, r.err && strstr(r.err, "WHAT THE FUCK DID I DO WRONG: bad numeric input") != NULL);
    CHECK(ts, r.err && strstr(r.err, "(in.arnoldc:3)") != NULL);
    r = RUN("printf '1,234' | ./rtprog read 1");
    CHECK(ts, r.exited && r.exit_code == 1);
    r = RUN("printf '' | ./rtprog read 1");
    CHECK(ts, r.exited && r.exit_code == 1 && r.err && strstr(r.err, "bad numeric input"));
    r = RUN("printf '  \\n ' | ./rtprog read 1");
    CHECK(ts, r.exited && r.exit_code == 1);
    r = RUN("printf '2147483648' | ./rtprog read 1");
    CHECK(ts, r.exited && r.exit_code == 1 && r.err && strstr(r.err, "bad numeric input"));
    r = RUN("printf -- '-2147483649' | ./rtprog read 1");
    CHECK(ts, r.exited && r.exit_code == 1);
    r = RUN("printf '99999999999999999999999' | ./rtprog read 1");
    CHECK(ts, r.exited && r.exit_code == 1);
    r = RUN("printf '+ 5' | ./rtprog read 1");
    CHECK(ts, r.exited && r.exit_code == 1);
    r = RUN("printf -- '--5' | ./rtprog read 1");
    CHECK(ts, r.exited && r.exit_code == 1);

    /* Panics: stdout flushed first, message on stderr, exit status 1. */
    r = RUN("./rtprog div");
    CHECK(ts, r.exited && r.exit_code == 1);
    CHECK_STR(ts, r.out, "before");
    CHECK_STR(ts, r.err, "WHAT THE FUCK DID I DO WRONG: HE HAD TO SPLIT BY ZERO (score.arnoldc:22:31)\n");
    r = RUN("./rtprog panic");
    CHECK(ts, r.exited && r.exit_code == 1);
    CHECK_STR(ts, r.err, "WHAT THE FUCK DID I DO WRONG: I'll be back (p.arnoldc:9)\n");
    r = RUN("./rtprog oom");
    CHECK(ts, r.exited && r.exit_code == 1 && r.err && strstr(r.err, "out of memory"));

    /* SIGSEGV handler on the alternate stack: exit 1, not a signal. M4: a
     * fault in the first page is a null dereference (also p[1000] through
     * a null p), one in the main stack's reservation a stack overflow,
     * anything else a segmentation fault; no position (§7). */
    r = RUN("./rtprog null");
    CHECK(ts, r.exited && r.exit_code == 1);
    CHECK_STR(ts, r.out, "before\n");
    CHECK_STR(ts, r.err, "WHAT THE FUCK DID I DO WRONG: null dereference\n");
    r = RUN("./rtprog nulloff");
    CHECK(ts, r.exited && r.exit_code == 1);
    CHECK_STR(ts, r.err, "WHAT THE FUCK DID I DO WRONG: null dereference\n");
    r = RUN("./rtprog stack");
    CHECK(ts, r.exited && r.exit_code == 1);
    CHECK_STR(ts, r.err, "WHAT THE FUCK DID I DO WRONG: stack overflow\n");
    r = RUN("./rtprog segv");
    CHECK(ts, r.exited && r.exit_code == 1);
    CHECK_STR(ts, r.err, "WHAT THE FUCK DID I DO WRONG: segmentation fault\n");

    /* M4: pointers print as 0x + lowercase hex, unpadded, null as 0x0. */
    r = RUN("./rtprog ptr");
    CHECK(ts, r.exited && r.exit_code == 0);
    CHECK_STR(ts, r.out, sizeof(void *) == 8 ? "0x0\n0x1234abcd\n0x10\n0xffffffffffffffff\n" : "0x0\n0x1234abcd\n0x10\n0xffffffff\n");
    CHECK(ts, r.err && strncmp(r.err, "0x", 2) == 0 && strlen(r.err) > 3 && r.err[2] != '0');
    r = RUN("./rtprog bytes");
    CHECK(ts, r.exited && r.exit_code == 0 && r.out && r.out_len == 3 && memcmp(r.out, "a\0b", 3) == 0);
    CHECK_STR(ts, r.err, "err");
    /* main's args: built once from argv, args[0] the program path */
    r = RUN("./rtprog args '' 'two words' \"$(printf 'x\\001y')\"");
    CHECK(ts, r.exited && r.exit_code == 0);
    CHECK_STR(ts, r.out, "8:./rtprog\n4:args\n0:\n9:two words\n3:x\001y\n");
    /* counted allocation: zeroed, n == 0 is the empty (null) slice */
    r = RUN("./rtprog alloc");
    CHECK(ts, r.exited && r.exit_code == 0);
    CHECK_STR(ts, r.out, "0\n1\n1\n");
    r = RUN("./rtprog allocneg");
    CHECK(ts, r.exited && r.exit_code == 1);
    CHECK_STR(ts, r.err, "WHAT THE FUCK DID I DO WRONG: out of memory: negative length (h.arnoldc:7:3)\n");
    r = RUN("./rtprog allocovf");
    CHECK(ts, r.exited && r.exit_code == 1);
    CHECK_STR(ts, r.err, "WHAT THE FUCK DID I DO WRONG: out of memory: allocation size overflows (h.arnoldc:8:2)\n");
    r = RUN("./rtprog allocbig");
    CHECK(ts, r.exited && r.exit_code == 1);
    CHECK(ts, r.err && strncmp(r.err, "WHAT THE FUCK DID I DO WRONG: out of memory", 43) == 0);
    /* the --checked access checks (§7 texts) */
    r = RUN("./rtprog chkok");
    CHECK(ts, r.exited && r.exit_code == 0);
    CHECK_STR(ts, r.out, "ok");
    r = RUN("./rtprog chkneg");
    CHECK(ts, r.exited && r.exit_code == 1);
    CHECK_STR(ts, r.err, "WHAT THE FUCK DID I DO WRONG: index out of bounds: index -1, length 3 (c.arnoldc:4:9)\n");
    r = RUN("./rtprog chkhi");
    CHECK_STR(ts, r.err, "WHAT THE FUCK DID I DO WRONG: index out of bounds: index 18446744073709551615, length 3 "
                         "(c.arnoldc:5:2)\n");
    r = RUN("./rtprog chkslice");
    CHECK(ts, r.exited && r.exit_code == 1);
    CHECK_STR(ts, r.err, "WHAT THE FUCK DID I DO WRONG: slice bounds out of range [-2:1] with length 4 (c.arnoldc:6:7)\n");
    r = RUN("./rtprog chkslice2");
    CHECK_STR(ts, r.err, "WHAT THE FUCK DID I DO WRONG: slice bounds out of range [3:2] with length 4 (c.arnoldc:6:8)\n");
    r = RUN("./rtprog chkslice3");
    CHECK_STR(ts, r.err, "WHAT THE FUCK DID I DO WRONG: slice bounds out of range [1:5] with length 4 (c.arnoldc:6:9)\n");
    r = RUN("./rtprog chknull");
    CHECK(ts, r.exited && r.exit_code == 1);
    CHECK_STR(ts, r.out, "x");
    CHECK_STR(ts, r.err, "WHAT THE FUCK DID I DO WRONG: null dereference (c.arnoldc:7:4)\n");
    r = RUN("./rtprog copy");
    CHECK_STR(ts, r.out, "1403\n");
#undef RUN
    compiler_free(&c);
}

/* ---- ICE path ---------------------------------------------------------------------------- */
static void test_ice(TestState *ts, const char *dir) {
    Compiler c;
    CcInfo cc;
    const char *csrc, *exe;
    size_t i;
    bool kept_note = false;
    new_compiler(&c);
    if (!cc_probe(&c, &cc)) {
        compiler_free(&c);
        return;
    }
    csrc = path_join(&c.arena, dir, "ice.c");
    exe = path_join(&c.arena, dir, "ice");
    write_text(csrc, "this is not C;\n");
    CHECK(ts, !cc_compile_and_link(&c, &cc, csrc, NULL, exe));
    CHECK(ts, has_diag(&c, DIAG_E0699));
    CHECK(ts, path_exists(csrc));
    for (i = 0; i < vec_len(c.diag.diags); i++) {
        Diagnostic *d = c.diag.diags[i];
        size_t k;
        if (d->code != DIAG_E0699) continue;
        CHECK(ts, strstr(d->msg, "I'M A CYBORG, NOT PERFECT") != NULL);
        for (k = 0; k < vec_len(d->notes); k++)
            if (strstr(d->notes[k].msg, csrc)) kept_note = true;
    }
    CHECK(ts, kept_note);
    compiler_free(&c);
    /* M5: a crash of the C compiler itself is E0639, not an arnoldc ICE */
    {
        ProcResult r;
        memset(&r, 0, sizeof r);
        r.spawned = true;
        r.exited = false;
        r.term_signal = 11;
        CHECK(ts, cc_crashed(&r));
        r.exited = true;
        r.exit_code = 254;
        r.err = (char *)"clang: error: clang frontend command failed due to signal (use -v to see invocation)\n";
        CHECK(ts, cc_crashed(&r));
        r.exit_code = 1;
        r.err = (char *)"x.c:3:1: internal compiler error: Segmentation fault\n";
        CHECK(ts, cc_crashed(&r));
        r.err = (char *)"cc1: out of memory allocating 65536 bytes\n";
        CHECK(ts, cc_crashed(&r));
        r.err = (char *)"x.c:1:1: error: unknown type name 'this'\n";
        CHECK(ts, !cc_crashed(&r));
        r.err = NULL;
        CHECK(ts, !cc_crashed(&r));
        r.exit_code = 0;
        r.err = (char *)"internal compiler error";
        CHECK(ts, !cc_crashed(&r)); /* it succeeded */
        r.spawned = false;
        r.exited = false;
        CHECK(ts, !cc_crashed(&r)); /* cannot start: E0699 */
    }
}

/* ---- driver_run end to end ------------------------------------------------------------- */
static int run_driver(Options *o, Compiler *c) {
    o->color = COLOR_NEVER;
    compiler_init(c, o);
    return driver_run(c);
}

static void test_driver_run(TestState *ts, const char *dir) {
    Compiler c;
    Options o;
    Arena a;
    ProcResult r;
    const char *prog, *hello, *out, *src_before, *src_after;
    int st;
    arena_init(&a, 0);
    prog = path_join(&a, dir, "prog");
    hello = path_join(&a, dir, "hello.arnoldc");
    write_text(prog, HELLO_SRC);
    write_text(hello, HELLO_SRC);
    src_before = read_text(&a, prog);

    /* `arnoldc prog` writes prog.out and leaves the source intact (§8 M0). */
    options_init(&o);
    o.input_path = prog;
    st = run_driver(&o, &c);
    if (st != 0) diag_flush(&c.diag, stderr);
    CHECK(ts, st == 0);
    out = arena_printf(&a, "%s.out", prog);
    CHECK(ts, path_exists(out));
    src_after = read_text(&a, prog);
    CHECK_STR(ts, src_after, src_before);
    r = sh(&c, out);
    CHECK_STR(ts, r.out, "hello world\n");
    CHECK(ts, c.temp_dir == NULL); /* removed after a successful build */
    compiler_free(&c);

    /* `arnoldc hello.arnoldc` writes ./hello; --keep-c keeps hello.c. */
    options_init(&o);
    o.input_path = hello;
    o.keep_c = true;
    st = run_driver(&o, &c);
    CHECK(ts, st == 0);
    CHECK(ts, path_exists(path_join(&a, dir, "hello")));
    CHECK(ts, path_exists(path_join(&a, dir, "hello.c")));
    compiler_free(&c);

    /* -o naming the input is E0632 and the source survives. */
    options_init(&o);
    o.input_path = prog;
    o.output_path = prog;
    st = run_driver(&o, &c);
    CHECK(ts, st == 1);
    CHECK(ts, has_diag(&c, DIAG_E0632));
    CHECK_STR(ts, read_text(&a, prog), src_before);
    compiler_free(&c);

    /* Missing input: E0630. */
    options_init(&o);
    o.input_path = path_join(&a, dir, "missing.arnoldc");
    st = run_driver(&o, &c);
    CHECK(ts, st == 1);
    CHECK(ts, has_diag(&c, DIAG_E0630));
    compiler_free(&c);

    /* declaim (M1): with ARNOLDC_DECLAIM=txt it writes <stem>.txt next to
     * the input; a missing input is E0630 like every other command. */
    options_init(&o);
    o.command = CMD_DECLAIM;
    o.input_path = path_join(&a, dir, "missing.arnoldc");
    st = run_driver(&o, &c);
    CHECK(ts, st == 1);
    CHECK(ts, has_diag(&c, DIAG_E0630));
    CHECK(ts, !has_diag(&c, DIAG_E0199));
    compiler_free(&c);

    /* --emit=c to a file. */
    options_init(&o);
    o.input_path = hello;
    o.emit = EMIT_C;
    o.output_path = path_join(&a, dir, "hello.gen.c");
    st = run_driver(&o, &c);
    CHECK(ts, st == 0);
    {
        char *txt = read_text(&a, o.output_path);
        CHECK(ts, txt && strstr(txt, "ar_rt_init") != NULL);
    }
    compiler_free(&c);

    /* --emit=c -o -: standard output, not a file named "-" (M4 audit: the
     * help says "to stdout or -o"; a stray "-" was left in a working dir). */
    {
        int saved = dup(1);
        const char *cap = path_join(&a, dir, "emit-dash.txt");
        int fd = open(cap, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        bool dash_before = access("-", F_OK) == 0;
        fflush(stdout);
        dup2(fd, 1);
        close(fd);
        options_init(&o);
        o.input_path = hello;
        o.emit = EMIT_C;
        o.output_path = "-";
        st = run_driver(&o, &c);
        fflush(stdout);
        dup2(saved, 1);
        close(saved);
        CHECK(ts, st == 0);
        {
            char *txt = read_text(&a, cap);
            CHECK(ts, txt && strstr(txt, "ar_rt_init") != NULL);
        }
        CHECK(ts, dash_before || access("-", F_OK) != 0);
        compiler_free(&c);
    }

    /* run: program output on our stdout (redirected here), status 0. */
    {
        int saved = dup(1);
        const char *cap = path_join(&a, dir, "run-out.txt");
        int fd = open(cap, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        fflush(stdout);
        dup2(fd, 1);
        close(fd);
        options_init(&o);
        o.command = CMD_RUN;
        o.input_path = hello;
        st = run_driver(&o, &c);
        fflush(stdout);
        dup2(saved, 1);
        close(saved);
        CHECK(ts, st == 0);
        CHECK_STR(ts, read_text(&a, cap), "hello world\n");
        compiler_free(&c);
    }
    arena_free(&a);
}

/* ---- the real binary (CLI) ------------------------------------------------------------- */
/* The same rules once more through ./arnoldc itself, so main.c's argument
 * handling is covered too. The Makefile passes the binary in $ARNOLDC; when it
 * is unset (test built by hand) this section is skipped with a note. */
static void test_cli(TestState *ts, const char *dir) {
    const char *bin = getenv("ARNOLDC");
    Compiler c;
    Arena *a;
    ProcResult r;
    const char *cli, *before, *icecc;
    if (!bin || !*bin) {
        printf("test_driver: note: $ARNOLDC not set, skipping the CLI tests\n");
        return;
    }
    new_compiler(&c);
    a = &c.arena;
    cli = path_join(a, dir, "cli");
    CHECK(ts, path_mkdir_p(a, cli, false));
    CHECK(ts, write_text(path_join(a, cli, "prog"), HELLO_SRC));
    CHECK(ts, write_text(path_join(a, cli, "hello.arnoldc"), HELLO_SRC));
    before = read_text(a, path_join(a, cli, "prog"));
#define CLI(fmt, ...) sh(&c, arena_printf(a, "cd '%s' && " fmt, cli, __VA_ARGS__))

    /* §8 M0: `arnoldc prog` (no extension) writes prog.out, source intact. */
    r = CLI("'%s' --plain prog", bin);
    CHECK(ts, r.exited && r.exit_code == 0);
    CHECK(ts, path_exists(path_join(a, cli, "prog.out")));
    CHECK_STR(ts, read_text(a, path_join(a, cli, "prog")), before);
    r = CLI("./prog.out%s", "");
    CHECK_STR(ts, r.out, "hello world\n");

    /* `-o` naming the input (spelled several ways) is E0632; source intact. */
    r = CLI("'%s' --plain prog -o prog", bin);
    CHECK(ts, r.exited && r.exit_code == 1 && r.err && strstr(r.err, "error[E0632]"));
    r = CLI("'%s' --plain prog -o ./././prog", bin);
    CHECK(ts, r.exited && r.exit_code == 1 && r.err && strstr(r.err, "error[E0632]"));
    r = CLI("ln -sf prog link && '%s' --plain prog -o link", bin);
    CHECK(ts, r.exited && r.exit_code == 1 && r.err && strstr(r.err, "error[E0632]"));
    CHECK_STR(ts, read_text(a, path_join(a, cli, "prog")), before);

    /* `arnoldc hello.arnoldc` writes ./hello; run and legacy -run work. */
    r = CLI("'%s' hello.arnoldc && ./hello", bin);
    CHECK_STR(ts, r.out, "hello world\n");
    r = CLI("'%s' run hello.arnoldc", bin);
    CHECK(ts, r.exited && r.exit_code == 0);
    CHECK_STR(ts, r.out, "hello world\n");
    r = CLI("'%s' -run hello.arnoldc", bin);
    CHECK(ts, r.exited && r.exit_code == 0);
    CHECK_STR(ts, r.out, "hello world\n");
    r = CLI("'%s' --plain --std=t1 run hello.arnoldc", bin); /* options before the subcommand */
    CHECK(ts, r.exited && r.exit_code == 0);
    CHECK_STR(ts, r.out, "hello world\n");

    /* M8: `explain` prints a code's explanation (any case; exit 0), an
     * unknown code is E0640 (exit 1), a usage error of fmt / explain
     * exits 2 (E0637). The fmt formatter itself is P1's (its own tests). */
    r = CLI("'%s' --plain explain e0101", bin);
    CHECK(ts, r.exited && r.exit_code == 0 && r.out && strncmp(r.out, "E0101: ", 7) == 0); /* --plain: no banner; "# " dropped */
    r = CLI("'%s' --plain explain E9999", bin);
    CHECK(ts, r.exited && r.exit_code == 1 && r.err && strstr(r.err, "error[E0640]"));
    r = CLI("'%s' --plain explain", bin);
    CHECK(ts, r.exited && r.exit_code == 2 && r.err && strstr(r.err, "error[E0637]"));
    r = CLI("'%s' --plain fmt --check --stdout hello.arnoldc", bin);
    CHECK(ts, r.exited && r.exit_code == 2 && r.err && strstr(r.err, "error[E0637]"));
    r = CLI("'%s' --plain fmt -O2 hello.arnoldc", bin);
    CHECK(ts, r.exited && r.exit_code == 2 && r.err && strstr(r.err, "error[E0637]"));

    /* An -o in a missing directory is the user's problem (E0631), not an ICE. */
    r = CLI("'%s' --plain hello.arnoldc -o no/such/dir/x", bin);
    CHECK(ts, r.exited && r.exit_code == 1 && r.err && strstr(r.err, "error[E0631]"));
    CHECK(ts, r.err && !strstr(r.err, "E0699"));

    /* ICE path: a cc that answers --version and builds the runtime but rejects
     * the generated program -> E0699 with cc's stderr and the kept .c path. */
    icecc = path_join(a, cli, "icecc.sh");
    CHECK(ts, write_text(icecc,
                         "#!/bin/sh\n"
                         "for a in \"$@\"; do\n"
                         "  case \"$a\" in --version|-dumpmachine|*arnold_rt*.c) exec cc \"$@\" ;; esac\n"
                         "done\n"
                         "echo 'icecc: error: simulated backend failure' >&2\n"
                         "exit 1\n"));
    CHECK(ts, chmod(icecc, 0755) == 0);
    r = CLI("'%s' --plain --cc=./icecc.sh hello.arnoldc -o ice", bin);
    CHECK(ts, r.exited && r.exit_code == 1);
    CHECK(ts, r.err && strstr(r.err, "error[E0699]") && strstr(r.err, "internal compiler error"));
    CHECK(ts, r.err && strstr(r.err, "simulated backend failure"));
    {
        const char *kept = r.err ? strstr(r.err, "the generated C was kept: ") : NULL;
        CHECK(ts, kept != NULL);
        if (kept) {
            const char *p = kept + strlen("the generated C was kept: ");
            const char *nl = strchr(p, '\n');
            char *path = arena_strndup(a, p, nl ? (size_t)(nl - p) : strlen(p));
            char *txt = read_text(a, path);
            CHECK(ts, txt && strstr(txt, "ar_rt_init") != NULL);
        }
    }
    CHECK(ts, !path_exists(path_join(a, cli, "ice")));

    /* M5: a cc that crashes like clang on records nested ~10,000 levels deep
     * by value -> E0639 naming the C compiler's limits, never "a bug in
     * arnoldc" (E0699); the .c is kept. */
    icecc = path_join(a, cli, "crashcc.sh");
    CHECK(ts, write_text(icecc,
                         "#!/bin/sh\n"
                         "for a in \"$@\"; do\n"
                         "  case \"$a\" in --version|-dumpmachine|*arnold_rt*.c) exec cc \"$@\" ;; esac\n"
                         "done\n"
                         "echo 'clang: error: unable to execute command: Illegal instruction: 4' >&2\n"
                         "echo 'clang: error: clang frontend command failed due to signal (use -v to see invocation)' >&2\n"
                         "exit 254\n"));
    CHECK(ts, chmod(icecc, 0755) == 0);
    r = CLI("'%s' --plain --cc=./crashcc.sh hello.arnoldc -o crash", bin);
    CHECK(ts, r.exited && r.exit_code == 1);
    CHECK(ts, r.err && strstr(r.err, "error[E0639]") && strstr(r.err, "crashed on the generated code"));
    CHECK(ts, r.err && !strstr(r.err, "E0699") && !strstr(r.err, "bug in arnoldc"));
    CHECK(ts, r.err && strstr(r.err, "limit of the C compiler") && strstr(r.err, "the generated C was kept: "));
    CHECK(ts, !path_exists(path_join(a, cli, "crash")));

    /* `run -o NAME` runs ./NAME, never a NAME found in $PATH (or nothing). */
    CHECK(ts, path_mkdir_p(a, path_join(a, cli, "fakebin"), false));
    CHECK(ts, write_text(path_join(a, cli, "fakebin/myprog2"), "#!/bin/sh\necho WRONG PROGRAM FROM PATH\n"));
    CHECK(ts, chmod(path_join(a, cli, "fakebin/myprog2"), 0755) == 0);
    r = CLI("'%s' --plain run hello.arnoldc -o myprog", bin);
    CHECK(ts, r.exited && r.exit_code == 0);
    CHECK_STR(ts, r.out, "hello world\n");
    r = CLI("PATH=\"$PWD/fakebin:$PATH\" '%s' --plain run hello.arnoldc -o myprog2", bin);
    CHECK(ts, r.exited && r.exit_code == 0);
    CHECK_STR(ts, r.out, "hello world\n");
    r = CLI("'%s' --plain run hello.arnoldc -o -foo", bin);
    CHECK(ts, r.exited && r.exit_code == 0);
    CHECK_STR(ts, r.out, "hello world\n");

    /* Paths starting with '-' reach cc as files, not options (no E0699). */
    r = CLI("cp hello.arnoldc ./-x.arnoldc && '%s' --plain build --keep-c -- -x.arnoldc && ./-x", bin);
    CHECK(ts, r.exited && r.exit_code == 0);
    CHECK_STR(ts, r.out, "hello world\n");
    CHECK(ts, path_exists(path_join(a, cli, "-x.c")));
    r = CLI("'%s' --plain build hello.arnoldc --keep-c -o -lfoo && ./-lfoo", bin);
    CHECK(ts, r.exited && r.exit_code == 0);
    CHECK_STR(ts, r.out, "hello world\n");
    CHECK(ts, path_exists(path_join(a, cli, "-lfoo.c")));

    /* `run rt.arnoldc` with a cold cache, and with no cache at all: the
     * program's temp files cannot collide with the runtime's (<tmp>/rt). */
    r = CLI("cp hello.arnoldc rt.arnoldc && XDG_CACHE_HOME=\"$PWD/xdg-cold\" '%s' --plain run rt.arnoldc", bin);
    CHECK(ts, r.exited && r.exit_code == 0);
    CHECK_STR(ts, r.out, "hello world\n");
    r = CLI("cp hello.arnoldc arnold_rt.o.arnoldc && XDG_CACHE_HOME= HOME=\"$PWD/hello.arnoldc/home\" "
            "'%s' --plain run rt.arnoldc && XDG_CACHE_HOME= HOME=\"$PWD/hello.arnoldc/home\" '%s' --plain run arnold_rt.o.arnoldc",
            bin, bin);
    CHECK(ts, r.exited && r.exit_code == 0);
    CHECK_STR(ts, r.out, "hello world\nhello world\n");

    /* An empty -o is a command-line error, not an ICE. */
    r = CLI("'%s' --plain hello.arnoldc -o ''", bin);
    CHECK(ts, r.exited && r.exit_code == 1 && r.err && strstr(r.err, "error[E0637]"));
    CHECK(ts, r.err && !strstr(r.err, "E0699"));

    /* HOME below a regular file (hello.arnoldc/home) can never be created,
     * not even by root (ENOTDIR), so these cases have no cache however the
     * suite is run (a root container can create /nonexistent). */
    /* Without a writable cache the runtime is built in the temp dir silently
     * (W0638 is off by default), so -Werror does not fail a good program;
     * when W0638 is enabled and promoted, nothing is built or run. */
    r = CLI("rm -f nocache && XDG_CACHE_HOME= HOME=\"$PWD/hello.arnoldc/home\" '%s' --plain -Werror hello.arnoldc -o nocache "
            "&& ./nocache", bin);
    CHECK(ts, r.exited && r.exit_code == 0 && r.err && r.err[0] == '\0');
    CHECK_STR(ts, r.out, "hello world\n");
    r = CLI("XDG_CACHE_HOME= HOME=\"$PWD/hello.arnoldc/home\" '%s' --plain -Werror -Wruntime-cache hello.arnoldc -o nocache2", bin);
    CHECK(ts, r.exited && r.exit_code == 1 && r.err && strstr(r.err, "error[W0638]"));
    CHECK(ts, !path_exists(path_join(a, cli, "nocache2")));
    r = CLI("XDG_CACHE_HOME= HOME=\"$PWD/hello.arnoldc/home\" '%s' --plain -Werror -Wruntime-cache run hello.arnoldc", bin);
    CHECK(ts, r.exited && r.exit_code == 1 && r.out && r.out[0] == '\0');

    /* M6: the (formerly planned) flags work; values glued or separate */
    r = CLI("rm -f hello.o && '%s' --plain -I inc -D FOO=1 --main -c hello.arnoldc && test -s hello.o", bin);
    CHECK(ts, r.exited && r.exit_code == 0 && r.err && r.err[0] == '\0');
    r = CLI("'%s' --plain --main hello.arnoldc -o x", bin);
    CHECK(ts, r.exited && r.exit_code == 1 && r.err && strstr(r.err, "error[E0637]") && strstr(r.err, "`--main` only applies with `-c`"));
    r = CLI("'%s' --plain -D 9bad hello.arnoldc -o x", bin);
    CHECK(ts, r.exited && r.exit_code == 1 && r.err && strstr(r.err, "error[E0637]: invalid -D `9bad`"));
    r = CLI("'%s' --plain -D X=99999999999999999999 hello.arnoldc -o x", bin);
    CHECK(ts, r.exited && r.exit_code == 1 && r.err && strstr(r.err, "error[E0637]") && strstr(r.err, "out of range"));
    r = CLI("'%s' --plain -c run hello.arnoldc", bin);
    CHECK(ts, r.exited && r.exit_code == 1 && r.err && strstr(r.err, "error[E0637]"));
    r = CLI("'%s' --plain --emit-header=h.h --emit=lir hello.arnoldc", bin);
    CHECK(ts, r.exited && r.exit_code == 1 && r.err && strstr(r.err, "error[E0637]") && strstr(r.err, "--emit-header"));
    r = CLI("'%s' --plain -I", bin);
    CHECK(ts, r.exited && r.exit_code == 1 && r.err && strstr(r.err, "`-I` needs a value"));

    /* M4 (§2 checks policy): --checked by default at -O0, --unchecked at -O1
     * / -O2; the flags override the level (the last one wins); division by
     * zero is checked in every mode. The LIR shows the checks. */
    CHECK(ts, write_text(path_join(a, cli, "oob.arnoldc"),
                         "IT'S SHOWTIME\nHEY CHRISTMAS TREE a: [3]i32\nHEY CHRISTMAS TREE i: i32 YOU SET US UP 3\n"
                         "HEY CHRISTMAS TREE z: i32\nTALK TO THE HAND \"in\"\nBECAUSE I'M GOING TO SAY PLEASE i == 4\n"
                         "TALK TO THE HAND 1 / z\nYOU HAVE NO RESPECT FOR LOGIC\n"
                         "GET TO THE CHOPPER a[i] HERE IS MY INVITATION 1\nTALK TO THE HAND \"out\"\nYOU HAVE BEEN TERMINATED\n"));
    {
        static const struct { const char *flags; bool checked; } modes[] = {
            {"", true},           {"-O0", true},          {"-O1", false},          {"-O2", false},
            {"--unchecked", false}, {"-O2 --checked", true}, {"--checked -O1", true}, {"-O0 --unchecked", false},
            {"--checked --unchecked", false}, {"-O2 --unchecked --checked", true},
        };
        size_t k;
        for (k = 0; k < sizeof modes / sizeof modes[0]; k++) {
            r = CLI("'%s' --plain --emit=lir %s oob.arnoldc", bin, modes[k].flags);
            CHECK(ts, r.exited && r.exit_code == 0);
            CHECK(ts, r.out && (strstr(r.out, "check index") != NULL) == modes[k].checked);
            CHECK(ts, r.out && strstr(r.out, "(div i32") != NULL); /* ar_div_i32: always checked */
            if (!r.out || (strstr(r.out, "check index") != NULL) != modes[k].checked)
                fprintf(stderr, "check mode `%s`: want %s\n%s", modes[k].flags, modes[k].checked ? "checked" : "unchecked",
                        r.out ? r.out : "");
        }
        r = CLI("'%s' --plain run oob.arnoldc", bin);
        CHECK(ts, r.exited && r.exit_code == 1);
        CHECK_STR(ts, r.out, "in\n");
        CHECK_STR(ts, r.err, "WHAT THE FUCK DID I DO WRONG: index out of bounds: index 3, length 3 (oob.arnoldc:9:21)\n");
        r = CLI("'%s' --plain -O2 --checked run oob.arnoldc", bin);
        CHECK(ts, r.exited && r.exit_code == 1);
        CHECK_STR(ts, r.err, "WHAT THE FUCK DID I DO WRONG: index out of bounds: index 3, length 3 (oob.arnoldc:9:21)\n");
        r = CLI("'%s' --plain --help", bin);
        CHECK(ts, r.out && strstr(r.out, "--checked | --unchecked"));
    }
    /* `run file -- args`: main's args: []str, args[0] the program path */
    CHECK(ts, write_text(path_join(a, cli, "echo.arnoldc"),
                         "IT'S SHOWTIME\nGIVE THESE PEOPLE AIR i32\n"
                         "I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE argv: []str\n"
                         "TWO WEEKS i: usize FROM 1 UNTIL argv.len\nTALK TO THE HAND i, \"=\", argv[i], \"|\"\nCHILL\n"
                         "I'LL BE BACK I'M A COP YOU IDIOT(i32, argv.len)\nYOU HAVE BEEN TERMINATED\n"));
    r = CLI("'%s' --plain run echo.arnoldc -- one 'two three' '' --flag", bin);
    CHECK(ts, r.exited && r.exit_code == 5);
    CHECK_STR(ts, r.out, "1=one|\n2=two three|\n3=|\n4=--flag|\n");
    r = CLI("'%s' --plain echo.arnoldc -o echo && ./echo x", bin);
    CHECK(ts, r.exited && r.exit_code == 2);
    CHECK_STR(ts, r.out, "1=x|\n");

    /* SIGTERM while cc builds the runtime: no stray .tmp in the cache, no
     * temp dir left behind, and we die by the signal. */
    CHECK(ts, write_text(path_join(a, cli, "slowcc.sh"),
                         "#!/bin/sh\nfor a in \"$@\"; do [ \"$a\" = -c ] && sleep 3; done\nexec cc \"$@\"\n"));
    CHECK(ts, chmod(path_join(a, cli, "slowcc.sh"), 0755) == 0);
    /* (`;` first: CLI's `cd ... &&` must not become part of the async list) */
    r = CLI("mkdir -p sigtmp; TMPDIR=\"$PWD/sigtmp\" XDG_CACHE_HOME=\"$PWD/sigxdg\" "
            "'%s' --plain --cc=./slowcc.sh hello.arnoldc -o sigout & p=$!; sleep 1; kill -TERM $p; wait $p; "
            "echo \"rc=$?\"; ls -A sigtmp sigxdg/arnoldc", bin);
    CHECK(ts, r.out && strstr(r.out, "rc=143"));
    CHECK(ts, r.out && !strstr(r.out, ".tmp-") && !strstr(r.out, "arnoldc-"));
    CHECK(ts, !path_exists(path_join(a, cli, "sigout")));
    if (r.out && (!strstr(r.out, "rc=143") || strstr(r.out, ".tmp-") || strstr(r.out, "arnoldc-")))
        fprintf(stderr, "signal cleanup:\n%s%s", r.out, r.err ? r.err : "");

    /* No C compiler: E0633 with an install hint. */
    r = CLI("'%s' --plain --cc=./no-such-cc hello.arnoldc -o nocc", bin);
    CHECK(ts, r.exited && r.exit_code == 1 && r.err && strstr(r.err, "error[E0633]"));
    CHECK(ts, r.err && (strstr(r.err, "xcode-select --install") || strstr(r.err, "build-essential")));
#undef CLI
    compiler_free(&c);
}

/* ---- M6: link plans, link-error translation, objects and the archive ------------- */

/* Real linker stderr, captured verbatim (Apple ld-prime on macOS arm64,
 * Xcode 16+; GNU ld 2.44 / gcc 14 on Debian arm64; lld). */
static const char APPLE_UNDEF[] =
    "Undefined symbols for architecture arm64:\n"
    "  \"_fooz_var\", referenced from:\n"
    "      _main in u-74b9e7.o\n"
    "  \"_sqrtx\", referenced from:\n"
    "      _main in u-74b9e7.o\n"
    "ld: symbol(s) not found for architecture arm64\n"
    "clang: error: linker command failed with exit code 1 (use -v to see invocation)\n";
static const char APPLE_NOLIB[] =
    "ld: library 'nosuchlib' not found\n"
    "clang: error: linker command failed with exit code 1 (use -v to see invocation)\n";
static const char APPLE_DUP[] =
    "duplicate symbol '_dup' in:\n"
    "    /private/var/folders/yb/T/a-dd9295.o\n"
    "    /private/var/folders/yb/T/b-a6037a.o\n"
    "ld: 1 duplicate symbols\n"
    "clang: error: linker command failed with exit code 1 (use -v to see invocation)\n";
static const char GNU_UNDEF[] =
    "/usr/bin/ld: /tmp/cchQVN6l.o: in function `main':\n"
    "u.c:(.text+0xc): undefined reference to `sqrtx'\n"
    "/usr/bin/ld: u.c:(.text+0x18): undefined reference to `fooz_var'\n"
    "/usr/bin/ld: u.c:(.text+0x1c): undefined reference to `fooz_var'\n"
    "collect2: error: ld returned 1 exit status\n";
static const char GNU_NOLIB[] =
    "/usr/bin/ld: cannot find -lnosuchlib: No such file or directory\n"
    "collect2: error: ld returned 1 exit status\n";
static const char GNU_DUP[] =
    "/usr/bin/ld: /tmp/ccXuaagb.o: in function `dup':\n"
    "b.c:(.text+0x0): multiple definition of `dup'; /tmp/ccLcPBzp.o:a.c:(.text+0x0): first defined here\n"
    "collect2: error: ld returned 1 exit status\n";
static const char LLD_UNDEF[] =
    "ld.lld: error: undefined symbol: sqrtx\n"
    ">>> referenced by u.c\n"
    ">>>               /tmp/u-1.o:(main)\n"
    "clang: error: linker command failed with exit code 1 (use -v to see invocation)\n";
static const char GNU_UNDEF_NEWQUOTES[] = "u.c:(.text+0xc): undefined reference to 'sqrtx'\n";

static size_t count_code(const Compiler *c, DiagCode code) {
    size_t i, n = 0;
    for (i = 0; i < vec_len(c->diag.diags); i++)
        if (c->diag.diags[i]->code == code) n++;
    return n;
}

static void test_m6_link_errors(TestState *ts) {
    Compiler c;
    CcExternSym ex[3];
    const char *mlib[1];
    mlib[0] = "m";
    memset(ex, 0, sizeof ex);
    ex[0].name = "sqrtx";
    ex[0].span = span_make(1, 0, 4);
    ex[1].name = "fooz_var";
    ex[1].span = span_make(1, 10, 14);
    ex[2].name = "sqrtx"; /* a second declaration of the same symbol */
    ex[2].span = span_make(1, 20, 24);
    {
        static const char *const samples[] = {APPLE_UNDEF, GNU_UNDEF};
        size_t k;
        for (k = 0; k < 2; k++) {
            new_compiler(&c);
            CHECK(ts, cc_report_link_failure(&c, samples[k], ex, 3));
            CHECK(ts, count_code(&c, DIAG_E0610) == 2); /* each symbol once (fooz_var twice in GNU) */
            CHECK(ts, count_code(&c, DIAG_E0699) == 0 && count_code(&c, DIAG_E0611) == 0);
            /* reported at the first declaration, noting the second */
            {
                size_t i, j;
                bool at_first = false, noted = false;
                for (i = 0; i < vec_len(c.diag.diags); i++) {
                    if (c.diag.diags[i]->span.lo != 0) continue;
                    at_first = true;
                    for (j = 0; j < vec_len(c.diag.diags[i]->notes); j++)
                        if (c.diag.diags[i]->notes[j].span.lo == 20) noted = true;
                }
                CHECK(ts, at_first && noted);
            }
            compiler_free(&c);
        }
    }
    /* lld and newer GNU quoting */
    new_compiler(&c);
    CHECK(ts, cc_report_link_failure(&c, LLD_UNDEF, ex, 2));
    CHECK(ts, count_code(&c, DIAG_E0610) == 1);
    compiler_free(&c);
    new_compiler(&c);
    CHECK(ts, cc_report_link_failure(&c, GNU_UNDEF_NEWQUOTES, ex, 2));
    CHECK(ts, count_code(&c, DIAG_E0610) == 1);
    compiler_free(&c);
    /* an undefined symbol no extern declares: the internal-error path */
    new_compiler(&c);
    CHECK(ts, !cc_report_link_failure(&c, APPLE_UNDEF, ex, 1));
    CHECK(ts, count_code(&c, DIAG_E0610) == 1 && count_code(&c, DIAG_E0699) == 1);
    compiler_free(&c);
    new_compiler(&c);
    CHECK(ts, !cc_report_link_failure(&c, GNU_UNDEF, NULL, 0));
    CHECK(ts, count_code(&c, DIAG_E0699) == 1 && count_code(&c, DIAG_E0610) == 0);
    compiler_free(&c);
    /* M6 review: an undefined symbol that only ANOTHER input references (a
     * library's own dependency: a forgotten second -l) is the user's link
     * line, E0611 naming the referrer - the ICE stays for the generated
     * object's references (and for referrers the linker did not name) */
    {
        static const char *const own[] = {"/tmp/arnoldc-1/w/w.o"};
        static const char *const libdep[] = {
            "Undefined symbols for architecture arm64:\n"
            "  \"_needs_dep\", referenced from:\n"
            "      _wrapper in libw.a[2](w.o)\n"
            "ld: symbol(s) not found for architecture arm64\n",
            "/usr/bin/ld: ./libw.a(w.o): in function `wrapper':\n"
            "w.c:(.text+0x10): undefined reference to `needs_dep'\n"
            "collect2: error: ld returned 1 exit status\n",
            "/usr/bin/ld: ./libw.a(w.o):(.data+0x0): undefined reference to `needs_dep'\n",
            ("ld.lld: error: undefined symbol: needs_dep\n"
             ">>> referenced by w.c\n"
             ">>>               w.o:(wrapper) in archive ./libw.a\n"),
        };
        static const char *const ours[] = {
            "Undefined symbols for architecture arm64:\n"
            "  \"_ghost\", referenced from:\n"
            "      _wrapper in libw.a[2](w.o)\n"
            "      _main in w.o\n",
            "/usr/bin/ld: /tmp/arnoldc-1/w/w.o: in function `main':\n"
            "w.arnoldc:3:(.text+0x8): undefined reference to `ghost'\n",
            "/usr/bin/ld: /tmp/arnoldc-1/w/w.o:(.data.rel+0x0): undefined reference to `ghost'\n",
            ("ld.lld: error: undefined symbol: ghost\n>>> referenced by w.arnoldc:3\n"
             ">>>               /tmp/arnoldc-1/w/w.o:(main)\n"),
            "u.c:(.text+0xc): undefined reference to `ghost'\n", /* no referrer named */
        };
        size_t k;
        for (k = 0; k < sizeof libdep / sizeof libdep[0]; k++) {
            new_compiler(&c);
            CHECK(ts, cc_report_link_failure_from(&c, libdep[k], own, 1, ex, 3));
            CHECK(ts, count_code(&c, DIAG_E0611) == 1 && count_code(&c, DIAG_E0699) == 0 &&
                          count_code(&c, DIAG_E0610) == 0);
            CHECK(ts, vec_len(c.diag.diags) == 1 && strstr(c.diag.diags[0]->msg, "`needs_dep`") &&
                          vec_len(c.diag.diags[0]->notes) >= 1 && strstr(c.diag.diags[0]->notes[0].msg, "w.o"));
            compiler_free(&c);
        }
        for (k = 0; k < sizeof ours / sizeof ours[0]; k++) {
            new_compiler(&c);
            CHECK(ts, !cc_report_link_failure_from(&c, ours[k], own, 1, ex, 3));
            CHECK(ts, count_code(&c, DIAG_E0699) == 1 && count_code(&c, DIAG_E0611) == 0);
            compiler_free(&c);
        }
    }
    /* linear in the number of externs (generated bindings declare 10^4+) */
    {
        CcExternSym *many = NULL;
        size_t k, n = 60000;
        new_compiler(&c);
        for (k = 0; k < n; k++) {
            CcExternSym x;
            memset(&x, 0, sizeof x);
            x.name = arena_printf(&c.arena, "fn%zu", k % (n / 3)); /* every name declared three times */
            x.span = span_make(1, (uint32_t)k, (uint32_t)k + 1);
            vec_push(&c.arena, many, x);
        }
        CHECK(ts, cc_report_link_failure(&c, "x.c:(.text+0x1): undefined reference to `fn7'\n", many, n));
        CHECK(ts, count_code(&c, DIAG_E0610) == 1 && vec_len(c.diag.diags) == 1 &&
                      c.diag.diags[0]->span.lo == 7 && vec_len(c.diag.diags[0]->notes) >= 2);
        compiler_free(&c);
    }
    /* other link failures are E0611, never an ICE */
    {
        static const char *const others[] = {APPLE_NOLIB, APPLE_DUP, GNU_NOLIB, GNU_DUP, "ld: something else\n"};
        size_t k;
        for (k = 0; k < sizeof others / sizeof others[0]; k++) {
            new_compiler(&c);
            CHECK(ts, cc_report_link_failure(&c, others[k], ex, 3));
            CHECK(ts, count_code(&c, DIAG_E0611) == 1 && count_code(&c, DIAG_E0699) == 0 &&
                          count_code(&c, DIAG_E0610) == 0);
            compiler_free(&c);
        }
    }
    /* a missing @link library is reported at the extern that names it */
    {
        static const char *const nolib[] = {APPLE_NOLIB, GNU_NOLIB};
        StrId *libs = NULL;
        CcExternSym ext;
        size_t k;
        memset(&ext, 0, sizeof ext);
        ext.name = "frob";
        ext.span = span_make(1, 30, 34);
        for (k = 0; k < 2; k++) {
            new_compiler(&c);
            libs = NULL;
            vec_push(&c.arena, libs, "nosuchlib");
            ext.libs = (const char *const *)libs;
            CHECK(ts, cc_report_link_failure(&c, nolib[k], &ext, 1));
            CHECK(ts, count_code(&c, DIAG_E0611) == 1 && vec_len(c.diag.diags) == 1 &&
                          c.diag.diags[0]->span.lo == 30 && strstr(c.diag.diags[0]->msg, "-lnosuchlib"));
            compiler_free(&c);
        }
    }
    /* the libm help */
    {
        CcExternSym sq;
        StrBuf sb;
        memset(&sq, 0, sizeof sq);
        sq.name = "sqrt";
        sq.span = span_make(1, 0, 4);
        sq.libs = NULL;
        new_compiler(&c);
        CHECK(ts, cc_report_link_failure(&c, "u.c:(.text+0xc): undefined reference to `sqrt'\n", &sq, 1));
        strbuf_init(&sb, &c.arena);
        CHECK(ts, count_code(&c, DIAG_E0610) == 1);
        CHECK(ts, vec_len(c.diag.diags) == 1 && vec_len(c.diag.diags[0]->notes) >= 1);
        {
            size_t i;
            bool lm = false;
            for (i = 0; vec_len(c.diag.diags) && i < vec_len(c.diag.diags[0]->notes); i++)
                if (strstr(c.diag.diags[0]->notes[i].msg, "-lm")) lm = true;
            CHECK(ts, lm);
        }
        compiler_free(&c);
    }
    (void)mlib;
}

static void test_m6_link_plan(TestState *ts) {
    Compiler c;
    CcInfo cc;
    LinkPlan plan;
    const char **argv;
    StrBuf sb;
    size_t i;
    new_compiler(&c);
    memset(&cc, 0, sizeof cc);
    cc.path = "/usr/bin/cc";
    cc.family = CC_CLANG;
    CHECK_STR(ts, cc_builtin_redecl_flag(&cc), "-Wno-incompatible-library-redeclaration");
    cc.family = CC_GCC;
    CHECK_STR(ts, cc_builtin_redecl_flag(&cc), "-Wno-builtin-declaration-mismatch");
    cc.family = CC_UNKNOWN;
    CHECK(ts, cc_builtin_redecl_flag(&cc) == NULL);
    cc.family = CC_CLANG;
    memset(&plan, 0, sizeof plan);
    vec_push(&c.arena, plan.inputs, "prog.o");
    vec_push(&c.arena, plan.inputs, "-weird.o");
    vec_push(&c.arena, plan.lib_dirs, "/opt/lib");
    vec_push(&c.arena, plan.libs, "m");
    vec_push(&c.arena, plan.libs, "z");
    plan.runtime = "/cache/rt-1/libarnold_rt.a";
    plan.need_libm = true;
    argv = cc_link_plan_argv(&c, &cc, &plan, "out");
    strbuf_init(&sb, &c.arena);
    for (i = 0; argv[i]; i++) strbuf_printf(&sb, "%s%s", i ? " " : "", argv[i]);
    /* objects, then -L, then -l in order, then the archive, then -lm */
    CHECK_STR(ts, strbuf_cstr(&sb), "/usr/bin/cc ./prog.o ./-weird.o -L/opt/lib -lm -lz /cache/rt-1/libarnold_rt.a -lm -o ./out");
    compiler_free(&c);
}

/* -c objects without the driver: hand-written "generated" C with an
 * exported function, compiled with cc_compile_object, archived runtime,
 * and a C host linking two such objects (static names do not clash). */
/* ---- M6 driver review findings (-g, output identity, flag x mode rules,
 * header-only libraries, the runtime key's environment, --cc / CC paths) */
static void test_m6_driver_rules(TestState *ts, const char *dir) {
    const char *bin = getenv("ARNOLDC");
    Compiler c;
    Arena *a;
    ProcResult r;
    const char *wd;
    if (!bin || !*bin) return;
    new_compiler(&c);
    a = &c.arena;
    wd = path_join(a, dir, "m6drv");
    CHECK(ts, path_mkdir_p(a, wd, false));
    CHECK(ts, write_text(path_join(a, wd, "hello.arnoldc"), HELLO_SRC));
    CHECK(ts, write_text(path_join(a, wd, "lib.arnoldc"),
                         "@export(\"lib_twice\")\nLISTEN TO ME VERY CAREFULLY twice(x: i32) GIVE THESE PEOPLE AIR i32\n"
                         "    I'LL BE BACK x * 2\nHASTA LA VISTA, BABY\n"));
#define W(fmt, ...) sh(&c, arena_printf(a, "cd '%s' && " fmt, wd, __VA_ARGS__))

    /* (1) -g: debug info that a debugger can use, independent of the temp
     * dir. Two builds of one program to one name are identical (macOS: the
     * debug map is relative to the temp dir with timestamp 0, and the DWARF
     * is in OUT.dSYM; elsewhere the DWARF is in the executable). */
    r = W("'%s' --plain -g hello.arnoldc -o gdet && cp gdet gdet.1 && '%s' --plain -g hello.arnoldc -o gdet && cmp gdet gdet.1 "
          "&& ./gdet", bin, bin);
    CHECK(ts, r.exited && r.exit_code == 0 && r.err && !strstr(r.err, "W0628"));
    CHECK_STR(ts, r.out, "hello world\n");
    r = W("'%s' --plain -g -c lib.arnoldc -o gd.o && cp gd.o gd1.o && '%s' --plain -g -c lib.arnoldc -o gd.o && cmp gd.o gd1.o "
          "&& grep -q lib.arnoldc gd.o && grep -q arnoldc-tmp gd.o", bin, bin);
    CHECK(ts, r.exited && r.exit_code == 0);
#if defined(__APPLE__)
    CHECK(ts, path_is_dir(path_join(a, wd, "gdet.dSYM")));
    r = W("grep -q hello.arnoldc gdet.dSYM/Contents/Resources/DWARF/gdet && cp gdet.dSYM/Contents/Resources/DWARF/gdet d1 && "
          "rm -rf gdet.dSYM && '%s' --plain -g hello.arnoldc -o gdet && cmp gdet.dSYM/Contents/Resources/DWARF/gdet d1", bin);
    CHECK(ts, r.exited && r.exit_code == 0);
    /* dsymutil failing is a warning (W0628), the executable stays; under
     * -Werror nothing is left behind */
    CHECK(ts, path_mkdir_p(a, path_join(a, wd, "fakedsym"), false));
    CHECK(ts, write_text(path_join(a, wd, "fakedsym/cc"), "#!/bin/sh\nexec cc \"$@\"\n"));
    CHECK(ts, write_text(path_join(a, wd, "fakedsym/dsymutil"), "#!/bin/sh\necho 'error: no dsym today' >&2\nexit 1\n"));
    r = W("chmod +x fakedsym/cc fakedsym/dsymutil && '%s' --plain -g --cc=fakedsym/cc hello.arnoldc -o nodsym && ./nodsym", bin);
    CHECK(ts, r.exited && r.exit_code == 0 && r.err && strstr(r.err, "warning[W0628]") && strstr(r.err, "no dsym today"));
    /* the help says what is wrong: a dsymutil that fails is not missing */
    CHECK(ts, r.err && strstr(r.err, "dsymutil was found but failed") && !strstr(r.err, "xcode-select"));
    CHECK_STR(ts, r.out, "hello world\n");
    /* no dsymutil at all (none next to cc, none in PATH): install the tools */
    CHECK(ts, path_mkdir_p(a, path_join(a, wd, "nodsymdir"), false));
    CHECK(ts, write_text(path_join(a, wd, "nodsymdir/cc"), "#!/bin/sh\nexec /usr/bin/cc \"$@\"\n"));
    r = W("chmod +x nodsymdir/cc && env PATH=/nonexistent-arnoldc AR=/usr/bin/ar '%s' --plain -g --cc=nodsymdir/cc "
          "hello.arnoldc -o nodsym3 && ./nodsym3", bin);
    CHECK(ts, r.exited && r.exit_code == 0 && r.err && strstr(r.err, "warning[W0628]") && strstr(r.err, "xcode-select") &&
                  !strstr(r.err, "found but failed"));
    r = W("'%s' --plain -Werror -g --cc=fakedsym/cc hello.arnoldc -o nodsym2", bin);
    CHECK(ts, r.exited && r.exit_code == 1 && r.err && strstr(r.err, "error[W0628]"));
    CHECK(ts, !path_exists(path_join(a, wd, "nodsym2")));
    /* the .dSYM is an output too */
    r = W("'%s' --plain -g hello.arnoldc -o hx --emit-header=hx.dSYM", bin);
    CHECK(ts, r.exited && r.exit_code == 1 && r.err && strstr(r.err, "error[E0637]") && strstr(r.err, "debug symbols"));
#endif

    /* (3) two outputs of one run never name the same file (E0637), by
     * identity: textually, through `..` of an existing directory, through a
     * symlink, and whether or not the file exists yet */
    {
        static const char *const clashes[] = {
            "-c hello.arnoldc -o same.o --emit-header=same.o",
            "hello.arnoldc -o p --keep-c --emit-header=p.c",
            "--emit=c hello.arnoldc -o q.h --emit-header=q.h",
            "--emit=c hello.arnoldc -o q.h --emit-header=sub/../q.h",
            "--emit=c hello.arnoldc -o q.h --emit-header=./nosuchdir/../q.h",
            "-c hello.arnoldc -o zz.h --emit-header=link.h",
            "-c hello.arnoldc -o exists.o --emit-header=exists-link.h",
            "-c --keep-c hello.arnoldc -o k.o --emit-header=k.o.c",
        };
        size_t k;
        CHECK(ts, path_mkdir_p(a, path_join(a, wd, "sub"), false));
        r = W("ln -sf zz.h link.h && : > exists.o && ln -sf exists.o exists-link.h%s", "");
        CHECK(ts, r.exited && r.exit_code == 0);
        for (k = 0; k < sizeof clashes / sizeof clashes[0]; k++) {
            r = W("'%s' --plain %s", bin, clashes[k]);
            if (!(r.exited && r.exit_code == 1 && r.err && strstr(r.err, "error[E0637]") && strstr(r.err, "same file")))
                fprintf(stderr, "no clash reported for `%s`:\n%s", clashes[k], r.err ? r.err : "");
            CHECK(ts, r.exited && r.exit_code == 1 && r.err && strstr(r.err, "error[E0637]") && strstr(r.err, "same file"));
        }
        CHECK(ts, !path_exists(path_join(a, wd, "same.o")) && !path_exists(path_join(a, wd, "zz.h")));
        CHECK_STR(ts, read_text(a, path_join(a, wd, "exists.o")), "");
#if defined(__APPLE__)
        /* names that differ only in case are one file on a case-insensitive
         * volume (APFS by default), also before either exists */
        r = W("rm -f CaseProbe caseprobe && : > CaseProbe && test -e caseprobe && rm -f CaseProbe%s", "");
        if (r.exited && r.exit_code == 0) {
            static const char *const case_clashes[] = {
                "-c lib.arnoldc -o out.o --emit-header=OUT.O",
                "-c lib.arnoldc -o LIB.H --emit-header=lib.h",
                "-g hello.arnoldc -o h3 --keep-c --emit-header=H3.C",
                "-g hello.arnoldc -o h4 --emit-header=H4.dsym",
                "-c lib.arnoldc -o cs.o --emit-header=SUB/../CS.O",
            };
            for (k = 0; k < sizeof case_clashes / sizeof case_clashes[0]; k++) {
                r = W("rm -f out.o OUT.O lib.h h3 h3.c h4 cs.o && '%s' --plain %s", bin, case_clashes[k]);
                if (!(r.exited && r.exit_code == 1 && r.err && strstr(r.err, "error[E0637]") && strstr(r.err, "same file")))
                    fprintf(stderr, "no case clash reported for `%s`:\n%s", case_clashes[k], r.err ? r.err : "");
                CHECK(ts, r.exited && r.exit_code == 1 && r.err && strstr(r.err, "error[E0637]") && strstr(r.err, "same file"));
            }
            CHECK(ts, !path_exists(path_join(a, wd, "out.o")) && !path_exists(path_join(a, wd, "lib.h")));
            /* names that differ in more than case are still distinct */
            r = W("'%s' --plain -c lib.arnoldc -o out1.o --emit-header=OUT2.H && test -s out1.o && test -s OUT2.H", bin);
            CHECK(ts, r.exited && r.exit_code == 0);
        }
#endif
        /* --emit-header=- is an error (headers are files), unlike -o - */
        r = W("'%s' --plain -c hello.arnoldc --emit-header=-", bin);
        CHECK(ts, r.exited && r.exit_code == 1 && r.err && strstr(r.err, "error[E0637]") && strstr(r.err, "--emit-header=-"));
        CHECK(ts, !path_exists(path_join(a, wd, "-")));
        /* distinct outputs are fine */
        r = W("'%s' --plain -c hello.arnoldc -o d.o --emit-header=d.h --keep-c && test -s d.o && test -s d.h && test -s d.o.c", bin);
        CHECK(ts, r.exited && r.exit_code == 0);
    }

    /* (4) --emit-header alone on a library (no IT'S SHOWTIME): no W0504,
     * so -Werror writes the header */
    r = W("rm -f lib.h && '%s' --plain -Werror lib.arnoldc --emit-header=lib.h && test -s lib.h", bin);
    CHECK(ts, r.exited && r.exit_code == 0 && r.err && r.err[0] == '\0');
    CHECK(ts, !path_exists(path_join(a, wd, "lib")));
    r = W("'%s' --plain -Werror check -c lib.arnoldc", bin);
    CHECK(ts, r.exited && r.exit_code == 0 && r.err && r.err[0] == '\0');
    /* an executable is still a program: W0504 */
    r = W("'%s' --plain -Werror lib.arnoldc -o libexe --emit-header=lib2.h", bin);
    CHECK(ts, r.exited && r.exit_code == 1 && r.err && strstr(r.err, "W0504"));
    /* --emit-header with -o: the executable and the header */
    r = W("rm -f both both.h && '%s' --plain hello.arnoldc -o both --emit-header=both.h && test -s both.h && ./both", bin);
    CHECK(ts, r.exited && r.exit_code == 0);
    CHECK_STR(ts, r.out, "hello world\n");

    /* (5) the flag x mode rules (main.c FLAG_RULES): a flag that does not
     * apply is E0637 naming it, never ignored */
    {
        static const struct { const char *args, *flag; } bad[] = {
            {"check lib.arnoldc --emit-header=h.h", "`--emit-header` does not apply to `check`"},
            {"check hello.arnoldc -o x", "`-o` does not apply to `check`"},
            {"check hello.arnoldc --keep-c", "`--keep-c` does not apply to `check`"},
            {"check hello.arnoldc -lm", "`-l` does not apply to `check`"},
            {"lib.arnoldc --emit-header=x.h --keep-c", "`--keep-c` does not apply to `--emit-header` alone"},
            {"lib.arnoldc --emit-header=x.h -L.", "`-L` does not apply to `--emit-header` alone"},
            {"declaim hello.arnoldc -c", "`-c` does not apply to `declaim`"},
            {"declaim hello.arnoldc --emit-header=d.h", "`--emit-header` does not apply to `declaim`"},
            {"declaim hello.arnoldc -lfoo", "`-l` does not apply to `declaim`"},
            {"declaim hello.arnoldc -o x", "`-o` does not apply to `declaim`"},
            {"declaim hello.arnoldc -O2", "`-O2` does not apply to `declaim`"},
            {"-c hello.arnoldc -lm", "`-l` does not apply to `-c`"},
            {"-c hello.arnoldc -L.", "`-L` does not apply to `-c`"},
            {"--emit=c hello.arnoldc --keep-c", "`--keep-c` does not apply to `--emit=c`"},
            {"--emit=c hello.arnoldc -lm", "`-l` does not apply to `--emit=c`"},
            {"--emit=ast hello.arnoldc -c", "`-c` does not apply to `--emit=ast`"},
            {"--emit-header=h.h --emit=lir hello.arnoldc", "`--emit-header` does not apply to `--emit=lir`"},
            {"run hello.arnoldc --emit=c", "`--emit=c` does not apply to `run`"},
            {"run hello.arnoldc --emit-header=r.h", "`--emit-header` does not apply to `run`"},
            {"run -c hello.arnoldc", "`-c` does not apply to `run`"},
            {"check hello.arnoldc --emit=lir", "`--emit=lir` does not apply to `check`"},
            {"--print-runtime hello.arnoldc", "an input file (`hello.arnoldc`) does not apply to `--print-runtime`"},
            {"--print-runtime -o x", "`-o` does not apply to `--print-runtime`"},
            {"--print-runtime -I inc", "`-I` does not apply to `--print-runtime`"},
            {"--list-keywords -O2", "`-O2` does not apply to `--list-keywords`"},
            {"--list-keywords hello.arnoldc", "does not apply to `--list-keywords`"},
            /* one command per run: --print-runtime / --list-keywords too */
            {"run --print-runtime", "`--print-runtime` cannot be combined with `run`"},
            {"declaim --print-runtime", "`--print-runtime` cannot be combined with `declaim`"},
            {"check --list-keywords", "`--list-keywords` cannot be combined with `check`"},
            {"-run --list-keywords", "`--list-keywords` cannot be combined with `-run`"},
            {"--print-runtime --list-keywords", "`--list-keywords` cannot be combined with `--print-runtime`"},
            {"--print-runtime run hello.arnoldc", "`run` cannot be combined with `--print-runtime`"},
            {"run -run hello.arnoldc", "`-run` cannot be combined with `run`"},
            /* --emit=exe (the default kind) is ruled too, and --emit kinds do not mix */
            {"check hello.arnoldc --emit=exe", "`--emit=exe` does not apply to `check`"},
            {"declaim hello.arnoldc --emit=exe", "`--emit=exe` does not apply to `declaim`"},
            {"--print-runtime --emit=exe", "`--emit=exe` does not apply to `--print-runtime`"},
            {"-c hello.arnoldc --emit=exe", "`--emit=exe` does not apply to `-c`"},
            {"--emit=c --emit=exe hello.arnoldc -o z", "`--emit=exe` cannot be combined with `--emit=c`"},
        };
        size_t k;
        for (k = 0; k < sizeof bad / sizeof bad[0]; k++) {
            r = W("'%s' --plain %s", bin, bad[k].args);
            if (!(r.exited && r.exit_code == 1 && r.err && strstr(r.err, "error[E0637]") && strstr(r.err, bad[k].flag)))
                fprintf(stderr, "flag rule `%s`: want `%s`, got:\n%s", bad[k].args, bad[k].flag, r.err ? r.err : "");
            CHECK(ts, r.exited && r.exit_code == 1 && r.err && strstr(r.err, "error[E0637]") && strstr(r.err, bad[k].flag));
            CHECK(ts, r.out && r.out[0] == '\0');
        }
        CHECK(ts, !path_exists(path_join(a, wd, "h.h")) && !path_exists(path_join(a, wd, "r.h")));
    }
    /* ... and the combinations that apply */
    r = W("'%s' --plain -c --main --emit=c hello.arnoldc -o m.c && grep -q 'int main' m.c", bin);
    CHECK(ts, r.exited && r.exit_code == 0);
    r = W("'%s' --plain -O2 -g --print-runtime", bin);
    CHECK(ts, r.exited && r.exit_code == 0 && r.out && strstr(r.out, "libarnold_rt.a"));
    r = W("'%s' --plain --std=t1 --emit=tokens -O2 --checked -D X hello.arnoldc", bin);
    CHECK(ts, r.exited && r.exit_code == 0);
    r = W("'%s' --plain --std=t1 --error-limit=3 -Wall check hello.arnoldc", bin);
    CHECK(ts, r.exited && r.exit_code == 0);
    r = W("'%s' --plain --help -o x -lm", bin);
    CHECK(ts, r.exited && r.exit_code == 0 && r.out && strstr(r.out, "usage:"));
    r = W("'%s' --plain run --help --main", bin);
    CHECK(ts, r.exited && r.exit_code == 0 && r.out && strstr(r.out, "usage:"));
    r = W("'%s' --plain --print-runtime --print-runtime", bin);
    CHECK(ts, r.exited && r.exit_code == 0 && r.out && strstr(r.out, "libarnold_rt.a"));
    r = W("'%s' --plain --emit=c --emit=c hello.arnoldc -o twice.c && test -s twice.c", bin);
    CHECK(ts, r.exited && r.exit_code == 0);
    /* --emit=exe asks for the executable: with --emit-header it is not
     * header-only */
    r = W("rm -f hello hello_ex.h && '%s' --plain --emit=exe hello.arnoldc --emit-header=hello_ex.h && ./hello && "
          "test -s hello_ex.h", bin);
    CHECK(ts, r.exited && r.exit_code == 0);
    CHECK_STR(ts, r.out, "hello world\n");

    /* (6) the runtime's key includes the environment cc reads */
    {
        const char *base, *dt, *sdk;
        r = W("env -u MACOSX_DEPLOYMENT_TARGET -u SDKROOT -u CPATH '%s' --print-runtime", bin);
        base = r.out ? arena_strdup(a, r.out) : "";
        r = W("env -u SDKROOT -u CPATH MACOSX_DEPLOYMENT_TARGET=11.0 '%s' --print-runtime", bin);
        CHECK(ts, r.exited && r.exit_code == 0);
        dt = r.out ? arena_strdup(a, r.out) : "";
        r = W("env -u MACOSX_DEPLOYMENT_TARGET -u SDKROOT CPATH=/nonexistent-arnoldc '%s' --print-runtime", bin);
        CHECK(ts, r.exited && r.exit_code == 0);
        sdk = r.out ? arena_strdup(a, r.out) : "";
        CHECK(ts, *base && *dt && *sdk && strcmp(base, dt) != 0 && strcmp(base, sdk) != 0 && strcmp(dt, sdk) != 0);
#if defined(__APPLE__)
        /* and a program linked under it is warning-free (minos matches) */
        r = W("MACOSX_DEPLOYMENT_TARGET=11.0 '%s' --plain hello.arnoldc -o dt11 && ./dt11 && "
              "vtool -show-build dt11 2>/dev/null | grep -q 'minos 11.0'", bin);
        CHECK(ts, r.exited && r.exit_code == 0);
#endif
    }

    /* (7) --cc / CC paths are run as given: a ccache-style dispatcher that
     * looks at argv[0] works through a symlink; a CC path that does not work
     * is E0633, never silently replaced by another compiler */
    CHECK(ts, path_mkdir_p(a, path_join(a, wd, "ccache bin"), false));
    CHECK(ts, write_text(path_join(a, wd, "ccache bin/dispatch"),
                         "#!/bin/sh\ncase ${0##*/} in\n  mycc) exec cc \"$@\" ;;\n  *) echo \"dispatch: unknown tool $0\" >&2; exit 3 ;;\n"
                         "esac\n"));
    r = W("chmod +x 'ccache bin/dispatch' && ln -sf dispatch 'ccache bin/mycc' && "
          "'%s' --plain --cc='ccache bin/mycc' hello.arnoldc -o viadisp && ./viadisp", bin);
    CHECK(ts, r.exited && r.exit_code == 0 && r.err && r.err[0] == '\0');
    CHECK_STR(ts, r.out, "hello world\n");
    r = W("CC=\"$PWD/ccache bin/mycc\" '%s' --plain hello.arnoldc -o viadisp2 && ./viadisp2", bin);
    CHECK(ts, r.exited && r.exit_code == 0 && r.err && r.err[0] == '\0');
    CHECK_STR(ts, r.out, "hello world\n");
    r = W("CC=\"$PWD/ccache bin/dispatch\" '%s' --plain hello.arnoldc -o nocc", bin);
    CHECK(ts, r.exited && r.exit_code == 1 && r.err && strstr(r.err, "error[E0633]") && strstr(r.err, "CC environment"));
    CHECK(ts, !path_exists(path_join(a, wd, "nocc")));
    r = W("CC=/nonexistent/arnoldc-cc '%s' --plain hello.arnoldc -o nocc", bin);
    CHECK(ts, r.exited && r.exit_code == 1 && r.err && strstr(r.err, "error[E0633]") && strstr(r.err, "/nonexistent/arnoldc-cc"));
    r = W("CC=arnoldc-no-such-cc-name '%s' --plain hello.arnoldc -o bare && ./bare", bin); /* a bare name falls back */
    CHECK(ts, r.exited && r.exit_code == 0);
#undef W
    compiler_free(&c);
}

static void test_m6_objects(TestState *ts, const char *dir) {
    Compiler c;
    CcInfo cc;
    const EmbeddedFile *api = embedded_find("runtime/arnold_rt_api.h");
    const char *rt, *tmp;
    StrBuf a, b;
    ProcResult r;
    new_compiler(&c);
    if (!cc_probe(&c, &cc) || !api) {
        CHECK(ts, !"cc / api");
        compiler_free(&c);
        return;
    }
    tmp = driver_temp_dir(&c);
    rt = rtcache_runtime_archive(&c, &cc, tmp);
    CHECK(ts, rt && strstr(rt, "/libarnold_rt.a"));
    CHECK(ts, rt && rtcache_runtime_archive(&c, &cc, tmp) && strcmp(rtcache_runtime_archive(&c, &cc, tmp), rt) == 0);
    strbuf_init(&a, &c.arena);
    strbuf_init(&b, &c.arena);
    strbuf_append(&a, api->data, api->len);
    strbuf_append(&b, api->data, api->len);
    /* the same static names in both objects, distinct exports */
    strbuf_puts(&a, "static AR_UNUSED int32_t a_3obj__1f(void) { return 40; }\n"
                    "AR_EXPORT int32_t one(void);\nAR_EXPORT int32_t one(void) { ar_print_str(\"one \", 4); return a_3obj__1f(); }\n");
    strbuf_puts(&b, "static AR_UNUSED int32_t a_3obj__1f(void) { return 2; }\n"
                    "AR_EXPORT int32_t two(void);\nAR_EXPORT int32_t two(void) { ar_print_str(\"two\", 3); ar_print_newline(); return a_3obj__1f(); }\n");
    CHECK(ts, write_text(path_join(&c.arena, dir, "m6a.c"), strbuf_cstr(&a)));
    CHECK(ts, write_text(path_join(&c.arena, dir, "m6b.c"), strbuf_cstr(&b)));
    CHECK(ts, write_text(path_join(&c.arena, dir, "m6host.c"),
                         "#include <stdio.h>\n#include <stdint.h>\nint32_t one(void);\nint32_t two(void);\n"
                         "int main(void) { int v = one() + two(); fflush(stdout); printf(\"%d\\n\", v); return 0; }\n"));
    CHECK(ts, cc_compile_object(&c, &cc, path_join(&c.arena, dir, "m6a.c"), path_join(&c.arena, dir, "m6a.o")));
    CHECK(ts, cc_compile_object(&c, &cc, path_join(&c.arena, dir, "m6b.c"), path_join(&c.arena, dir, "m6b.o")));
    if (rt) {
        const char *cmd = arena_printf(&c.arena, "cd '%s' && '%s' m6host.c m6a.o m6b.o -L'%s' -larnold_rt -lm -o m6host && ./m6host",
                                       dir, cc.path, path_dirname(&c.arena, rt));
        r = sh(&c, cmd);
        CHECK(ts, r.exited && r.exit_code == 0);
        CHECK_STR(ts, r.out, "one two\n42\n");
    }
    /* a rejected object is the internal-error path (E0699) */
    CHECK(ts, write_text(path_join(&c.arena, dir, "m6bad.c"), "this is not C\n"));
    CHECK(ts, !cc_compile_object(&c, &cc, path_join(&c.arena, dir, "m6bad.c"), path_join(&c.arena, dir, "m6bad.o")));
    CHECK(ts, has_diag(&c, DIAG_E0699));
    compiler_free(&c);
}

int main(void) {
    TestState ts = {0, 0};
    const char *tmpdir = getenv("TMPDIR");
    char path[1024], cmd[1200];
    char *dir;
    snprintf(path, sizeof path, "%s/arnoldc-test-driver-XXXXXX", tmpdir && tmpdir[0] ? tmpdir : "/tmp");
    dir = mkdtemp(path);
    if (!dir) {
        perror("mkdtemp");
        return 1;
    }
    /* Keep the user's real cache untouched. */
    snprintf(cmd, sizeof cmd, "%s/xdg", dir);
    setenv("XDG_CACHE_HOME", cmd, 1);
    setenv("TMPDIR", dir, 1); /* driver temp dirs land inside dir too */
    unsetenv("ARNOLDC_SANITIZE");

    test_embedded(&ts);
    test_output_path(&ts, dir);
    test_temp_dir(&ts);
    test_proc(&ts);
    test_cc_probe(&ts);
    test_cache_key(&ts);
    test_cache_dir(&ts, dir);
    test_parallel_cold_cache(&ts, dir);
    test_runtime_program(&ts, dir);
    test_ice(&ts, dir);
    test_driver_run(&ts, dir);
    test_cli(&ts, dir);
    test_m6_link_errors(&ts);
    test_m6_link_plan(&ts);
    test_m6_objects(&ts, dir);
    test_m6_driver_rules(&ts, dir);

    snprintf(cmd, sizeof cmd, "rm -rf '%s'", dir);
    if (ts.failures == 0 && system(cmd) != 0) fprintf(stderr, "warning: could not remove %s\n", dir);
    if (ts.failures) fprintf(stderr, "test_driver: test files kept in %s\n", dir);
    printf("test_driver: %d checks, %d failures\n", ts.checks, ts.failures);
    return ts.failures ? 1 : 0;
}
