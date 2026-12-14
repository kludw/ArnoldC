/* main.c - command line parsing and dispatch (§2 CLI; M6: -c, --main,
 * --emit-header, -I, -D, -l, -L).
 *
 *   arnoldc [build] FILE.arnoldc [-o OUT]
 *   arnoldc run FILE.arnoldc [-- ARGS...]
 *   arnoldc check FILE.arnoldc
 *   arnoldc -run FILE.arnoldc | -declaim FILE.arnoldc     (legacy jar syntax)
 *   arnoldc declaim FILE.arnoldc                          (speech, or a .txt)
 *   arnoldc fmt | explain CODE                            (not in M1: E0199)
 *
 * Exit status: 0 on success, 1 on any compile or command-line error, or the
 * program's own status for `run`.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "compiler.h"
#include "driver/driver.h"
#include "util/arena.h"
#include "util/vec.h"

static const char USAGE[] =
    "usage: arnoldc [build] FILE.arnoldc [-o OUT]   compile to a native executable\n"
    "       arnoldc run FILE.arnoldc [-- ARGS...]   compile and run\n"
    "       arnoldc check FILE.arnoldc              check without building\n"
    "       arnoldc -run FILE.arnoldc               legacy: compile and run\n"
    "       arnoldc declaim FILE.arnoldc            speak the program (FILE.aiff/.wav, else FILE.txt)\n"
    "       arnoldc -declaim FILE.arnoldc           legacy spelling of declaim\n"
    "\n"
    "options:\n"
    "  -o FILE                  output path (default: FILE without .arnoldc, or FILE.out)\n"
    "  --emit=tokens|ast|lir|c  print an intermediate form (to stdout, or to -o FILE;\n"
    "                           -o - is stdout) and stop (--emit=exe: the default build)\n"
    "  --keep-c                 keep the generated C next to the output as OUT.c\n"
    "  -O0 | -O1 | -O2          optimisation level passed to the C compiler (default -O0)\n"
    "  --checked | --unchecked  run-time bounds, slice and null checks (default: checked at\n"
    "                           -O0, unchecked at -O1 / -O2; division by zero is always checked)\n"
    "  -g                       debug information (#line maps back to .arnoldc;\n"
    "                           on macOS also OUT.dSYM next to the executable)\n"
    "  -c                       compile to an object (FILE.o) instead of an executable;\n"
    "                           only @export functions are external, no C main\n"
    "  --main                   with -c: also emit the C main (IT'S SHOWTIME)\n"
    "  --emit-header=FILE.h     write the C header of the @export functions (C11, C23,\n"
    "                           C++); alone: only the header, with -o / -c / --emit=c: too\n"
    "  -I DIR                   search DIR for imported modules (after the importing\n"
    "                           file's directory; then $ARNOLDC_PATH, then std/)\n"
    "  -D NAME[=VALUE]          define a build flag (@has_flag / @flag)\n"
    "  -l LIB, -L DIR           link with libLIB, search DIR for libraries\n"
    "  --cc=PATH                C compiler to use (default: $CC, then cc, clang, gcc)\n"

    "  --std=t1|t2              t1: legacy-strict dialect; t2: default\n"
    "  --diag-format=human|json diagnostics format (json: one object per line)\n"
    "  --plain                  no banner or flavour text in diagnostics\n"
    "  --color=auto|always|never\n"
    "  --error-limit=N          stop after N errors (default 20, 0 = no limit)\n"
    "  -W<name> -Wno-<name> -Werror -Wall\n"
    "  --print-runtime          print the path of the runtime archive (libarnold_rt.a)\n"
    "  --list-keywords          print every Arnold phrase\n"
    "  --version, --help\n"
    "  (a flag that does not apply to the command, e.g. -l with -c or -o with check,\n"
    "  is an error; docs/MIGRATION.md (M6) has the flag table)\n"
    "\n"
    "environment:\n"
    "  CC                       C compiler (see --cc)\n"
    "  ARNOLDC_SANITIZE=LIST    build programs and their runtime with -fsanitize=LIST\n"
    "  ARNOLDC_PATH=DIR:DIR     module search directories (after -I)\n"
    "  ARNOLDC_STD=DIR          use DIR instead of the embedded std modules\n"
    "  ARNOLDC_DECLAIM=say|espeak-ng|espeak|txt  force the declaim voice\n";

typedef struct KeywordRow {
    const char *phrase;
    const char *doc;
} KeywordRow;

static void list_keywords(void) {
    static const KeywordRow rows[] = {
#define X(tok, phrase, cls, since, conf, doc) {phrase, doc},
#include "front/keywords.def"
#undef X
    };
    size_t i, w = 0;
    for (i = 0; i < sizeof rows / sizeof rows[0]; i++)
        if (strlen(rows[i].phrase) > w) w = strlen(rows[i].phrase);
    for (i = 0; i < sizeof rows / sizeof rows[0]; i++) printf("%-*s  %s\n", (int)w, rows[i].phrase, rows[i].doc);
}

/* ---- FLAG x MODE RULES (M6, E0637) -----------------------------------------
 * Every command-line flag that selects, names or shapes an output, the
 * link, or the program configuration applies only in the MODES listed for
 * it below; given in any other mode it is E0637 naming the flag and the
 * mode (never silently ignored). The diagnostics flags (--diag-format,
 * --plain, --color, --error-limit, -W...) apply everywhere; --help and
 * --version print and exit whatever else is given; `fmt` / `explain` are
 * not implemented yet (E0199). docs/MIGRATION.md (M6, "flag x mode table")
 * is the user-facing copy of this table. */
