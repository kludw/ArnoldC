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
#include "util/map.h"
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
    return proc_run_env(c, argv, NULL, capture_out, capture_err, res);
}

const char *const *proc_c_locale_env(Compiler *c) {
    const char **v = NULL;
    char **e;
    for (e = environ; e && *e; e++) {
        if (strncmp(*e, "LC_ALL=", 7) == 0 || strncmp(*e, "LC_MESSAGES=", 12) == 0 ||
            strncmp(*e, "LANGUAGE=", 9) == 0)
            continue;
        vec_push(&c->arena, v, (const char *)*e);
    }
    vec_push(&c->arena, v, "LC_ALL=C");
    vec_push(&c->arena, v, (const char *)NULL);
    return v;
}

static bool proc_spawn(Compiler *c, const char *const *argv, const char *const *envp, const char *cwd,
                       bool capture_out, bool capture_err, ProcResult *res);

bool proc_run_env(Compiler *c, const char *const *argv, const char *const *envp, bool capture_out,
                  bool capture_err, ProcResult *res) {
    return proc_spawn(c, argv, envp, NULL, capture_out, capture_err, res);
}

/* proc_run_env, the child starting in directory `cwd` (NULL: ours). Only
 * macOS is needed (dsymutil) and supported: elsewhere a cwd fails with
 * ENOSYS. */
