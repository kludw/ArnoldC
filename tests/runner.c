/* runner.c - parallel end-to-end test runner for arnoldc (§9).
 *
 * Usage:
 *   runner [--arnoldc PATH | --compiler PATH] [-j N | --jobs N] [--filter S]...
 *          [--timeout SECS] [--no-retry] [--compiler-arg ARG]... [--strict-c CC] [--keep]
 *          [--dialects LIST] [--update-goldens] [--verbose] [--host-cc CC]
 *          [DIR | FILE.arnoldc]...
 *
 * Every *.arnoldc below the given directories (default: tests/legacy and
 * tests/lang) is a test. Each test runs in its own worker process
 * (fork/exec), at most N at a time (default: number of online CPUs):
 *
 *   1. compile:  COMPILER FILE -o TMP/prog [--compiler-arg...] [FLAGS...]
 *                [--diag-format=json when diagnostics are checked]
 *   2. if a compile failure is expected (.diag sidecar or EXPECT-ERROR), the
 *      compiler must exit with status 1, every expected error must be
 *      reported and no other error may be; nothing is run. A .diag sidecar
 *      must list at least one error code (since M1 the ported legacy error
 *      cases assert the legacy error they test, so a program rejected for
 *      some other reason, such as E0199, is a FAIL);
 *   3. otherwise the compiler must exit 0, and TMP/prog runs with ARGS, with
 *      the test's stdin (or /dev/null); its stdout must match byte for byte
 *      and its exit status must match (default 0).
 *   With --strict-c CC, step 1 also passes --keep-c, and after a successful
 *   compile the generated TMP/prog.c must pass
 *   `CC -std=c11 -Wall -Wextra -Wpedantic -Werror -O2 -fwrapv
 *    -fno-strict-aliasing -c -o TMP/strict.o` (§9 item 8: a real -O2
 *   compile, so gcc's middle-end warnings such as -Wmaybe-uninitialized and
 *   -Warray-bounds fire); otherwise the test FAILs. CC may be several words
 *   ("ccache gcc", "cc -m64"); it is split on blanks.
 *
 *   With --dialects LIST (comma-separated: `default` and/or `t1`, `t2`),
 *   every test below a `legacy` directory runs once per dialect: `default`
 *   adds no flag, any other name adds --std=NAME. Such tests are reported as
 *   `PATH [NAME]`. An XFAIL entry applies to every dialect of its test (§9
 *   item 1: the ported cases run in both dialects). A `.dialects` sidecar
 *   (dialect names separated by blanks, commas or newlines; `#` comments)
 *   restricts its test to those of the LIST dialects it names: the frozen
 *   jar goldens of a §1.1 row that only --std=t1 reproduces say `t1`
 *   (tools/freeze_jar_goldens.sh). Without --dialects it is ignored.
 *
 * Expectations come from sidecar files next to FILE.arnoldc (the ported
 * legacy suite) and from inline directives in `//` comment lines (tests/lang):
 *
 *   sidecars   .in    stdin bytes            .out   expected stdout bytes
 *              .exit  expected exit status   .diag  expected compile failure;
 *              each non-comment .diag line is `CODE [@LINE[:COL]] ["TEXT"]`
 *              (at least one E code; TEXT: the message must contain it)
 *              .dialects  the --dialects a legacy-dir test runs in (above)
 *              .tokens .ast .lir  front-end goldens (§9 item 4): the
 *                     stdout of `COMPILER --emit=KIND --plain --color=never
 *                     FILE [--compiler-arg...] [FLAGS...] [--std=...]` must
 *                     equal the sidecar byte for byte (checked before the
 *                     compile step; the emit may exit 0 or 1, but a crash,
 *                     an internal compiler error or a sanitizer report is a
 *                     CRASH). With --update-goldens the runner instead
 *                     rewrites every EXISTING golden sidecar with the actual
 *                     output (`touch t.ast` first to create a new one; review
 *                     the diff by eye) and still runs the rest of the test.
 *   directives // STDIN: text            stdin line (text + "\n")
 *              // STDIN-NO-EOL: text     stdin bytes without a newline
 *              // ARGS: a b c            program arguments
 *              // FLAGS: --std=t1        extra compiler arguments
 *              // EXPECT-STDOUT: text    expected stdout line (text + "\n")
 *              // EXPECT-STDOUT-NO-EOL: text   expected bytes, no newline
 *              // EXPECT-STDOUT-BEGIN    block: every following `// text`
 *              // ...                   line is an expected stdout line,
 *              // EXPECT-STDOUT-END      up to the END marker
 *              // EXPECT-EXIT n          expected program exit status
 *              // EXPECT-STDERR-CONTAINS: text   the program's stderr must
 *                                        contain text (repeatable; panics)
 *              // EXPECT-STDERR: text    expected stderr line (text + "\n");
 *              // EXPECT-STDERR-NO-EOL: text   bytes without a newline;
 *              // EXPECT-STDERR-BEGIN ... // EXPECT-STDERR-END   block, as
 *                                        for stdout. Any of these makes the
 *                                        program's stderr an exact match
 *                                        (without them stderr is unchecked
 *                                        except for EXPECT-STDERR-CONTAINS)
 *              // EXPECT-ERROR CODE [@LINE[:COL]] ["TEXT"]  compile must fail with it
 *              // EXPECT-WARNING [CODE [@LINE[:COL]] ["TEXT"]] compile must warn
 *              // EXPECT-NO-OTHER-WARNINGS   every warning the compiler
 *                                        reports must match an
 *                                        EXPECT-WARNING (none: the compile
 *                                        must be warning-free). Always on
 *                                        for tests below a `legacy`
 *                                        directory (decision (d): 1.x
 *                                        programs keep their diagnostics)
 *   A quoted TEXT (no `"` or `\` inside) must occur in the diagnostic's
 *   message, so the legacy wording (§7) is asserted, not just the code.
 *              // XFAIL[: reason]        expected to fail at this milestone
 *              // MODE NAME: FLAGS...    (M4) run the test once per MODE line,
 *                                        adding FLAGS to the compile (e.g.
 *                                        `// MODE checked: -O0`, `// MODE
 *                                        unchecked: -O2`); reported as
 *                                        `PATH [NAME]`. A directive written
 *              // [NAME] DIRECTIVE...    applies only in mode NAME (e.g.
 *                                        `// [unchecked] EXPECT-STDERR: ...`;
 *                                        a prefixed ...-BEGIN block's END
 *                                        may be written bare or with the
 *                                        same prefix (M9);
 *                                        DIRECTIVE: EXPECT-*, STDIN*, ARGS:,
 *                                        FLAGS:, NO-SANITIZE, XFAIL, ENV:; its MODE
 *                                        line must come first); unprefixed
 *                                        directives apply in every mode.
 *                                        NAME: [A-Za-z0-9_-]+
 *              // NO-SANITIZE[: reason]  compile this test without the
 *                                        ARNOLDC_SANITIZE environment
 *                                        variable (programs that rely on the
 *                                        runtime's SIGSEGV handler, which
 *                                        sanitizers replace by design)
 *              // ENV: NAME=VALUE        set an environment variable for
 *                                        the compile and the run (e.g. a
 *                                        test's own ASAN_OPTIONS)
 *   A program whose stderr contains a sanitizer report (ASan, UBSan, ...)
 *   FAILs even when its exit status and output match (ARNOLDC_SANITIZE
 *   runs, `make test-sanitize-programs`).
 *   One space after a directive's colon is dropped; the rest of the line is
 *   taken byte for byte (a trailing CR is ignored). With no stdout
 *   expectation the program must print nothing. When EXPECT-ERROR is used,
 *   every error the compiler reports must be expected.
 *
 * M6 (modules and FFI; directives, no sidecars):
 *              // NOT-A-TEST[: reason]   this .arnoldc is not a test (a
 *                                        module imported by one, e.g.
 *                                        examples/modules/); discovery
 *                                        skips it (the line must be within
 *                                        the first 4 KiB of the file)
 *              // MODULE: rel/path       block: every following `// text`
 *              // ...                    line, up to `// END-MODULE`, is a
 *              // END-MODULE             line of the file rel/path (one
 *                                        space after `//` dropped; any
 *                                        extension: modules, C hosts, ...)
 *              // ROOT: rel/path         where the test file itself goes
 *                                        (default: its own file name)
 *              // MKDIR: rel/path        an (empty) directory
 *              // SYMLINK: rel/link -> target    a symbolic link
 *              // CHMOD: OCTAL rel/path  permissions (restored afterwards);
 *                                        a mode without the owner's read bit
 *                                        on a regular file is probed: when
 *                                        the file is still readable (root,
 *                                        or a file system that ignores
 *                                        modes, e.g. a docker virtiofs bind
 *                                        mount) the test is skipped
 *     With any of these the test is MATERIALISED: the test file is copied
 *     to TMP/src/<ROOT> and every other file is written below TMP/src, and
 *     that copy is compiled (the .tokens / .ast goldens still use the
 *     original file; .lir uses the copy). Paths are relative, without `..`
 *     components (link targets may be anything). Directive text may use
 *     $SRC (TMP/src, or the test's own directory when not materialised),
 *     $TESTDIR (the test's directory) and $TMP (the test's temp dir) in
 *     FLAGS, MODE flags, ARGS, ENV, HOST-CFLAGS, HOST-LIBS and HOST-OBJECT (e.g.
 *     `// FLAGS: -I $SRC/inc`, `// ENV: ARNOLDC_PATH=$SRC/a:$SRC/b`); in
 *     FLAGS, HOST-CFLAGS, HOST-LIBS and HOST-OBJECT a "double-quoted" word
 *     may hold blanks (ARGS stay literal).
 *     A diagnostic expectation may name a file: `EXPECT-ERROR E0608
 *     @util.arnoldc:3:7` matches a diagnostic whose file is util.arnoldc or
 *     ends with /util.arnoldc (std modules: @std/libc/stdio.arnoldc:LINE);
 *     an expectation WITHOUT a file only matches diagnostics in the root
 *     file (or without a file).
 *              // EMIT-HEADER: name.h    also pass --emit-header=TMP/inc/name.h
 *                                        (without HOST-C that compile has no
 *                                        -o and writes ONLY the header:
 *                                        nothing is run, and the header must
 *                                        compile on its own)
 *              // EXPECT-HEADER-CONTAINS: text   that header must contain text
 *              // EXPECT-C-CONTAINS: text        the generated C (--keep-c)
 *              // EXPECT-C-NOT-CONTAINS: text    must / must not contain text
 *              // NO-RUN                 compile (and check) only
 *              // REQUIRES: WORD...      skip (report PASS, "skipped" with
 *                                        -v) unless every WORD holds:
 *                                        macos linux arm64 x86_64 non-root
 *              // HOST-C: file.c         C HOST mode (repeatable): the test
 *                                        is compiled with `-c -o TMP/prog.o
 *                                        --emit-header=TMP/inc/<EMIT-HEADER
 *                                        or the root's stem>.h`; each
 *              // HOST-OBJECT: rel.arnoldc [FLAGS...]  is compiled the same
 *                                        way into TMP/obj<k>.o with
 *                                        TMP/inc/<its stem>.h; every header
 *                                        must pass `HOSTCC -std=c11 -Wall
 *                                        -Wextra -Wpedantic -Werror
 *                                        -fsyntax-only` on its own; then
 *                                        `HOSTCC -std=c11 -Wall -Wextra
 *                                        -Wpedantic -Werror [-fsanitize=
 *                                        $ARNOLDC_SANITIZE] -I TMP/inc -I
 *                                        $SRC [HOST-CFLAGS] file.c...
 *                                        TMP/prog.o TMP/obj*.o
 *                                        <arnoldc --print-runtime>
 *                                        [HOST-LIBS] -lm -o TMP/prog`
 *                                        links the program, which then runs
 *                                        and is checked as usual. file.c is
 *                                        looked up in $SRC, then $TESTDIR.
 *              // HOST-LIB: NAME a.c [b.c...]   before the compile, the
 *                                        C files (looked up in $SRC, then
 *                                        $TESTDIR) are compiled with
 *                                        `HOSTCC -std=c11 -c` and archived
 *                                        with `ar rcs` into TMP/libNAME.a
 *                                        (repeatable): link it with
 *                                        `// FLAGS: -L $TMP` and `-l NAME`
 *                                        or an @link("NAME") line; works
 *                                        with and without HOST-C
 *              // HOST-CFLAGS: ...       extra host compile flags
 *              // HOST-LIBS: ...         extra host link arguments (-lm ...)
 *     HOSTCC: --host-cc CC (default $CC, else cc). With --strict-c every
 *     generated C file (objects included) is checked as above, with the
 *     builtin-redeclaration warning of the strict compiler's family
 *     disabled (§4.10: clang -Wno-incompatible-library-redeclaration, gcc
 *     -Wno-builtin-declaration-mismatch; probed with `CC --version`).
 *     Expected link errors are ordinary diagnostics (`// EXPECT-ERROR
 *     E0610 @LINE`).
 *
 * XFAIL lists: a file named XFAIL in a test directory (or any ancestor of one)
 * lists tests as paths relative to that directory without the .arnoldc
 * extension, one per line, '#' comments.
 *
 * Results: PASS, FAIL, XFAIL (listed and failed: ok), XPASS (listed but passed:
 * reported loudly, not a failure) and CRASH: the compiler was killed by a
 * signal, hung past the timeout, reported a sanitizer error or an internal
 * compiler error (E0699). A CRASH is a hard failure even for listed tests.
 * The exit status is 0 iff there is no FAIL and no CRASH.
 *
 * Timeouts (--timeout SECS, default 10, per compile and per run; `make
 * TIMEOUT=n`): a test that FAILs or CRASHes after its compiler or program
 * hit the limit is, once every test has run, rerun ONE AT A TIME with twice
 * the limit (at most MAX_TIMEOUT_RETRIES of them; more than that is not
 * host load but a real regression, reported as is). The second result
 * stands and is listed in a NOTE, so a load spike on the host (seen: a
 * virus scanner at 200% CPU, load 15) does not fail a gen-test run while a
 * real hang still FAILs. --no-retry turns this off.
 *
 * M8 DOC TESTS (--doc). `runner --doc [OPTIONS] FILE.md|DIR...` tests the
 * fenced code blocks of Markdown files instead of .arnoldc files (DIR: every
 * *.md below it, sorted). Every block fenced with ``` or ~~~ (CommonMark:
 * up to 3 spaces of indentation, which is removed from the block's lines;
 * the closing fence uses the same character, at least as many, and nothing
 * else) whose info string's first word is exactly `arnoldc` is one complete
 * test case: the block's lines are written to TMP/doc/<k>/<stem>.arnoldc
 * (<stem>: the Markdown file's name without .md, so a panic location reads
 * `E0302.arnoldc:3:5`) and run exactly like a test file, with every inline
 * directive above. Line and column numbers of directives (EXPECT-ERROR
 * E0302 @3:48) count from the block's first line (the line after the
 * opening fence) - the example as a reader copies it. ONE difference from
 * test files: a block with no EXPECT-STDOUT* directive may print anything
 * (it must still compile and exit with status 0, or EXPECT-EXIT; under
 * --strict-c its C must be clean). Blocks tagged anything else
 * (`arnoldc-fragment`, `text`, `c`, no tag) are not run. A block is skipped
 * when the last non-blank line before its opening fence is exactly
 *     <!-- doctest: skip (REASON) -->
 * (REASON non-empty). A malformed `<!-- doctest:` line, a skip line not
 * followed by a fence, or an unclosed fence is a FAIL of the run. Tests are
 * named FILE.md:LINE (LINE: the opening fence's line); --filter matches
 * those names. Without any arnoldc block the run passes (with a note).
 * XFAIL files do not apply (use `// XFAIL: reason` in the block).
 *
 * Portable POSIX.1-2008 C11; no mutable globals (all state lives in Runner).
 */
#define _POSIX_C_SOURCE 200809L
#define _XOPEN_SOURCE 700 /* M6: realpath (XSI in glibc) */
#if defined(__APPLE__)
#define _DARWIN_C_SOURCE 1
#endif

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define DEFAULT_TIMEOUT_SECS 10
#define MAX_TIMEOUT_RETRIES 32
#define MAX_SHOWN 600       /* bytes of expected/actual output shown on a mismatch */
#define MAX_STDERR_LINES 25 /* lines of compiler/program stderr shown on failure */

/* ------------------------------------------------------------------------ */
/* Small utilities                                                          */
/* ------------------------------------------------------------------------ */

typedef struct Buf {
    char *data;
    size_t len, cap;
} Buf;

static void die_oom(void) {
    fputs("runner: out of memory\n", stderr);
    exit(2);
}

static void *xmalloc(size_t n) {
    void *p = malloc(n ? n : 1);
    if (!p) die_oom();
    return p;
}

static void *xrealloc(void *p, size_t n) {
    p = realloc(p, n ? n : 1);
    if (!p) die_oom();
    return p;
}

static char *xstrndup(const char *s, size_t n) {
    char *p = xmalloc(n + 1);
    memcpy(p, s, n);
    p[n] = '\0';
    return p;
}

static char *xstrdup(const char *s) { return xstrndup(s, strlen(s)); }

static void buf_reserve(Buf *b, size_t extra) {
    if (b->len + extra + 1 > b->cap) {
        size_t cap = b->cap ? b->cap : 64;
        while (cap < b->len + extra + 1) cap *= 2;
        b->data = xrealloc(b->data, cap);
        b->cap = cap;
    }
}

static void buf_add(Buf *b, const void *p, size_t n) {
    buf_reserve(b, n);
    if (n) memcpy(b->data + b->len, p, n);
    b->len += n;
    b->data[b->len] = '\0';
}

static void buf_addc(Buf *b, char c) { buf_add(b, &c, 1); }
static void buf_adds(Buf *b, const char *s) { buf_add(b, s, strlen(s)); }

#if defined(__GNUC__) || defined(__clang__)
__attribute__((format(printf, 2, 3)))
#endif
static void buf_printf(Buf *b, const char *fmt, ...) {
    va_list ap;
    int n;
    va_start(ap, fmt);
    n = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    if (n < 0) return;
    buf_reserve(b, (size_t)n);
    va_start(ap, fmt);
    vsnprintf(b->data + b->len, (size_t)n + 1, fmt, ap);
    va_end(ap);
    b->len += (size_t)n;
}

static const char *buf_cstr(Buf *b) {
    buf_reserve(b, 0);
    b->data[b->len] = '\0';
    return b->data;
}

/* Append bytes as a quoted C-like string, at most max input bytes. */
static void buf_add_escaped(Buf *b, const char *s, size_t n, size_t max) {
    size_t i, lim = n < max ? n : max;
    buf_addc(b, '"');
    for (i = 0; i < lim; i++) {
        unsigned char c = (unsigned char)s[i];
        switch (c) {
        case '\n': buf_adds(b, "\\n"); break;
        case '\t': buf_adds(b, "\\t"); break;
        case '\r': buf_adds(b, "\\r"); break;
        case '"': buf_adds(b, "\\\""); break;
        case '\\': buf_adds(b, "\\\\"); break;
        default:
            if (c < 0x20 || c == 0x7f) buf_printf(b, "\\x%02x", c);
            else buf_addc(b, (char)c);
        }
    }
    buf_addc(b, '"');
    if (lim < n) buf_printf(b, "... (%zu more bytes)", n - lim);
}

