/* cc.h - system C compiler probe, argv building, process spawning (cc.c).
 *
 * Only clang and gcc are supported (§2). Processes are started with
 * posix_spawnp and waited for with waitpid; output can be captured into
 * arena strings. When cc rejects generated C, that is an internal compiler
 * error: the driver keeps the .c file and reports E0699 with the first lines
 * of cc's stderr (cc_compile_and_link does this). When cc itself crashes or
 * runs out of memory (M5: clang on records nested ~10,000 levels deep by
 * value), the code is E0639 instead, whose help names the C compiler's
 * limits rather than claiming an arnoldc bug.
 */
#ifndef ARNOLDC_DRIVER_CC_H
#define ARNOLDC_DRIVER_CC_H

#include <stdbool.h>
#include <stddef.h>

struct Compiler;

typedef enum CcFamily { CC_UNKNOWN, CC_CLANG, CC_GCC } CcFamily;

typedef struct CcInfo {
    const char *path;         /* resolved absolute path of the compiler */
    const char *version_text; /* full `--version` output (part of the cache key) */
    const char *target;       /* `-dumpmachine` output, trimmed ("arm64-apple-darwin27.0.0") */
    CcFamily family;
} CcInfo;

/* Probe, in order: c->opts.cc (--cc), $CC, cc, clang, gcc. The first that
 * runs `--version` successfully and is clang or gcc wins. On failure reports
 * E0633 with install hints (xcode-select --install / apt install
 * build-essential) and returns false. */
bool cc_probe(struct Compiler *c, CcInfo *out);

typedef struct ProcResult {
    bool spawned;       /* false: posix_spawnp failed (errno in spawn_errno) */
    int spawn_errno;
    bool exited;        /* normal exit */
    int exit_code;      /* valid when exited */
    int term_signal;    /* valid when !exited */
    char *out;          /* captured stdout (arena, NUL-terminated) or NULL */
    size_t out_len;
    char *err;          /* captured stderr (arena, NUL-terminated) or NULL */
    size_t err_len;
    int interrupted;    /* a stop signal (SIGINT/SIGTERM/SIGHUP) became pending
                           while blocked: it was forwarded to the child (or the
                           child was not started); 0 otherwise */
} ProcResult;

/* Run argv (NULL-terminated, argv[0] searched in PATH unless it contains a
 * '/': pass user paths through path_for_argv) and wait. stdin is inherited.
 * Captured streams are read fully (no deadlock on large output). The child
 * gets default SIGINT/SIGQUIT/SIGPIPE dispositions and SIGINT/SIGTERM/SIGHUP
 * unblocked. While waiting, a pending (blocked, not ignored) stop signal is
 * forwarded to the child once and recorded in res->interrupted, so the caller
 * can clean up before the signal is delivered (driver_run). Returns true if
 * the process was spawned. */
bool proc_run(struct Compiler *c, const char *const *argv, bool capture_out,
              bool capture_err, ProcResult *res);

/* The first of SIGINT, SIGTERM, SIGHUP that is pending and not ignored, or 0.
 * Only meaningful while they are blocked (driver_run blocks them). */
int proc_pending_stop_signal(void);

/* Shell-style exit status of a finished process: exit code, or 128+signal. */
int proc_status(const ProcResult *res);

/* Build the argv for compiling generated C and linking it with the runtime:
 *   <cc> -std=c11 -fwrapv -fno-strict-aliasing -fno-delete-null-pointer-checks
 *        -O<opt> [-g] <c_path> <rt_obj> -lm -o <out_path>
 * plus -Wno-incompatible-library-redeclaration (clang) or
 * -Wno-builtin-declaration-mismatch (gcc). NULL-terminated arena array. */
const char **cc_link_argv(struct Compiler *c, const CcInfo *cc, const char *c_path,
                          const char *rt_obj, const char *out_path);

/* M5: did the C compiler crash or run out of memory (killed by a signal, or
 * clang's / gcc's crash report in r->err) rather than reject the code? */
bool cc_crashed(const ProcResult *r);

/* Compile + link. On cc failure reports E0699 (ICE) naming the kept c_path
 * and the first lines of stderr, or E0639 if the C compiler itself crashed
 * (cc_crashed), and returns false. */
bool cc_compile_and_link(struct Compiler *c, const CcInfo *cc, const char *c_path,
                         const char *rt_obj, const char *out_path);

#endif