typedef enum CliMode {
    MODE_EXE,      /* build: an executable (default; -o FILE or the derived name) */
    MODE_OBJ,      /* build -c: an object */
    MODE_TOKENS,   /* build --emit=tokens */
    MODE_AST,      /* build --emit=ast */
    MODE_LIR,      /* build --emit=lir */
    MODE_C,        /* build --emit=c */
    MODE_HEADER,   /* build --emit-header=F without -o, -c, --emit: the header only */
    MODE_CHECK,    /* check */
    MODE_RUN,      /* run / -run */
    MODE_DECLAIM,  /* declaim / -declaim */
    MODE_RUNTIME,  /* --print-runtime */
    MODE_KEYWORDS, /* --list-keywords */
    MODE_EXEMPT    /* --help, --version, fmt, explain: no rules */
} CliMode;

#define MB(m) (1u << (m))
/* every mode that reads (and, but for check, compiles) a program */
#define M_PROGRAM                                                                                              \
    (MB(MODE_EXE) | MB(MODE_OBJ) | MB(MODE_TOKENS) | MB(MODE_AST) | MB(MODE_LIR) | MB(MODE_C) | MB(MODE_HEADER) | \
     MB(MODE_CHECK) | MB(MODE_RUN))

typedef enum CliFlag {
    FL_INPUT, FL_O, FL_KEEP_C, FL_C, FL_MAIN, FL_EMIT, FL_EMIT_EXE, FL_EMIT_HEADER, FL_LIB, FL_LIBDIR,
    FL_OPT, FL_G, FL_CHECKS, FL_INCLUDE, FL_DEFINE, FL_STD, FL_CC, FL_COUNT
} CliFlag;

typedef struct FlagRule {
    unsigned modes;   /* MB() of the modes the flag applies to */
    const char *what; /* why it does not apply elsewhere (a note) */
} FlagRule;