/* Append up to max_lines lines of text, each indented. */
static void buf_add_lines(Buf *b, const char *indent, const char *s, size_t n, int max_lines) {
    size_t i = 0;
    int lines = 0;
    while (i < n) {
        size_t j = i;
        while (j < n && s[j] != '\n') j++;
        if (lines == max_lines) {
            buf_printf(b, "%s...\n", indent);
            return;
        }
        buf_adds(b, indent);
        buf_add(b, s + i, j - i);
        buf_addc(b, '\n');
        lines++;
        i = j + 1;
    }
}

static bool read_file(const char *path, Buf *out) {
    int fd = open(path, O_RDONLY);
    char tmp[8192];
    if (fd < 0) return false;
    for (;;) {
        ssize_t r = read(fd, tmp, sizeof tmp);
        if (r < 0) {
            if (errno == EINTR) continue;
            close(fd);
            return false;
        }
        if (r == 0) break;
        buf_add(out, tmp, (size_t)r);
    }
    close(fd);
    buf_reserve(out, 0);
    return true;
}

static bool write_file(const char *path, const char *data, size_t len) {
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    size_t off = 0;
    if (fd < 0) return false;
    while (off < len) {
        ssize_t w = write(fd, data + off, len - off);
        if (w < 0) {
            if (errno == EINTR) continue;
            close(fd);
            return false;
        }
        off += (size_t)w;
    }
    return close(fd) == 0;
}

