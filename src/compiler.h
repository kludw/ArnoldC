/* compiler.h - the Compiler context (§2: no mutable globals anywhere).
 *
 * Everything a compilation needs hangs off one Compiler: options, the arena
 * that owns all memory, the string interner, the source map, the diagnostics
 * engine and lazily built tables (keyword trie). Every phase takes a
 * `Compiler *c` as its first argument.
 *
 * Allocation: use c->arena for anything that lives as long as the compilation
 * (AST, LIR, interned strings, diagnostics) and c->scratch for temporaries
 * (arena_mark / arena_reset_to). Nothing is freed individually; compiler_free
 * releases everything.
 *
 * Reporting: diag_report(&c->diag, DIAG_E0007, span, "fmt", ...) -- see
 * diag/diag.h.
 */
#ifndef ARNOLDC_COMPILER_H
#define ARNOLDC_COMPILER_H

#include <stdbool.h>
#include <stddef.h>

#include "diag/diag.h"
#include "front/source.h"
#include "util/arena.h"
#include "util/intern.h"
#include "util/strbuf.h"

#define ARNOLDC_VERSION "2.0.0-m8"

struct Trie;
struct TypeTable;

typedef enum Command {
    CMD_BUILD,          /* arnoldc [build] file.arnoldc [-o out] */
    CMD_RUN,            /* arnoldc run file.arnoldc [-- args] ; legacy -run */
    CMD_CHECK,          /* arnoldc check file.arnoldc (front end only) */
    CMD_FMT,            /* M8: arnoldc fmt [--migrate] [--arnold] [--check | --stdout]
                           [--std=t1|t2] [FILE... | -] (src/tools/fmt.h) */
    CMD_EXPLAIN,        /* M8: arnoldc explain CODE | --list (explain_code holds
                           the code as typed; src/tools/explain.h) */
    CMD_DECLAIM,        /* M1: E0199 in M0 ; legacy -declaim */
    CMD_LIST_KEYWORDS,  /* --list-keywords */
    CMD_PRINT_RUNTIME,  /* --print-runtime (M6) */
    CMD_HELP,
    CMD_VERSION
} Command;

typedef enum EmitMode {
    EMIT_EXE,           /* default: native executable */
    EMIT_TOKENS,        /* --emit=tokens */
    EMIT_AST,           /* --emit=ast */
    EMIT_LIR,           /* --emit=lir */
    EMIT_C              /* --emit=c */
} EmitMode;

typedef enum LangStd {
    STD_T2,             /* default dialect */
    STD_T1              /* --std=t1: legacy-strict mode (§1.1) */
} LangStd;

typedef enum ColorMode { COLOR_AUTO, COLOR_ALWAYS, COLOR_NEVER } ColorMode;

/* M4 (§2 "Checks policy"): run-time bounds, slice and null checks.
 * CHECKS_DEFAULT means checked at -O0 and unchecked at -O1 / -O2; the
 * flags --checked / --unchecked override it whatever the -O level (the
 * last one on the command line wins). Integer division by zero is ALWAYS
 * checked (ar_div_* / ar_mod_*), whatever the mode. Lowering reads the
 * resolved mode with compiler_checks_enabled (lower_checks.c); nothing else
 * in the compiler depends on it, and the runtime object does not either
 * (the checks are static inline helpers in arnold_rt_api.h, so the runtime
 * cache key does not include the mode). */
typedef enum CheckMode {
    CHECKS_DEFAULT = 0, /* by -O level */
    CHECKS_ON,          /* --checked */
    CHECKS_OFF          /* --unchecked */
} CheckMode;

