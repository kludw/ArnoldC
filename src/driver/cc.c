/* cc.c - system C compiler probe, argv building and process spawning (§2, §7). */
#if !defined(_POSIX_C_SOURCE) || _POSIX_C_SOURCE < 200809L
#  undef _POSIX_C_SOURCE
#  define _POSIX_C_SOURCE 200809L
#endif
/* realpath is XSI on glibc. */
#if !defined(_XOPEN_SOURCE) || _XOPEN_SOURCE < 700
#  undef _XOPEN_SOURCE
#  define _XOPEN_SOURCE 700
#endif
#ifndef _DARWIN_C_SOURCE
#  define _DARWIN_C_SOURCE 1
#endif

#include "driver/cc.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include "compiler.h"
#include "util/path.h"
#include "util/vec.h"

/* The process environment (libc's, not ours: declared, never defined here). */
extern char **environ;

/* ---- processes ---------------------------------------------------------------- */

static void close_quietly(int fd) {
    if (fd >= 0) close(fd);
}

int proc_pending_stop_signal(void) {
    static const int sigs[] = {SIGINT, SIGTERM, SIGHUP};
    sigset_t pend;
    size_t i;
    if (sigpending(&pend) != 0) return 0;
    for (i = 0; i < sizeof sigs / sizeof sigs[0]; i++) {
        struct sigaction sa;
        if (sigismember(&pend, sigs[i]) != 1) continue;
        if (sigaction(sigs[i], NULL, &sa) == 0 && sa.sa_handler == SIG_IGN) continue;
        return sigs[i];
    }
    return 0;
}

/* Wait slices: short at first (most children are quick), then up to 50 ms,
 * so a blocked stop signal is noticed promptly without busy-waiting. */
static int next_slice(int ms) { return ms >= 50 ? 50 : ms * 2; }

/* A stop signal is pending (blocked by driver_run): forward it to the child
 * once, and remember it. */
static void check_stop(pid_t pid, ProcResult *res) {
    int sig;
    if (res->interrupted) return;
    sig = proc_pending_stop_signal();
    if (!sig) return;
    res->interrupted = sig;
    kill(pid, sig);
}

/* Read every pipe in fds[0..n) to EOF without deadlocking (poll), appending to
 * the matching StrBuf; checks for stop signals between slices. */
static void drain_pipes(pid_t pid, ProcResult *res, int *fds, StrBuf **bufs, int n) {
    int slice = 1;
    for (;;) {
        struct pollfd pfd[2];
        int map[2];
        int k = 0, i, r;
        for (i = 0; i < n; i++) {
            if (fds[i] < 0) continue;
            pfd[k].fd = fds[i];
            pfd[k].events = POLLIN;
            pfd[k].revents = 0;
            map[k] = i;
            k++;
        }
        if (k == 0) return;
        check_stop(pid, res);
        r = poll(pfd, (nfds_t)k, slice);
        if (r == 0) {
            slice = next_slice(slice);
            continue;
        }
        if (r < 0) {
            if (errno == EINTR) continue;
            for (i = 0; i < n; i++) {
                close_quietly(fds[i]);
                fds[i] = -1;
            }
            return;
        }
        slice = 1;
        for (i = 0; i < k; i++) {
            char buf[8192];
            ssize_t got;
            if (!(pfd[i].revents & (POLLIN | POLLHUP | POLLERR | POLLNVAL))) continue;
            got = read(pfd[i].fd, buf, sizeof buf);
            if (got > 0) {
                strbuf_append(bufs[map[i]], buf, (size_t)got);
            } else if (got == 0 || errno != EINTR) {
                close(pfd[i].fd);
                fds[map[i]] = -1;
            }
        }
    }
}

/* waitpid, polling for stop signals while the child runs. */
static bool wait_child(pid_t pid, ProcResult *res, int *status) {
    int slice = 1;
    for (;;) {
        pid_t w;
        check_stop(pid, res);
        w = waitpid(pid, status, WNOHANG);
        if (w == pid) return true;
        if (w < 0 && errno != EINTR) return false;
        if (w == 0) {
            poll(NULL, 0, slice);
            slice = next_slice(slice);
        }
    }
}