static const FlagRule FLAG_RULES[FL_COUNT] = {
    /* FL_INPUT */ {M_PROGRAM | MB(MODE_DECLAIM), "this mode reads no program"},
    /* FL_O */ {MB(MODE_EXE) | MB(MODE_OBJ) | MB(MODE_TOKENS) | MB(MODE_AST) | MB(MODE_LIR) | MB(MODE_C) | MB(MODE_RUN),
                "-o names the executable, object or --emit output (or the executable `run` builds)"},
    /* FL_KEEP_C */ {MB(MODE_EXE) | MB(MODE_OBJ) | MB(MODE_RUN),
                     "--keep-c keeps the C that is compiled into an executable or object (with --emit=c the C is "
                     "the output)"},
    /* FL_C */ {MB(MODE_OBJ) | MB(MODE_LIR) | MB(MODE_C) | MB(MODE_CHECK),
                "-c compiles an object; with --emit=lir / c it shows the object's code, with `check` it checks a "
                "library (no IT'S SHOWTIME needed)"},
    /* FL_MAIN */ {MB(MODE_OBJ) | MB(MODE_LIR) | MB(MODE_C) | MB(MODE_CHECK), "--main only applies with -c"},
    /* FL_EMIT */ {MB(MODE_TOKENS) | MB(MODE_AST) | MB(MODE_LIR) | MB(MODE_C),
                   "--emit prints an intermediate form instead of building (`arnoldc --emit=KIND FILE`)"},
    /* FL_EMIT_EXE */ {MB(MODE_EXE) | MB(MODE_RUN),
                       "--emit=exe (the default) builds an executable"},
    /* FL_EMIT_HEADER */ {MB(MODE_EXE) | MB(MODE_OBJ) | MB(MODE_C) | MB(MODE_HEADER),
                          "--emit-header writes the header next to an executable (-o), an object (-c), --emit=c, "
                          "or alone"},
    /* FL_LIB */ {MB(MODE_EXE) | MB(MODE_RUN),
                  "-l is for the link of an executable (a -c object is linked by its host's link command)"},
    /* FL_LIBDIR */ {MB(MODE_EXE) | MB(MODE_RUN),
                     "-L is for the link of an executable (a -c object is linked by its host's link command)"},
    /* FL_OPT */ {M_PROGRAM | MB(MODE_RUNTIME), "-O selects the code (and the runtime) of a build"},
    /* FL_G */ {M_PROGRAM | MB(MODE_RUNTIME), "-g selects the debug info of a build (and of the runtime)"},
    /* FL_CHECKS */ {M_PROGRAM, "--checked / --unchecked select the run-time checks of the program's code"},
    /* FL_INCLUDE */ {M_PROGRAM, "-I is the module search path of a program"},
    /* FL_DEFINE */ {M_PROGRAM, "-D defines a build flag of a program"},
    /* FL_STD */ {M_PROGRAM | MB(MODE_DECLAIM), "--std selects the dialect a program is read in"},
    /* FL_CC */ {M_PROGRAM | MB(MODE_RUNTIME), "--cc selects the C compiler of a build (and of the runtime)"},
};

static const char *mode_name(CliMode m) {
    switch (m) {
    case MODE_EXE: return "an executable build";
    case MODE_OBJ: return "`-c` (an object is compiled, not linked)";
    case MODE_TOKENS: return "`--emit=tokens`";
    case MODE_AST: return "`--emit=ast`";
    case MODE_LIR: return "`--emit=lir`";
    case MODE_C: return "`--emit=c`";
    case MODE_HEADER: return "`--emit-header` alone (only the header is written: add `-o FILE` or `-c` to compile too)";
    case MODE_CHECK: return "`check` (nothing is written)";
    case MODE_RUN: return "`run`";
    case MODE_DECLAIM: return "`declaim` (it only speaks the program)";
    case MODE_RUNTIME: return "`--print-runtime`";
    case MODE_KEYWORDS: return "`--list-keywords`";
    default: return "this command";
    }
}

static CliMode cli_mode(const Options *o) {
    switch (o->command) {
    case CMD_RUN: return MODE_RUN;
    case CMD_CHECK: return MODE_CHECK;
    case CMD_DECLAIM: return MODE_DECLAIM;
    case CMD_PRINT_RUNTIME: return MODE_RUNTIME;
    case CMD_LIST_KEYWORDS: return MODE_KEYWORDS;
    case CMD_BUILD:
        switch (o->emit) {
        case EMIT_TOKENS: return MODE_TOKENS;
        case EMIT_AST: return MODE_AST;
        case EMIT_LIR: return MODE_LIR;
        case EMIT_C: return MODE_C;
        default: break;
        }
        if (o->compile_only) return MODE_OBJ;
        if (o->header_only) return MODE_HEADER;
        return MODE_EXE;
    default: return MODE_EXEMPT;
    }
}