static bool proc_spawn(Compiler *c, const char *const *argv, const char *const *envp, const char *cwd,
                       bool capture_out, bool capture_err, ProcResult *res) {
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
#if !defined(__APPLE__)
    if (cwd) {
        res->spawn_errno = ENOSYS;
        return false;
    }
#endif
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
#if defined(__APPLE__)
    /* the _np spelling: every macOS since 10.15 has it (macOS 26 deprecates
     * it in favour of POSIX 2024's posix_spawn_file_actions_addchdir, which
     * older SDKs lack) */
#  pragma GCC diagnostic push
#  pragma GCC diagnostic ignored "-Wdeprecated-declarations"
    if (cwd) posix_spawn_file_actions_addchdir_np(&fa, cwd);
#  pragma GCC diagnostic pop
#endif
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

    rc = posix_spawnp(&pid, argv[0], &fa, &attr, (char *const *)argv, envp ? (char *const *)envp : environ);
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

/* Resolve a command name the way posix_spawnp would; absolute result. An
 * explicit path (--cc=PATH, CC=/path) is run AS GIVEN, only made absolute:
 * symlinks are not resolved, because a ccache-style dispatcher
 * (/usr/lib/ccache/gcc -> ../../bin/ccache) decides what to be from
 * argv[0], and its realpath is a different program. */
static const char *resolve_program(Compiler *c, const char *name) {
    const char *path_env, *s;
    char resolved[PATH_MAX];
    if (!name || !*name) return NULL;
    if (strchr(name, '/')) {
        if (!is_executable_file(name)) return NULL;
        if (name[0] == '/') return arena_strdup(&c->arena, name);
        if (getcwd(resolved, sizeof resolved)) return path_join(&c->arena, resolved, name);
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
            if (getcwd(resolved, sizeof resolved)) return path_join(&c->arena, resolved, cand);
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
    {
        /* the program behind the path, for the cache key only (cc.h) */
        const char *real = path_realpath(&c->arena, path);
        out->real_path = real ? real : path;
    }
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
        if (strchr(env_cc, '/')) {
            /* CC naming a path is as explicit as --cc: honoured or
             * rejected, never silently replaced by another compiler */
            strbuf_printf(&tried, "`%s` from the CC environment variable", env_cc);
            report_no_cc(c, strbuf_cstr(&tried));
            return false;
        }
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

const char *cc_builtin_redecl_flag(const CcInfo *cc) {
    if (!cc) return NULL;
    if (cc->family == CC_CLANG) return "-Wno-incompatible-library-redeclaration";
    if (cc->family == CC_GCC) return "-Wno-builtin-declaration-mismatch";
    return NULL;
}

/* The flags of every compile of generated C (cc_link_argv's, minus the
 * inputs and outputs), appended to *v. */
static void push_codegen_flags(Compiler *c, const CcInfo *cc, const char ***v) {
    const char *san = getenv("ARNOLDC_SANITIZE");
    vec_push(&c->arena, *v, "-std=c11");
    vec_push(&c->arena, *v, "-fwrapv");
    vec_push(&c->arena, *v, "-fno-strict-aliasing");
    vec_push(&c->arena, *v, "-ffp-contract=off");
    vec_push(&c->arena, *v, "-frounding-math");
    vec_push(&c->arena, *v, "-fno-delete-null-pointer-checks");
    vec_push(&c->arena, *v, "-fno-optimize-sibling-calls");
    vec_push(&c->arena, *v, arena_printf(&c->arena, "-O%d", c->opts.opt_level));
    if (c->opts.debug_info) vec_push(&c->arena, *v, "-g");
    if (san && *san) vec_push(&c->arena, *v, arena_printf(&c->arena, "-fsanitize=%s", san));
    if (cc_builtin_redecl_flag(cc)) vec_push(&c->arena, *v, cc_builtin_redecl_flag(cc));
    if (cc->family == CC_CLANG) vec_push(&c->arena, *v, "-fno-crash-diagnostics");
}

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

/* ---- M6: objects, links and link-error translation (cc.h "M6") ------------------- */

/* Report a failed compile of generated C (E0639 when cc crashed, else the
 * E0699 internal compiler error), as cc_compile_and_link does. */
static void report_cc_failure(Compiler *c, const CcInfo *cc, const ProcResult *r, const char *c_path) {
    Diagnostic *d;
    if (cc_crashed(r)) {
        d = diag_report(&c->diag, DIAG_E0639, span_none(), "the C compiler `%s` crashed on the generated code (%s)",
                        cc->path,
                        r->exited ? arena_printf(&c->scratch, "exit status %d", r->exit_code)
                                  : arena_printf(&c->scratch, "killed by signal %d", r->term_signal));
        note_stderr_head(c, d, "cc", r->err, 4);
        diag_note(&c->diag, d, span_none(), "the generated C was kept: %s", c_path);
        diag_help(&c->diag, d,
                  "the program probably exceeds a limit of the C compiler, such as records or arrays nested "
                  "thousands of levels deep by value (see docs/MIGRATION.md); simplify the deepest type, or try "
                  "another C compiler with --cc; if nothing in the program is that large, please report it with "
                  "the kept .c file");
        return;
    }
    if (!r->spawned) {
        d = diag_report(&c->diag, DIAG_E0699, span_none(),
                        "I'M A CYBORG, NOT PERFECT: internal compiler error: cannot start `%s`: %s", cc->path,
                        strerror(r->spawn_errno));
    } else {
        d = diag_report(&c->diag, DIAG_E0699, span_none(),
                        "I'M A CYBORG, NOT PERFECT: internal compiler error: the C compiler rejected the generated code (%s)",
                        r->exited ? arena_printf(&c->scratch, "exit status %d", r->exit_code)
                                  : arena_printf(&c->scratch, "killed by signal %d", r->term_signal));
        note_stderr_head(c, d, "cc", r->err, 12);
    }
    diag_note(&c->diag, d, span_none(), "the generated C was kept: %s", c_path);
    diag_help(&c->diag, d, "this is a bug in arnoldc, not in your program; please report it with the kept .c file");
}

bool cc_targets_apple(const CcInfo *cc) {
    return cc && cc->target && (strstr(cc->target, "-apple-") != NULL || strncmp(cc->target, "apple-", 6) == 0);
}

/* Is p inside dir ("dir/...")? */
static bool path_under(const char *p, const char *dir) {
    size_t n = dir ? strlen(dir) : 0;
    return n && strncmp(p, dir, n) == 0 && p[n] == '/';
}

const char *cc_debug_prefix_map(Compiler *c, const char *c_path) {
    if (!c->opts.debug_info || !c->temp_dir || !path_under(c_path, c->temp_dir)) return NULL;
    if (strchr(c->temp_dir, '=')) return NULL; /* OLD=NEW cannot hold it */
    return arena_printf(&c->arena, "-fdebug-prefix-map=%s=" CC_DEBUG_TEMP_NAME, c->temp_dir);
}

bool cc_compile_object(Compiler *c, const CcInfo *cc, const char *c_path, const char *obj_path) {
    const char **v = NULL;
    const char *pmap = cc_debug_prefix_map(c, c_path);
    ProcResult r;
    vec_push(&c->arena, v, cc->path);
    push_codegen_flags(c, cc, &v);
    if (pmap) vec_push(&c->arena, v, pmap);
    vec_push(&c->arena, v, "-c");
    vec_push(&c->arena, v, path_for_argv(&c->arena, c_path));
    vec_push(&c->arena, v, "-o");
    vec_push(&c->arena, v, path_for_argv(&c->arena, obj_path));
    vec_push(&c->arena, v, (const char *)NULL);
    if (proc_run(c, v, true, true, &r) && r.exited && r.exit_code == 0) return true;
    report_cc_failure(c, cc, &r, c_path);
    return false;
}

/* The link command of a plan (cc.h LinkPlan order). */
const char **cc_link_plan_argv(Compiler *c, const CcInfo *cc, const LinkPlan *plan, const char *out_path) {
    const char **v = NULL;
    const char *san = getenv("ARNOLDC_SANITIZE");
    size_t i;
    vec_push(&c->arena, v, cc->path);
    if (c->opts.debug_info) vec_push(&c->arena, v, "-g");
    if (san && *san) vec_push(&c->arena, v, arena_printf(&c->arena, "-fsanitize=%s", san));
    for (i = 0; i < vec_len(plan->inputs); i++) vec_push(&c->arena, v, path_for_argv(&c->arena, plan->inputs[i]));
    for (i = 0; i < vec_len(plan->lib_dirs); i++) vec_push(&c->arena, v, arena_printf(&c->arena, "-L%s", plan->lib_dirs[i]));
    for (i = 0; i < vec_len(plan->libs); i++) vec_push(&c->arena, v, arena_printf(&c->arena, "-l%s", plan->libs[i]));
    if (plan->runtime) vec_push(&c->arena, v, path_for_argv(&c->arena, plan->runtime));
    if (plan->need_libm) vec_push(&c->arena, v, "-lm");
    if (plan->oso_prefix) {
        /* ld64: debug-map object paths relative to the temp dir (-Xlinker,
         * not -Wl: the path may contain a comma) */
        vec_push(&c->arena, v, "-Xlinker");
        vec_push(&c->arena, v, "-oso_prefix");
        vec_push(&c->arena, v, "-Xlinker");
        vec_push(&c->arena, v, arena_printf(&c->arena, "%s/", plan->oso_prefix));
    }
    vec_push(&c->arena, v, "-o");
    vec_push(&c->arena, v, path_for_argv(&c->arena, out_path));
    vec_push(&c->arena, v, (const char *)NULL);
    return v;
}

bool cc_link(Compiler *c, const CcInfo *cc, const LinkPlan *plan, const char *out_path, const CcExternSym *externs,
             size_t nexterns) {
    const char **argv = cc_link_plan_argv(c, cc, plan, out_path);
    const char *const *env = proc_c_locale_env(c);
    ProcResult r;
    if (plan->oso_prefix) {
        /* ld64: debug-map timestamps 0, so a -g executable does not depend
         * on when its (temporary) object was written */
        const char **v = NULL;
        size_t i;
        for (i = 0; env[i]; i++)
            if (strncmp(env[i], "ZERO_AR_DATE=", 13) != 0) vec_push(&c->arena, v, env[i]);
        vec_push(&c->arena, v, "ZERO_AR_DATE=1");
        vec_push(&c->arena, v, (const char *)NULL);
        env = v;
    }
    /* LC_ALL=C: the undefined-symbol lines are parsed (cc.h) */
    if (proc_run_env(c, argv, env, true, true, &r) && r.exited && r.exit_code == 0) return true;
    if (!r.spawned) {
        Diagnostic *d = diag_report(&c->diag, DIAG_E0611, span_none(), "cannot start the linker `%s`: %s", cc->path,
                                    strerror(r.spawn_errno));
        diag_help(&c->diag, d, "check the C compiler with --cc");
        return false;
    }
    if (!r.exited) {
        Diagnostic *d = diag_report(&c->diag, DIAG_E0611, span_none(), "the link was killed by signal %d", r.term_signal);
        note_stderr_head(c, d, "linker", r.err, 8);
        return false;
    }
    cc_report_link_failure_from(c, r.err ? r.err : "", plan->inputs, vec_len(plan->inputs), externs, nexterns);
    return false;
}

/* `dsymutil` of the same toolchain as cc (next to it), else from PATH. */
static const char *dsymutil_tool(Compiler *c, const CcInfo *cc) {
    if (cc && cc->path && strchr(cc->path, '/')) {
        const char *cand = path_join(&c->arena, path_dirname(&c->scratch, cc->path), "dsymutil");
        if (is_executable_file(cand)) return cand;
    }
    return "dsymutil";
}

/* p made absolute against our working directory (a child runs elsewhere). */
static const char *absolute_path(Compiler *c, const char *p) {
    char cwd[PATH_MAX];
    if (p[0] == '/' || !getcwd(cwd, sizeof cwd)) return p;
    return path_join(&c->arena, cwd, p);
}

const char *cc_make_dsym(Compiler *c, const CcInfo *cc, const char *exe, const char *dsym, const char *oso_dir,
                         bool *missing) {
    const char **v = NULL;
    ProcResult r;
    const char *tool = dsymutil_tool(c, cc);
    /* run IN oso_dir: the debug map names the program's objects relative to
     * it (LinkPlan.oso_prefix), the runtime archive by its absolute path
     * (--oso-prepend-path would prefix that one too) */
    vec_push(&c->arena, v, strchr(tool, '/') ? absolute_path(c, tool) : tool);
    vec_push(&c->arena, v, absolute_path(c, exe));
    vec_push(&c->arena, v, "-o");
    vec_push(&c->arena, v, absolute_path(c, dsym));
    vec_push(&c->arena, v, (const char *)NULL);
    *missing = false;
    if (!proc_spawn(c, v, NULL, oso_dir, true, true, &r)) {
        *missing = true;
        return arena_printf(&c->arena, "cannot start `%s`: %s", tool, strerror(r.spawn_errno));
    }
    /* /usr/bin/dsymutil is an xcrun shim that exists without the tools */
    if (r.exited && r.exit_code != 0 && r.err &&
        (strstr(r.err, "xcrun: error") || strstr(r.err, "invalid active developer path")))
        *missing = true;
    if (!r.exited) return arena_printf(&c->arena, "`%s` was killed by signal %d", tool, r.term_signal);
    if (r.exit_code != 0) {
        const char *e = r.err && *r.err ? r.err : r.out ? r.out : "";
        const char *nl = strchr(e, '\n');
        return arena_printf(&c->arena, "`%s` exited with status %d%s%.*s", tool, r.exit_code, *e ? ": " : "",
                            (int)(nl ? (size_t)(nl - e) : strlen(e)), e);
    }
    /* dsymutil reports missing objects as warnings and still exits 0 */
    if (r.err && strstr(r.err, "warning:")) {
        const char *e = strstr(r.err, "warning:");
        const char *nl = strchr(e, '\n');
        return arena_printf(&c->arena, "`%s`: %.*s", tool, (int)(nl ? (size_t)(nl - e) : strlen(e)), e);
    }
    return NULL;
}

/* ---- link-error parsing ---- */

/* Known libraries for the E0610 help (a small table: libm). */
static const char *const LIBM_FUNCS[] = {
    "sqrt", "pow", "sin", "cos", "tan", "asin", "acos", "atan", "atan2", "exp", "exp2", "log", "log10", "log2",
    "floor", "ceil", "fabs", "fmod", "round", "trunc", "hypot", "cbrt", "sinh", "cosh", "tanh", "expm1", "log1p",
    "lround", "llround", "nearbyint", "rint", "copysign", "fmin", "fmax", "fma", "remainder", "ldexp", "frexp",
    "modf", "erf", "erfc", "tgamma", "lgamma",
};

static bool is_libm_func(const char *name) {
    size_t i, n = strlen(name);
    for (i = 0; i < sizeof LIBM_FUNCS / sizeof LIBM_FUNCS[0]; i++) {
        size_t k = strlen(LIBM_FUNCS[i]);
        if (strcmp(name, LIBM_FUNCS[i]) == 0) return true;
        /* the f32 / long double variants (sqrtf, sqrtl) */
        if (n == k + 1 && strncmp(name, LIBM_FUNCS[i], k) == 0 && (name[k] == 'f' || name[k] == 'l')) return true;
    }
    return false;
}

/* One undefined symbol of a linker's stderr. */
typedef struct Undef {
    const char *name;    /* interned */
    bool own;            /* a generated object references it */
    bool any_ref;        /* the linker named at least one referrer */
    const char *foreign; /* the first other referrer, as the linker wrote it */
} Undef;

typedef struct UndefSet {
    Undef *v;  /* vec, in order of first mention */
    Map index; /* interned name -> index + 1 */
} UndefSet;

static Undef *undef_add(Compiler *c, UndefSet *u, const char *name, size_t len) {
    const char *k = compiler_intern(c, name, len);
    size_t i = (size_t)(uintptr_t)map_get(&u->index, k);
    Undef x;
    if (i) return &u->v[i - 1];
    memset(&x, 0, sizeof x);
    x.name = k;
    vec_push(&c->arena, u->v, x);
    map_put(&u->index, k, (void *)(uintptr_t)vec_len(u->v));
    return &u->v[vec_len(u->v) - 1];
}

/* Is the object `obj` (n bytes, maybe with a directory) one arnoldc
 * generated? (basename equality with an `own` path) */
static bool own_object(const char *obj, size_t n, const char *const *own, size_t nown) {
    size_t i, b = n;
    while (b > 0 && obj[b - 1] != '/') b--;
    for (i = 0; i < nown; i++) {
        const char *base = path_basename(own[i] ? own[i] : "");
        if (strlen(base) == n - b && memcmp(base, obj + b, n - b) == 0) return true;
    }
    return false;
}

/* Record a referrer of u: the object `obj` (n bytes; a library member when
 * `in_archive`), `whole` the linker's text for it. */
static void undef_ref(Compiler *c, Undef *u, const char *obj, size_t n, bool in_archive, const char *whole,
                      const char *const *own, size_t nown) {
    while (n && (obj[0] == ' ' || obj[0] == '\t')) {
        obj++;
        n--;
    }
    while (n && (obj[n - 1] == ' ' || obj[n - 1] == '\t')) n--;
    if (!u || !n) return;
    u->any_ref = true;
    if (!in_archive && (nown == 0 || own_object(obj, n, own, nown))) { /* unknown objects: ours */
        u->own = true;
    } else if (!u->foreign) {
        const char *w = whole;
        while (*w == ' ' || *w == '\t' || *w == '>') w++;
        u->foreign = arena_strdup(&c->arena, w);
    }
}

/* The undefined symbols named in a linker's stderr (deduplicated, in order
 * of first mention) with their referrers (cc.h). Apple ld64 / ld-prime:
 *     Undefined symbols for architecture arm64:
 *       "_name", referenced from:
 *           _f in x.o                  (or `_f in libw.a[2](w.o)`)
 * GNU ld / gold: `ld: OBJ: in function `f':` then `SRC:(.text+0x10):
 * undefined reference to `name'` (any quote style), or `ld: OBJ:(.data+0):
 * undefined reference ...` without a function; lld: `undefined symbol:
 * name` then `>>> referenced by SRC` / `>>>   OBJ:(f) [in archive A]`. */
static void parse_undefined(Compiler *c, const char *err, const char *const *own, size_t nown, UndefSet *out) {
    const char *s = err;
    bool in_apple = false;
    Undef *cur = NULL;      /* Apple / lld: the symbol whose referrers follow */
    const char *ctx = NULL; /* GNU: the object of the last `in function` line */
    map_init(&out->index, &c->arena);
    out->v = NULL;
    while (s && *s) {
        const char *e = strchr(s, '\n');
        size_t n = e ? (size_t)(e - s) : strlen(s);
        const char *line = arena_strndup(&c->scratch, s, n);
        const char *p;
        if (strstr(line, "Undefined symbols for architecture")) {
            in_apple = true;
            cur = NULL;
        } else if (in_apple && line[0] == ' ' && (p = strchr(line, '"')) != NULL && strstr(line, "referenced from")) {
            const char *q = strchr(p + 1, '"');
            const char *name = p + 1;
            size_t nlen = q ? (size_t)(q - name) : 0;
            if (nlen && name[0] == '_') {
                name++;
                nlen--;
            }
            cur = nlen ? undef_add(c, out, name, nlen) : NULL;
        } else if (in_apple && line[0] == ' ' && cur && (p = strstr(line, " in ")) != NULL) {
            /* `_f in x.o` / `_f in libw.a[2](w.o)` */
            undef_ref(c, cur, p + 4, strlen(p + 4), strchr(p + 4, '(') != NULL, line, own, nown);
        } else if (in_apple && line[0] != ' ') {
            in_apple = false;
            cur = NULL;
        }
        if (in_apple) goto next;
        if ((p = strstr(line, ": in function ")) != NULL) {
            /* GNU: `/usr/bin/ld: OBJ: in function `f':` (the first `: `
             * ends the linker's name) */
            const char *b = strstr(line, ": ");
            const char *o = b && b < p ? b + 2 : line;
            ctx = arena_strndup(&c->arena, o, (size_t)(p - o));
        }
        if ((p = strstr(line, "undefined reference to ")) != NULL) {
            const char *q = p + strlen("undefined reference to ");
            const char *name, *obj, *paren, *ld;
            size_t nlen;
            Undef *u;
            /* `name' / 'name' / ‘name’ */
            while (*q == '`' || *q == '\'' || *q == '"' || (unsigned char)*q >= 0x80) q++;
            name = q;
            while (*q && *q != '\'' && *q != '`' && *q != '"' && (unsigned char)*q < 0x80) q++;
            nlen = (size_t)(q - name);
            u = nlen ? undef_add(c, out, name, nlen) : NULL;
            /* the referrer: `OBJ:(.data+0x0): undefined ...` names an object
             * (`x.o`, an archive member `lib.a(m.o)`); `SRC:(.text+..)` or
             * `SRC:12:` a source file of the last `in function` object */
            ld = strstr(line, "ld: ");
            obj = ld && ld < p ? ld + 4 : line;
            paren = strstr(obj, ":(");
            if (u && paren && paren < p &&
                ((paren - obj > 2 && paren[-2] == '.' && paren[-1] == 'o') || paren[-1] == ')'))
                undef_ref(c, u, obj, (size_t)(paren - obj), paren[-1] == ')', line, own, nown);
            else if (u && ctx)
                undef_ref(c, u, ctx, strlen(ctx), strchr(ctx, '(') != NULL,
                          arena_printf(&c->arena, "%s (a function in it)", ctx), own, nown);
            cur = NULL;
        } else if ((p = strstr(line, "undefined symbol: ")) != NULL) {
            const char *q = p + strlen("undefined symbol: ");
            const char *name = q;
            while (*q && *q != ' ' && *q != '\n' && *q != '\r' && *q != '>' && *q != ')') q++;
            cur = q > name ? undef_add(c, out, name, (size_t)(q - name)) : NULL;
        } else if (cur && strncmp(line, ">>>", 3) == 0 && (p = strstr(line, ":(")) != NULL) {
            /* lld: `>>>               w.o:(wrapper) in archive ./libw.a` */
            const char *b = line + 3;
            while (*b == ' ') b++;
            undef_ref(c, cur, b, (size_t)(p - b), strstr(line, " in archive ") != NULL, line, own, nown);
        }
    next:
        if (!e) break;
        s = e + 1;
    }
}

/* The library of "ld: library 'X' not found" (ld64), "cannot find -lX"
 * (GNU ld) or "unable to find library -lX" (lld), or NULL. */
static const char *missing_library(Compiler *c, const char *err) {
    static const char *const marks[] = {"library '", "cannot find -l", "unable to find library -l", "library not found for -l"};
    size_t i;
    for (i = 0; i < sizeof marks / sizeof marks[0]; i++) {
        const char *p = strstr(err, marks[i]);
        size_t n = 0;
        if (!p) continue;
        p += strlen(marks[i]);
        while (p[n] && p[n] != '\'' && p[n] != ':' && p[n] != '\n' && p[n] != ' ') n++;
        if (i == 0 && !strstr(p, "not found")) continue;
        if (n) return arena_strndup(&c->arena, p, n);
    }
    return NULL;
}

bool cc_report_link_failure(Compiler *c, const char *ld_stderr, const CcExternSym *externs, size_t nexterns) {
    return cc_report_link_failure_from(c, ld_stderr, NULL, 0, externs, nexterns);
}

bool cc_report_link_failure_from(Compiler *c, const char *ld_stderr, const char *const *own, size_t nown,
                                 const CcExternSym *externs, size_t nexterns) {
    UndefSet undef;
    Map first;           /* interned extern name -> first extern index + 1 */
    Map last;            /* interned name -> last extern index + 1 (building next) */
    size_t *next = NULL; /* next[k]: the next extern with k's name, or SIZE_MAX */
    const char **xname = NULL;
    StrBuf names;
    size_t i, k;
    bool any = false;
    parse_undefined(c, ld_stderr, own, nown, &undef);
    /* group the externs by name (linear: generated bindings declare
     * thousands) */
    map_init(&first, &c->arena);
    map_init(&last, &c->arena);
    for (k = 0; k < nexterns; k++) {
        const char *n = externs[k].name ? compiler_intern(c, externs[k].name, strlen(externs[k].name)) : NULL;
        size_t prev;
        vec_push(&c->arena, xname, n);
        vec_push(&c->arena, next, (size_t)SIZE_MAX);
        if (!n) continue;
        prev = (size_t)(uintptr_t)map_get(&last, n);
        if (prev) next[prev - 1] = k;
        else map_put(&first, n, (void *)(uintptr_t)(k + 1));
        map_put(&last, n, (void *)(uintptr_t)(k + 1));
    }
    /* one E0610 per undefined extern symbol, in DECLARATION order (the
     * linkers list them in different orders), at its first declaration */
    for (k = 0; k < nexterns; k++) {
        const CcExternSym *x = &externs[k];
        const char *n = xname[k];
        Diagnostic *d;
        size_t j;
        if (!n || (size_t)(uintptr_t)map_get(&first, n) != k + 1 || !map_get(&undef.index, n)) continue;
        any = true;
        d = diag_report(&c->diag, DIAG_E0610, x->span, "undefined symbol `%s`: no linked library defines this extern", n);
        diag_primary_label(&c->diag, d, "declared here, but the linker found no definition");
        for (j = next[k]; j != (size_t)SIZE_MAX; j = next[j]) diag_note(&c->diag, d, externs[j].span, "also declared here");
        if (vec_len(x->libs)) {
            StrBuf libs;
            strbuf_init(&libs, &c->scratch);
            for (j = 0; j < vec_len(x->libs); j++) strbuf_printf(&libs, "%s-l%s", j ? " " : "", x->libs[j]);
            diag_note(&c->diag, d, span_none(), "it was linked with %s (from @link), which does not define it",
                      strbuf_cstr(&libs));
        }
        if (is_libm_func(n))
            diag_help(&c->diag, d, "`%s` is in the math library: pass `-lm`, or put `@link(\"m\")` on the line before the extern",
                      n);
        else
            diag_help(&c->diag, d,
                      "pass the library that defines it with `-l<name>` (and `-L<dir>`), or put `@link(\"<name>\")` on "
                      "the line before the extern");
    }
    /* undefined symbols no extern names: a dependency of another input -
     * a -l / @link library, a user object - is the user's link line
     * (E0611); one the generated code references (or whose referrer the
     * linker did not name) is an internal error */
    strbuf_init(&names, &c->scratch);
    for (i = 0; i < vec_len(undef.v); i++) {
        const Undef *u = &undef.v[i];
        Diagnostic *d;
        if (map_get(&first, u->name)) continue;
        if (u->own || !u->foreign) {
            strbuf_printf(&names, "%s`%s`", names.len ? ", " : "", u->name);
            continue;
        }
        any = true;
        d = diag_report(&c->diag, DIAG_E0611, span_none(),
                        "the link failed: undefined symbol `%s`, needed by another input of the link (not by this "
                        "program)",
                        u->name);
        diag_note(&c->diag, d, span_none(), "referenced from: %s", u->foreign);
        note_stderr_head(c, d, "linker", ld_stderr, 8);
        if (is_libm_func(u->name))
            diag_help(&c->diag, d, "`%s` is in the math library: pass `-lm`", u->name);
        else
            diag_help(&c->diag, d,
                      "a library on the link line needs another one: pass the library that defines `%s` with "
                      "`-l<name>` (and `-L<dir>`), or an `@link(\"<name>\")` line on an extern",
                      u->name);
    }
    if (names.len) {
        Diagnostic *d = diag_report(&c->diag, DIAG_E0699, span_none(),
                                    "I'M A CYBORG, NOT PERFECT: internal compiler error: the generated code references "
                                    "undefined symbol(s) %s that no extern declares",
                                    strbuf_cstr(&names));
        note_stderr_head(c, d, "linker", ld_stderr, 8);
        diag_help(&c->diag, d, "this is a bug in arnoldc, not in your program; please report it with --keep-c");
        return false;
    }
    if (!any) {
        /* duplicate symbols, a missing -l library, a bad -L ...: the
         * user's link line, never an internal error. A missing library
         * that an @link names is reported at that extern. */
        Span at = span_none();
        const char *missing = missing_library(c, ld_stderr);
        Diagnostic *d;
        for (k = 0; missing && k < nexterns && span_is_none(at); k++) {
            size_t j;
            for (j = 0; j < vec_len(externs[k].libs); j++)
                if (externs[k].libs[j] && strcmp(externs[k].libs[j], missing) == 0) at = externs[k].span;
        }
        if (!span_is_none(at)) {
            d = diag_report(&c->diag, DIAG_E0611, at, "the link failed: library `-l%s` (from @link) not found", missing);
            diag_primary_label(&c->diag, d, "this extern asks for it");
            note_stderr_head(c, d, "linker", ld_stderr, 8);
            diag_help(&c->diag, d, "install the library, or pass the directory that holds lib%s with `-L<dir>`", missing);
            return true;
        }
        d = diag_report(&c->diag, DIAG_E0611, span_none(), "the link failed");
        note_stderr_head(c, d, "linker", ld_stderr, 8);
        if (strstr(ld_stderr, "duplicate symbol") || strstr(ld_stderr, "multiple definition"))
            diag_help(&c->diag, d, "two inputs define the same symbol: check the objects, libraries and @export names");
        else if (strstr(ld_stderr, "library") || strstr(ld_stderr, "cannot find -l"))
            diag_help(&c->diag, d, "check the -l libraries and the -L directories that should contain them");
    }
    return true;
}
