/* main.c - command line parsing and dispatch (§2 CLI, restricted to M1).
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
    "                           -o - is stdout) and stop\n"
    "  --keep-c                 keep the generated C next to the output as OUT.c\n"
    "  -O0 | -O1 | -O2          optimisation level passed to the C compiler (default -O0)\n"
    "  --checked | --unchecked  run-time bounds, slice and null checks (default: checked at\n"
    "                           -O0, unchecked at -O1 / -O2; division by zero is always checked)\n"
    "  -g                       debug information (#line maps back to .arnoldc)\n"
    "  --cc=PATH                C compiler to use (default: $CC, then cc, clang, gcc)\n"
    "  --std=t1|t2              t1: legacy-strict dialect; t2: default\n"
    "  --diag-format=human|json diagnostics format (json: one object per line)\n"
    "  --plain                  no banner or flavour text in diagnostics\n"
    "  --color=auto|always|never\n"
    "  --error-limit=N          stop after N errors (default 20, 0 = no limit)\n"
    "  -W<name> -Wno-<name> -Werror -Wall\n"
    "  --print-runtime          print the path of the compiled runtime object\n"
    "  --list-keywords          print every Arnold phrase\n"
    "  --version, --help\n"
    "\n"
    "environment:\n"
    "  CC                       C compiler (see --cc)\n"
    "  ARNOLDC_SANITIZE=LIST    build programs and their runtime with -fsanitize=LIST\n"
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

typedef struct Cli {
    Arena *arena;
    Options *o;
    const char **errors; /* vec of E0637 messages */
    const char **wflags; /* vec */
    const char **unsupported; /* vec: planned flags not in this milestone (E0199) */
    bool command_seen;
    bool explain_seen;
} Cli;

static void cli_error(Cli *cli, const char *msg) { vec_push(cli->arena, cli->errors, msg); }

static bool set_command(Cli *cli, Command cmd, bool legacy) {
    if (cli->command_seen) return false;
    cli->command_seen = true;
    cli->o->command = cmd;
    cli->o->legacy_cli = legacy;
    return true;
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
        if (!cli->command_seen && !o->input_path && a[0] != '-') {
            static const struct { const char *name; Command cmd; } cmds[] = {
                {"build", CMD_BUILD}, {"run", CMD_RUN}, {"check", CMD_CHECK},
                {"fmt", CMD_FMT}, {"explain", CMD_EXPLAIN}, {"declaim", CMD_DECLAIM},
            };
            size_t k;
            bool matched = false;
            for (k = 0; k < sizeof cmds / sizeof cmds[0]; k++) {
                if (strcmp(a, cmds[k].name) == 0) {
                    set_command(cli, cmds[k].cmd, false);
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
            if (!set_command(cli, a[1] == 'r' ? CMD_RUN : CMD_DECLAIM, true))
                cli_error(cli, arena_printf(cli->arena, "`%s` cannot be combined with another command", a));
            continue;
        }
        if (strcmp(a, "-h") == 0 || strcmp(a, "--help") == 0) {
            o->command = CMD_HELP;
            cli->command_seen = true;
        } else if (strcmp(a, "--version") == 0) {
            o->command = CMD_VERSION;
            cli->command_seen = true;
        } else if (strcmp(a, "--list-keywords") == 0) {
            o->command = CMD_LIST_KEYWORDS;
            cli->command_seen = true;
        } else if (strcmp(a, "--print-runtime") == 0) {
            o->command = CMD_PRINT_RUNTIME;
            cli->command_seen = true;
        } else if (strcmp(a, "-o") == 0) {
            if (i + 1 >= argc) {
                cli_error(cli, "`-o` needs a file name");
            } else if (argv[++i][0] == '\0') {
                cli_error(cli, "`-o` needs a file name, not an empty string");
            } else {
                o->output_path = argv[i];
            }
        } else if (strncmp(a, "-o", 2) == 0) {
            o->output_path = a + 2;
        } else if (strcmp(a, "-O0") == 0 || strcmp(a, "-O1") == 0 || strcmp(a, "-O2") == 0) {
            o->opt_level = a[2] - '0';
        } else if (strcmp(a, "-O") == 0) {
            o->opt_level = 1;
        } else if (strcmp(a, "-g") == 0) {
            o->debug_info = true;
        } else if (strcmp(a, "--keep-c") == 0) {
            o->keep_c = true;
        } else if (strcmp(a, "--plain") == 0) {
            o->plain = true;
        } else if (option_is(a, "--emit")) {
            if ((v = option_value(cli, argc, argv, &i, "--emit")) == NULL) continue;
            if (strcmp(v, "tokens") == 0) o->emit = EMIT_TOKENS;
            else if (strcmp(v, "ast") == 0) o->emit = EMIT_AST;
            else if (strcmp(v, "lir") == 0) o->emit = EMIT_LIR;
            else if (strcmp(v, "c") == 0) o->emit = EMIT_C;
            else if (strcmp(v, "exe") == 0) o->emit = EMIT_EXE;
            else cli_error(cli, arena_printf(cli->arena, "unknown --emit kind `%s` (expected tokens, ast, lir or c)", v));
        } else if (option_is(a, "--cc")) {
            if ((v = option_value(cli, argc, argv, &i, "--cc")) == NULL) continue;
            o->cc = v;
        } else if (option_is(a, "--std")) {
            if ((v = option_value(cli, argc, argv, &i, "--std")) == NULL) continue;
            if (strcmp(v, "t1") == 0) o->std = STD_T1;
            else if (strcmp(v, "t2") == 0) o->std = STD_T2;
            else cli_error(cli, arena_printf(cli->arena, "unknown --std `%s` (expected t1 or t2)", v));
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
        } else if (strcmp(a, "-c") == 0 || strcmp(a, "--main") == 0) {
            /* Planned (§2 CLI) but not in this milestone: E0199, not "unknown". */
            vec_push(cli->arena, cli->unsupported, a);
        } else if (option_is(a, "--emit-header")) {
            if (option_value(cli, argc, argv, &i, "--emit-header") == NULL) continue;
            vec_push(cli->arena, cli->unsupported, "--emit-header");
        } else if ((a[1] == 'I' || a[1] == 'L' || a[1] == 'l' || a[1] == 'D')) {
            /* -I DIR / -IDIR, -L DIR, -l LIB, -D NAME=VAL: the value is consumed
             * so it is not mistaken for the input file. */
            const char *flag = arena_printf(cli->arena, "-%c", a[1]);
            if (a[2] == '\0') {
                if (i + 1 < argc) i++;
                else cli_error(cli, arena_printf(cli->arena, "`%s` needs a value", flag));
            }
            vec_push(cli->arena, cli->unsupported, flag);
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
    parse_args(&cli, argc, argv);
    opts.wflags = cli.wflags;
    opts.nwflags = vec_len(cli.wflags);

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