typedef struct Cli {
    Arena *arena;
    Options *o;
    const char *flag_seen[FL_COUNT]; /* first spelling of each ruled flag */
    const char **errors; /* vec of E0637 messages */
    const char **wflags; /* vec */
    const char **unsupported; /* vec: planned flags not in this milestone (E0199) */
    /* M6 lists (vecs, command-line order) */
    const char **include_dirs;
    const char **defines;
    const char **link_libs;
    const char **lib_dirs;
    bool command_seen;
    const char *command_spelling; /* how the command was given (`run`, `-run`, `--print-runtime`) */
    Command exempt;               /* CMD_HELP / CMD_VERSION if asked for (the last wins), else CMD_BUILD */
    const char *emit_spelling;    /* the first --emit=KIND */
    bool explain_seen;
} Cli;

static void cli_error(Cli *cli, const char *msg) { vec_push(cli->arena, cli->errors, msg); }

static void seen(Cli *cli, CliFlag f, const char *spelling) {
    if (!cli->flag_seen[f]) cli->flag_seen[f] = spelling;
}

/* E0637 for every ruled flag given in a mode it does not apply to. */
static void check_flag_rules(Cli *cli) {
    CliMode m = cli_mode(cli->o);
    size_t f;
    if (m == MODE_EXEMPT) return;
    if (cli->o->input_path) seen(cli, FL_INPUT, cli->o->input_path);
    for (f = 0; f < FL_COUNT; f++) {
        const char *sp = cli->flag_seen[f];
        if (!sp || (FLAG_RULES[f].modes & MB(m))) continue;
        if (f == FL_MAIN && !cli->o->compile_only) continue; /* its own message below */
        if (f == FL_INPUT)
            cli_error(cli, arena_printf(cli->arena, "an input file (`%s`) does not apply to %s", sp, mode_name(m)));
        else
            cli_error(cli, arena_printf(cli->arena, "`%s` does not apply to %s: %s", sp, mode_name(m),
                                        FLAG_RULES[f].what));
    }
}

/* One command per run: a subcommand word, -run / -declaim, --print-runtime
 * or --list-keywords; a second, different one is E0637 (the same spelling
 * twice is harmless). --help / --version are not commands: they win over
 * everything (Cli.exempt). */
static void set_command(Cli *cli, Command cmd, bool legacy, const char *spelling) {
    if (cli->command_seen) {
        if (strcmp(cli->command_spelling, spelling) != 0)
            cli_error(cli, arena_printf(cli->arena, "`%s` cannot be combined with `%s` (one command per run)",
                                        spelling, cli->command_spelling));
        return;
    }
    cli->command_seen = true;
    cli->command_spelling = spelling;
    cli->o->command = cmd;
    cli->o->legacy_cli = legacy;
}

static void positional(Cli *cli, const char *arg) {
    Options *o = cli->o;
    if (o->command == CMD_EXPLAIN && !o->explain_code) {
        o->explain_code = arg;
        return;
    }
    if (!o->input_path) {
        o->input_path = arg;
        return;
    }
    if (o->command == CMD_RUN)
        cli_error(cli, arena_printf(cli->arena, "unexpected argument `%s` (pass program arguments after `--`)", arg));
    else
        cli_error(cli, arena_printf(cli->arena, "unexpected argument `%s` (only one input file is supported)", arg));
}

/* "--name=value" or "--name value": returns the value or NULL (error noted). */
static const char *option_value(Cli *cli, int argc, char **argv, int *i, const char *name) {
    const char *arg = argv[*i];
    size_t n = strlen(name);
    if (arg[n] == '=') return arg + n + 1;
    if (*i + 1 < argc) return argv[++*i];
    cli_error(cli, arena_printf(cli->arena, "`%s` needs a value", name));
    return NULL;
}

static bool option_is(const char *arg, const char *name) {
    size_t n = strlen(name);
    return strncmp(arg, name, n) == 0 && (arg[n] == '\0' || arg[n] == '=');
}

