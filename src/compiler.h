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

#define ARNOLDC_VERSION "2.0.0-m0"

struct Trie;

typedef enum Command {
    CMD_BUILD,          /* arnoldc [build] file.arnoldc [-o out] */
    CMD_RUN,            /* arnoldc run file.arnoldc [-- args] ; legacy -run */
    CMD_CHECK,          /* arnoldc check file.arnoldc (front end only) */
    CMD_FMT,            /* M8: E0199 in M0 */
    CMD_EXPLAIN,        /* M8: E0199 in M0 (explain_code holds the code) */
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

typedef struct Options {
    Command command;
    const char *input_path;     /* NULL: none given */
    const char *output_path;    /* -o; NULL: derive (driver_output_path) or stdout for --emit */
    EmitMode emit;
    bool keep_c;                /* --keep-c */
    int opt_level;              /* -O0..-O2 (default 0) */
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
    const char *explain_code;   /* `explain E0302` */
    bool legacy_cli;            /* invoked as `-run` / `-declaim` (jar syntax) */
} Options;

typedef struct Compiler {
    Options opts;
    Arena arena;                /* lives for the whole compilation */
    Arena scratch;              /* temporaries; reset freely */
    Interner strs;
    SourceMap sources;
    DiagEngine diag;
    const struct Trie *trie;    /* keyword trie, built lazily by trie_get() */
    const char *temp_dir;       /* driver_temp_dir() cache; NULL until created */
} Compiler;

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

/* Convenience: intern a C string / byte range in c->strs. */
static inline StrId compiler_intern(Compiler *c, const char *s, size_t len) {
    return intern(&c->strs, s, len);
}

#endif
