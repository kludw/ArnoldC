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

#include "front/source.h" /* Span (M6 CcExternSym) */

struct Compiler;

typedef enum CcFamily { CC_UNKNOWN, CC_CLANG, CC_GCC } CcFamily;

typedef struct CcInfo {
    const char *path;         /* absolute path of the compiler, run as argv[0]:
                                 a PATH lookup's directory entry, or an explicit
                                 --cc / CC path made absolute WITHOUT resolving
                                 symlinks (ccache-style dispatchers look at
                                 argv[0]) */
    const char *real_path;    /* realpath of `path` (or `path`); only part of
                                 the runtime cache key */
    const char *version_text; /* full `--version` output (part of the cache key) */
    const char *target;       /* `-dumpmachine` output, trimmed ("arm64-apple-darwin27.0.0") */
    CcFamily family;
} CcInfo;

/* Probe, in order: c->opts.cc (--cc), $CC, cc, clang, gcc. The first that
 * runs `--version` successfully and is clang or gcc wins. On failure reports
 * E0633 with install hints (xcode-select --install / apt install
 * build-essential) and returns false. An explicit --cc, and a $CC that
 * names a path (contains '/'), are not second-guessed: if it does not work
 * the probe fails with E0633 naming it (no fallback); a $CC that is a bare
 * name not found in PATH falls back to cc, clang, gcc. */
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
/* M6: proc_run with the child's environment `envp` (NULL-terminated; NULL:
 * ours). */
bool proc_run_env(struct Compiler *c, const char *const *argv, const char *const *envp, bool capture_out,
                  bool capture_err, ProcResult *res);
/* M6: our environment with the messages locale forced to C (LC_ALL=C;
 * LC_MESSAGES, LANGUAGE dropped), for a tool whose stderr is PARSED - the
 * linker's undefined-symbol lines are translated under a non-English
 * locale (GNU binutils' catalogues), which link-error translation would
 * not recognise. Arena-allocated. */
const char *const *proc_c_locale_env(struct Compiler *c);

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

/* ---- M6 (§4.10; P3) ------------------------------------------------------------
 * BUILTIN REDECLARATION. A user extern is the user's claim, so EVERY compile
 * of generated C (executables, -c objects, the runner's --strict-c hygiene
 * build, gen_* tools) passes the flag of the probed compiler family:
 * clang -Wno-incompatible-library-redeclaration, gcc
 * -Wno-builtin-declaration-mismatch. A deliberately mistyped extern (strlen
 * returning i32) builds, runs and is never reported as an ICE. NULL for
 * CC_UNKNOWN. */
const char *cc_builtin_redecl_flag(const CcInfo *cc);

/* M6 -g (debug info). The generated C of an executable lives in the
 * random temp dir; with -g, cc_compile_object maps that directory to
 * CC_DEBUG_TEMP_NAME in the debug info (-fdebug-prefix-map, clang and
 * gcc), so the DWARF of the program (and of a -c object) does not depend on
 * the temp dir: two -g builds of one program are identical. The #line
 * directives point at the .arnoldc files, which keep their own paths. NULL
 * when there is nothing to map (no -g, a --keep-c file outside the temp
 * dir, a temp dir containing '='). */
#define CC_DEBUG_TEMP_NAME "arnoldc-tmp"
const char *cc_debug_prefix_map(struct Compiler *c, const char *c_path);

/* Does cc target an Apple platform (`-dumpmachine` contains "-apple-")?
 * There the DWARF stays in the objects and an executable only has a debug
 * map, so a -g executable needs a .dSYM (cc_make_dsym). */
bool cc_targets_apple(const CcInfo *cc);

/* M6 -g on Apple: `dsymutil <exe> -o <dsym>` run in directory oso_dir (the
 * LinkPlan.oso_prefix the executable was linked with; paths made absolute;
 * the dsymutil next to cc, else from PATH), run while the objects still
 * exist (before the temp dir is removed: clang only runs dsymutil itself
 * for a one-step compile-and-link). Returns NULL on success, else a short
 * reason (the driver's warning W0628: the executable is fine, only its
 * debug info is missing); *missing tells whether dsymutil itself is absent
 * (cannot be started, or the /usr/bin shim finds no developer tools) rather
 * than present and failing. */
const char *cc_make_dsym(struct Compiler *c, const CcInfo *cc, const char *exe, const char *dsym,
                         const char *oso_dir, bool *missing);

/* -c: compile generated C to an object (no link). Same flags as the
 * executable build (std, -fwrapv ..., -O, -g, sanitizers, the redeclaration
 * flag) plus -c -o obj_path. Failure: E0699 / E0639 as cc_compile_and_link. */