bool proc_run(Compiler *c, const char *const *argv, bool capture_out, bool capture_err,
              ProcResult *res) {
    posix_spawn_file_actions_t fa;
    posix_spawnattr_t attr;
    sigset_t defsigs, childmask;
    int out_pipe[2] = {-1, -1}, err_pipe[2] = {-1, -1};
    int fds[2];
    StrBuf out_sb, err_sb;
    StrBuf *bufs[2];
    int nfds = 0;
    pid_t pid;
    int rc, status;

    memset(res, 0, sizeof *res);
    strbuf_init(&out_sb, &c->arena);
    strbuf_init(&err_sb, &c->arena);
    /* Interrupted before we started: do not start anything. */
    if ((res->interrupted = proc_pending_stop_signal()) != 0) {
        res->spawn_errno = EINTR;
        return false;
    }
    if ((capture_out && pipe(out_pipe) != 0) || (capture_err && pipe(err_pipe) != 0)) {
        res->spawn_errno = errno;
        close_quietly(out_pipe[0]);
        close_quietly(out_pipe[1]);
        return false;
    }
    /* The parent's read ends must not leak into other children. */
    if (out_pipe[0] >= 0) fcntl(out_pipe[0], F_SETFD, FD_CLOEXEC);
    if (err_pipe[0] >= 0) fcntl(err_pipe[0], F_SETFD, FD_CLOEXEC);

    posix_spawn_file_actions_init(&fa);
    if (capture_out) {
        posix_spawn_file_actions_adddup2(&fa, out_pipe[1], 1);
        posix_spawn_file_actions_addclose(&fa, out_pipe[1]);
    }
    if (capture_err) {
        posix_spawn_file_actions_adddup2(&fa, err_pipe[1], 2);
        posix_spawn_file_actions_addclose(&fa, err_pipe[1]);
    }
    /* Children start with default dispositions even if we ignore SIGINT while
     * waiting for a `run` program, and without the stop signals that
     * driver_run blocks. */
    posix_spawnattr_init(&attr);
    sigemptyset(&defsigs);
    sigaddset(&defsigs, SIGINT);
    sigaddset(&defsigs, SIGQUIT);
    sigaddset(&defsigs, SIGPIPE);
    posix_spawnattr_setsigdefault(&attr, &defsigs);
    sigemptyset(&childmask);
    sigprocmask(SIG_BLOCK, NULL, &childmask);
    sigdelset(&childmask, SIGINT);
    sigdelset(&childmask, SIGTERM);
    sigdelset(&childmask, SIGHUP);
    posix_spawnattr_setsigmask(&attr, &childmask);
    posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETSIGDEF | POSIX_SPAWN_SETSIGMASK);

    rc = posix_spawnp(&pid, argv[0], &fa, &attr, (char *const *)argv, environ);
    posix_spawn_file_actions_destroy(&fa);
    posix_spawnattr_destroy(&attr);
    close_quietly(out_pipe[1]);
    close_quietly(err_pipe[1]);
    if (rc != 0) {
        res->spawn_errno = rc;
        close_quietly(out_pipe[0]);
        close_quietly(err_pipe[0]);
        return false;
    }
    res->spawned = true;

    if (capture_out) {
        fds[nfds] = out_pipe[0];
        bufs[nfds++] = &out_sb;
    }
    if (capture_err) {
        fds[nfds] = err_pipe[0];
        bufs[nfds++] = &err_sb;
    }
    drain_pipes(pid, res, fds, bufs, nfds);

    if (!wait_child(pid, res, &status)) {
        res->exited = true;
        res->exit_code = 127;
        status = 0;
        goto captured;
    }
    if (WIFEXITED(status)) {
        res->exited = true;
        res->exit_code = WEXITSTATUS(status);
    } else if (WIFSIGNALED(status)) {
        res->exited = false;
        res->term_signal = WTERMSIG(status);
    }
captured:
    if (capture_out) {
        res->out = strbuf_dup(&out_sb, &c->arena);
        res->out_len = out_sb.len;
    }
    if (capture_err) {
        res->err = strbuf_dup(&err_sb, &c->arena);
        res->err_len = err_sb.len;
    }
    return true;
}