typedef struct Options {
    Command command;
    const char *input_path;     /* NULL: none given */
    const char *output_path;    /* -o; NULL: derive (driver_output_path) or stdout for --emit */
    EmitMode emit;
    bool keep_c;                /* --keep-c */
    int opt_level;              /* -O0..-O2 (default 0); passed to cc unchanged (cc.c,
                                   rtcache.c) and, M4, selects the default check
                                   mode */
    CheckMode checks;           /* M4: --checked / --unchecked (default
                                   CHECKS_DEFAULT; main.c parses the flags) */
    bool debug_info;            /* -g */
    const char *cc;             /* --cc=PATH; NULL: probe */
    LangStd std;                /* --std=t1|t2 */
    DiagFormat diag_format;     /* --diag-format=human|json */
    bool plain;                 /* --plain */
    unsigned error_limit;       /* --error-limit=N (default 20, 0 = unlimited) */
    ColorMode color;            /* auto: colour only when stderr is a TTY */
    const char **wflags;        /* -W<x> bodies in order ("error", "no-missing-comma", ...);
                                   count in nwflags; applied by compiler_init */
    size_t nwflags;
    const char *const *run_args;/* `run`: program arguments after `--` */
    size_t nrun_args;
    const char *explain_code;   /* `explain E0302` (as typed: any case; NULL with --list) */
    /* ---- M8 (main.c parses; the flag x mode table rows are in main.c) ----
     * fmt reads every positional argument as a file (`-`: standard input;
     * none: standard input too). input_path is inputs[0] (NULL if none). */
    const char *const *inputs;  /* fmt: the files in command-line order */
    size_t ninputs;
    bool fmt_migrate;           /* fmt --migrate: legacy 1.x forms -> modern ArnoldC 2 */
    bool fmt_arnold;            /* fmt --arnold: symbol operators -> Arnold phrases */
    bool fmt_check;             /* fmt --check: rewrite nothing, list files that would
                                   change, exit 1 if any (E0637 with --stdout) */
    bool fmt_stdout;            /* fmt --stdout: print the result instead of rewriting */
    bool explain_list;          /* explain --list: every code, severity and short text */
    bool ast_no_spans;          /* --emit=ast --no-spans: no "@line:col" tags and no
                                   module file name (fmt's AST-equivalence checks) */
    bool legacy_cli;            /* invoked as `-run` / `-declaim` (jar syntax) */
    /* ---- M6 (§4.10, §2 CLI; main.c parses, P3) ----
     * Every list keeps command-line order. A flag value may be glued or
     * separate (`-Idir` / `-I dir`, `-lm` / `-l m`, `-DX=1` / `-D X=1`);
     * --emit-header takes `=FILE`. */
    bool compile_only;          /* -c: write an object (default output: the
                                   input's stem + ".o"); IT'S SHOWTIME is a
                                   static function and no C main is emitted
                                   unless --main */
    bool emit_main;             /* --main (only with -c: E0637 otherwise) */
    const char *emit_header_path; /* --emit-header=FILE: also write the C header
                                   of every @export (with -c, with -o (an
                                   executable), with --emit=c, or alone) */
    bool header_only;           /* derived by main.c: --emit-header with no
                                   -o, -c or --emit (a `build`): only the header
                                   is written, nothing is compiled; like -c, no
                                   entry point is required (no W0504) */
    const char **include_dirs;  /* -I DIR: module search directories, in order */
    size_t ninclude_dirs;
    const char **defines;       /* -D NAME / -D NAME=VALUE, raw (validated by
                                   define_check in main.c; E0637) */
    size_t ndefines;
    const char **link_libs;     /* -l NAME (passed as -lNAME, in order) */
    size_t nlink_libs;
    const char **lib_dirs;      /* -L DIR */
    size_t nlib_dirs;
} Options;

/* ---- M6: the build configuration of compile-time conditionals (§4.5) -----
 * comptime.c evaluates top-level compile-time ifs against it, and sema
 * rewrites @os / @arch / @debug / @flag / @has_flag in ordinary expressions
 * from it (sema/comptime.h). The target is the HOST (no cross-compilation
 * in M6): os/arch come from the compiler's own build (sema/types.h
 * type_host_target). */
typedef enum FlagKind {
    FLAG_BOOL,                  /* -D NAME (true), -D NAME=true / =false */
    FLAG_INT,                   /* -D NAME=<integer literal>: optional '-', then
                                   decimal, 0x hex or 0b binary digits with `_`
                                   between digits, at most UINT64_MAX in
                                   magnitude (an untyped integer constant) */
    FLAG_STR                    /* -D NAME=anything else (also `NAME=`: "") */
} FlagKind;

typedef struct DefineFlag {
    StrId name;                 /* an identifier [A-Za-z_][A-Za-z0-9_]* */
    FlagKind kind;
    bool b;                     /* FLAG_BOOL */
    uint64_t mag;               /* FLAG_INT: magnitude ... */
    bool neg;                   /* ... and sign (never "-0") */
    StrId str;                  /* FLAG_STR: the bytes after '=' (interned) */
    size_t len;
} DefineFlag;

typedef struct BuildConfig {
    const char *os;             /* "macos" or "linux" */
    const char *arch;           /* "arm64" or "x86_64" */
    bool debug;                 /* run-time checks on (compiler_checks_enabled) */
    DefineFlag *flags;          /* vec: one entry per distinct NAME, in order of
                                   first appearance; a later -D of the same
                                   NAME replaces the value (the last wins, as
                                   with cc) */
} BuildConfig;

typedef struct Compiler {
    Options opts;
    Arena arena;                /* lives for the whole compilation */
    Arena scratch;              /* temporaries; reset freely */
    Interner strs;
    SourceMap sources;
    DiagEngine diag;
    const struct Trie *trie;    /* keyword trie, built lazily by trie_get() */
    struct TypeTable *types;    /* type table, built lazily by types_get() (sema/types.h) */
    const char *temp_dir;       /* driver_temp_dir() cache; NULL until created */
    const BuildConfig *build;   /* M6: compiler_build_config() cache */
    struct EmitNames *emit_names; /* M6: emit_types.c's structural type names (lazy) */
} Compiler;