static bool write_all_fd(int fd, const char *data, size_t len) {
    size_t off = 0;
    while (off < len) {
        ssize_t w = write(fd, data + off, len - off);
        if (w < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        off += (size_t)w;
    }
    return true;
}

static char *path_join2(const char *a, const char *b) {
    Buf r = {0};
    buf_adds(&r, a);
    if (r.len && r.data[r.len - 1] != '/') buf_addc(&r, '/');
    buf_adds(&r, b);
    return r.data;
}

static bool ends_with(const char *s, const char *suffix) {
    size_t n = strlen(s), m = strlen(suffix);
    return n >= m && memcmp(s + n - m, suffix, m) == 0;
}

static const char *mem_find(const char *hay, size_t n, const char *needle) {
    size_t m = strlen(needle), i;
    if (m == 0) return hay;
    if (n < m) return NULL;
    for (i = 0; i + m <= n; i++)
        if (hay[i] == needle[0] && memcmp(hay + i, needle, m) == 0) return hay + i;
    return NULL;
}

static double now_secs(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

static void sleep_ms(long ms) {
    struct timespec ts;
    ts.tv_sec = ms / 1000;
    ts.tv_nsec = (ms % 1000) * 1000000L;
    nanosleep(&ts, NULL);
}

/* Recursively remove a directory tree (best effort, does not follow links;
 * M6: makes directories searchable first, for `// CHMOD:` tests). */
static void remove_tree(const char *path) {
    struct stat st;
    if (lstat(path, &st) != 0) return;
    if (S_ISDIR(st.st_mode)) {
        DIR *d;
        (void)chmod(path, 0700);
        d = opendir(path);
        if (d) {
            struct dirent *e;
            while ((e = readdir(d)) != NULL) {
                char *child;
                if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0) continue;
                child = path_join2(path, e->d_name);
                remove_tree(child);
                free(child);
            }
            closedir(d);
        }
        rmdir(path);
    } else {
        unlink(path);
    }
}

static const char *signal_name(int sig) {
    switch (sig) {
    case SIGSEGV: return "SIGSEGV";
    case SIGABRT: return "SIGABRT";
#ifdef SIGBUS
    case SIGBUS: return "SIGBUS";
#endif
    case SIGILL: return "SIGILL";
    case SIGFPE: return "SIGFPE";
    case SIGKILL: return "SIGKILL";
    case SIGTERM: return "SIGTERM";
    case SIGINT: return "SIGINT";
    case SIGPIPE: return "SIGPIPE";
#ifdef SIGTRAP
    case SIGTRAP: return "SIGTRAP";
#endif
    default: return "signal";
    }
}

/* ------------------------------------------------------------------------ */
/* Runner state                                                             */
/* ------------------------------------------------------------------------ */

typedef enum Status { ST_PASS, ST_FAIL, ST_XFAIL, ST_XPASS, ST_CRASH, ST_COUNT } Status;

static const char *const status_names[ST_COUNT] = {"PASS", "FAIL", "XFAIL", "XPASS", "CRASH"};
static const char status_chars[ST_COUNT + 1] = "PFXUC";

typedef struct XfailEntry {
    char *dir;      /* directory holding the XFAIL file */
    char *key;      /* dir + "/" + entry: compared with the test path minus .arnoldc */
    char *origin;   /* "dir/XFAIL:line" */
    bool walked;    /* the XFAIL file sits in a directory that was fully walked */
    bool used;
} XfailEntry;

typedef struct Test {
    char *path;
    const char *dialect; /* --dialects: NULL, or the dialect name (label) */
    char *mode;          /* `// MODE NAME:` expansion: NULL, or NAME (label) */
    char **mode_flags;   /* that MODE line's compiler flags */
    size_t nmode_flags;
    const char *std;     /* --std=<std> to pass, or NULL for the default dialect */
    bool xfail;          /* from an XFAIL list (the worker also honours `// XFAIL`) */
    Status status;
    bool done;
    bool timed_out;      /* the compiler or the program hit the timeout */
    bool retried;        /* run a second time after a timeout (see main) */
    char *msg;
    double secs;
    /* M8 --doc */
    char *label;         /* "FILE.md:LINE" (reported and filtered by), or NULL */
    bool doc;            /* a doc test: stdout unchecked without EXPECT-STDOUT */
} Test;

typedef struct Slot {
    pid_t pid;
    int fd;
    size_t test;
    double start;
    Buf out;
} Slot;

typedef struct Runner {
    const char *compiler;
    char **compiler_args;
    size_t ncompiler_args;
    char **filters;
    size_t nfilters;
    char **strict_cc;      /* --strict-c: re-check the generated C with this cc (argv words) */
    size_t nstrict_cc;
    const char *strict_cc_text;
    const char *strict_redecl;  /* M6: the strict cc's builtin-redeclaration flag, or NULL */
    char **host_cc;        /* M6 --host-cc (argv words): HOST-C compiles and header checks */
    size_t nhost_cc;
    const char *host_cc_text;
    char **dialects;       /* --dialects */
    size_t ndialects;
    int jobs;
    int timeout_secs;
    bool no_retry;         /* --no-retry: no serial rerun of tests that timed out */
    bool *timeout_seen;    /* worker only: set by run_proc on a timeout */
    bool verbose;
    bool keep;
    bool update_goldens;   /* --update-goldens: rewrite .tokens/.ast/.lir sidecars */
    bool doc_mode;         /* M8 --doc: test the arnoldc blocks of Markdown files */
    size_t doc_errors;     /* malformed Markdown (unclosed fence, bad skip line) */
    size_t doc_skipped;    /* arnoldc blocks skipped with <!-- doctest: skip (...) --> */
    size_t doc_files;      /* Markdown files read */

    Test *tests;
    size_t ntests, tests_cap;
    XfailEntry *xfails;
    size_t nxfails, xfails_cap;
    char **xfail_dirs; /* directories whose XFAIL file has been looked at */
    size_t nxfail_dirs, xfail_dirs_cap;

    char *tmp_base;
    sigset_t orig_mask;  /* signal mask to restore in exec'd children */
    sigset_t stop_mask;  /* SIGINT, SIGTERM, SIGHUP: blocked, polled with sigpending */
    bool interrupted;
} Runner;

static bool stop_requested(const Runner *r) {
    sigset_t pend;
    if (sigpending(&pend) != 0) return false;
    return sigismember(&pend, SIGINT) == 1 || sigismember(&pend, SIGTERM) == 1 ||
           sigismember(&pend, SIGHUP) == 1 || r->interrupted;
}

/* ------------------------------------------------------------------------ */
/* Discovery and XFAIL lists                                                */
/* ------------------------------------------------------------------------ */

static void load_xfail_dir(Runner *r, const char *dir, bool walked) {
    size_t i;
    char *path;
    Buf text = {0};
    size_t pos = 0;
    int lineno = 0;
    for (i = 0; i < r->nxfail_dirs; i++) {
        if (strcmp(r->xfail_dirs[i], dir) == 0) {
            if (walked) {
                size_t k;
                for (k = 0; k < r->nxfails; k++)
                    if (strcmp(r->xfails[k].dir, dir) == 0) r->xfails[k].walked = true;
            }
            return;
        }
    }
    if (r->nxfail_dirs == r->xfail_dirs_cap) {
        r->xfail_dirs_cap = r->xfail_dirs_cap ? r->xfail_dirs_cap * 2 : 16;
        r->xfail_dirs = xrealloc(r->xfail_dirs, r->xfail_dirs_cap * sizeof *r->xfail_dirs);
    }
    r->xfail_dirs[r->nxfail_dirs++] = xstrdup(dir);

    path = path_join2(dir, "XFAIL");
    if (!read_file(path, &text)) {
        free(path);
        return;
    }
    while (pos < text.len) {
        size_t end = pos, a, b;
        Buf origin = {0};
        XfailEntry *e;
        char *name;
        while (end < text.len && text.data[end] != '\n') end++;
        lineno++;
        a = pos;
        b = end;
        pos = end + 1;
        {
            size_t hash = a;
            while (hash < b && text.data[hash] != '#') hash++;
            b = hash;
        }
        while (a < b && (text.data[a] == ' ' || text.data[a] == '\t')) a++;
        while (b > a && (text.data[b - 1] == ' ' || text.data[b - 1] == '\t' || text.data[b - 1] == '\r')) b--;
        if (a == b) continue;
        name = xstrndup(text.data + a, b - a);
        if (ends_with(name, ".arnoldc")) name[strlen(name) - strlen(".arnoldc")] = '\0';
        if (r->nxfails == r->xfails_cap) {
            r->xfails_cap = r->xfails_cap ? r->xfails_cap * 2 : 64;
            r->xfails = xrealloc(r->xfails, r->xfails_cap * sizeof *r->xfails);
        }
        e = &r->xfails[r->nxfails++];
        memset(e, 0, sizeof *e);
        e->dir = xstrdup(dir);
        e->key = path_join2(dir, name);
        buf_printf(&origin, "%s:%d", path, lineno);
        e->origin = origin.data;
        e->walked = walked;
        free(name);
    }
    free(text.data);
    free(path);
}

static char *dirname_of(const char *path) {
    const char *slash = strrchr(path, '/');
    if (!slash) return NULL;
    if (slash == path) return xstrdup("/");
    return xstrndup(path, (size_t)(slash - path));
}

/* Load the XFAIL files of every ancestor directory of path (not path itself). */
static void load_xfail_ancestors(Runner *r, const char *path) {
    char *d = dirname_of(path);
    while (d) {
        char *up;
        load_xfail_dir(r, d, false);
        if (strcmp(d, "/") == 0) {
            free(d);
            break;
        }
        up = dirname_of(d);
        free(d);
        d = up;
    }
}

static void add_test(Runner *r, const char *path) {
    Test *t;
    if (r->ntests == r->tests_cap) {
        r->tests_cap = r->tests_cap ? r->tests_cap * 2 : 128;
        r->tests = xrealloc(r->tests, r->tests_cap * sizeof *r->tests);
    }
    t = &r->tests[r->ntests++];
    memset(t, 0, sizeof *t);
    t->path = xstrdup(path);
}

/* M6: does the file declare `// NOT-A-TEST` (a module imported by another
 * test) within its first 4 KiB? */
static bool not_a_test(const char *path) {
    char buf[4096];
    ssize_t n;
    size_t i = 0;
    int fd = open(path, O_RDONLY);
    if (fd < 0) return false;
    n = read(fd, buf, sizeof buf);
    close(fd);
    if (n <= 0) return false;
    while (i < (size_t)n) {
        size_t e = i, k;
        while (e < (size_t)n && buf[e] != '\n') e++;
        k = i;
        while (k < e && (buf[k] == ' ' || buf[k] == '\t')) k++;
        if (e - k >= 2 && buf[k] == '/' && buf[k + 1] == '/') {
            k += 2;
            while (k < e && (buf[k] == ' ' || buf[k] == '\t')) k++;
            if (e - k >= 10 && memcmp(buf + k, "NOT-A-TEST", 10) == 0 &&
                (e - k == 10 || buf[k + 10] == ':' || buf[k + 10] == ' ' || buf[k + 10] == '\r'))
                return true;
        }
        i = e + 1;
    }
    return false;
}

static int cmp_str(const void *a, const void *b) {
    return strcmp(*(char *const *)a, *(char *const *)b);
}

static void walk_dir(Runner *r, const char *dir) {
    DIR *d = opendir(dir);
    struct dirent *e;
    char **names = NULL;
    size_t n = 0, cap = 0, i;
    if (!d) {
        fprintf(stderr, "runner: warning: cannot open directory %s: %s\n", dir, strerror(errno));
        return;
    }
    load_xfail_dir(r, dir, true);
    while ((e = readdir(d)) != NULL) {
        if (e->d_name[0] == '.') continue;
        if (n == cap) {
            cap = cap ? cap * 2 : 32;
            names = xrealloc(names, cap * sizeof *names);
        }
        names[n++] = xstrdup(e->d_name);
    }
    closedir(d);
    if (n) qsort(names, n, sizeof *names, cmp_str);
    for (i = 0; i < n; i++) {
        char *child = path_join2(dir, names[i]);
        struct stat st;
        if (lstat(child, &st) == 0) {
            if (S_ISDIR(st.st_mode)) {
                walk_dir(r, child);
            } else if (ends_with(names[i], ".arnoldc") && (S_ISREG(st.st_mode) || S_ISLNK(st.st_mode)) &&
                       !not_a_test(child)) {
                add_test(r, child);
            }
        }
        free(child);
        free(names[i]);
    }
    free(names);
}

/* Is some directory component of path exactly "legacy"? */
static bool in_legacy_dir(const char *path) {
    const char *p = path;
    for (;;) {
        const char *slash = strchr(p, '/');
        if (!slash) return false;
        if ((size_t)(slash - p) == 6 && strncmp(p, "legacy", 6) == 0) return true;
        p = slash + 1;
    }
}

/* The `.dialects` sidecar of a test: false if there is none, else whether
 * `name` is listed in it. */
static bool sidecar_allows_dialect(const char *test_path, const char *name, bool *has_sidecar) {
    size_t plen = strlen(test_path) - (ends_with(test_path, ".arnoldc") ? strlen(".arnoldc") : 0);
    Buf path = {0}, text = {0};
    bool found = false;
    size_t pos = 0;
    buf_printf(&path, "%.*s.dialects", (int)plen, test_path);
    *has_sidecar = read_file(path.data, &text);
    free(path.data);
    if (!*has_sidecar) return false;
    while (pos < text.len) {
        size_t end = pos, a;
        if (text.data[pos] == '#') {
            while (pos < text.len && text.data[pos] != '\n') pos++;
            continue;
        }
        if (strchr(" \t\r\n,", text.data[pos])) {
            pos++;
            continue;
        }
        a = pos;
        while (end < text.len && !strchr(" \t\r\n,#", text.data[end])) end++;
        if (end - a == strlen(name) && memcmp(text.data + a, name, end - a) == 0) found = true;
        pos = end;
    }
    free(text.data);
    return found;
}

/* --dialects: every legacy test becomes one test per dialect (restricted by
 * its `.dialects` sidecar, if any). */
static void expand_dialects(Runner *r) {
    Test *old = r->tests;
    size_t n = r->ntests, i, d;
    r->tests = NULL;
    r->ntests = r->tests_cap = 0;
    for (i = 0; i < n; i++) {
        if (!in_legacy_dir(old[i].path)) {
            add_test(r, old[i].path);
            r->tests[r->ntests - 1].xfail = old[i].xfail;
            r->tests[r->ntests - 1].label = old[i].label;
            r->tests[r->ntests - 1].doc = old[i].doc;
            free(old[i].path);
            continue;
        }
        for (d = 0; d < r->ndialects; d++) {
            Test *t;
            bool has_sidecar = false;
            if (!sidecar_allows_dialect(old[i].path, r->dialects[d], &has_sidecar) && has_sidecar) continue;
            add_test(r, old[i].path);
            t = &r->tests[r->ntests - 1];
            t->xfail = old[i].xfail;
            t->label = old[i].label;
            t->doc = old[i].doc;
            t->dialect = r->dialects[d];
            t->std = strcmp(r->dialects[d], "default") == 0 ? NULL : r->dialects[d];
        }
        free(old[i].path);
    }
    free(old);
}

static void split_words(const char *s, size_t n, char ***v, size_t *count);
static bool comment_body(const char *s, size_t n, const char **body, size_t *blen);

static bool is_mode_char(char c) {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
}

/* `// MODE NAME: FLAGS...` lines of a test file: names and flag strings.
 * A malformed MODE line is left to parse_directives to report. */
static size_t read_modes(const char *path, char ***names, char ***flags) {
    Buf src = {0};
    size_t pos = 0, n = 0;
    *names = NULL;
    *flags = NULL;
    if (!read_file(path, &src)) return 0;
    while (pos < src.len) {
        size_t end = pos, len, k = 0, a;
        const char *line = src.data + pos, *b;
        size_t bl;
        while (end < src.len && src.data[end] != '\n') end++;
        len = end - pos;
        if (len && line[len - 1] == '\r') len--;
        pos = end + 1;
        if (!comment_body(line, len, &b, &bl)) continue;
        while (k < bl && (b[k] == ' ' || b[k] == '\t')) k++;
        if (bl - k < 5 || memcmp(b + k, "MODE ", 5) != 0) continue;
        k += 5;
        while (k < bl && b[k] == ' ') k++;
        a = k;
        while (k < bl && is_mode_char(b[k])) k++;
        if (k == a || k >= bl || b[k] != ':') continue;
        *names = xrealloc(*names, (n + 1) * sizeof **names);
        *flags = xrealloc(*flags, (n + 1) * sizeof **flags);
        (*names)[n] = xstrndup(b + a, k - a);
        (*flags)[n] = xstrndup(b + k + 1, bl - k - 1);
        n++;
    }
    free(src.data);
    return n;
}

/* `// MODE` lines: a test becomes one test per mode (after --dialects). */
static void expand_modes(Runner *r) {
    Test *old = r->tests;
    size_t n = r->ntests, i, m;
    r->tests = NULL;
    r->ntests = r->tests_cap = 0;
    for (i = 0; i < n; i++) {
        char **names, **flags;
        size_t nm = read_modes(old[i].path, &names, &flags);
        if (nm == 0) {
            add_test(r, old[i].path);
            r->tests[r->ntests - 1].xfail = old[i].xfail;
            r->tests[r->ntests - 1].dialect = old[i].dialect;
            r->tests[r->ntests - 1].std = old[i].std;
            r->tests[r->ntests - 1].label = old[i].label;
            r->tests[r->ntests - 1].doc = old[i].doc;
        }
        for (m = 0; m < nm; m++) {
            Test *t;
            add_test(r, old[i].path);
            t = &r->tests[r->ntests - 1];
            t->xfail = old[i].xfail;
            t->dialect = old[i].dialect;
            t->std = old[i].std;
            t->label = old[i].label;
            t->doc = old[i].doc;
            t->mode = names[m];
            split_words(flags[m], strlen(flags[m]), &t->mode_flags, &t->nmode_flags);
            free(flags[m]);
        }
        free(names);
        free(flags);
        free(old[i].path);
    }
    free(old);
}

static void discover_docs(Runner *r, char **roots, size_t nroots);

static void discover(Runner *r, char **roots, size_t nroots) {
    size_t i, k;
    if (r->doc_mode) {
        discover_docs(r, roots, nroots);
        nroots = 0; /* the XFAIL matching and expansions below still apply */
    }
    for (i = 0; i < nroots; i++) {
        char *root = xstrdup(roots[i]);
        size_t len = strlen(root);
        struct stat st;
        while (len > 1 && root[len - 1] == '/') root[--len] = '\0';
        if (stat(root, &st) != 0) {
            fprintf(stderr, "runner: warning: %s: %s\n", root, strerror(errno));
        } else if (S_ISDIR(st.st_mode)) {
            load_xfail_ancestors(r, root);
            walk_dir(r, root);
        } else {
            load_xfail_ancestors(r, root);
            add_test(r, root);
        }
        free(root);
    }
    for (i = 0; i < r->ntests; i++) {
        Test *t = &r->tests[i];
        size_t plen = strlen(t->path) - (ends_with(t->path, ".arnoldc") ? strlen(".arnoldc") : 0);
        for (k = 0; k < r->nxfails; k++) {
            if (strlen(r->xfails[k].key) == plen && strncmp(r->xfails[k].key, t->path, plen) == 0) {
                t->xfail = true;
                r->xfails[k].used = true;
            }
        }
    }
    if (r->ndialects) expand_dialects(r);
    expand_modes(r);
}

static bool selected(const Runner *r, const Test *t) {
    size_t i;
    if (r->nfilters == 0) return true;
    for (i = 0; i < r->nfilters; i++)
        if (strstr(t->label ? t->label : t->path, r->filters[i])) return true;
    return false;
}

/* ------------------------------------------------------------------------ */
/* M8: doc tests (--doc; see the header)                                    */
/* ------------------------------------------------------------------------ */

#define DOC_SKIP_PREFIX "<!-- doctest:"

/* A fence line: up to 3 spaces, then 3+ '`' or '~'. Sets the fence char,
 * its length, the indentation and the info string (trimmed). Backtick
 * fences may not have a backtick in the info string. */
static bool doc_fence(const char *l, size_t n, char *ch, size_t *flen, size_t *indent, const char **info,
                      size_t *ilen) {
    size_t i = 0, k;
    while (i < n && i < 4 && l[i] == ' ') i++;
    if (i > 3 || i >= n || (l[i] != '`' && l[i] != '~')) return false;
    k = i;
    while (k < n && l[k] == l[i]) k++;
    if (k - i < 3) return false;
    *ch = l[i];
    *flen = k - i;
    *indent = i;
    while (k < n && (l[k] == ' ' || l[k] == '\t')) k++;
    *info = l + k;
    *ilen = n - k;
    while (*ilen && ((*info)[*ilen - 1] == ' ' || (*info)[*ilen - 1] == '\t')) (*ilen)--;
    if (*ch == '`' && memchr(*info, '`', *ilen)) return false;
    return true;
}

/* Does line l close a fence of `ch` x flen? */
static bool doc_fence_closes(const char *l, size_t n, char ch, size_t flen) {
    size_t i = 0, k;
    while (i < n && i < 4 && l[i] == ' ') i++;
    if (i > 3) return false;
    k = i;
    while (k < n && l[k] == ch) k++;
    if (k - i < flen) return false;
    while (k < n && (l[k] == ' ' || l[k] == '\t')) k++;
    return k == n;
}

static void doc_error(Runner *r, const char *md, size_t line, const char *what) {
    fprintf(stderr, "runner: %s:%zu: %s\n", md, line, what);
    r->doc_errors++;
}

/* Is the (trimmed) line a doctest comment, and a valid skip? */
static bool doc_skip_line(const char *l, size_t n, bool *valid) {
    static const char tail[] = ") -->";
    const char *pre = DOC_SKIP_PREFIX " skip (";
    size_t a = 0;
    while (a < n && (l[a] == ' ' || l[a] == '\t')) a++;
    while (n > a && (l[n - 1] == ' ' || l[n - 1] == '\t')) n--;
    l += a;
    n -= a;
    if (n < strlen(DOC_SKIP_PREFIX) || memcmp(l, DOC_SKIP_PREFIX, strlen(DOC_SKIP_PREFIX)) != 0) return false;
    *valid = n > strlen(pre) + strlen(tail) && memcmp(l, pre, strlen(pre)) == 0 &&
             memcmp(l + n - strlen(tail), tail, strlen(tail)) == 0;
    return true;
}

static void doc_add_test(Runner *r, const char *md, size_t line, const Buf *body) {
    const char *base = strrchr(md, '/');
    Buf dir = {0}, file = {0}, label = {0};
    size_t i;
    Test *t;
    base = base ? base + 1 : md;
    buf_printf(&dir, "%s/doc", r->tmp_base);
    (void)mkdir(dir.data, 0700);
    buf_printf(&dir, "/%zu", r->ntests);
    if (mkdir(dir.data, 0700) != 0) {
        doc_error(r, md, line, "cannot create the doc test's directory");
        free(dir.data);
        return;
    }
    buf_printf(&file, "%s/", dir.data);
    for (i = 0; base[i] && !(strcmp(base + i, ".md") == 0); i++) {
        char ch = base[i];
        bool ok = (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '_';
        buf_addc(&file, ok ? ch : '_');
    }
    if (i == 0) buf_adds(&file, "doc");
    buf_adds(&file, ".arnoldc");
    if (!write_file(file.data, body->data ? body->data : "", body->len)) {
        doc_error(r, md, line, "cannot write the doc test's file");
    } else {
        add_test(r, file.data);
        t = &r->tests[r->ntests - 1];
        buf_printf(&label, "%s:%zu", md, line);
        t->label = label.data;
        t->doc = true;
        label.data = NULL;
    }
    free(dir.data);
    free(file.data);
}

static void doc_scan_file(Runner *r, const char *md) {
    Buf text = {0}, body = {0};
    size_t pos = 0, lineno = 0;
    bool in_fence = false, run = false, skip_pending = false;
    char fch = 0;
    size_t flen = 0, findent = 0, fline = 0, skip_line = 0;
    if (!read_file(md, &text)) {
        fprintf(stderr, "runner: cannot read %s: %s\n", md, strerror(errno));
        r->doc_errors++;
        return;
    }
    r->doc_files++;
    while (pos < text.len) {
        size_t end = pos, n;
        const char *l = text.data + pos;
        const char *info = NULL;
        size_t ilen = 0, ind = 0, fl = 0;
        char ch = 0;
        bool valid = false;
        while (end < text.len && text.data[end] != '\n') end++;
        n = end - pos;
        if (n && l[n - 1] == '\r') n--;
        pos = end + 1;
        lineno++;
        if (in_fence) {
            if (doc_fence_closes(l, n, fch, flen)) {
                if (run) doc_add_test(r, md, fline, &body);
                in_fence = false;
                continue;
            }
            if (run) {
                size_t k = 0;
                while (k < findent && k < n && l[k] == ' ') k++;
                buf_add(&body, l + k, n - k);
                buf_addc(&body, '\n');
            }
            continue;
        }
        if (doc_fence(l, n, &ch, &fl, &ind, &info, &ilen)) {
            size_t w = 0;
            while (w < ilen && info[w] != ' ' && info[w] != '\t') w++;
            in_fence = true;
            fch = ch;
            flen = fl;
            findent = ind;
            fline = lineno;
            body.len = 0;
            run = w == strlen("arnoldc") && memcmp(info, "arnoldc", w) == 0;
            if (skip_pending && run) {
                run = false;
                r->doc_skipped++;
            }
            skip_pending = false;
            continue;
        }
        {
            size_t k = 0;
            while (k < n && (l[k] == ' ' || l[k] == '\t')) k++;
            if (k == n) continue; /* blank */
        }
        if (skip_pending) doc_error(r, md, skip_line, "`<!-- doctest: skip (...) -->` is not followed by a code block");
        skip_pending = false;
        if (doc_skip_line(l, n, &valid)) {
            if (!valid) {
                doc_error(r, md, lineno, "malformed doctest comment (expected `<!-- doctest: skip (REASON) -->`)");
            } else {
                skip_pending = true;
                skip_line = lineno;
            }
        }
    }
    if (in_fence) doc_error(r, md, fline, "code block never closed");
    else if (skip_pending) doc_error(r, md, skip_line, "`<!-- doctest: skip (...) -->` is not followed by a code block");
    free(text.data);
    free(body.data);
}

static void doc_walk(Runner *r, const char *dir) {
    DIR *d = opendir(dir);
    struct dirent *e;
    char **names = NULL;
    size_t n = 0, i;
    if (!d) {
        fprintf(stderr, "runner: cannot open directory %s: %s\n", dir, strerror(errno));
        r->doc_errors++;
        return;
    }
    while ((e = readdir(d)) != NULL) {
        if (e->d_name[0] == '.') continue;
        names = xrealloc(names, (n + 1) * sizeof *names);
        names[n++] = xstrdup(e->d_name);
    }
    closedir(d);
    if (n) qsort(names, n, sizeof *names, cmp_str);
    for (i = 0; i < n; i++) {
        char *child = path_join2(dir, names[i]);
        struct stat st;
        if (lstat(child, &st) == 0) {
            if (S_ISDIR(st.st_mode)) doc_walk(r, child);
            else if (ends_with(names[i], ".md") && S_ISREG(st.st_mode)) doc_scan_file(r, child);
        }
        free(child);
        free(names[i]);
    }
    free(names);
}

static void discover_docs(Runner *r, char **roots, size_t nroots) {
    size_t i;
    for (i = 0; i < nroots; i++) {
        char *root = xstrdup(roots[i]);
        size_t len = strlen(root);
        struct stat st;
        while (len > 1 && root[len - 1] == '/') root[--len] = '\0';
        if (stat(root, &st) != 0) {
            fprintf(stderr, "runner: %s: %s\n", root, strerror(errno));
            r->doc_errors++;
        } else if (S_ISDIR(st.st_mode)) {
            doc_walk(r, root);
        } else {
            doc_scan_file(r, root);
        }
        free(root);
    }
}

/* ------------------------------------------------------------------------ */
/* Test specification (sidecars + directives)                               */
/* ------------------------------------------------------------------------ */

typedef struct Expect {
    char code[16];   /* "" = any code (bare EXPECT-WARNING) */
    bool error;      /* EXPECT-ERROR vs EXPECT-WARNING */
    unsigned line, col; /* 0 = any */
    char *text;      /* NULL = any message, else a required substring */
    char *file;      /* M6: NULL = the root file, else a path suffix */
    bool matched;
} Expect;

/* M6: one `// MODULE: path` block. */
typedef struct ModFile {
    char *path;
    Buf text;
} ModFile;

typedef struct Spec {
    Buf in;
    bool has_in;
    Buf out;
    bool has_out;
    int exit_code;
    char **stderr_needles; /* EXPECT-STDERR-CONTAINS */
    size_t nstderr_needles;
    Buf err;               /* EXPECT-STDERR*: exact program stderr */
    bool has_err;
    char **args;
    size_t nargs;
    char **flags;
    size_t nflags;
    bool expect_fail;
    Expect *expects;
    size_t nexpects;
    bool strict_warnings; /* EXPECT-NO-OTHER-WARNINGS, or a legacy-dir test */
    bool xfail;
    bool no_sanitize;   /* NO-SANITIZE */
    char **env;         /* ENV: NAME=VALUE */
    size_t nenv;
    char **modes;       /* MODE names declared in the file */
    size_t nmodes;
    /* M6 */
    ModFile *files;     /* MODULE: blocks */
    size_t nfiles;
    char **mkdirs, **symlinks, **chmods; /* raw directive texts */
    size_t nmkdirs, nsymlinks, nchmods;
    char *root;         /* ROOT: */
    char **host_c;      /* HOST-C: */
    size_t nhost_c;
    char **host_objects; /* HOST-OBJECT: raw "path [flags]" */
    size_t nhost_objects;
    char **host_cflags, **host_libs;
    size_t nhost_cflags, nhost_libs;
    char **host_lib_specs; /* HOST-LIB: raw "NAME file.c..." */
    size_t nhost_lib_specs;
    char **mode_flags;     /* this run's MODE flags, $SRC / $TESTDIR / $TMP expanded */
    size_t nmode_flags;
    bool mode_flags_set;
    char *emit_header;  /* EMIT-HEADER: */
    bool no_run;        /* NO-RUN */
    char **header_needles, **c_needles, **c_antineedles;
    size_t nheader_needles, nc_needles, nc_antineedles;
    char **requires;    /* REQUIRES: words */
    size_t nrequires;
    Buf error;          /* malformed test file */
} Spec;

static void push_str(char ***v, size_t *n, char *s) {
    *v = xrealloc(*v, (*n + 1) * sizeof **v);
    (*v)[(*n)++] = s;
}

/* Blank-separated words, taken literally (ARGS: `""` is a two-byte
 * argument). */
static void split_words(const char *s, size_t n, char ***v, size_t *count) {
    size_t i = 0;
    while (i < n) {
        size_t j;
        while (i < n && (s[i] == ' ' || s[i] == '\t')) i++;
        j = i;
        while (j < n && s[j] != ' ' && s[j] != '\t') j++;
        if (j > i) push_str(v, count, xstrndup(s + i, j - i));
        i = j;
    }
}

/* M6: the same for compiler flags (FLAGS, HOST-CFLAGS, HOST-LIBS,
 * HOST-OBJECT), where a word may be "double-quoted" to hold blanks (the
 * quotes are dropped; no escapes), e.g. `-I "$SRC/dir with spaces"`. */
static void split_flag_words(const char *s, size_t n, char ***v, size_t *count) {
    size_t i = 0;
    while (i < n) {
        size_t j;
        while (i < n && (s[i] == ' ' || s[i] == '\t')) i++;
        if (i < n && s[i] == '"') {
            j = i + 1;
            while (j < n && s[j] != '"') j++;
            push_str(v, count, xstrndup(s + i + 1, j - i - 1));
            i = j < n ? j + 1 : j;
            continue;
        }
        j = i;
        while (j < n && s[j] != ' ' && s[j] != '\t') j++;
        if (j > i) push_str(v, count, xstrndup(s + i, j - i));
        i = j;
    }
}

/* Parse `CODE [@LINE[:COL]]` (code optional when allow_bare). */
static bool parse_expect(const char *s, size_t n, bool error, bool allow_bare, Spec *sp) {
    size_t i = 0, j;
    Expect e;
    memset(&e, 0, sizeof e);
    e.error = error;
    while (i < n && (s[i] == ' ' || s[i] == '\t' || s[i] == ':')) i++;
    j = i;
    while (j < n && s[j] != ' ' && s[j] != '\t' && s[j] != '@') j++;
    if (j == i) {
        if (!allow_bare) return false;
    } else {
        size_t k;
        if (j - i >= sizeof e.code || (s[i] != 'E' && s[i] != 'W')) return false;
        for (k = i + 1; k < j; k++)
            if (s[k] < '0' || s[k] > '9') return false;
        memcpy(e.code, s + i, j - i);
        e.code[j - i] = '\0';
    }
    i = j;
    while (i < n && (s[i] == ' ' || s[i] == '\t')) i++;
    if (i < n && s[i] == '@') {
        unsigned long v = 0;
        i++;
        if (i < n && (s[i] < '0' || s[i] > '9')) {
            /* M6: @FILE:LINE[:COL] (FILE without blanks) */
            size_t f = i;
            while (i < n && s[i] != ':' && s[i] != ' ' && s[i] != '\t') i++;
            if (i >= n || s[i] != ':' || i == f) return false;
            e.file = xstrndup(s + f, i - f);
            i++;
        }
        if (i >= n || s[i] < '0' || s[i] > '9') {
            free(e.file);
            return false;
        }
        while (i < n && s[i] >= '0' && s[i] <= '9') v = v * 10 + (unsigned long)(s[i++] - '0');
        e.line = (unsigned)v;
        if (i < n && s[i] == ':') {
            v = 0;
            i++;
            if (i >= n || s[i] < '0' || s[i] > '9') return false;
            while (i < n && s[i] >= '0' && s[i] <= '9') v = v * 10 + (unsigned long)(s[i++] - '0');
            e.col = (unsigned)v;
        }
    }
    while (i < n && (s[i] == ' ' || s[i] == '\t')) i++;
    if (i < n && s[i] == '"') {
        size_t k = i + 1;
        while (k < n && s[k] != '"' && s[k] != '\\') k++;
        if (k >= n || s[k] != '"' || k == i + 1) return false;
        e.text = xstrndup(s + i + 1, k - i - 1);
        i = k + 1;
        while (i < n && (s[i] == ' ' || s[i] == '\t')) i++;
    }
    if (i != n) {
        free(e.text);
        free(e.file);
        return false;
    }
    sp->expects = xrealloc(sp->expects, (sp->nexpects + 1) * sizeof *sp->expects);
    sp->expects[sp->nexpects++] = e;
    if (error) sp->expect_fail = true;
    return true;
}

static bool parse_int(const char *s, size_t n, int *out) {
    size_t i = 0;
    long v = 0;
    bool neg = false;
    while (i < n && (s[i] == ' ' || s[i] == '\t' || s[i] == ':')) i++;
    if (i < n && s[i] == '-') {
        neg = true;
        i++;
    }
    if (i >= n || s[i] < '0' || s[i] > '9') return false;
    while (i < n && s[i] >= '0' && s[i] <= '9') {
        v = v * 10 + (s[i++] - '0');
        if (v > 100000) return false;
    }
    while (i < n && (s[i] == ' ' || s[i] == '\t' || s[i] == '\r' || s[i] == '\n')) i++;
    if (i != n) return false;
    *out = (int)(neg ? -v : v);
    return true;
}

/* If line (after leading blanks) is a `//` comment, return the comment body
 * (after `//`) through *body and *blen. */
static bool comment_body(const char *s, size_t n, const char **body, size_t *blen) {
    size_t i = 0;
    while (i < n && (s[i] == ' ' || s[i] == '\t')) i++;
    if (n - i < 2 || s[i] != '/' || s[i + 1] != '/') return false;
    *body = s + i + 2;
    *blen = n - i - 2;
    return true;
}

static bool starts_with_word(const char *s, size_t n, const char *word, size_t *after) {
    size_t m = strlen(word);
    if (n < m || memcmp(s, word, m) != 0) return false;
    *after = m;
    return true;
}

/* `XFAIL` must stand alone or be followed by `:` (so prose such as
 * "// XFAIL lists are..." is not a directive). */
static bool is_bare_or_colon(const char *s, size_t n) {
    size_t i = 0;
    if (n && s[0] == ':') return true;
    while (i < n && (s[i] == ' ' || s[i] == '\t')) i++;
    return i == n;
}

/* Text after `DIRECTIVE:`, with one leading space dropped. */
static void rest_text(const char *s, size_t n, size_t at, const char **out, size_t *olen) {
    if (at < n && s[at] == ' ') at++;
    *out = s + at;
    *olen = n - at;
}

/* Does a comment body `[NAME] ...` carry a mode-prefixed directive? */
static bool mode_prefixed_directive(const char *b, size_t bl) {
    static const char *const words[] = {"EXPECT-", "STDIN", "ARGS:", "FLAGS:", "NO-SANITIZE", "XFAIL", "ENV:"};
    size_t e = 1, k;
    while (e < bl && is_mode_char(b[e])) e++;
    if (e == 1 || e >= bl || b[e] != ']') return false;
    e++;
    while (e < bl && (b[e] == ' ' || b[e] == '\t')) e++;
    for (k = 0; k < sizeof words / sizeof words[0]; k++)
        if (bl - e >= strlen(words[k]) && memcmp(b + e, words[k], strlen(words[k])) == 0) return true;
    return false;
}

static void parse_directives(const char *src, size_t len, Spec *sp, const char *mode) {
    size_t pos = 0;
    unsigned lineno = 0;
    bool in_block = false;
    unsigned block_line = 0;
    Buf *block_buf = NULL;          /* &sp->out or &sp->err */
    const char *block_end = NULL;   /* "EXPECT-STDOUT-END" / "EXPECT-STDERR-END" */
    ModFile *module = NULL;         /* M6: inside a MODULE block */
    unsigned module_line = 0;
    if (len >= 3 && (unsigned char)src[0] == 0xEF && (unsigned char)src[1] == 0xBB && (unsigned char)src[2] == 0xBF)
        pos = 3;
    while (pos < len) {
        size_t end = pos, n;
        const char *line = src + pos, *b, *t;
        size_t bl, after, tl;
        while (end < len && src[end] != '\n') end++;
        n = end - pos;
        if (n && line[n - 1] == '\r') n--;
        pos = end + 1;
        lineno++;

        if (module) {
            /* M6: `// MODULE:` block content up to `// END-MODULE` */
            size_t k = 0;
            if (!comment_body(line, n, &b, &bl)) {
                buf_printf(&sp->error, "line %u: MODULE block (line %u) interrupted by a non-comment line\n", lineno,
                           module_line);
                module = NULL;
                continue;
            }
            while (k < bl && (b[k] == ' ' || b[k] == '\t')) k++;
            if (bl - k >= 10 && memcmp(b + k, "END-MODULE", 10) == 0 && is_bare_or_colon(b + k + 10, bl - k - 10)) {
                module = NULL;
            } else {
                rest_text(b, bl, 0, &t, &tl);
                buf_add(&module->text, t, tl);
                buf_addc(&module->text, '\n');
            }
            continue;
        }
        if (!comment_body(line, n, &b, &bl)) {
            if (in_block) {
                buf_printf(&sp->error, "line %u: %.*s-BEGIN block (line %u) interrupted by a non-comment line\n",
                           lineno, (int)(strlen(block_end) - 4), block_end, block_line);
                in_block = false;
            }
            continue;
        }
        {
            /* directive keyword starts after optional blanks */
            size_t k = 0;
            while (k < bl && (b[k] == ' ' || b[k] == '\t')) k++;
            if (in_block) {
                /* M9: the END may carry the BEGIN's `[NAME] ` mode prefix */
                size_t m = k;
                if (m < bl && b[m] == '[') {
                    size_t e = m + 1;
                    while (e < bl && is_mode_char(b[e])) e++;
                    if (e > m + 1 && e < bl && b[e] == ']') {
                        e++;
                        while (e < bl && (b[e] == ' ' || b[e] == '\t')) e++;
                        if (bl - e >= strlen(block_end) && memcmp(b + e, block_end, strlen(block_end)) == 0) m = e;
                    }
                }
                if (bl - m >= strlen(block_end) && memcmp(b + m, block_end, strlen(block_end)) == 0) {
                    in_block = false;
                } else if (block_buf) { /* NULL: the block of another mode */
                    rest_text(b, bl, 0, &t, &tl);
                    buf_add(block_buf, t, tl);
                    buf_addc(block_buf, '\n');
                }
                continue;
            }
            b += k;
            bl -= k;
        }
        if (bl && b[0] == '[' && mode_prefixed_directive(b, bl)) {
            /* `[NAME] DIRECTIVE`: only in mode NAME (any other comment that
             * starts with `[`, such as "// []T converts...", is prose) */
            size_t e = 1;
            while (e < bl && is_mode_char(b[e])) e++;
            {
                bool known = false, active = mode && strlen(mode) == e - 1 && memcmp(mode, b + 1, e - 1) == 0;
                size_t q;
                for (q = 0; q < sp->nmodes; q++)
                    if (strlen(sp->modes[q]) == e - 1 && memcmp(sp->modes[q], b + 1, e - 1) == 0) known = true;
                if (!known) {
                    buf_printf(&sp->error, "line %u: mode `%.*s` has no `// MODE %.*s:` line before it\n", lineno,
                               (int)(e - 1), b + 1, (int)(e - 1), b + 1);
                    continue;
                }
                if (!active) {
                    /* M9: `// [NAME] EXPECT-STDOUT-BEGIN` of another mode:
                     * skip its block, up to its END (bare or prefixed) */
                    size_t e2 = e + 1, a2;
                    while (e2 < bl && (b[e2] == ' ' || b[e2] == '\t')) e2++;
                    if (starts_with_word(b + e2, bl - e2, "EXPECT-STDOUT-BEGIN", &a2) ||
                        starts_with_word(b + e2, bl - e2, "EXPECT-STDERR-BEGIN", &a2)) {
                        in_block = true;
                        block_line = lineno;
                        block_buf = NULL;
                        block_end = b[e2 + 10] == 'O' ? "EXPECT-STDOUT-END" : "EXPECT-STDERR-END";
                    }
                    continue;
                }
            }
            e++;
            while (e < bl && (b[e] == ' ' || b[e] == '\t')) e++;
            b += e;
            bl -= e;
        }
        if (starts_with_word(b, bl, "MODULE:", &after)) {
            rest_text(b, bl, after, &t, &tl);
            while (tl && (t[tl - 1] == ' ' || t[tl - 1] == '\t')) tl--;
            if (tl == 0) {
                buf_printf(&sp->error, "line %u: MODULE needs a path\n", lineno);
            } else {
                sp->files = xrealloc(sp->files, (sp->nfiles + 1) * sizeof *sp->files);
                module = &sp->files[sp->nfiles++];
                memset(module, 0, sizeof *module);
                module->path = xstrndup(t, tl);
                module_line = lineno;
            }
            continue;
        }
        if (starts_with_word(b, bl, "END-MODULE", &after) && is_bare_or_colon(b + after, bl - after)) {
            buf_printf(&sp->error, "line %u: END-MODULE without MODULE\n", lineno);
        } else if (starts_with_word(b, bl, "NOT-A-TEST", &after) && is_bare_or_colon(b + after, bl - after)) {
            /* discovery only */
        } else if (starts_with_word(b, bl, "ROOT:", &after)) {
            rest_text(b, bl, after, &t, &tl);
            free(sp->root);
            sp->root = xstrndup(t, tl);
        } else if (starts_with_word(b, bl, "MKDIR:", &after)) {
            rest_text(b, bl, after, &t, &tl);
            push_str(&sp->mkdirs, &sp->nmkdirs, xstrndup(t, tl));
        } else if (starts_with_word(b, bl, "SYMLINK:", &after)) {
            rest_text(b, bl, after, &t, &tl);
            if (!mem_find(t, tl, " -> "))
                buf_printf(&sp->error, "line %u: malformed SYMLINK (want `// SYMLINK: link -> target`)\n", lineno);
            else
                push_str(&sp->symlinks, &sp->nsymlinks, xstrndup(t, tl));
        } else if (starts_with_word(b, bl, "CHMOD:", &after)) {
            rest_text(b, bl, after, &t, &tl);
            push_str(&sp->chmods, &sp->nchmods, xstrndup(t, tl));
        } else if (starts_with_word(b, bl, "HOST-C:", &after)) {
            rest_text(b, bl, after, &t, &tl);
            push_str(&sp->host_c, &sp->nhost_c, xstrndup(t, tl));
        } else if (starts_with_word(b, bl, "HOST-OBJECT:", &after)) {
            rest_text(b, bl, after, &t, &tl);
            push_str(&sp->host_objects, &sp->nhost_objects, xstrndup(t, tl));
        } else if (starts_with_word(b, bl, "HOST-LIB:", &after)) {
            rest_text(b, bl, after, &t, &tl);
            push_str(&sp->host_lib_specs, &sp->nhost_lib_specs, xstrndup(t, tl));
        } else if (starts_with_word(b, bl, "HOST-CFLAGS:", &after)) {
            split_flag_words(b + after, bl - after, &sp->host_cflags, &sp->nhost_cflags);
        } else if (starts_with_word(b, bl, "HOST-LIBS:", &after)) {
            split_flag_words(b + after, bl - after, &sp->host_libs, &sp->nhost_libs);
        } else if (starts_with_word(b, bl, "EMIT-HEADER:", &after)) {
            rest_text(b, bl, after, &t, &tl);
            free(sp->emit_header);
            sp->emit_header = xstrndup(t, tl);
        } else if (starts_with_word(b, bl, "NO-RUN", &after) && is_bare_or_colon(b + after, bl - after)) {
            sp->no_run = true;
        } else if (starts_with_word(b, bl, "REQUIRES:", &after)) {
            split_words(b + after, bl - after, &sp->requires, &sp->nrequires);
        } else if (starts_with_word(b, bl, "EXPECT-HEADER-CONTAINS:", &after)) {
            rest_text(b, bl, after, &t, &tl);
            push_str(&sp->header_needles, &sp->nheader_needles, xstrndup(t, tl));
        } else if (starts_with_word(b, bl, "EXPECT-C-CONTAINS:", &after)) {
            rest_text(b, bl, after, &t, &tl);
            push_str(&sp->c_needles, &sp->nc_needles, xstrndup(t, tl));
        } else if (starts_with_word(b, bl, "EXPECT-C-NOT-CONTAINS:", &after)) {
            rest_text(b, bl, after, &t, &tl);
            push_str(&sp->c_antineedles, &sp->nc_antineedles, xstrndup(t, tl));
        } else if (starts_with_word(b, bl, "MODE ", &after)) {
            size_t k = after, a;
            while (k < bl && b[k] == ' ') k++;
            a = k;
            while (k < bl && is_mode_char(b[k])) k++;
            if (k == a || k >= bl || b[k] != ':')
                buf_printf(&sp->error, "line %u: malformed MODE (want `// MODE NAME: FLAGS...`)\n", lineno);
            else
                push_str(&sp->modes, &sp->nmodes, xstrndup(b + a, k - a));
        } else if (starts_with_word(b, bl, "NO-SANITIZE", &after) && is_bare_or_colon(b + after, bl - after)) {
            sp->no_sanitize = true;
        } else if (starts_with_word(b, bl, "STDIN-NO-EOL:", &after)) {
            rest_text(b, bl, after, &t, &tl);
            buf_add(&sp->in, t, tl);
            sp->has_in = true;
        } else if (starts_with_word(b, bl, "STDIN:", &after)) {
            rest_text(b, bl, after, &t, &tl);
            buf_add(&sp->in, t, tl);
            buf_addc(&sp->in, '\n');
            sp->has_in = true;
        } else if (starts_with_word(b, bl, "ARGS:", &after)) {
            split_words(b + after, bl - after, &sp->args, &sp->nargs);
        } else if (starts_with_word(b, bl, "ENV:", &after)) {
            rest_text(b, bl, after, &t, &tl);
            if (tl == 0 || !memchr(t, '=', tl) || t[0] == '=')
                buf_printf(&sp->error, "line %u: malformed ENV (want `// ENV: NAME=VALUE`)\n", lineno);
            else
                push_str(&sp->env, &sp->nenv, xstrndup(t, tl));
        } else if (starts_with_word(b, bl, "FLAGS:", &after)) {
            split_flag_words(b + after, bl - after, &sp->flags, &sp->nflags);
        } else if (starts_with_word(b, bl, "EXPECT-STDOUT-NO-EOL:", &after)) {
            rest_text(b, bl, after, &t, &tl);
            buf_add(&sp->out, t, tl);
            sp->has_out = true;
        } else if (starts_with_word(b, bl, "EXPECT-STDOUT-BEGIN", &after)) {
            in_block = true;
            block_line = lineno;
            block_buf = &sp->out;
            block_end = "EXPECT-STDOUT-END";
            sp->has_out = true;
        } else if (starts_with_word(b, bl, "EXPECT-STDOUT-END", &after)) {
            buf_printf(&sp->error, "line %u: EXPECT-STDOUT-END without EXPECT-STDOUT-BEGIN\n", lineno);
        } else if (starts_with_word(b, bl, "EXPECT-STDOUT:", &after)) {
            rest_text(b, bl, after, &t, &tl);
            buf_add(&sp->out, t, tl);
            buf_addc(&sp->out, '\n');
            sp->has_out = true;
        } else if (starts_with_word(b, bl, "EXPECT-STDERR-CONTAINS:", &after)) {
            rest_text(b, bl, after, &t, &tl);
            if (tl == 0)
                buf_printf(&sp->error, "line %u: empty EXPECT-STDERR-CONTAINS\n", lineno);
            else
                push_str(&sp->stderr_needles, &sp->nstderr_needles, xstrndup(t, tl));
        } else if (starts_with_word(b, bl, "EXPECT-STDERR-NO-EOL:", &after)) {
            rest_text(b, bl, after, &t, &tl);
            buf_add(&sp->err, t, tl);
            sp->has_err = true;
        } else if (starts_with_word(b, bl, "EXPECT-STDERR-BEGIN", &after)) {
            in_block = true;
            block_line = lineno;
            block_buf = &sp->err;
            block_end = "EXPECT-STDERR-END";
            sp->has_err = true;
        } else if (starts_with_word(b, bl, "EXPECT-STDERR-END", &after)) {
            buf_printf(&sp->error, "line %u: EXPECT-STDERR-END without EXPECT-STDERR-BEGIN\n", lineno);
        } else if (starts_with_word(b, bl, "EXPECT-STDERR:", &after)) {
            rest_text(b, bl, after, &t, &tl);
            buf_add(&sp->err, t, tl);
            buf_addc(&sp->err, '\n');
            sp->has_err = true;
        } else if (starts_with_word(b, bl, "EXPECT-EXIT", &after)) {
            if (!parse_int(b + after, bl - after, &sp->exit_code))
                buf_printf(&sp->error, "line %u: malformed EXPECT-EXIT (want `// EXPECT-EXIT n`)\n", lineno);
        } else if (starts_with_word(b, bl, "EXPECT-ERROR", &after)) {
            if (!parse_expect(b + after, bl - after, true, false, sp))
                buf_printf(&sp->error, "line %u: malformed EXPECT-ERROR (want `// EXPECT-ERROR E0123 @line:col`)\n",
                           lineno);
        } else if (starts_with_word(b, bl, "EXPECT-WARNING", &after)) {
            if (!parse_expect(b + after, bl - after, false, true, sp))
                buf_printf(&sp->error,
                           "line %u: malformed EXPECT-WARNING (want `// EXPECT-WARNING [W0123 [@line:col]]`)\n",
                           lineno);
        } else if (starts_with_word(b, bl, "EXPECT-NO-OTHER-WARNINGS", &after) &&
                   is_bare_or_colon(b + after, bl - after)) {
            sp->strict_warnings = true;
        } else if (starts_with_word(b, bl, "XFAIL", &after) && is_bare_or_colon(b + after, bl - after)) {
            sp->xfail = true;
        } else if ((bl >= 7 && memcmp(b, "EXPECT-", 7) == 0) ||
                   (bl >= 6 && memcmp(b, "STDIN", 5) == 0 && (b[5] == '-' || b[5] == ':'))) {
            size_t w = 0;
            while (w < bl && b[w] != ' ' && b[w] != '\t') w++;
            buf_printf(&sp->error, "line %u: unknown directive `%.*s`\n", lineno, (int)w, b);
        }
    }
    if (in_block)
        buf_printf(&sp->error, "line %u: %.*s-BEGIN block is never closed with %s\n", block_line,
                   (int)(strlen(block_end) - 4), block_end, block_end);
    if (module) buf_printf(&sp->error, "line %u: MODULE block is never closed with END-MODULE\n", module_line);
}

static void parse_diag_sidecar(const char *text, size_t len, const char *path, Spec *sp) {
    size_t pos = 0;
    unsigned lineno = 0;
    sp->expect_fail = true;
    while (pos < len) {
        size_t end = pos, a, b;
        while (end < len && text[end] != '\n') end++;
        a = pos;
        b = end;
        pos = end + 1;
        lineno++;
        {
            size_t h = a;
            while (h < b && text[h] != '#') h++;
            b = h;
        }
        while (a < b && (text[a] == ' ' || text[a] == '\t')) a++;
        while (b > a && (text[b - 1] == ' ' || text[b - 1] == '\t' || text[b - 1] == '\r')) b--;
        if (a == b) continue;
        if (!parse_expect(text + a, b - a, text[a] != 'W', false, sp))
            buf_printf(&sp->error, "%s:%u: malformed line (want `E0123 [@line[:col]] [\"text\"]`)\n", path,
                       lineno);
    }
    {
        size_t i;
        bool any_error = false;
        for (i = 0; i < sp->nexpects; i++) any_error = any_error || sp->expects[i].error;
        if (!any_error)
            buf_printf(&sp->error, "%s: lists no error code (each .diag must assert the error it tests)\n", path);
    }
}

static void load_spec(const char *path, const Buf *src, Spec *sp, const char *mode) {
    char *base = xstrndup(path, strlen(path) - (ends_with(path, ".arnoldc") ? strlen(".arnoldc") : 0));
    Buf side = {0};

    parse_directives(src->data, src->len, sp, mode);
    {
        Buf name = {0};
        buf_printf(&name, "%s.in", base);
        if (read_file(name.data, &side)) {
            sp->in.len = 0;
            buf_add(&sp->in, side.data, side.len);
            sp->has_in = true;
        }
        side.len = 0;
        name.len = 0;
        buf_printf(&name, "%s.out", base);
        if (read_file(name.data, &side)) {
            sp->out.len = 0;
            buf_add(&sp->out, side.data, side.len);
            sp->has_out = true;
        }
        side.len = 0;
        name.len = 0;
        buf_printf(&name, "%s.exit", base);
        if (read_file(name.data, &side)) {
            if (!parse_int(side.data, side.len, &sp->exit_code))
                buf_printf(&sp->error, "%s: malformed exit status\n", name.data);
        }
        side.len = 0;
        name.len = 0;
        buf_printf(&name, "%s.diag", base);
        if (read_file(name.data, &side)) parse_diag_sidecar(side.data, side.len, name.data, sp);
        free(name.data);
    }
    free(side.data);
    free(base);
}

/* ------------------------------------------------------------------------ */
/* Process execution with timeout                                           */
/* ------------------------------------------------------------------------ */

typedef struct ProcOutcome {
    bool spawned;
    bool timed_out;
    bool interrupted;
    bool signaled;
    int sig;
    int exit_code;
    double secs;
} ProcOutcome;

static void child_fail(const char *what, const char *arg) {
    /* stderr is already redirected to the capture file */
    char msg[512];
    int n = snprintf(msg, sizeof msg, "runner: cannot %s %s: %s\n", what, arg, strerror(errno));
    if (n > 0) (void)!write(2, msg, (size_t)n < sizeof msg ? (size_t)n : sizeof msg - 1);
    _exit(127);
}

/* Run argv with stdin from in_path (or /dev/null), stdout/stderr into files,
 * in its own process group, killing the whole group on timeout or on a
 * pending SIGINT/SIGTERM. */
static ProcOutcome run_proc(const Runner *r, char *const argv[], const char *in_path, const char *out_path,
                            const char *err_path) {
    ProcOutcome o;
    pid_t pid;
    double start = now_secs(), deadline = start + (double)r->timeout_secs;
    long nap = 1;
    int st = 0;
    memset(&o, 0, sizeof o);

    pid = fork();
    if (pid < 0) return o;
    if (pid == 0) {
        int fd;
        (void)setpgid(0, 0);
        fd = open(err_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (fd < 0 || dup2(fd, 2) < 0) _exit(126);
        close(fd);
        fd = open(in_path ? in_path : "/dev/null", O_RDONLY);
        if (fd < 0) child_fail("open", in_path ? in_path : "/dev/null");
        if (dup2(fd, 0) < 0) child_fail("dup2", "stdin");
        close(fd);
        fd = open(out_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (fd < 0) child_fail("open", out_path);
        if (dup2(fd, 1) < 0) child_fail("dup2", "stdout");
        close(fd);
        sigprocmask(SIG_SETMASK, &r->orig_mask, NULL);
        execvp(argv[0], argv);
        child_fail("execute", argv[0]);
    }
    (void)setpgid(pid, pid); /* also done by the child; whichever runs first wins */
    o.spawned = true;

    for (;;) {
        pid_t w = waitpid(pid, &st, WNOHANG);
        if (w == pid) break;
        if (w < 0 && errno != EINTR) break;
        if (stop_requested(r) || now_secs() >= deadline) {
            if (now_secs() >= deadline) {
                o.timed_out = true;
                if (r->timeout_seen) *r->timeout_seen = true;
            } else {
                o.interrupted = true;
            }
            kill(-pid, SIGKILL);
            kill(pid, SIGKILL);
            while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {
            }
            break;
        }
        sleep_ms(nap);
        if (nap < 20) nap *= 2;
    }
    /* Leftover members of the group (e.g. a backgrounded grandchild) die too. */
    kill(-pid, SIGKILL);
    o.secs = now_secs() - start;
    if (WIFSIGNALED(st)) {
        o.signaled = true;
        o.sig = WTERMSIG(st);
    } else if (WIFEXITED(st)) {
        o.exit_code = WEXITSTATUS(st);
    }
    return o;
}

/* ------------------------------------------------------------------------ */
/* Diagnostics (JSON lines from --diag-format=json)                         */
/* ------------------------------------------------------------------------ */

typedef struct Diag {
    char code[16];
    bool error;
    unsigned line, col;
    const char *msg; /* points into the stderr buffer (JSON-escaped) */
    size_t msg_len;
    char *file;      /* M6: the primary file (unescaped), NULL for "file":null */
    bool used;
} Diag;

/* Value of the first `"key": value` in one JSON line (whitespace tolerant).
 * Good enough for the flat top-level fields arnoldc prints first. */
static const char *json_field(const char *s, size_t n, const char *key) {
    Buf pat = {0};
    const char *p = s, *end = s + n, *found = NULL;
    buf_printf(&pat, "\"%s\"", key);
    while (p < end && (p = mem_find(p, (size_t)(end - p), pat.data)) != NULL) {
        const char *q = p + pat.len;
        while (q < end && (*q == ' ' || *q == '\t')) q++;
        if (q < end && *q == ':') {
            q++;
            while (q < end && (*q == ' ' || *q == '\t')) q++;
            found = q;
            break;
        }
        p += pat.len;
    }
    free(pat.data);
    return found;
}

static size_t json_string_len(const char *p, const char *end) {
    const char *q = p;
    while (q < end && *q != '"') q += (*q == '\\' && q + 1 < end) ? 2 : 1;
    return (size_t)(q - p);
}

static unsigned json_uint(const char *p, const char *end) {
    unsigned long v = 0;
    while (p && p < end && *p >= '0' && *p <= '9') v = v * 10 + (unsigned long)(*p++ - '0');
    return (unsigned)v;
}

static size_t parse_json_diags(const Buf *err, Diag **out) {
    size_t pos = 0, n = 0;
    Diag *v = NULL;
    while (pos < err->len) {
        size_t end = pos;
        const char *line = err->data + pos, *lend, *p;
        Diag d;
        while (end < err->len && err->data[end] != '\n') end++;
        lend = err->data + end;
        pos = end + 1;
        if (line == lend || *line != '{') continue;
        memset(&d, 0, sizeof d);
        p = json_field(line, (size_t)(lend - line), "code");
        if (!p || *p != '"') continue;
        {
            size_t l = json_string_len(p + 1, lend);
            if (l >= sizeof d.code) l = sizeof d.code - 1;
            memcpy(d.code, p + 1, l);
        }
        p = json_field(line, (size_t)(lend - line), "severity");
        d.error = p && strncmp(p, "\"error\"", 7) == 0;
        p = json_field(line, (size_t)(lend - line), "line");
        d.line = json_uint(p, lend);
        p = json_field(line, (size_t)(lend - line), "col");
        d.col = json_uint(p, lend);
        p = json_field(line, (size_t)(lend - line), "message");
        if (p && *p == '"') {
            d.msg = p + 1;
            d.msg_len = json_string_len(p + 1, lend);
        }
        p = json_field(line, (size_t)(lend - line), "file");
        if (p && *p == '"') {
            /* JSON-unescape the path (\" \\ \/ and \uXXXX for ASCII; other
             * escapes keep the escaped character) */
            size_t l = json_string_len(p + 1, lend), k;
            Buf f = {0};
            for (k = 0; k < l; k++) {
                char ch = p[1 + k];
                if (ch == '\\' && k + 1 < l) {
                    char e2 = p[2 + k];
                    k++;
                    if (e2 == 'u' && k + 4 < l) {
                        unsigned u = 0, h;
                        for (h = 1; h <= 4; h++) {
                            char x = p[1 + k + h];
                            u = u * 16 + (unsigned)(x >= '0' && x <= '9' ? x - '0' : (x | 32) - 'a' + 10);
                        }
                        buf_addc(&f, (char)u);
                        k += 4;
                    } else {
                        buf_addc(&f, e2 == 'n' ? '\n' : e2 == 't' ? '\t' : e2);
                    }
                } else {
                    buf_addc(&f, ch);
                }
            }
            d.file = f.data ? f.data : xstrdup("");
        }
        v = xrealloc(v, (n + 1) * sizeof *v);
        v[n++] = d;
    }
    *out = v;
    return n;
}

static void describe_expect(Buf *b, const Expect *e) {
    buf_printf(b, "%s %s", e->error ? "EXPECT-ERROR" : "EXPECT-WARNING", e->code[0] ? e->code : "(any)");
    if (e->line) {
        buf_printf(b, " @%s%s%u", e->file ? e->file : "", e->file ? ":" : "", e->line);
        if (e->col) buf_printf(b, ":%u", e->col);
    }
    if (e->text) buf_printf(b, " \"%s\"", e->text);
}

static void describe_diag(Buf *b, const Diag *d) {
    buf_printf(b, "%s %s @%s%s%u:%u: %.*s", d->error ? "error" : "warning", d->code, d->file ? d->file : "",
               d->file ? ":" : "", d->line, d->col, (int)(d->msg_len > 200 ? 200 : d->msg_len),
               d->msg ? d->msg : "");
}

/* M6: is the diagnostic's file the one an expectation names? An expectation
 * without a file means the root (the file passed to the compiler); a
 * diagnostic without a file (CLI, link-level) matches any expectation. */
static bool diag_file_matches(const Diag *d, const Expect *e, const char *root) {
    if (!d->file || !*d->file) return true;
    if (e->file) {
        size_t n = strlen(d->file), m = strlen(e->file);
        if (strcmp(d->file, e->file) == 0) return true;
        return n > m && d->file[n - m - 1] == '/' && strcmp(d->file + n - m, e->file) == 0;
    }
    if (!root) return true;
    {
        const char *a = d->file, *b = root;
        char ra[PATH_MAX], rb[PATH_MAX];
        while (a[0] == '.' && a[1] == '/') a += 2;
        while (b[0] == '.' && b[1] == '/') b += 2;
        if (strcmp(a, b) == 0) return true;
        return realpath(d->file, ra) && realpath(root, rb) && strcmp(ra, rb) == 0;
    }
}

/* Returns true when every expectation is met (and, if strict_errors, no
 * unexpected error was reported; if sp->strict_warnings, no unexpected
 * warning either). Problems are appended to msg. */
static bool check_diags(Spec *sp, const Buf *cerr, bool strict_errors, const char *root, Buf *msg) {
    Diag *ds = NULL;
    size_t nd = parse_json_diags(cerr, &ds), i, k;
    bool ok = true;
    int pass;
    /* Most specific expectations first, so `E0199` cannot steal the
     * diagnostic that `E0199 @5:1` needs (a message text counts as more
     * specific at the same position level). */
    for (pass = 0; pass < 8; pass++) {
        for (i = 0; i < sp->nexpects; i++) {
            Expect *e = &sp->expects[i];
            int spec = (e->col ? 0 : e->line ? 1 : e->code[0] ? 2 : 3) * 2 + (e->text ? 0 : 1);
            if (spec != pass) continue;
            for (k = 0; k < nd; k++) {
                Diag *d = &ds[k];
                if (d->used) continue;
                if (e->code[0] && strcmp(e->code, d->code) != 0) continue;
                if (!e->code[0] && d->error) continue;
                if (e->line && e->line != d->line) continue;
                if (e->col && e->col != d->col) continue;
                if (e->line && !diag_file_matches(d, e, root)) continue;
                if (e->text && (!d->msg || !mem_find(d->msg, d->msg_len, e->text))) continue;
                d->used = true;
                e->matched = true;
                break;
            }
        }
    }
    for (i = 0; i < sp->nexpects; i++) {
        if (!sp->expects[i].matched) {
            ok = false;
            buf_adds(msg, "missing diagnostic: ");
            describe_expect(msg, &sp->expects[i]);
            buf_addc(msg, '\n');
        }
    }
    if (strict_errors || sp->strict_warnings) {
        for (k = 0; k < nd; k++) {
            if (!ds[k].used && ((ds[k].error && strict_errors) || (!ds[k].error && sp->strict_warnings))) {
                ok = false;
                buf_adds(msg, "unexpected diagnostic: ");
                describe_diag(msg, &ds[k]);
                buf_addc(msg, '\n');
            }
        }
    }
    if (!ok && nd == 0) buf_adds(msg, "(the compiler printed no JSON diagnostics)\n");
    for (k = 0; k < nd; k++) free(ds[k].file);
    free(ds);
    return ok;
}

/* ------------------------------------------------------------------------ */
/* One test (runs inside a worker process)                                  */
/* ------------------------------------------------------------------------ */

static const char *sanitizer_report(const Buf *b) {
    static const char *const markers[] = {
        "ERROR: AddressSanitizer", "ERROR: LeakSanitizer", "ERROR: ThreadSanitizer", "ERROR: MemorySanitizer",
        "AddressSanitizer:DEADLYSIGNAL", "UndefinedBehaviorSanitizer", ": runtime error: ",
    };
    size_t i;
    for (i = 0; i < sizeof markers / sizeof markers[0]; i++)
        if (mem_find(b->data, b->len, markers[i])) return markers[i];
    return NULL;
}

static bool reports_ice(const Buf *b) {
    return mem_find(b->data, b->len, "[E0699]") != NULL || mem_find(b->data, b->len, "\"E0699\"") != NULL;
}

static void describe_mismatch(Buf *msg, const char *what, const Buf *want, const Buf *got) {
    size_t i = 0, line = 1;
    while (i < want->len && i < got->len && want->data[i] == got->data[i]) {
        if (want->data[i] == '\n') line++;
        i++;
    }
    buf_printf(msg, "%s mismatch at byte %zu (line %zu):\n", what, i, line);
    buf_adds(msg, "  expected: ");
    buf_add_escaped(msg, want->data ? want->data : "", want->len, MAX_SHOWN);
    buf_adds(msg, "\n  actual:   ");
    buf_add_escaped(msg, got->data ? got->data : "", got->len, MAX_SHOWN);
    buf_addc(msg, '\n');
}

typedef enum Verdict { V_OK, V_FAIL, V_CRASH } Verdict;

/* Front-end goldens: for each existing FILE.{tokens,ast,lir} sidecar, the
 * stdout of `--emit=KIND` must match it (or, with --update-goldens, is
 * written to it). */
static Verdict check_goldens(const Runner *r, const Test *t, const char *dir, const Spec *sp, const char *lir_path,
                             Buf *msg) {
    static const char *const kinds[] = {"tokens", "ast", "lir"};
    char *base = xstrndup(t->path, strlen(t->path) - (ends_with(t->path, ".arnoldc") ? strlen(".arnoldc") : 0));
    Verdict v = V_OK;
    size_t k;
    for (k = 0; k < sizeof kinds / sizeof kinds[0] && v == V_OK; k++) {
        Buf name = {0}, want = {0}, got = {0}, gerr = {0}, emit = {0};
        char **argv = NULL;
        size_t argc = 0, i;
        char *g_out = path_join2(dir, "golden.stdout"), *g_err = path_join2(dir, "golden.stderr");
        ProcOutcome o;
        buf_printf(&name, "%s.%s", base, kinds[k]);
        if (!read_file(name.data, &want)) {
            free(name.data);
            free(g_out);
            free(g_err);
            continue;
        }
        buf_printf(&emit, "--emit=%s", kinds[k]);
        push_str(&argv, &argc, (char *)r->compiler);
        push_str(&argv, &argc, emit.data);
        push_str(&argv, &argc, "--plain");
        push_str(&argv, &argc, "--color=never");
        /* M6: --emit=tokens / ast dump the root only; --emit=lir loads the
         * whole program, so it needs the materialised copy */
        push_str(&argv, &argc, (char *)(k == 2 && lir_path ? lir_path : t->path));
        for (i = 0; i < r->ncompiler_args; i++) push_str(&argv, &argc, r->compiler_args[i]);
        for (i = 0; i < sp->nflags; i++) push_str(&argv, &argc, sp->flags[i]);
        for (i = 0; i < t->nmode_flags; i++) push_str(&argv, &argc, t->mode_flags[i]);
        if (t->std) {
            Buf f = {0};
            buf_printf(&f, "--std=%s", t->std);
            push_str(&argv, &argc, f.data);
        }
        push_str(&argv, &argc, NULL);
        o = run_proc(r, argv, NULL, g_out, g_err);
        read_file(g_out, &got);
        read_file(g_err, &gerr);
        if (!o.spawned || o.interrupted) {
            buf_printf(msg, "%s golden: cannot run the compiler\n", kinds[k]);
            v = V_FAIL;
        } else if (o.timed_out || o.signaled || sanitizer_report(&gerr) || reports_ice(&gerr)) {
            buf_printf(msg, "--emit=%s crashed (%s)\n", kinds[k],
                       o.timed_out ? "timeout" : o.signaled ? signal_name(o.sig) : "sanitizer report or ICE");
            buf_add_lines(msg, "  | ", gerr.data, gerr.len, MAX_STDERR_LINES);
            v = V_CRASH;
        } else if (o.exit_code != 0 && o.exit_code != 1) {
            buf_printf(msg, "--emit=%s exited with status %d\n", kinds[k], o.exit_code);
            buf_add_lines(msg, "  | ", gerr.data, gerr.len, MAX_STDERR_LINES);
            v = V_FAIL;
        } else if (r->update_goldens) {
            if (got.len != want.len || (got.len && memcmp(got.data, want.data, got.len) != 0)) {
                if (!write_file(name.data, got.data ? got.data : "", got.len)) {
                    buf_printf(msg, "cannot write %s: %s\n", name.data, strerror(errno));
                    v = V_FAIL;
                } else {
                    fprintf(stderr, "runner: updated %s\n", name.data);
                }
            }
        } else if (got.len != want.len || (got.len && memcmp(got.data, want.data, got.len) != 0)) {
            Buf what = {0};
            buf_printf(&what, "--emit=%s golden %s", kinds[k], name.data);
            describe_mismatch(msg, what.data, &want, &got);
            buf_printf(msg, "  (regenerate with `make update-goldens` and review the diff)\n");
            if (gerr.len) buf_add_lines(msg, "  | ", gerr.data, gerr.len, MAX_STDERR_LINES);
            free(what.data);
            v = V_FAIL;
        }
        free(name.data);
        free(want.data);
        free(got.data);
        free(gerr.data);
        free(argv);
        free(g_out);
        free(g_err);
    }
    free(base);
    return v;
}

/* ---- M6 helpers: materialised tests, placeholders, C hosts ---------------- */

/* mkdir -p for the directory part of path (dirs_only: path itself too). */
static bool mkdir_parents(const char *path, bool dirs_only) {
    char *p = xstrdup(path);
    size_t i, n = strlen(p);
    bool ok = true;
    for (i = 1; i <= n && ok; i++) {
        if (p[i] == '/' || (dirs_only && i == n)) {
            char save = p[i];
            p[i] = '\0';
            if (mkdir(p, 0755) != 0 && errno != EEXIST) ok = false;
            p[i] = save;
        }
    }
    free(p);
    return ok;
}

/* A relative path inside TMP/src: not empty, not absolute, no `..`. */
static bool safe_rel_path(const char *p) {
    const char *c = p;
    if (!*p || *p == '/') return false;
    for (;;) {
        size_t len = strcspn(c, "/");
        if (len == 2 && c[0] == '.' && c[1] == '.') return false;
        if (!c[len]) return true;
        c += len + 1;
    }
}

static const char *base_name(const char *path) {
    const char *s = strrchr(path, '/');
    return s ? s + 1 : path;
}

/* "dir/name.ext" -> "name" (malloc). */
static char *stem_of(const char *path) {
    const char *b = base_name(path), *dot = strrchr(b, '.');
    return xstrndup(b, dot && dot != b ? (size_t)(dot - b) : strlen(b));
}

/* Replace $SRC, $TESTDIR and $TMP (malloc). */
static char *expand_vars(const char *s, const char *src, const char *testdir, const char *tmp) {
    Buf b = {0};
    while (*s) {
        if (strncmp(s, "$SRC", 4) == 0) {
            buf_adds(&b, src);
            s += 4;
        } else if (strncmp(s, "$TESTDIR", 8) == 0) {
            buf_adds(&b, testdir);
            s += 8;
        } else if (strncmp(s, "$TMP", 4) == 0) {
            buf_adds(&b, tmp);
            s += 4;
        } else {
            buf_addc(&b, *s++);
        }
    }
    buf_addc(&b, '\0');
    return b.data;
}

static void expand_all(char **v, size_t n, const char *src, const char *testdir, const char *tmp) {
    size_t i;
    for (i = 0; i < n; i++) {
        char *x = expand_vars(v[i], src, testdir, tmp);
        free(v[i]);
        v[i] = x;
    }
}

/* REQUIRES words: NULL when all hold, else the first that does not. */
static const char *unmet_requirement(const Spec *sp) {
    size_t i;
    for (i = 0; i < sp->nrequires; i++) {
        const char *w = sp->requires[i];
        bool ok;
        if (strcmp(w, "macos") == 0) {
#if defined(__APPLE__)
            ok = true;
#else
            ok = false;
#endif
        } else if (strcmp(w, "linux") == 0) {
#if defined(__linux__)
            ok = true;
#else
            ok = false;
#endif
        } else if (strcmp(w, "arm64") == 0) {
#if defined(__aarch64__) || defined(__arm64__)
            ok = true;
#else
            ok = false;
#endif
        } else if (strcmp(w, "x86_64") == 0) {
#if defined(__x86_64__)
            ok = true;
#else
            ok = false;
#endif
        } else if (strcmp(w, "non-root") == 0) {
            ok = geteuid() != 0;
        } else {
            return w; /* unknown words never hold (a typo must not skip silently: see below) */
        }
        if (!ok) return w;
    }
    return NULL;
}

static bool known_requirement(const char *w) {
    return strcmp(w, "macos") == 0 || strcmp(w, "linux") == 0 || strcmp(w, "arm64") == 0 ||
           strcmp(w, "x86_64") == 0 || strcmp(w, "non-root") == 0;
}

/* Write the MODULE / MKDIR / SYMLINK / CHMOD layout below src and copy the
 * test itself to src/<ROOT>. */
static bool materialise(const Spec *sp, const Buf *src_text, const char *test_path, const char *src, char **root_out,
                        char **unenforced_out,
                        Buf *msg) {
    size_t i;
    const char *rootrel = sp->root ? sp->root : base_name(test_path);
    char *root;
    if (!safe_rel_path(rootrel)) {
        buf_printf(msg, "malformed test: ROOT `%s` must be a relative path without `..`\n", rootrel);
        return false;
    }
    if (!mkdir_parents(src, true)) {
        buf_printf(msg, "cannot create %s: %s\n", src, strerror(errno));
        return false;
    }
    for (i = 0; i < sp->nmkdirs; i++) {
        char *p;
        if (!safe_rel_path(sp->mkdirs[i])) {
            buf_printf(msg, "malformed test: MKDIR `%s` must be a relative path without `..`\n", sp->mkdirs[i]);
            return false;
        }
        p = path_join2(src, sp->mkdirs[i]);
        if (!mkdir_parents(p, true)) {
            buf_printf(msg, "cannot create %s: %s\n", p, strerror(errno));
            free(p);
            return false;
        }
        free(p);
    }
    for (i = 0; i < sp->nfiles; i++) {
        char *p;
        if (!safe_rel_path(sp->files[i].path)) {
            buf_printf(msg, "malformed test: MODULE `%s` must be a relative path without `..`\n", sp->files[i].path);
            return false;
        }
        p = path_join2(src, sp->files[i].path);
        if (!mkdir_parents(p, false) ||
            !write_file(p, sp->files[i].text.data ? sp->files[i].text.data : "", sp->files[i].text.len)) {
            buf_printf(msg, "cannot write %s: %s\n", p, strerror(errno));
            free(p);
            return false;
        }
        free(p);
    }
    root = path_join2(src, rootrel);
    if (!mkdir_parents(root, false) || !write_file(root, src_text->data ? src_text->data : "", src_text->len)) {
        buf_printf(msg, "cannot write %s: %s\n", root, strerror(errno));
        free(root);
        return false;
    }
    for (i = 0; i < sp->nsymlinks; i++) {
        const char *arrow = strstr(sp->symlinks[i], " -> ");
        char *link = xstrndup(sp->symlinks[i], (size_t)(arrow - sp->symlinks[i]));
        char *p;
        if (!safe_rel_path(link)) {
            buf_printf(msg, "malformed test: SYMLINK `%s` must be a relative path without `..`\n", link);
            free(link);
            return false;
        }
        p = path_join2(src, link);
        if (!mkdir_parents(p, false) || symlink(arrow + 4, p) != 0) {
            buf_printf(msg, "cannot create the symlink %s: %s\n", p, strerror(errno));
            free(p);
            free(link);
            return false;
        }
        free(p);
        free(link);
    }
    for (i = 0; i < sp->nchmods; i++) {
        char *end;
        long mode = strtol(sp->chmods[i], &end, 8);
        char *p;
        while (*end == ' ' || *end == '\t') end++;
        if (end == sp->chmods[i] || mode < 0 || mode > 07777 || !safe_rel_path(end)) {
            buf_printf(msg, "malformed test: CHMOD `%s` (want `// CHMOD: 000 rel/path`)\n", sp->chmods[i]);
            return false;
        }
        p = path_join2(src, end);
        if (chmod(p, (mode_t)mode) != 0) {
            buf_printf(msg, "cannot chmod %s: %s\n", p, strerror(errno));
            free(p);
            return false;
        }
        /* The mode is meant to lock the file: check that it does. Keying on
         * the uid alone is not enough (some file systems ignore modes). */
        if (!(mode & 0400) && !*unenforced_out) {
            struct stat st;
            if (stat(p, &st) == 0 && S_ISREG(st.st_mode)) {
                FILE *probe = fopen(p, "rb");
                if (probe) {
                    fclose(probe);
                    *unenforced_out = xstrdup(end);
                }
            }
        }
        free(p);
    }
    *root_out = root;
    return true;
}

/* Undo CHMOD so the temp tree can be removed and nothing stays unreadable. */
static void restore_modes(const Spec *sp, const char *src) {
    size_t i;
    for (i = 0; i < sp->nchmods; i++) {
        char *end;
        (void)strtol(sp->chmods[i], &end, 8);
        while (*end == ' ' || *end == '\t') end++;
        if (safe_rel_path(end)) {
            char *p = path_join2(src, end);
            struct stat st;
            if (lstat(p, &st) == 0 && !S_ISLNK(st.st_mode)) (void)chmod(p, S_ISDIR(st.st_mode) ? 0755 : 0644);
            free(p);
        }
    }
}

/* Run a compiler-like process; V_CRASH on a signal, hang, sanitizer report
 * or ICE, V_FAIL when it could not run or exited non-zero, else V_OK.
 * *out / *err receive its output. */
static Verdict run_tool(const Runner *r, char **argv, const char *dir, const char *what, Buf *out, Buf *err,
                        Buf *msg) {
    char *o_path = path_join2(dir, "tool.stdout"), *e_path = path_join2(dir, "tool.stderr");
    ProcOutcome o = run_proc(r, argv, NULL, o_path, e_path);
    Verdict v = V_OK;
    read_file(o_path, out);
    read_file(e_path, err);
    free(o_path);
    free(e_path);
    if (!o.spawned || o.interrupted) {
        buf_printf(msg, "%s: cannot run (or interrupted)\n", what);
        return V_FAIL;
    }
    if (o.timed_out || o.signaled || sanitizer_report(err) || reports_ice(err)) {
        buf_printf(msg, "%s crashed (%s)\n", what,
                   o.timed_out ? "timeout" : o.signaled ? signal_name(o.sig) : "sanitizer report or ICE");
        v = V_CRASH;
    } else if (o.exit_code != 0) {
        buf_printf(msg, "%s failed (exit status %d)\n", what, o.exit_code);
        v = V_FAIL;
    }
    if (v != V_OK) buf_add_lines(msg, "  | ", err->data, err->len, MAX_STDERR_LINES);
    return v;
}

/* --strict-c: the generated C must be clean under -Wall -Wextra -Wpedantic
 * -Werror -O2 (the builtin-redeclaration warning excepted, §4.10). */
static Verdict strict_check(const Runner *r, const char *dir, const char *gen_c, Buf *msg) {
    char **argv = NULL;
    size_t argc = 0, i;
    Buf sout = {0}, serr = {0};
    char *s_out = path_join2(dir, "strict.stdout"), *s_err = path_join2(dir, "strict.stderr");
    char *obj = path_join2(dir, "strict.o");
    ProcOutcome o;
    for (i = 0; i < r->nstrict_cc; i++) push_str(&argv, &argc, r->strict_cc[i]);
    push_str(&argv, &argc, "-std=c11");
    push_str(&argv, &argc, "-Wall");
    push_str(&argv, &argc, "-Wextra");
    push_str(&argv, &argc, "-Wpedantic");
    push_str(&argv, &argc, "-Werror");
    /* M6 (§4.10): a user extern is the user's claim */
    if (r->strict_redecl) push_str(&argv, &argc, (char *)r->strict_redecl);
    /* A real optimising compile: -fsyntax-only skips gcc's middle end,
     * where -Wmaybe-uninitialized, -Warray-bounds etc. live. Same
     * semantics flags as arnoldc's own build. */
    push_str(&argv, &argc, "-O2");
    push_str(&argv, &argc, "-fwrapv");
    push_str(&argv, &argc, "-fno-strict-aliasing");
    push_str(&argv, &argc, "-c");
    push_str(&argv, &argc, (char *)gen_c);
    push_str(&argv, &argc, "-o");
    push_str(&argv, &argc, obj);
    push_str(&argv, &argc, NULL);
    o = run_proc(r, argv, NULL, s_out, s_err);
    read_file(s_out, &sout);
    read_file(s_err, &serr);
    free(argv);
    free(s_out);
    free(s_err);
    free(obj);
    if (o.interrupted) {
        buf_adds(msg, "interrupted\n");
        return V_FAIL;
    }
    if (!o.spawned || o.timed_out || o.signaled || o.exit_code != 0) {
        buf_printf(msg, "generated C %s is not clean under `%s -std=c11 -Wall -Wextra -Wpedantic -Werror -O2`\n",
                   gen_c, r->strict_cc_text);
        buf_add_lines(msg, "  | ", serr.data, serr.len, MAX_STDERR_LINES);
        free(sout.data);
        free(serr.data);
        return V_FAIL;
    }
    free(sout.data);
    free(serr.data);
    return V_OK;
}

/* Common compiler arguments after the input: runner args, FLAGS, MODE
 * flags, --std. */
static void push_compile_flags(const Runner *r, const Test *t, const Spec *sp, char ***argv, size_t *argc,
                               bool with_spec_flags) {
    size_t i;
    for (i = 0; i < r->ncompiler_args; i++) push_str(argv, argc, r->compiler_args[i]);
    if (with_spec_flags)
        for (i = 0; i < sp->nflags; i++) push_str(argv, argc, sp->flags[i]);
    if (sp->mode_flags_set)
        for (i = 0; i < sp->nmode_flags; i++) push_str(argv, argc, sp->mode_flags[i]);
    else
        for (i = 0; i < t->nmode_flags; i++) push_str(argv, argc, t->mode_flags[i]);
    if (t->std) {
        Buf f = {0};
        buf_printf(&f, "--std=%s", t->std);
        push_str(argv, argc, f.data);
    }
}

/* Is flag one that changes the runtime archive's cache key (so it must be
 * passed to --print-runtime too)? */
static bool runtime_key_flag(const char *f) {
    return strncmp(f, "-O", 2) == 0 || strcmp(f, "-g") == 0 || strcmp(f, "--checked") == 0 ||
           strcmp(f, "--unchecked") == 0 || strncmp(f, "--cc", 4) == 0;
}

/* M6 HOST-LIB: TMP/libNAME.a from C files, before the compile. */
static Verdict build_host_libs(const Runner *r, const Spec *sp, const char *dir, const char *src, const char *testdir,
                               Buf *msg) {
    size_t k, i;
    for (k = 0; k < sp->nhost_lib_specs; k++) {
        char **words = NULL, **argv = NULL, **objs = NULL;
        size_t nwords = 0, argc = 0, nobjs = 0;
        Buf lib = {0}, out = {0}, err = {0};
        Verdict v;
        split_words(sp->host_lib_specs[k], strlen(sp->host_lib_specs[k]), &words, &nwords);
        if (nwords < 2) {
            buf_adds(msg, "malformed test: HOST-LIB needs `NAME file.c...`\n");
            return V_FAIL;
        }
        for (i = 1; i < nwords; i++) {
            char *p = path_join2(src, words[i]);
            Buf o = {0};
            if (access(p, R_OK) != 0) {
                free(p);
                p = path_join2(testdir, words[i]);
            }
            if (access(p, R_OK) != 0) {
                buf_printf(msg, "HOST-LIB file %s not found in %s or %s\n", words[i], src, testdir);
                return V_FAIL;
            }
            buf_printf(&o, "%s/lib%s_%zu.o", dir, words[0], i);
            argc = 0;
            for (size_t h = 0; h < r->nhost_cc; h++) push_str(&argv, &argc, r->host_cc[h]);
            push_str(&argv, &argc, "-std=c11");
            push_str(&argv, &argc, "-c");
            push_str(&argv, &argc, p);
            push_str(&argv, &argc, "-o");
            push_str(&argv, &argc, o.data);
            push_str(&argv, &argc, NULL);
            out.len = err.len = 0;
            v = run_tool(r, argv, dir, "HOST-LIB compile", &out, &err, msg);
            if (v == V_CRASH) v = V_FAIL; /* the host's cc, not arnoldc */
            if (v != V_OK) return v;
            push_str(&objs, &nobjs, o.data);
        }
        buf_printf(&lib, "%s/lib%s.a", dir, words[0]);
        argc = 0;
        push_str(&argv, &argc, "ar");
        push_str(&argv, &argc, "rcs");
        push_str(&argv, &argc, lib.data);
        for (i = 0; i < nobjs; i++) push_str(&argv, &argc, objs[i]);
        push_str(&argv, &argc, NULL);
        out.len = err.len = 0;
        v = run_tool(r, argv, dir, "HOST-LIB ar", &out, &err, msg);
        if (v == V_CRASH) v = V_FAIL;
        if (v != V_OK) return v;
    }
    return V_OK;
}

/* C HOST mode after the test's own object TMP/prog.o was built: the
 * HOST-OBJECTs, header checks, the runtime archive and the host link. */
static Verdict build_host(const Runner *r, const Test *t, const Spec *sp, const char *dir, const char *src,
                          const char *testdir, const char *inc, const char *prog_o, char **headers, size_t nheaders,
                          const char *prog, Buf *msg) {
    char **objs = NULL, **argv = NULL;
    size_t nobjs = 0, argc = 0, i, k;
    Buf out = {0}, err = {0};
    Verdict v;
    char *runtime;
    const char *san = getenv("ARNOLDC_SANITIZE");

    push_str(&objs, &nobjs, xstrdup(prog_o));
    for (k = 0; k < sp->nhost_objects; k++) {
        char **words = NULL;
        size_t nwords = 0;
        char *path, *obj, *stem, *hdr;
        Buf a = {0};
        split_flag_words(sp->host_objects[k], strlen(sp->host_objects[k]), &words, &nwords);
        if (nwords == 0) {
            buf_adds(msg, "malformed test: empty HOST-OBJECT\n");
            return V_FAIL;
        }
        path = words[0][0] == '/' ? xstrdup(words[0]) : path_join2(src, words[0]);
        buf_printf(&a, "%s/obj%zu.o", dir, k + 1);
        obj = a.data;
        stem = stem_of(words[0]);
        a.data = NULL;
        a.len = a.cap = 0;
        buf_printf(&a, "--emit-header=%s/%s.h", inc, stem);
        hdr = a.data;
        argc = 0;
        push_str(&argv, &argc, (char *)r->compiler);
        push_str(&argv, &argc, path);
        push_str(&argv, &argc, "-c");
        push_str(&argv, &argc, "-o");
        push_str(&argv, &argc, obj);
        push_str(&argv, &argc, hdr);
        push_compile_flags(r, t, sp, &argv, &argc, false);
        for (i = 1; i < nwords; i++) push_str(&argv, &argc, words[i]);
        if (r->strict_cc) push_str(&argv, &argc, "--keep-c");
        push_str(&argv, &argc, NULL);
        out.len = err.len = 0;
        v = run_tool(r, argv, dir, "HOST-OBJECT compile", &out, &err, msg);
        if (v != V_OK) return v;
        if (r->strict_cc) {
            Buf g = {0};
            buf_printf(&g, "%s.c", obj);
            v = strict_check(r, dir, g.data, msg);
            if (v != V_OK) return v;
        }
        push_str(&objs, &nobjs, obj);
        push_str(&headers, &nheaders, xstrdup(hdr + strlen("--emit-header=")));
    }
    /* every header must stand on its own */
    for (k = 0; k < nheaders; k++) {
        struct stat st;
        if (stat(headers[k], &st) != 0) {
            buf_printf(msg, "--emit-header did not write %s\n", headers[k]);
            return V_FAIL;
        }
        argc = 0;
        for (i = 0; i < r->nhost_cc; i++) push_str(&argv, &argc, r->host_cc[i]);
        push_str(&argv, &argc, "-std=c11");
        push_str(&argv, &argc, "-Wall");
        push_str(&argv, &argc, "-Wextra");
        push_str(&argv, &argc, "-Wpedantic");
        push_str(&argv, &argc, "-Werror");
        push_str(&argv, &argc, "-fsyntax-only");
        push_str(&argv, &argc, "-x");
        push_str(&argv, &argc, "c");
        push_str(&argv, &argc, headers[k]);
        push_str(&argv, &argc, NULL);
        out.len = err.len = 0;
        v = run_tool(r, argv, dir, "header self-containment check (-fsyntax-only)", &out, &err, msg);
        if (v != V_OK) return v;
    }
    /* the runtime archive, built for the same key-relevant flags */
    argc = 0;
    push_str(&argv, &argc, (char *)r->compiler);
    push_str(&argv, &argc, "--print-runtime");
    for (i = 0; i < r->ncompiler_args; i++)
        if (runtime_key_flag(r->compiler_args[i])) push_str(&argv, &argc, r->compiler_args[i]);
    for (i = 0; i < sp->nflags; i++)
        if (runtime_key_flag(sp->flags[i])) push_str(&argv, &argc, sp->flags[i]);
    for (i = 0; i < t->nmode_flags; i++)
        if (runtime_key_flag(t->mode_flags[i])) push_str(&argv, &argc, t->mode_flags[i]);
    push_str(&argv, &argc, NULL);
    out.len = err.len = 0;
    v = run_tool(r, argv, dir, "arnoldc --print-runtime", &out, &err, msg);
    if (v != V_OK) return v;
    while (out.len && (out.data[out.len - 1] == '\n' || out.data[out.len - 1] == '\r')) out.len--;
    runtime = xstrndup(out.data ? out.data : "", out.len);
    if (!*runtime || access(runtime, R_OK) != 0) {
        buf_printf(msg, "arnoldc --print-runtime printed `%s`, which is not a readable file\n", runtime);
        return V_FAIL;
    }
    /* the host program */
    argc = 0;
    for (i = 0; i < r->nhost_cc; i++) push_str(&argv, &argc, r->host_cc[i]);
    push_str(&argv, &argc, "-std=c11");
    push_str(&argv, &argc, "-Wall");
    push_str(&argv, &argc, "-Wextra");
    push_str(&argv, &argc, "-Wpedantic");
    push_str(&argv, &argc, "-Werror");
    if (san && *san) {
        Buf f = {0};
        buf_printf(&f, "-fsanitize=%s", san);
        push_str(&argv, &argc, f.data);
    }
    push_str(&argv, &argc, "-I");
    push_str(&argv, &argc, (char *)inc);
    push_str(&argv, &argc, "-I");
    push_str(&argv, &argc, (char *)src);
    for (i = 0; i < sp->nhost_cflags; i++) push_str(&argv, &argc, sp->host_cflags[i]);
    for (k = 0; k < sp->nhost_c; k++) {
        char *p = path_join2(src, sp->host_c[k]);
        if (access(p, R_OK) != 0) {
            free(p);
            p = path_join2(testdir, sp->host_c[k]);
        }
        if (access(p, R_OK) != 0) {
            buf_printf(msg, "HOST-C file %s not found in %s or %s\n", sp->host_c[k], src, testdir);
            return V_FAIL;
        }
        push_str(&argv, &argc, p);
    }
    for (k = 0; k < nobjs; k++) push_str(&argv, &argc, objs[k]);
    push_str(&argv, &argc, runtime);
    for (i = 0; i < sp->nhost_libs; i++) push_str(&argv, &argc, sp->host_libs[i]);
    push_str(&argv, &argc, "-lm");
    push_str(&argv, &argc, "-o");
    push_str(&argv, &argc, (char *)prog);
    push_str(&argv, &argc, NULL);
    out.len = err.len = 0;
    v = run_tool(r, argv, dir, "host C compile and link", &out, &err, msg);
    if (v == V_CRASH) v = V_FAIL; /* the host's cc, not arnoldc */
    return v;
}

static bool file_contains(const char *path, const char *needle) {
    Buf b = {0};
    bool found = read_file(path, &b) && mem_find(b.data ? b.data : "", b.len, needle) != NULL;
    free(b.data);
    return found;
}

static Verdict run_test(const Runner *r, const Test *t, const char *dir, bool *xfail_directive, Buf *msg) {
    const char *path = t->path;
    Buf src = {0}, cout = {0}, cerr = {0}, pout = {0}, perr = {0};
    Spec sp;
    char *prog = path_join2(dir, "prog");
    char *c_out = path_join2(dir, "compile.stdout"), *c_err = path_join2(dir, "compile.stderr");
    char *p_out = path_join2(dir, "run.stdout"), *p_err = path_join2(dir, "run.stderr");
    char *in_path = NULL;
    char **argv = NULL;
    size_t argc = 0, i;
    ProcOutcome o;
    bool json, host, materialised;
    char *testdir, *srcdir, *root, *inc = path_join2(dir, "inc");
    char *out_file, *header = NULL, *gen_c;
    char **headers = NULL;
    size_t nheaders = 0;
    bool want_c, header_only;

    memset(&sp, 0, sizeof sp);
    if (!read_file(path, &src)) {
        buf_printf(msg, "cannot read %s: %s\n", path, strerror(errno));
        return V_FAIL;
    }
    load_spec(path, &src, &sp, t->mode);
    if (sp.no_sanitize) unsetenv("ARNOLDC_SANITIZE"); /* this worker process only */
    /* decision (d): a 1.x program keeps its exact diagnostics, so a ported
     * legacy case may not gain a warning nobody expected */
    if (in_legacy_dir(path)) sp.strict_warnings = true;
    *xfail_directive = sp.xfail;
    for (i = 0; i < sp.nrequires; i++)
        if (!known_requirement(sp.requires[i]))
            buf_printf(&sp.error, "unknown REQUIRES word `%s` (macos linux arm64 x86_64 non-root)\n", sp.requires[i]);
    if (sp.error.len) {
        buf_adds(msg, "malformed test:\n");
        buf_add_lines(msg, "  ", sp.error.data, sp.error.len, MAX_STDERR_LINES);
        return V_FAIL;
    }
    {
        const char *unmet = unmet_requirement(&sp);
        if (unmet) {
            buf_printf(msg, "skipped: REQUIRES %s does not hold here\n", unmet);
            return V_OK;
        }
    }

    /* ---- M6: materialise MODULE blocks etc., expand $SRC / $TESTDIR / $TMP ---- */
    testdir = dirname_of(path);
    if (!testdir) testdir = xstrdup("."); /* M7: a bare FILE.arnoldc argument (no directory) */
    materialised = sp.nfiles || sp.nmkdirs || sp.nsymlinks || sp.nchmods || sp.root;
    if (materialised) {
        srcdir = path_join2(dir, "src");
        char *unenforced = NULL;
        if (!materialise(&sp, &src, path, srcdir, &root, &unenforced, msg)) {
            free(unenforced);
            return V_FAIL;
        }
        if (unenforced) {
            restore_modes(&sp, srcdir);
            buf_printf(msg, "skipped: CHMOD did not make %s unreadable here (root, or a file system that ignores modes)\n",
                       unenforced);
            free(unenforced);
            return V_OK;
        }
    } else {
        srcdir = xstrdup(testdir);
        root = xstrdup(path);
    }
    expand_all(sp.flags, sp.nflags, srcdir, testdir, dir);
    expand_all(sp.args, sp.nargs, srcdir, testdir, dir);
    expand_all(sp.env, sp.nenv, srcdir, testdir, dir);
    expand_all(sp.host_cflags, sp.nhost_cflags, srcdir, testdir, dir);
    expand_all(sp.host_libs, sp.nhost_libs, srcdir, testdir, dir);
    expand_all(sp.host_objects, sp.nhost_objects, srcdir, testdir, dir);
    for (i = 0; i < t->nmode_flags; i++) push_str(&sp.mode_flags, &sp.nmode_flags, xstrdup(t->mode_flags[i]));
    expand_all(sp.mode_flags, sp.nmode_flags, srcdir, testdir, dir);
    sp.mode_flags_set = true;
    for (i = 0; i < sp.nenv; i++) {
        char *eq = strchr(sp.env[i], '=');
        *eq = '\0';
        setenv(sp.env[i], eq + 1, 1); /* this worker process only */
        *eq = '=';
    }
    host = sp.nhost_c > 0;
    if (sp.nhost_objects && !host) {
        buf_adds(msg, "malformed test: HOST-OBJECT needs HOST-C\n");
        return V_FAIL;
    }
    if (host || sp.emit_header) {
        char *stem = stem_of(root);
        Buf h = {0};
        if (!mkdir_parents(inc, true)) {
            buf_printf(msg, "cannot create %s: %s\n", inc, strerror(errno));
            return V_FAIL;
        }
        buf_printf(&h, "%s/%s", inc, sp.emit_header ? sp.emit_header : stem);
        if (!sp.emit_header) buf_adds(&h, ".h");
        header = h.data;
        free(stem);
        push_str(&headers, &nheaders, xstrdup(header));
    }

    /* ---- front-end goldens (.tokens / .ast / .lir sidecars) ---- */
    {
        Verdict gv = check_goldens(r, t, dir, &sp, materialised ? root : NULL, msg);
        if (gv != V_OK) {
            restore_modes(&sp, srcdir);
            return gv;
        }
    }

    /* ---- M6 HOST-LIB: static libraries the compile links ---- */
    if (sp.nhost_lib_specs) {
        Verdict lv = build_host_libs(r, &sp, dir, srcdir, testdir, msg);
        if (lv != V_OK) {
            restore_modes(&sp, srcdir);
            return lv;
        }
    }

    /* ---- compile ---- */
    json = sp.nexpects > 0 || sp.expect_fail || sp.strict_warnings;
    out_file = host ? path_join2(dir, "prog.o") : xstrdup(prog);
    want_c = (r->strict_cc || sp.nc_needles || sp.nc_antineedles) && !(sp.emit_header && !host);
    push_str(&argv, &argc, (char *)r->compiler);
    push_str(&argv, &argc, root);
    if (host) push_str(&argv, &argc, "-c");
    if (host || !header) { /* EMIT-HEADER alone: only the header (no -o) */
        push_str(&argv, &argc, "-o");
        push_str(&argv, &argc, out_file);
    }
    if (header) {
        Buf h = {0};
        buf_printf(&h, "--emit-header=%s", header);
        push_str(&argv, &argc, h.data);
    }
    push_compile_flags(r, t, &sp, &argv, &argc, true);
    if (json) push_str(&argv, &argc, "--diag-format=json");
    /* --emit=KIND in the test's flags: a dump, which has no C to keep
     * (arnoldc: E0637, --keep-c does not apply) */
    for (i = 0; want_c && i < argc; i++)
        if (argv[i] && (strncmp(argv[i], "--emit=", 7) == 0 || strcmp(argv[i], "--emit") == 0)) want_c = false;
    if (want_c) push_str(&argv, &argc, "--keep-c");
    push_str(&argv, &argc, NULL);

    o = run_proc(r, argv, NULL, c_out, c_err);
    restore_modes(&sp, srcdir);
    read_file(c_out, &cout);
    read_file(c_err, &cerr);
    if (!o.spawned) {
        buf_printf(msg, "cannot fork: %s\n", strerror(errno));
        return V_FAIL;
    }
    if (o.interrupted) {
        buf_adds(msg, "interrupted\n");
        return V_FAIL;
    }
    if (o.timed_out) {
        buf_printf(msg, "compiler hung: killed after %ds\n", r->timeout_secs);
        return V_CRASH;
    }
    if (o.signaled) {
        buf_printf(msg, "compiler killed by %s (%d)\n", signal_name(o.sig), o.sig);
        buf_add_lines(msg, "  | ", cerr.data, cerr.len, MAX_STDERR_LINES);
        return V_CRASH;
    }
    {
        const char *san = sanitizer_report(&cerr);
        if (san) {
            buf_printf(msg, "compiler sanitizer report (%s)\n", san);
            buf_add_lines(msg, "  | ", cerr.data, cerr.len, MAX_STDERR_LINES);
            return V_CRASH;
        }
    }
    if (reports_ice(&cerr) || reports_ice(&cout)) {
        buf_adds(msg, "internal compiler error (E0699)\n");
        buf_add_lines(msg, "  | ", cerr.data, cerr.len, MAX_STDERR_LINES);
        return V_CRASH;
    }
    if (o.exit_code == 127 && mem_find(cerr.data, cerr.len, "runner: cannot execute")) {
        buf_add_lines(msg, "", cerr.data, cerr.len, 3);
        return V_FAIL;
    }

    if (sp.expect_fail) {
        bool ok = true;
        if (o.exit_code != 1) {
            if (o.exit_code == 0) buf_adds(msg, "compiled successfully, but a compile error was expected\n");
            else buf_printf(msg, "compiler exited with status %d, expected 1 (compile error)\n", o.exit_code);
            ok = false;
        }
        if (ok && !check_diags(&sp, &cerr, true, root, msg)) ok = false;
        if (!ok) {
            buf_add_lines(msg, "  | ", cerr.data, cerr.len, MAX_STDERR_LINES);
            return V_FAIL;
        }
        return V_OK;
    }
    if (o.exit_code != 0) {
        buf_printf(msg, "compile failed (exit status %d)\n", o.exit_code);
        buf_add_lines(msg, "  | ", cerr.data, cerr.len, MAX_STDERR_LINES);
        return V_FAIL;
    }
    if ((sp.nexpects || sp.strict_warnings) && !check_diags(&sp, &cerr, false, root, msg)) {
        buf_add_lines(msg, "  | ", cerr.data, cerr.len, MAX_STDERR_LINES);
        return V_FAIL;
    }

    /* ---- generated-C hygiene (--strict-c) and EXPECT-C-* ---- */
    {
        Buf g = {0};
        buf_printf(&g, "%s.c", out_file);
        gen_c = g.data;
    }
    header_only = header && !host; /* --emit-header alone writes only the header */
    if (header_only && (sp.nc_needles || sp.nc_antineedles)) {
        buf_adds(msg, "malformed test: EXPECT-C-* needs a compile (EMIT-HEADER alone only writes the header)\n");
        return V_FAIL;
    }
    if (r->strict_cc && !header_only) {
        Verdict sv = strict_check(r, dir, gen_c, msg);
        if (sv != V_OK) return sv;
    }
    for (i = 0; i < sp.nc_needles; i++) {
        if (!file_contains(gen_c, sp.c_needles[i])) {
            buf_printf(msg, "generated C %s does not contain `%s`\n", gen_c, sp.c_needles[i]);
            return V_FAIL;
        }
    }
    for (i = 0; i < sp.nc_antineedles; i++) {
        if (file_contains(gen_c, sp.c_antineedles[i])) {
            buf_printf(msg, "generated C %s contains `%s`\n", gen_c, sp.c_antineedles[i]);
            return V_FAIL;
        }
    }
    for (i = 0; i < sp.nheader_needles; i++) {
        if (!header || !file_contains(header, sp.header_needles[i])) {
            buf_printf(msg, "header %s does not contain `%s`\n", header ? header : "(no EMIT-HEADER)",
                       sp.header_needles[i]);
            return V_FAIL;
        }
    }

    /* ---- C host (HOST-C / HOST-OBJECT) ---- */
    if (host) {
        Verdict hv = build_host(r, t, &sp, dir, srcdir, testdir, inc, out_file, headers, nheaders, prog, msg);
        if (hv != V_OK) return hv;
    } else if (header) {
        /* EMIT-HEADER without a host: the header must still stand alone */
        Verdict hv;
        size_t k = 0;
        Buf hout = {0}, herr = {0};
        argc = 0;
        for (k = 0; k < r->nhost_cc; k++) push_str(&argv, &argc, r->host_cc[k]);
        push_str(&argv, &argc, "-std=c11");
        push_str(&argv, &argc, "-Wall");
        push_str(&argv, &argc, "-Wextra");
        push_str(&argv, &argc, "-Wpedantic");
        push_str(&argv, &argc, "-Werror");
        push_str(&argv, &argc, "-fsyntax-only");
        push_str(&argv, &argc, "-x");
        push_str(&argv, &argc, "c");
        push_str(&argv, &argc, header);
        push_str(&argv, &argc, NULL);
        hv = run_tool(r, argv, dir, "header self-containment check (-fsyntax-only)", &hout, &herr, msg);
        if (hv != V_OK) return hv == V_CRASH ? V_FAIL : hv;
    }
    if (sp.no_run || header_only) {
        if (sp.has_out || sp.has_err || sp.nstderr_needles || sp.exit_code) {
            buf_adds(msg, "malformed test: NO-RUN with run expectations\n");
            return V_FAIL;
        }
        return V_OK;
    }

    /* ---- run ---- */
    if (sp.has_in) {
        in_path = path_join2(dir, "stdin");
        if (!write_file(in_path, sp.in.data ? sp.in.data : "", sp.in.len)) {
            buf_printf(msg, "cannot write %s: %s\n", in_path, strerror(errno));
            return V_FAIL;
        }
    }
    argc = 0;
    push_str(&argv, &argc, prog);
    for (i = 0; i < sp.nargs; i++) push_str(&argv, &argc, sp.args[i]);
    push_str(&argv, &argc, NULL);
    o = run_proc(r, argv, in_path, p_out, p_err);
    read_file(p_out, &pout);
    read_file(p_err, &perr);
    if (!o.spawned) {
        buf_printf(msg, "cannot fork: %s\n", strerror(errno));
        return V_FAIL;
    }
    if (o.interrupted) {
        buf_adds(msg, "interrupted\n");
        return V_FAIL;
    }
    {
        bool ok = true;
        if (o.timed_out) {
            buf_printf(msg, "program timed out after %ds\n", r->timeout_secs);
            ok = false;
        } else if (o.signaled) {
            buf_printf(msg, "program killed by %s (%d)\n", signal_name(o.sig), o.sig);
            ok = false;
        } else if (o.exit_code == 127 && mem_find(perr.data, perr.len, "runner: cannot execute")) {
            buf_add_lines(msg, "", perr.data, perr.len, 3);
            ok = false;
        } else if (o.exit_code != sp.exit_code) {
            buf_printf(msg, "program exit status %d, expected %d\n", o.exit_code, sp.exit_code);
            ok = false;
        }
        if (!o.timed_out && sanitizer_report(&perr)) {
            buf_printf(msg, "program sanitizer report (%s)\n", sanitizer_report(&perr));
            ok = false;
        }
        /* M8 --doc: without EXPECT-STDOUT a doc block may print anything */
        if (!o.timed_out && (sp.has_out || !t->doc) &&
            (pout.len != sp.out.len || (pout.len && memcmp(pout.data, sp.out.data, pout.len) != 0))) {
            describe_mismatch(msg, "stdout", &sp.out, &pout);
            ok = false;
        }
        if (!o.timed_out && sp.has_err &&
            (perr.len != sp.err.len || (perr.len && memcmp(perr.data, sp.err.data, perr.len) != 0))) {
            describe_mismatch(msg, "stderr", &sp.err, &perr);
            ok = false;
        }
        for (i = 0; !o.timed_out && i < sp.nstderr_needles; i++) {
            if (!mem_find(perr.data, perr.len, sp.stderr_needles[i])) {
                buf_printf(msg, "program stderr does not contain `%s`\n", sp.stderr_needles[i]);
                ok = false;
            }
        }
        if (!ok) {
            if (perr.len) {
                buf_adds(msg, "program stderr:\n");
                buf_add_lines(msg, "  | ", perr.data, perr.len, MAX_STDERR_LINES);
            }
            return V_FAIL;
        }
    }
    return V_OK;
}

/* Worker process body: run one test, write "<status char><timeout char:
 * T or .><message>" to fd. */
static void worker_main(const Runner *r0, size_t idx, int fd) {
    Runner rw = *r0; /* this process's copy, to note timeouts in */
    const Runner *r = &rw;
    const Test *t = &r->tests[idx];
    Buf dirb = {0}, msg = {0}, res = {0};
    bool xfail_directive = false, xfail, timeout_seen = false;
    Verdict v;
    Status st;

    buf_printf(&dirb, "%s/%zu", r->tmp_base, idx);
    if (mkdir(dirb.data, 0700) != 0) {
        buf_printf(&msg, "cannot create %s: %s\n", dirb.data, strerror(errno));
        v = V_FAIL;
    } else {
        rw.timeout_seen = &timeout_seen;
        v = run_test(r, t, dirb.data, &xfail_directive, &msg);
    }
    xfail = t->xfail || xfail_directive;
    if (v == V_CRASH) st = ST_CRASH;
    else if (v == V_OK) st = xfail ? ST_XPASS : ST_PASS;
    else st = xfail ? ST_XFAIL : ST_FAIL;
    if (st == ST_XPASS)
        buf_adds(&msg, t->xfail ? "listed in an XFAIL file but passed; remove it from the list\n"
                                : "marked `// XFAIL` but passed; remove the directive\n");
    if (!r->keep) remove_tree(dirb.data);
    else buf_printf(&msg, "kept: %s\n", dirb.data);

    buf_addc(&res, status_chars[st]);
    buf_addc(&res, timeout_seen ? 'T' : '.');
    buf_add(&res, msg.data ? msg.data : "", msg.len);
    (void)write_all_fd(fd, res.data, res.len);
    close(fd);
    _exit(0);
}

/* ------------------------------------------------------------------------ */
/* Scheduler                                                                */
/* ------------------------------------------------------------------------ */

static bool start_worker(Runner *r, Slot *s, size_t idx) {
    int fds[2];
    pid_t pid;
    if (pipe(fds) != 0) {
        fprintf(stderr, "runner: pipe: %s\n", strerror(errno));
        return false;
    }
    fcntl(fds[0], F_SETFD, FD_CLOEXEC);
    fcntl(fds[1], F_SETFD, FD_CLOEXEC); /* compiled programs never inherit it */
    fflush(stdout);
    fflush(stderr);
    pid = fork();
    if (pid < 0) {
        fprintf(stderr, "runner: fork: %s\n", strerror(errno));
        close(fds[0]);
        close(fds[1]);
        return false;
    }
    if (pid == 0) {
        close(fds[0]);
        worker_main(r, idx, fds[1]);
    }
    close(fds[1]);
    s->pid = pid;
    s->fd = fds[0];
    s->test = idx;
    s->start = now_secs();
    s->out.len = 0;
    return true;
}

static void finish_worker(Runner *r, Slot *s) {
    Test *t = &r->tests[s->test];
    int st = 0;
    while (waitpid(s->pid, &st, 0) < 0 && errno == EINTR) {
    }
    close(s->fd);
    s->fd = -1;
    t->secs = now_secs() - s->start;
    t->done = true;
    t->timed_out = false;
    if (s->out.len >= 2) {
        const char *c = strchr(status_chars, s->out.data[0]);
        t->status = c && *c ? (Status)(c - status_chars) : ST_FAIL;
        t->timed_out = s->out.data[1] == 'T';
        t->msg = xstrndup(s->out.data + 2, s->out.len - 2);
    } else {
        Buf m = {0};
        if (WIFSIGNALED(st)) buf_printf(&m, "runner worker killed by %s\n", signal_name(WTERMSIG(st)));
        else buf_printf(&m, "runner worker exited with status %d without a result\n", WEXITSTATUS(st));
        t->status = ST_FAIL;
        t->msg = m.data;
    }
}

static void run_all(Runner *r, size_t *order, size_t n) {
    Slot *slots = xmalloc((size_t)r->jobs * sizeof *slots);
    struct pollfd *pfds = xmalloc((size_t)r->jobs * sizeof *pfds);
    int *map = xmalloc((size_t)r->jobs * sizeof *map);
    size_t next = 0;
    int running = 0, i;
    bool sent_stop = false;
    memset(slots, 0, (size_t)r->jobs * sizeof *slots);
    for (i = 0; i < r->jobs; i++) slots[i].fd = -1;

    while ((next < n && !r->interrupted) || running > 0) {
        int np = 0;
        for (i = 0; i < r->jobs && next < n && !r->interrupted; i++) {
            if (slots[i].fd >= 0) continue;
            if (!start_worker(r, &slots[i], order[next])) {
                r->interrupted = true;
                break;
            }
            next++;
            running++;
        }
        for (i = 0; i < r->jobs; i++) {
            if (slots[i].fd < 0) continue;
            pfds[np].fd = slots[i].fd;
            pfds[np].events = POLLIN;
            pfds[np].revents = 0;
            map[np++] = i;
        }
        if (np == 0) break;
        if (poll(pfds, (nfds_t)np, 100) > 0) {
            int k;
            for (k = 0; k < np; k++) {
                Slot *s = &slots[map[k]];
                char tmp[4096];
                ssize_t got;
                if (!(pfds[k].revents & (POLLIN | POLLHUP | POLLERR))) continue;
                got = read(s->fd, tmp, sizeof tmp);
                if (got > 0) {
                    buf_add(&s->out, tmp, (size_t)got);
                } else if (got == 0 || errno != EINTR) {
                    finish_worker(r, s);
                    running--;
                }
            }
        }
        if (!sent_stop && stop_requested(r)) {
            /* Workers have the stop signals blocked too and poll for them; a
             * terminal ^C reaches them directly, a kill(1) of the runner does
             * not, so forward one. */
            r->interrupted = true;
            sent_stop = true;
            for (i = 0; i < r->jobs; i++)
                if (slots[i].fd >= 0) kill(slots[i].pid, SIGTERM);
        }
    }
    for (i = 0; i < r->jobs; i++) free(slots[i].out.data);
    free(slots);
    free(pfds);
    free(map);
}

/* Rerun, one at a time and with twice the timeout, the tests that failed
 * after a timeout (see the header). Returns how many were rerun. */
static size_t retry_timeouts(Runner *r, const size_t *order, size_t n) {
    size_t *again, nagain = 0, i;
    int jobs = r->jobs;
    if (r->no_retry || r->interrupted || r->update_goldens) return 0;
    for (i = 0; i < n; i++) {
        const Test *t = &r->tests[order[i]];
        if (t->done && t->timed_out && (t->status == ST_FAIL || t->status == ST_CRASH)) nagain++;
    }
    if (nagain == 0 || nagain > MAX_TIMEOUT_RETRIES) return 0;
    again = xmalloc(nagain * sizeof *again);
    nagain = 0;
    for (i = 0; i < n; i++) {
        Test *t = &r->tests[order[i]];
        if (!(t->done && t->timed_out && (t->status == ST_FAIL || t->status == ST_CRASH))) continue;
        free(t->msg);
        t->msg = NULL;
        t->done = false;
        t->retried = true;
        again[nagain++] = order[i];
    }
    r->jobs = 1;
    r->timeout_secs = r->timeout_secs > 50000 ? 100000 : r->timeout_secs * 2;
    run_all(r, again, nagain);
    r->jobs = jobs;
    free(again);
    return nagain;
}

/* ------------------------------------------------------------------------ */
/* main                                                                     */
/* ------------------------------------------------------------------------ */

static void usage(FILE *f) {
    fputs("usage: runner [--arnoldc PATH | --compiler PATH] [-j N | --jobs N] [--filter SUBSTR]...\n"
          "              [--timeout SECS] [--no-retry] [--compiler-arg ARG]... [--strict-c CC] [--keep]\n"
          "              [--host-cc CC]\n"
          "              [--dialects default,t1] [--update-goldens] [-v | --verbose]\n"
          "              [DIR | FILE.arnoldc]...\n"
          "       runner --doc [OPTIONS] FILE.md|DIR...\n"
          "Runs every *.arnoldc test below the given directories (default: tests/legacy tests/lang);\n"
          "with --doc, every ```arnoldc block of the Markdown files (see tests/runner.c).\n",
          f);
}

/* M6: the builtin-redeclaration warning flag of a compiler family, from
 * `CC --version` (clang: -Wno-incompatible-library-redeclaration; gcc:
 * -Wno-builtin-declaration-mismatch; unknown: NULL). */
static const char *probe_redecl_flag(const char *cc_text) {
    Buf cmd = {0}, out = {0};
    FILE *f;
    char tmp[512];
    size_t n;
    const char *flag = NULL;
    buf_printf(&cmd, "%s --version 2>&1", cc_text);
    f = popen(cmd.data, "r");
    free(cmd.data);
    if (!f) return NULL;
    while ((n = fread(tmp, 1, sizeof tmp, f)) > 0) buf_add(&out, tmp, n);
    pclose(f);
    if (out.data && mem_find(out.data, out.len, "clang")) flag = "-Wno-incompatible-library-redeclaration";
    else if (out.data && (mem_find(out.data, out.len, "gcc") || mem_find(out.data, out.len, "GCC") ||
                          mem_find(out.data, out.len, "Free Software Foundation")))
        flag = "-Wno-builtin-declaration-mismatch";
    free(out.data);
    return flag;
}

static int default_jobs(void) {
    long n = -1;
#ifdef _SC_NPROCESSORS_ONLN
    n = sysconf(_SC_NPROCESSORS_ONLN);
#endif
    if (n < 1) n = 4;
    if (n > 64) n = 64;
    return (int)n;
}

/* Split s on any of the separator characters, skipping empty pieces. */
static void split_list(const char *s, const char *seps, char ***v, size_t *n) {
    while (*s) {
        size_t len = strcspn(s, seps);
        if (len) push_str(v, n, xstrndup(s, len));
        s += len;
        if (*s) s++;
    }
}

static bool parse_positive(const char *s, int *out) {
    char *end;
    long v;
    errno = 0;
    v = strtol(s, &end, 10);
    if (errno || end == s || *end || v < 1 || v > 100000) return false;
    *out = (int)v;
    return true;
}

int main(int argc, char **argv) {
    Runner r;
    char **roots = NULL;
    size_t nroots = 0, i, nsel = 0;
    size_t *order;
    size_t counts[ST_COUNT] = {0};
    size_t nretried;
    double t0;
    char tmpl[PATH_MAX];
    const char *tmpdir;
    int a;
    bool any_bad;

    memset(&r, 0, sizeof r);
    r.compiler = "./arnoldc";
    r.jobs = default_jobs();
    r.timeout_secs = DEFAULT_TIMEOUT_SECS;

    for (a = 1; a < argc; a++) {
        const char *arg = argv[a];
        const char *val = NULL;
#define TAKES_VALUE(longname)                                                                   \
    (strcmp(arg, longname) == 0 ? (a + 1 < argc ? (val = argv[++a], true) : (val = NULL, true)) \
                                : (strncmp(arg, longname "=", strlen(longname) + 1) == 0         \
                                       ? (val = arg + strlen(longname) + 1, true)                \
                                       : false))
        if (strcmp(arg, "-h") == 0 || strcmp(arg, "--help") == 0) {
            usage(stdout);
            return 0;
        } else if (strcmp(arg, "-v") == 0 || strcmp(arg, "--verbose") == 0) {
            r.verbose = true;
        } else if (strcmp(arg, "--keep") == 0) {
            r.keep = true;
        } else if (strcmp(arg, "--no-retry") == 0) {
            r.no_retry = true;
        } else if (strcmp(arg, "--update-goldens") == 0) {
            r.update_goldens = true;
        } else if (strcmp(arg, "--doc") == 0) {
            r.doc_mode = true;
        } else if (TAKES_VALUE("--arnoldc") || TAKES_VALUE("--compiler")) {
            if (!val) goto missing;
            r.compiler = val;
        } else if (TAKES_VALUE("--jobs") || (strncmp(arg, "-j", 2) == 0 && (arg[2] ? (val = arg + 2, true)
                                                                                     : TAKES_VALUE("-j")))) {
            if (!val) goto missing;
            if (!parse_positive(val, &r.jobs)) {
                fprintf(stderr, "runner: bad job count '%s'\n", val);
                return 2;
            }
        } else if (TAKES_VALUE("--filter")) {
            if (!val) goto missing;
            push_str(&r.filters, &r.nfilters, (char *)val);
        } else if (TAKES_VALUE("--timeout")) {
            if (!val) goto missing;
            if (!parse_positive(val, &r.timeout_secs)) {
                fprintf(stderr, "runner: bad timeout '%s'\n", val);
                return 2;
            }
        } else if (TAKES_VALUE("--strict-c")) {
            if (!val || !*val) goto missing;
            r.strict_cc_text = val;
            r.nstrict_cc = 0;
            split_list(val, " \t", &r.strict_cc, &r.nstrict_cc);
            if (r.nstrict_cc == 0) goto missing;
        } else if (TAKES_VALUE("--host-cc")) {
            if (!val || !*val) goto missing;
            r.host_cc_text = val;
            r.nhost_cc = 0;
            split_list(val, " \t", &r.host_cc, &r.nhost_cc);
            if (r.nhost_cc == 0) goto missing;
        } else if (TAKES_VALUE("--dialects")) {
            if (!val || !*val) goto missing;
            r.ndialects = 0;
            split_list(val, ",", &r.dialects, &r.ndialects);
            {
                size_t d;
                for (d = 0; d < r.ndialects; d++) {
                    const char *x = r.dialects[d];
                    if (strcmp(x, "default") != 0 && strcmp(x, "t1") != 0 && strcmp(x, "t2") != 0) {
                        fprintf(stderr, "runner: unknown dialect '%s' (expected default, t1 or t2)\n", x);
                        return 2;
                    }
                }
            }
        } else if (TAKES_VALUE("--compiler-arg")) {
            if (!val) goto missing;
            push_str(&r.compiler_args, &r.ncompiler_args, (char *)val);
        } else if (arg[0] == '-' && arg[1] != '\0') {
            fprintf(stderr, "runner: unknown option '%s'\n", arg);
            usage(stderr);
            return 2;
        } else {
            push_str(&roots, &nroots, (char *)arg);
        }
        continue;
    missing:
        fprintf(stderr, "runner: option '%s' needs a value\n", arg);
        return 2;
#undef TAKES_VALUE
    }
    if (nroots == 0) {
        if (r.doc_mode) {
            fputs("runner: --doc needs Markdown files or directories\n", stderr);
            return 2;
        }
        push_str(&roots, &nroots, "tests/legacy");
        push_str(&roots, &nroots, "tests/lang");
    }

    /* The compiler path must stay valid for workers: an explicit relative
     * path is used as given (workers never chdir). */
    if (strchr(r.compiler, '/') && access(r.compiler, X_OK) != 0) {
        fprintf(stderr, "runner: compiler '%s' is not executable: %s\n", r.compiler, strerror(errno));
        return 2;
    }

    /* M6: the host compiler (HOST-C tests, header checks) and the strict
     * compiler's builtin-redeclaration flag (§4.10) */
    if (!r.host_cc) {
        const char *cc = getenv("CC");
        r.host_cc_text = cc && *cc ? cc : "cc";
        split_list(r.host_cc_text, " \t", &r.host_cc, &r.nhost_cc);
        if (r.nhost_cc == 0) push_str(&r.host_cc, &r.nhost_cc, "cc");
    }
    if (r.strict_cc) r.strict_redecl = probe_redecl_flag(r.strict_cc_text);

    /* The temp dir exists before discovery: --doc writes the blocks there. */
    tmpdir = getenv("TMPDIR");
    if (!tmpdir || !*tmpdir) tmpdir = "/tmp";
    if ((size_t)snprintf(tmpl, sizeof tmpl, "%s%sarnoldc-tests.XXXXXX", tmpdir,
                         tmpdir[strlen(tmpdir) - 1] == '/' ? "" : "/") >= sizeof tmpl) {
        fputs("runner: TMPDIR too long\n", stderr);
        return 2;
    }
    if (!mkdtemp(tmpl)) {
        fprintf(stderr, "runner: cannot create a temp dir under %s: %s\n", tmpdir, strerror(errno));
        return 2;
    }
    r.tmp_base = tmpl;

    discover(&r, roots, nroots);
    if (r.doc_mode)
        printf("runner: --doc: %zu Markdown file%s, %zu arnoldc block%s to test, %zu skipped%s\n", r.doc_files,
               r.doc_files == 1 ? "" : "s", r.ntests, r.ntests == 1 ? "" : "s", r.doc_skipped,
               r.doc_errors ? ", MALFORMED MARKDOWN (above)" : "");
    order = xmalloc((r.ntests ? r.ntests : 1) * sizeof *order);
    for (i = 0; i < r.ntests; i++)
        if (selected(&r, &r.tests[i])) order[nsel++] = i;
    if (r.nfilters == 0) {
        for (i = 0; i < r.nxfails; i++)
            if (r.xfails[i].walked && !r.xfails[i].used)
                fprintf(stderr, "runner: warning: XFAIL entry '%s' (%s) matches no test\n", r.xfails[i].key,
                        r.xfails[i].origin);
    }
    if (nsel == 0) {
        remove_tree(r.tmp_base);
        if (r.doc_mode && !r.nfilters) { /* M8: Markdown without arnoldc blocks is fine */
            puts(r.doc_errors ? "runner: FAILED" : "runner: OK (no arnoldc blocks)");
            return r.doc_errors ? 1 : 0;
        }
        fprintf(stderr, "runner: no tests %s\n", r.nfilters ? "match the filter" : "found");
        return 1;
    }

    /* SIGINT/SIGTERM/SIGHUP stay blocked in the runner and its workers and
     * are polled with sigpending(), so no handler or global flag is needed;
     * exec'd compilers and programs get the original mask back. */
    sigemptyset(&r.stop_mask);
    sigaddset(&r.stop_mask, SIGINT);
    sigaddset(&r.stop_mask, SIGTERM);
    sigaddset(&r.stop_mask, SIGHUP);
    sigprocmask(SIG_BLOCK, &r.stop_mask, &r.orig_mask);

    if (r.jobs > (int)nsel) r.jobs = (int)nsel;
    printf("runner: %zu test%s, %d job%s, compiler %s\n", nsel, nsel == 1 ? "" : "s", r.jobs,
           r.jobs == 1 ? "" : "s", r.compiler);
    t0 = now_secs();
    run_all(&r, order, nsel);
    nretried = retry_timeouts(&r, order, nsel);

    for (i = 0; i < nsel; i++) {
        Test *t = &r.tests[order[i]];
        bool show;
        if (!t->done) continue;
        counts[t->status]++;
        show = r.verbose || t->status == ST_FAIL || t->status == ST_CRASH || t->status == ST_XPASS;
        if (!show) continue;
        if (t->dialect && t->mode)
            printf("%-5s %s [%s] [%s] (%.2fs)\n", status_names[t->status], t->label ? t->label : t->path, t->dialect,
                   t->mode, t->secs);
        else if (t->dialect || t->mode)
            printf("%-5s %s [%s] (%.2fs)\n", status_names[t->status], t->label ? t->label : t->path,
                   t->dialect ? t->dialect : t->mode, t->secs);
        else printf("%-5s %s (%.2fs)\n", status_names[t->status], t->label ? t->label : t->path, t->secs);
        if (t->msg && *t->msg && (t->status != ST_PASS)) {
            Buf ind = {0};
            buf_add_lines(&ind, "      ", t->msg, strlen(t->msg), r.verbose ? 200 : 60);
            fputs(buf_cstr(&ind), stdout);
            free(ind.data);
        }
    }
    if (!r.keep) remove_tree(r.tmp_base);
    else printf("runner: kept temp files in %s\n", r.tmp_base);

    any_bad = counts[ST_FAIL] || counts[ST_CRASH] || r.doc_errors;
    {
        size_t ran = 0;
        for (i = 0; i < ST_COUNT; i++) ran += counts[i];
        printf("runner: %zu tests: %zu PASS, %zu FAIL, %zu XFAIL, %zu XPASS, %zu CRASH in %.2fs%s\n", ran,
               counts[ST_PASS], counts[ST_FAIL], counts[ST_XFAIL], counts[ST_XPASS], counts[ST_CRASH],
               now_secs() - t0, r.interrupted ? " (INTERRUPTED)" : "");
        if (counts[ST_XPASS])
            printf("runner: NOTE: %zu unexpected pass%s (XPASS): update the XFAIL list\n", counts[ST_XPASS],
                   counts[ST_XPASS] == 1 ? "" : "es");
        if (nretried) {
            size_t passed = 0;
            for (i = 0; i < nsel; i++) {
                const Test *t = &r.tests[order[i]];
                if (t->retried && t->status == ST_PASS) passed++;
            }
            printf("runner: NOTE: %zu test%s timed out and %s rerun one at a time with a %ds limit: %zu passed "
                   "(a loaded host; --no-retry to disable)\n",
                   nretried, nretried == 1 ? "" : "s", nretried == 1 ? "was" : "were", r.timeout_secs, passed);
            for (i = 0; i < nsel; i++) {
                const Test *t = &r.tests[order[i]];
                if (t->retried && t->status == ST_PASS)
                    printf("runner:       passed on retry: %s\n", t->label ? t->label : t->path);
            }
        }
        if (r.interrupted) return 130;
        if (ran < nsel) any_bad = true;
    }
    puts(any_bad ? "runner: FAILED" : "runner: OK");
    return any_bad ? 1 : 0;
}