static void parse_args(Cli *cli, int argc, char **argv) {
    Options *o = cli->o;
    int i;
    for (i = 1; i < argc; i++) {
        const char *a = argv[i];
        const char *v;
        if (strcmp(a, "--") == 0) {
            if (o->command == CMD_RUN) {
                o->run_args = (const char *const *)(argv + i + 1);
                o->nrun_args = (size_t)(argc - i - 1);
            } else {
                for (i++; i < argc; i++) positional(cli, argv[i]);
            }
            return;
        }
        /* Subcommands: only as the first non-option word (options may come
         * before it: `arnoldc --std=t1 run f.arnoldc`). A file literally named
         * like a subcommand can be given as `./run`. */
        /* After --print-runtime / --list-keywords (which read no file) a
         * subcommand word is a second command, not an input file. */
        if ((!cli->command_seen ||
             o->command == CMD_PRINT_RUNTIME || o->command == CMD_LIST_KEYWORDS) &&
            !o->input_path && a[0] != '-') {
            static const struct { const char *name; Command cmd; } cmds[] = {
                {"build", CMD_BUILD}, {"run", CMD_RUN}, {"check", CMD_CHECK},
                {"fmt", CMD_FMT}, {"explain", CMD_EXPLAIN}, {"declaim", CMD_DECLAIM},
            };
            size_t k;
            bool matched = false;
            for (k = 0; k < sizeof cmds / sizeof cmds[0]; k++) {
                if (strcmp(a, cmds[k].name) == 0) {
                    set_command(cli, cmds[k].cmd, false, cmds[k].name);
                    matched = true;
                    break;
                }
            }
            if (matched) continue;
        }
        if (a[0] != '-' || a[1] == '\0') { /* "-" alone is a (strange) file name */
            positional(cli, a);
            continue;
        }
        /* Legacy jar syntax. */
        if (strcmp(a, "-run") == 0 || strcmp(a, "-declaim") == 0) {
            set_command(cli, a[1] == 'r' ? CMD_RUN : CMD_DECLAIM, true, a);
            continue;
        }
        if (strcmp(a, "-h") == 0 || strcmp(a, "--help") == 0) {
            cli->exempt = CMD_HELP;
        } else if (strcmp(a, "--version") == 0) {
            cli->exempt = CMD_VERSION;
        } else if (strcmp(a, "--list-keywords") == 0) {
            set_command(cli, CMD_LIST_KEYWORDS, false, a);
        } else if (strcmp(a, "--print-runtime") == 0) {
            set_command(cli, CMD_PRINT_RUNTIME, false, a);
        } else if (strcmp(a, "-o") == 0) {
            if (i + 1 >= argc) {
                cli_error(cli, "`-o` needs a file name");
            } else if (argv[++i][0] == '\0') {
                cli_error(cli, "`-o` needs a file name, not an empty string");
            } else {
                o->output_path = argv[i];
                seen(cli, FL_O, "-o");
            }
        } else if (strncmp(a, "-o", 2) == 0) {
            o->output_path = a + 2;
            seen(cli, FL_O, "-o");
        } else if (strcmp(a, "-O0") == 0 || strcmp(a, "-O1") == 0 || strcmp(a, "-O2") == 0) {
            o->opt_level = a[2] - '0';
            seen(cli, FL_OPT, a);
        } else if (strcmp(a, "-O") == 0) {
            o->opt_level = 1;
            seen(cli, FL_OPT, a);
        } else if (strcmp(a, "-g") == 0) {
            o->debug_info = true;
            seen(cli, FL_G, a);
        } else if (strcmp(a, "--keep-c") == 0) {
            o->keep_c = true;
            seen(cli, FL_KEEP_C, a);
        } else if (strcmp(a, "--plain") == 0) {
            o->plain = true;
        } else if (option_is(a, "--emit")) {
            EmitMode k;
            const char *sp;
            if ((v = option_value(cli, argc, argv, &i, "--emit")) == NULL) continue;
            if (strcmp(v, "tokens") == 0) k = EMIT_TOKENS;
            else if (strcmp(v, "ast") == 0) k = EMIT_AST;
            else if (strcmp(v, "lir") == 0) k = EMIT_LIR;
            else if (strcmp(v, "c") == 0) k = EMIT_C;
            else if (strcmp(v, "exe") == 0) k = EMIT_EXE;
            else {
                cli_error(cli, arena_printf(cli->arena,
                                            "unknown --emit kind `%s` (expected tokens, ast, lir, c or exe)", v));
                continue;
            }
            sp = arena_printf(cli->arena, "--emit=%s", v);
            /* one kind per run (the same one twice is harmless) */
            if (cli->emit_spelling && strcmp(cli->emit_spelling, sp) != 0) {
                cli_error(cli, arena_printf(cli->arena, "`%s` cannot be combined with `%s` (one --emit kind per run)",
                                            sp, cli->emit_spelling));
                continue;
            }
            cli->emit_spelling = sp;
            o->emit = k;
            seen(cli, k == EMIT_EXE ? FL_EMIT_EXE : FL_EMIT, sp);
        } else if (option_is(a, "--cc")) {
            if ((v = option_value(cli, argc, argv, &i, "--cc")) == NULL) continue;
            o->cc = v;
            seen(cli, FL_CC, "--cc");
        } else if (option_is(a, "--std")) {
            if ((v = option_value(cli, argc, argv, &i, "--std")) == NULL) continue;
            if (strcmp(v, "t1") == 0) o->std = STD_T1;
            else if (strcmp(v, "t2") == 0) o->std = STD_T2;
            else cli_error(cli, arena_printf(cli->arena, "unknown --std `%s` (expected t1 or t2)", v));
            seen(cli, FL_STD, "--std");
        } else if (option_is(a, "--diag-format")) {
            if ((v = option_value(cli, argc, argv, &i, "--diag-format")) == NULL) continue;
            if (strcmp(v, "human") == 0) o->diag_format = DIAG_FORMAT_HUMAN;
            else if (strcmp(v, "json") == 0) o->diag_format = DIAG_FORMAT_JSON;
            else cli_error(cli, arena_printf(cli->arena, "unknown --diag-format `%s` (expected human or json)", v));
        } else if (option_is(a, "--color") || option_is(a, "--colour")) {
            if ((v = option_value(cli, argc, argv, &i, option_is(a, "--colour") ? "--colour" : "--color")) == NULL)
                continue;
            if (strcmp(v, "auto") == 0) o->color = COLOR_AUTO;
            else if (strcmp(v, "always") == 0) o->color = COLOR_ALWAYS;
            else if (strcmp(v, "never") == 0) o->color = COLOR_NEVER;
            else cli_error(cli, arena_printf(cli->arena, "unknown --color `%s` (expected auto, always or never)", v));
        } else if (option_is(a, "--error-limit")) {
            char *end;
            unsigned long n;
            if ((v = option_value(cli, argc, argv, &i, "--error-limit")) == NULL) continue;
            n = strtoul(v, &end, 10);
            if (!*v || *end || v[0] == '-' || n > 1000000ul)
                cli_error(cli, arena_printf(cli->arena, "invalid --error-limit `%s` (expected a number)", v));
            else
                o->error_limit = (unsigned)n;
        } else if (a[1] == 'W' && a[2] != '\0') {
            vec_push(cli->arena, cli->wflags, a + 2);
        } else if (strcmp(a, "--checked") == 0 || strcmp(a, "--unchecked") == 0) {
            /* M4 (§2 checks policy): the last one wins, whatever the -O level */
            o->checks = a[2] == 'c' ? CHECKS_ON : CHECKS_OFF;
            seen(cli, FL_CHECKS, a);
        } else if (strcmp(a, "-c") == 0) {
            o->compile_only = true; /* M6 */
            seen(cli, FL_C, a);
        } else if (strcmp(a, "--main") == 0) {
            o->emit_main = true;
            seen(cli, FL_MAIN, a);
        } else if (option_is(a, "--emit-header")) {
            if ((v = option_value(cli, argc, argv, &i, "--emit-header")) == NULL) continue;
            if (!*v) {
                cli_error(cli, "`--emit-header` needs a file name");
            } else if (strcmp(v, "-") == 0) {
                /* unlike -o - for a dump: a header is meant to be
                 * #included, and with --emit=c -o - both would share
                 * standard output */
                cli_error(cli, "`--emit-header=-`: the header is written to a file, not to standard output (name "
                               "a file, e.g. `--emit-header=prog.h`)");
            } else {
                o->emit_header_path = v;
                seen(cli, FL_EMIT_HEADER, "--emit-header");
            }
        } else if ((a[1] == 'I' || a[1] == 'L' || a[1] == 'l' || a[1] == 'D')) {
            /* M6: -I DIR / -IDIR, -L DIR, -l LIB, -D NAME[=VAL] (glued or
             * separate), kept in command-line order */
            const char *flag = arena_printf(cli->arena, "-%c", a[1]);
            const char *val = a + 2;
            if (*val == '\0') {
                if (i + 1 < argc) {
                    val = argv[++i];
                } else {
                    cli_error(cli, arena_printf(cli->arena, "`%s` needs a value", flag));
                    continue;
                }
            }
            if (!*val) {
                cli_error(cli, arena_printf(cli->arena, "`%s` needs a non-empty value", flag));
                continue;
            }
            seen(cli, a[1] == 'I' ? FL_INCLUDE : a[1] == 'L' ? FL_LIBDIR : a[1] == 'l' ? FL_LIB : FL_DEFINE, flag);
            if (a[1] == 'I') vec_push(cli->arena, cli->include_dirs, val);
            else if (a[1] == 'L') vec_push(cli->arena, cli->lib_dirs, val);
            else if (a[1] == 'l') vec_push(cli->arena, cli->link_libs, val);
            else {
                const char *why = NULL;
                if (!define_check(val, &why))
                    cli_error(cli, arena_printf(cli->arena, "invalid -D `%s`: %s", val, why ? why : "malformed"));
                else
                    vec_push(cli->arena, cli->defines, val);
            }
        } else {
            cli_error(cli, arena_printf(cli->arena, "unknown option `%s` (see `arnoldc --help`)", a));
        }
    }
}