/* Dialect switches (§1.1, §2 "Legacy strategy"). Every phase that behaves
 * differently under --std=t1 asks compiler_dialect(c) for the specific
 * switch instead of testing opts.std, so each divergence is greppable and
 * documented in one place. M1 owners: [P] parser, [S] sema.
 *                          default (t2)            --std=t1
 *   block_scopes       [S] if/else/while bodies    one scope per function
 *                          are scopes. M2:         (legacy DUPLICATE VARIABLE,
 *                          redeclaring a name of   use after the declaring
 *                          an ENCLOSING block or   block resolves; unchanged
 *                          a parameter from a      in M2)
 *                          nested block shadows
 *                          it with W0209; the same
 *                          scope (the function
 *                          body's top level shares
 *                          the parameters' scope)
 *                          stays E0201
 *   truncate_literals  [S] literals are i32        SIPUSH: (int16_t)(v & 0xFFFF),
 *                                                  -2147483648 exempt
 *   warn_literal_range [S] W0005 on a literal      no warning
 *                          outside [-32768,32767]
 *                          (not -2147483648, not
 *                          CALL_PAREN arguments)
 *   paren_calls        [P] DO IT NOW f(a, b)       E0109
 *   resplit_fixit      [P] W0001 offers f(a, b)    W0001 without the fix-it
 *   decl_without_init  [P] HEY CHRISTMAS TREE x    E0109 (1.x required the
 *                          alone = 0               YOU SET US UP line)
 *   new_syntax         [P] M2+ syntax: every       E0109 "not part of the 1.x
 *                          SINCE_T2 phrase acting  language" (once per
 *                          as a keyword, symbol    construct); legacy operand
 *                          operators, parentheses, slots take atoms only
 *                          full expressions in     (parse_atom), so 1.x
 *                          legacy slots, typed and programs parse exactly as
 *                          same-line declarations, in M1. A SINCE_T2 phrase
 *                          one-line/compound       inside a legacy atom list
 *                          assignment, else-if,    is still re-split (W0001),
 *                          multi-argument and new  in both dialects.
 *                          print forms, SHUT UP,
 *                          char/hex/binary literals
 */
typedef struct Dialect {
    bool t1;                 /* --std=t1 */
    bool block_scopes;
    bool truncate_literals;
    bool warn_literal_range;
    bool paren_calls;
    bool resplit_fixit;
    bool decl_without_init;
    bool new_syntax;         /* M2 */
} Dialect;

static inline Dialect dialect_for(LangStd std) {
    Dialect d;
    d.t1 = std == STD_T1;
    d.block_scopes = !d.t1;
    d.truncate_literals = d.t1;
    d.warn_literal_range = !d.t1;
    d.paren_calls = !d.t1;
    d.resplit_fixit = !d.t1;
    d.decl_without_init = !d.t1;
    d.new_syntax = !d.t1;
    return d;
}

/* Defaults: CMD_BUILD, EMIT_EXE, -O0, STD_T2, human diagnostics, error limit
 * 20, COLOR_AUTO, everything else zero/NULL. */
void options_init(Options *o);

/* Initialise c from opts (copied). Sets up arenas, interner, source map and
 * diagnostics (error limit, -W flags, -Werror, render config; colour is
 * decided here with diag_stream_wants_color(stderr) under COLOR_AUTO).
 * Unknown -W flags are reported as E0637. Never fails. */
void compiler_init(Compiler *c, const Options *opts);
/* Release all memory. c must not be used afterwards. */
void compiler_free(Compiler *c);

static inline Dialect compiler_dialect(const Compiler *c) { return dialect_for(c->opts.std); }

/* M4: are bounds / slice / null checks emitted? (CheckMode above) */
static inline bool compiler_checks_enabled(const Compiler *c) {
    return c->opts.checks == CHECKS_ON || (c->opts.checks == CHECKS_DEFAULT && c->opts.opt_level == 0);
}

/* ---- M6 (compiler.c) ---- */
/* Is `arg` a valid -D argument ("NAME" or "NAME=VALUE", NAME an identifier,
 * VALUE anything)? On false *why is a static message for E0637. A VALUE
 * that looks like an integer but overflows UINT64_MAX is invalid. */
bool define_check(const char *arg, const char **why);
/* The build configuration from c->opts (built once, cached in c->build).
 * Invalid -D arguments (main.c already rejected them) are skipped. */
const BuildConfig *compiler_build_config(Compiler *c);
/* The flag named `name` (interned), or NULL when no -D gave it. */
const DefineFlag *build_config_flag(const BuildConfig *b, StrId name);

/* Convenience: intern a C string / byte range in c->strs. */
static inline StrId compiler_intern(Compiler *c, const char *s, size_t len) {
    return intern(&c->strs, s, len);
}

#endif