bool cc_compile_object(struct Compiler *c, const CcInfo *cc, const char *c_path, const char *obj_path);

/* What the final link needs, in cc-line order (decision (j)): objects (the
 * program's .c or .o), then -L dirs, then -l libs, then the runtime archive,
 * then -lm when the runtime needs it. */
typedef struct LinkPlan {
    const char **inputs;    /* vec: generated .c / objects */
    const char **lib_dirs;  /* vec: Options.lib_dirs (-L) */
    const char **libs;      /* vec: library names without "-l": Options.link_libs
                               first, then LProgram.link_libs, deduped,
                               first-seen order */
    const char *runtime;    /* libarnold_rt.a (rtcache_runtime_archive) */
    bool need_libm;         /* the runtime uses libm (always true in M6) */
    const char *oso_prefix; /* -g on Apple (cc_targets_apple): the temp dir
                               holding the program's objects; the link adds
                               `-Xlinker -oso_prefix -Xlinker <dir>/` and runs
                               with ZERO_AR_DATE=1, so the executable's debug
                               map names `out/<stem>.o` with timestamp 0 and
                               does not depend on the random temp dir. NULL
                               otherwise */
} LinkPlan;

/* The link command of a plan, NULL-terminated (cc_link runs it; exposed
 * for unit tests): cc [-g] [-fsanitize=..] <inputs> -L<dir>... -l<lib>...
 * <runtime> [-lm] -o <out>. */
const char **cc_link_plan_argv(struct Compiler *c, const CcInfo *cc, const LinkPlan *plan, const char *out_path);

/* One extern of the program, for link-error translation (built by the
 * driver from LProgram: every LLINK_EXTERN LFunc / LGlobal). */
typedef struct CcExternSym {
    const char *name;       /* the C symbol (LFunc.c_name / LGlobal.c_name) */
    Span span;              /* its (canonical) I'M A FRIEND OF SARAH CONNOR line */
    const char *const *libs;/* vec: its @link libraries (may be NULL) */
} CcExternSym;

/* Link per plan (cc <inputs> -L.. -l.. <runtime> -lm -o out [-g, sanitizers,
 * the redeclaration flag]). On failure: cc_report_link_failure, false. */
bool cc_link(struct Compiler *c, const CcInfo *cc, const LinkPlan *plan, const char *out_path,
             const CcExternSym *externs, size_t nexterns);

/* LINK-ERROR TRANSLATION (E0610 / E0611, decision (j)). Parse the linker's
 * stderr for undefined symbols: Apple ld64 (`Undefined symbols for
 * architecture arm64:` then `  "_name", referenced from:` lines; strip the
 * leading `_`), GNU ld / gold (`undefined reference to `name'`), lld
 * (`undefined symbol: name`). Each undefined symbol that names an extern
 * becomes E0610 at that extern's span ("undefined symbol `sqrt`: no linked
 * library defines this extern"), with help `-l<lib>` from a small table of
 * known libraries (libm: sqrt pow sin cos tan asin acos atan atan2 exp log
 * log10 log2 floor ceil fabs fmod round trunc hypot cbrt and their f
 * variants -> `-lm` or `@link("m")`), else a generic "pass the library
 * with -l<name> or @link". Undefined symbols that name NO extern are an
 * internal compiler error (E0699, the generated C referenced something it
 * should not). Any other link failure (duplicate symbols between -c
 * objects, `library not found for -lfoo`, ...) is E0611 with the linker's
 * first lines, never an ICE. Returns true when everything was attributed
 * to the user (E0610 / E0611 only), false when E0699 was reported. */
bool cc_report_link_failure(struct Compiler *c, const char *ld_stderr, const CcExternSym *externs, size_t nexterns);
/* M6: the same, knowing which objects arnoldc generated (`own`, paths as
 * passed to the linker; NULL / 0: unknown). The linker names the referrer
 * of each undefined symbol (ld64 `referenced from:` lines `_f in x.o` /
 * `_f in libw.a[2](w.o)`, GNU ld `x.o: in function` / `x.o:(.data+0)` /
 * `./libw.a(w.o): in function`, lld `>>> referenced by` lines and `in
 * archive`). An undefined symbol that no extern names and that ONLY other
 * inputs (a -l / @link library, a user object) reference is the user's
 * link line - E0611 naming the referrer, with `-l` help (a library needs
 * another library) - not an internal error; the ICE stays for symbols the
 * generated objects reference (or whose referrer the linker did not name).
 * Linear in the number of externs and undefined symbols. */
bool cc_report_link_failure_from(struct Compiler *c, const char *ld_stderr, const char *const *own, size_t nown,
                                 const CcExternSym *externs, size_t nexterns);

#endif