int proc_status(const ProcResult *res) {
    if (!res->spawned) return 127;
    if (res->exited) return res->exit_code;
    return 128 + res->term_signal;
}

/* ---- probing ------------------------------------------------------------------- */

static bool is_executable_file(const char *p) {
    struct stat st;
    return stat(p, &st) == 0 && S_ISREG(st.st_mode) && access(p, X_OK) == 0;
}

/* Resolve a command name the way posix_spawnp would; absolute result. */
static const char *resolve_program(Compiler *c, const char *name) {
    const char *path_env, *s;
    char resolved[PATH_MAX];
    if (!name || !*name) return NULL;
    if (strchr(name, '/')) {
        if (!is_executable_file(name)) return NULL;
        if (realpath(name, resolved)) return arena_strdup(&c->arena, resolved);
        return arena_strdup(&c->arena, name);
    }
    path_env = getenv("PATH");
    if (!path_env || !*path_env) path_env = "/usr/bin:/bin";
    s = path_env;
    for (;;) {
        const char *e = strchr(s, ':');
        size_t n = e ? (size_t)(e - s) : strlen(s);
        const char *dir = n ? arena_strndup(&c->scratch, s, n) : ".";
        const char *cand = path_join(&c->scratch, dir, name);
        if (is_executable_file(cand)) {
            /* Keep the PATH entry's name (e.g. /usr/bin/cc), but absolute:
             * realpath would turn ccache-style symlinks into the wrong tool. */
            if (cand[0] == '/') return arena_strdup(&c->arena, cand);
            if (realpath(cand, resolved)) return arena_strdup(&c->arena, resolved);
            return arena_strdup(&c->arena, cand);
        }
        if (!e) break;
        s = e + 1;
    }
    return NULL;
}

static char *trim_dup(Compiler *c, const char *s, size_t n) {
    while (n > 0 && (s[n - 1] == '\n' || s[n - 1] == '\r' || s[n - 1] == ' ' || s[n - 1] == '\t')) n--;
    while (n > 0 && (*s == ' ' || *s == '\t' || *s == '\n')) {
        s++;
        n--;
    }
    return arena_strndup(&c->arena, s, n);
}

static CcFamily family_of(const char *version_text) {
    if (strstr(version_text, "clang")) return CC_CLANG;
    if (strstr(version_text, "gcc") || strstr(version_text, "GCC") ||
        strstr(version_text, "Free Software Foundation"))
        return CC_GCC;
    return CC_UNKNOWN;
}

/* Try one candidate; fills *out on success. */
static bool try_cc(Compiler *c, const char *name, CcInfo *out) {
    const char *path = resolve_program(c, name);
    const char *argv[3];
    ProcResult r;
    StrBuf vt;
    if (!path) return false;
    argv[0] = path;
    argv[1] = "--version";
    argv[2] = NULL;
    if (!proc_run(c, argv, true, true, &r) || !r.exited || r.exit_code != 0) return false;
    strbuf_init(&vt, &c->arena);
    strbuf_append(&vt, r.out, r.out_len);
    strbuf_append(&vt, r.err, r.err_len);
    out->path = path;
    out->version_text = strbuf_dup(&vt, &c->arena);
    out->family = family_of(out->version_text);
    if (out->family == CC_UNKNOWN) return false;
    argv[1] = "-dumpmachine";
    if (proc_run(c, argv, true, true, &r) && r.exited && r.exit_code == 0)
        out->target = trim_dup(c, r.out, r.out_len);
    else
        out->target = "unknown";
    return true;
}

static void report_no_cc(Compiler *c, const char *tried) {
    Diagnostic *d = diag_report(&c->diag, DIAG_E0633, span_none(),
                                "no usable C compiler found (tried %s)", tried);
    diag_note(&c->diag, d, span_none(), "arnoldc turns your program into C and needs clang or gcc to finish the job");
#if defined(__APPLE__)
    diag_help(&c->diag, d, "install the command line tools: `xcode-select --install`");
#else
    diag_help(&c->diag, d, "install a C compiler, e.g. `apt install build-essential` or `dnf install gcc`");
#endif
    diag_help(&c->diag, d, "or point arnoldc at one with `--cc=PATH` or the CC environment variable");
}