int main(int argc, char **argv) {
    Arena cli_arena;
    Options opts;
    Cli cli;
    Compiler c;
    size_t i;
    int status;

    arena_init(&cli_arena, 0);
    options_init(&opts);
    memset(&cli, 0, sizeof cli);
    cli.arena = &cli_arena;
    cli.o = &opts;
    cli.exempt = CMD_BUILD;
    parse_args(&cli, argc, argv);
    if (cli.exempt != CMD_BUILD) opts.command = cli.exempt; /* --help / --version win */
    opts.wflags = cli.wflags;
    opts.nwflags = vec_len(cli.wflags);
    /* M6 lists and their combinations (E0637) */
    opts.include_dirs = cli.include_dirs;
    opts.ninclude_dirs = vec_len(cli.include_dirs);
    opts.defines = cli.defines;
    opts.ndefines = vec_len(cli.defines);
    opts.link_libs = cli.link_libs;
    opts.nlink_libs = vec_len(cli.link_libs);
    opts.lib_dirs = cli.lib_dirs;
    opts.nlib_dirs = vec_len(cli.lib_dirs);
    /* --emit-header with nothing else to write (no -o, -c, --emit): only
     * the header */
    opts.header_only = opts.emit_header_path && opts.command == CMD_BUILD && !opts.compile_only &&
                       !cli.emit_spelling && !opts.output_path;
    if (opts.emit_main && !opts.compile_only && opts.command != CMD_HELP && opts.command != CMD_VERSION)
        cli_error(&cli, "`--main` only applies with `-c` (an executable always has its C main)");
    check_flag_rules(&cli);

    if (argc < 2) {
        fputs(USAGE, stderr);
        arena_free(&cli_arena);
        return 1;
    }
    if (vec_len(cli.errors) == 0) {
        switch (opts.command) {
        case CMD_HELP:
            fputs(USAGE, stdout);
            arena_free(&cli_arena);
            return 0;
        case CMD_VERSION:
            printf("arnoldc %s\n", ARNOLDC_VERSION);
            arena_free(&cli_arena);
            return 0;
        case CMD_LIST_KEYWORDS:
            list_keywords();
            arena_free(&cli_arena);
            return 0;
        default: break;
        }
    }

    compiler_init(&c, &opts);
    for (i = 0; i < vec_len(cli.errors); i++) {
        Diagnostic *d = diag_report(&c.diag, DIAG_E0637, span_none(), "%s", cli.errors[i]);
        if (i == 0) diag_help(&c.diag, d, "run `arnoldc --help` for usage");
    }
    for (i = 0; i < vec_len(cli.unsupported); i++)
        diag_report(&c.diag, DIAG_E0199, span_none(), "`%s` is not supported yet in this milestone",
                    cli.unsupported[i]);
    status = diag_has_errors(&c.diag) ? 1 : driver_run(&c);
    diag_flush(&c.diag, stderr);
    fflush(stdout);
    compiler_free(&c);
    arena_free(&cli_arena);
    return status;
}