bool cc_probe(Compiler *c, CcInfo *out) {
    static const char *const defaults[] = {"cc", "clang", "gcc"};
    const char *env_cc = getenv("CC");
    StrBuf tried;
    size_t i;
    memset(out, 0, sizeof *out);
    strbuf_init(&tried, &c->scratch);
    if (c->opts.cc) {
        /* An explicit --cc is not second-guessed: no fallback. */
        if (try_cc(c, c->opts.cc, out)) return true;
        strbuf_printf(&tried, "`%s` from --cc", c->opts.cc);
        report_no_cc(c, strbuf_cstr(&tried));
        return false;
    }
    if (env_cc && *env_cc) {
        if (try_cc(c, env_cc, out)) return true;
        strbuf_printf(&tried, "$CC=`%s`, ", env_cc);
    }
    for (i = 0; i < sizeof defaults / sizeof defaults[0]; i++) {
        if (try_cc(c, defaults[i], out)) return true;
        strbuf_printf(&tried, "%s`%s`", i ? ", " : "", defaults[i]);
    }
    report_no_cc(c, strbuf_cstr(&tried));
    return false;
}

/* ---- compiling ------------------------------------------------------------------ */

const char **cc_link_argv(Compiler *c, const CcInfo *cc, const char *c_path, const char *rt_obj,
                          const char *out_path) {
    const char **v = NULL;
    const char *san = getenv("ARNOLDC_SANITIZE");
    vec_push(&c->arena, v, cc->path);
    vec_push(&c->arena, v, "-std=c11");
    vec_push(&c->arena, v, "-fwrapv");
    vec_push(&c->arena, v, "-fno-strict-aliasing");
    /* M3: `a * b + c` on floats rounds twice, as written (no fma); the
     * generated TU also says so for clang (#pragma STDC FP_CONTRACT OFF) */
    vec_push(&c->arena, v, "-ffp-contract=off");
    /* M3: IEEE signed zeros are part of the semantics (§4.2), but gcc's
     * expression folder applies sign-dependent rewrites such as
     * `-(double)i - -0.0` -> -0.0 (IEEE: +0.0) unless it must honour
     * sign-dependent rounding. -frounding-math only stops such folds (the
     * program never changes the rounding mode, so every result is the
     * round-to-nearest one); clang accepts the flag too. Regression test:
     * tests/lang/m3/float/signed_zero.arnoldc. */
    vec_push(&c->arena, v, "-frounding-math");
    vec_push(&c->arena, v, "-fno-delete-null-pointer-checks");
    /* No tail calls: at -O1/-O2 a self-recursive method would otherwise
     * become a loop, and unbounded recursion must still end in the
     * stack-overflow panic with exit status 1, as 1.x's StackOverflowError
     * did (§4.11 runtime, MIGRATION.md "Deliberately preserved"). */
    vec_push(&c->arena, v, "-fno-optimize-sibling-calls");
    vec_push(&c->arena, v, arena_printf(&c->arena, "-O%d", c->opts.opt_level));
    if (c->opts.debug_info) vec_push(&c->arena, v, "-g");
    if (san && *san) vec_push(&c->arena, v, arena_printf(&c->arena, "-fsanitize=%s", san));
    if (cc->family == CC_CLANG) vec_push(&c->arena, v, "-Wno-incompatible-library-redeclaration");
    /* M5: if clang crashes (E0639: e.g. records nested ~10,000 levels deep
     * by value), no reproducer files are left in the system temp dir */
    if (cc->family == CC_CLANG) vec_push(&c->arena, v, "-fno-crash-diagnostics");
    else if (cc->family == CC_GCC) vec_push(&c->arena, v, "-Wno-builtin-declaration-mismatch");
    /* User-derived paths: never an option (`-x.c`), never a bare name. */
    vec_push(&c->arena, v, path_for_argv(&c->arena, c_path));
    if (rt_obj) vec_push(&c->arena, v, path_for_argv(&c->arena, rt_obj));
    vec_push(&c->arena, v, "-lm");
    vec_push(&c->arena, v, "-o");
    vec_push(&c->arena, v, path_for_argv(&c->arena, out_path));
    vec_push(&c->arena, v, (const char *)NULL);
    return v;
}

/* Attach up to max_lines lines of a process's stderr as notes. */
static void note_stderr_head(Compiler *c, Diagnostic *d, const char *tool, const char *err, size_t max_lines) {
    const char *s = err ? err : "";
    size_t lines = 0;
    while (*s && lines < max_lines) {
        const char *e = strchr(s, '\n');
        size_t n = e ? (size_t)(e - s) : strlen(s);
        if (n > 0) {
            diag_note(&c->diag, d, span_none(), "%s: %.*s", tool, (int)n, s);
            lines++;
        }
        if (!e) break;
        s = e + 1;
    }
    if (*s && lines == max_lines) diag_note(&c->diag, d, span_none(), "%s: ...", tool);
}

/* M5: did the C compiler itself crash or run out of memory (rather than
 * reject the code)? Killed by a signal, or the crash reports of clang's
 * driver and of gcc. */
bool cc_crashed(const ProcResult *r) {
    static const char *const marks[] = {
        "command failed due to signal",          /* clang: cc1 (or the linker) died */
        "internal compiler error",               /* gcc */
        "virtual memory exhausted",              /* gcc */
        "out of memory",                         /* gcc cc1, clang */
        "Killed signal terminated program",      /* gcc: cc1 killed (OOM killer) */
    };
    size_t i;
    if (!r->spawned) return false;
    if (!r->exited) return true;
    if (r->exit_code == 0 || !r->err) return false;
    for (i = 0; i < sizeof marks / sizeof marks[0]; i++)
        if (strstr(r->err, marks[i])) return true;
    return false;
}

bool cc_compile_and_link(Compiler *c, const CcInfo *cc, const char *c_path, const char *rt_obj,
                         const char *out_path) {
    const char **argv = cc_link_argv(c, cc, c_path, rt_obj, out_path);
    ProcResult r;
    Diagnostic *d;
    if (proc_run(c, argv, true, true, &r) && r.exited && r.exit_code == 0) return true;
    if (cc_crashed(&r)) {
        /* Not an arnoldc bug as far as anyone can tell: the C compiler
         * itself failed (MIGRATION.md: types nested thousands of levels deep
         * by value are beyond clang's and gcc's limits). */
        d = diag_report(&c->diag, DIAG_E0639, span_none(), "the C compiler `%s` crashed on the generated code (%s)",
                        cc->path,
                        r.exited ? arena_printf(&c->scratch, "exit status %d", r.exit_code)
                                 : arena_printf(&c->scratch, "killed by signal %d", r.term_signal));
        note_stderr_head(c, d, "cc", r.err, 4);
        diag_note(&c->diag, d, span_none(), "the generated C was kept: %s", c_path);
        diag_help(&c->diag, d,
                  "the program probably exceeds a limit of the C compiler, such as records or arrays nested "
                  "thousands of levels deep by value (see docs/MIGRATION.md); simplify the deepest type, or try "
                  "another C compiler with --cc; if nothing in the program is that large, please report it with "
                  "the kept .c file");
        return false;
    }
    if (!r.spawned) {
        d = diag_report(&c->diag, DIAG_E0699, span_none(),
                        "I'M A CYBORG, NOT PERFECT: internal compiler error: cannot start `%s`: %s",
                        cc->path, strerror(r.spawn_errno));
    } else {
        d = diag_report(&c->diag, DIAG_E0699, span_none(),
                        "I'M A CYBORG, NOT PERFECT: internal compiler error: the C compiler rejected the generated code (%s)",
                        r.exited ? arena_printf(&c->scratch, "exit status %d", r.exit_code)
                                 : arena_printf(&c->scratch, "killed by signal %d", r.term_signal));
        note_stderr_head(c, d, "cc", r.err, 12);
    }
    diag_note(&c->diag, d, span_none(), "the generated C was kept: %s", c_path);
    diag_help(&c->diag, d, "this is a bug in arnoldc, not in your program; please report it with the kept .c file");
    return false;
}
