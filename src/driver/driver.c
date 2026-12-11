/* driver.c - pipeline orchestration, temp dir, output paths, --keep-c, run (§2, §3.1). */
#if !defined(_POSIX_C_SOURCE) || _POSIX_C_SOURCE < 200809L
#  undef _POSIX_C_SOURCE
#  define _POSIX_C_SOURCE 200809L
#endif
#ifndef _DARWIN_C_SOURCE
#  define _DARWIN_C_SOURCE 1 /* mkdtemp on macOS */
#endif

#include "driver/driver.h"

#include <dirent.h>
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include "compiler.h"
#include "driver/cc.h"
#include "driver/rtcache.h"
#include "emit/emit.h"
#include "front/ast.h"
#include "front/lexer.h"
#include "front/parse.h"
#include "lir/lir.h"
#include "sema/sema.h"
#include "tools/declaim.h"
#include "util/path.h"
#include "util/vec.h"

/* ---- small file helpers ----------------------------------------------------------- */

static bool write_file(const char *path, const char *data, size_t len) {
    FILE *f = fopen(path, "wb");
    bool ok;
    if (!f) return false;
    ok = fwrite(data, 1, len, f) == len;
    ok = (fclose(f) == 0) && ok;
    return ok;
}

/* rm -rf for our own private temp dir; never follows symlinks. */
static void remove_tree(Compiler *c, const char *path) {
    struct stat st;
    DIR *d;
    struct dirent *ent;
    if (lstat(path, &st) != 0) return;
    if (!S_ISDIR(st.st_mode)) {
        unlink(path);
        return;
    }
    d = opendir(path);
    if (d) {
        while ((ent = readdir(d)) != NULL) {
            if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) continue;
            remove_tree(c, path_join(&c->scratch, path, ent->d_name));
        }
        closedir(d);
    }
    rmdir(path);
}

/* Do a and b name the same file (textually after normalisation, or same
 * device and inode)? */
static bool names_same_file(Compiler *c, const char *a, const char *b) {
    if (strcmp(path_normalize(&c->scratch, a), path_normalize(&c->scratch, b)) == 0) return true;
    return path_same_file(a, b);
}

/* ---- public helpers ---------------------------------------------------------------- */

const char *driver_temp_dir(Compiler *c) {
    const char *base = getenv("TMPDIR");
    char *tmpl;
    if (c->temp_dir) return c->temp_dir;
    if (!base || !*base) base = "/tmp";
    tmpl = path_join(&c->arena, base, "arnoldc-XXXXXX");
    if (!mkdtemp(tmpl)) {
        Diagnostic *d = diag_report(&c->diag, DIAG_E0634, span_none(),
                                    "cannot create a temporary directory in `%s`: %s", base, strerror(errno));
        diag_help(&c->diag, d, "set TMPDIR to a writable directory");
        return NULL;
    }
    c->temp_dir = tmpl;
    return c->temp_dir;
}

const char *driver_output_path(Compiler *c, const char *input, const char *explicit_out) {
    const char *out;
    if (explicit_out) {
        if (!*explicit_out) {
            Diagnostic *d = diag_report(&c->diag, DIAG_E0631, span_none(), "the output path is empty");
            diag_help(&c->diag, d, "pick an output name with `-o`");
            return NULL;
        }
        if (names_same_file(c, explicit_out, input)) {
            Diagnostic *d = diag_report(&c->diag, DIAG_E0632, span_none(),
                                        "output `%s` names the input file; refusing to overwrite the source",
                                        explicit_out);
            diag_help(&c->diag, d, "pick a different name with `-o`");
            return NULL;
        }
        return explicit_out;
    }
    if (path_has_extension(input, ".arnoldc")) {
        out = path_strip_extension(&c->arena, input);
        if (*path_basename(out) && !names_same_file(c, out, input)) return out;
    }
    out = arena_printf(&c->arena, "%s.out", input);
    if (names_same_file(c, out, input)) {
        Diagnostic *d = diag_report(&c->diag, DIAG_E0632, span_none(),
                                    "derived output `%s` names the input file; refusing to overwrite the source", out);
        diag_help(&c->diag, d, "pick an output name with `-o`");
        return NULL;
    }
    return out;
}

bool driver_compile_to_c(Compiler *c, const SourceFile *src, StrBuf *c_out) {
    AstModule *m = parse_module(c, src);
    LProgram *p;
    if (diag_has_errors(&c->diag)) return false;
    if (!sema_check(c, m) || diag_has_errors(&c->diag)) return false;
    p = lower_program(c, m);
    if (diag_has_errors(&c->diag)) return false;
    if (!emit_c_program(c, p, c_out)) return false;
    return !diag_has_errors(&c->diag);
}

/* ---- pipeline ------------------------------------------------------------------------ */

/* Write a --emit dump to -o or stdout. */
static bool write_dump(Compiler *c, const char *out_path, const StrBuf *sb) {
    if (!out_path) {
        bool ok = strbuf_write(sb, stdout);
        ok = (fflush(stdout) == 0) && ok;
        if (!ok) diag_report(&c->diag, DIAG_E0631, span_none(), "cannot write to standard output: %s", strerror(errno));
        return ok;
    }
    if (!write_file(out_path, sb->data ? sb->data : "", sb->len)) {
        diag_report(&c->diag, DIAG_E0631, span_none(), "cannot write `%s`: %s", out_path, strerror(errno));
        return false;
    }
    return true;
}

/* "dir/hello.arnoldc" -> "hello" (never empty). */
static const char *program_stem(Compiler *c, const char *input) {
    const char *base = path_basename(input);
    char *stem = path_has_extension(base, ".arnoldc") ? path_strip_extension(&c->arena, base)
                                                       : arena_strdup(&c->arena, base);
    if (!*stem || strcmp(stem, ".") == 0 || strcmp(stem, "..") == 0) return "prog";
    return stem;
}

/* <tmp>/out: where the program's own temp files (the .c, and the executable
 * for `run`) go. Kept apart from <tmp>/rt (runtime sources) and the runtime
 * object, so no input name can collide with them (rt.arnoldc, arnold_rt.o...). */
static const char *program_dir(Compiler *c, const char *tmp) {
    const char *dir = path_join(&c->arena, tmp, "out");
    if (!path_mkdir_p(&c->scratch, dir, true)) {
        diag_report(&c->diag, DIAG_E0634, span_none(), "cannot create `%s`: %s", dir, strerror(errno));
        return NULL;
    }
    return dir;
}

/* Can an executable be created at `out`? Checked before cc runs, so that a
 * bad -o is reported as E0631 against the user's path instead of surfacing
 * as a linker failure on the internal-compiler-error path. */
static bool check_output_path(Compiler *c, const char *out) {
    const char *dir = path_dirname(&c->scratch, out);
    const char *why = NULL;
    Diagnostic *d;
    if (path_is_dir(out)) {
        d = diag_report(&c->diag, DIAG_E0631, span_none(), "output `%s` is a directory", out);
        diag_help(&c->diag, d, "pick an output name with `-o`");
        return false;
    }
    if (!path_is_dir(dir)) why = path_exists(dir) ? "is not a directory" : "does not exist";
    else if (access(dir, W_OK | X_OK) != 0) why = "is not writable";
    if (!why) return true;
    d = diag_report(&c->diag, DIAG_E0631, span_none(), "cannot write `%s`: directory `%s` %s", out, dir, why);
    diag_help(&c->diag, d, "pick an output path in an existing, writable directory with `-o`");
    return false;
}

/* Build an executable at exe_path from C text; for --keep-c / ICE the .c
 * survives. *keep_temp is set when the temp dir must not be removed. */
static bool build_executable(Compiler *c, const char *input, const StrBuf *csrc, const char *exe_path,
                             const char *keep_c_path, bool *keep_temp) {
    CcInfo cc;
    const char *tmp, *rt, *c_path;
    if (!cc_probe(c, &cc)) return false;
    tmp = driver_temp_dir(c);
    if (!tmp) return false;
    rt = rtcache_runtime_object(c, &cc, tmp);
    if (!rt) return false;
    /* An environment warning promoted by -Werror (W0638): stop before cc, so
     * no artifact is left behind (or run) under a failing status. */
    if (diag_has_errors(&c->diag)) return false;
    if (keep_c_path) {
        c_path = keep_c_path;
    } else {
        const char *pdir = program_dir(c, tmp);
        if (!pdir) return false;
        c_path = path_join(&c->arena, pdir, arena_printf(&c->scratch, "%s.c", program_stem(c, input)));
    }
    if (!write_file(c_path, csrc->data ? csrc->data : "", csrc->len)) {
        diag_report(&c->diag, DIAG_E0631, span_none(), "cannot write `%s`: %s", c_path, strerror(errno));
        return false;
    }
    if (!cc_compile_and_link(c, &cc, c_path, rt, exe_path)) {
        if (!keep_c_path) *keep_temp = true; /* §7: the .c is always kept when cc fails */
        return false;
    }
    return true;
}

/* Where --keep-c puts the C file: <out>.c, never the input. NULL + E0632 if
 * it would name the input. */
static const char *keep_c_path_for(Compiler *c, const char *input, const char *out) {
    const char *p = arena_printf(&c->arena, "%s.c", out);
    if (names_same_file(c, p, input)) {
        diag_report(&c->diag, DIAG_E0632, span_none(),
                    "--keep-c would write `%s`, which is the input file; refusing to overwrite the source", p);
        return NULL;
    }
    return p;
}

static int run_program(Compiler *c, const char *exe) {
    const char **argv = NULL;
    struct sigaction ign, old_int, old_quit;
    ProcResult r;
    size_t i;
    /* By explicit path: `-o myprog` must run ./myprog, not a `myprog` from
     * $PATH (posix_spawnp only searches names without a '/'). */
    vec_push(&c->arena, argv, path_for_argv(&c->arena, exe));
    for (i = 0; i < c->opts.nrun_args; i++) vec_push(&c->arena, argv, c->opts.run_args[i]);
    vec_push(&c->arena, argv, (const char *)NULL);

    /* Warnings go out before the program's own output. */
    diag_flush(&c->diag, stderr);
    fflush(stdout);
    fflush(stderr);
    /* Like system(3): Ctrl-C is for the program; we survive to clean up. */
    memset(&ign, 0, sizeof ign);
    ign.sa_handler = SIG_IGN;
    sigemptyset(&ign.sa_mask);
    sigaction(SIGINT, &ign, &old_int);
    sigaction(SIGQUIT, &ign, &old_quit);
    proc_run(c, argv, false, false, &r);
    sigaction(SIGINT, &old_int, NULL);
    sigaction(SIGQUIT, &old_quit, NULL);
    if (!r.spawned) {
        diag_report(&c->diag, DIAG_E0636, span_none(), "cannot run `%s`: %s", exe, strerror(r.spawn_errno));
        return 1;
    }
    return proc_status(&r);
}

static int compile_file(Compiler *c, bool *keep_temp) {
    const Options *o = &c->opts;
    const char *input = o->input_path;
    const char *out = NULL;
    const char *dump_out = NULL;
    const SourceFile *src;
    AstModule *m;
    LProgram *p;
    StrBuf sb;
    int err = 0;

    if (!input) {
        Diagnostic *d = diag_report(&c->diag, DIAG_E0637, span_none(), "no input file");
        diag_help(&c->diag, d, "usage: arnoldc [build|run|check] FILE.arnoldc (see `arnoldc --help`)");
        return 1;
    }
    if (o->emit != EMIT_EXE) {
        /* `-o -` is standard output for a dump (the usual convention), never
         * a file named "-". */
        if (o->output_path && strcmp(o->output_path, "-") != 0 &&
            !(dump_out = driver_output_path(c, input, o->output_path)))
            return 1;
    } else if (o->command == CMD_BUILD) {
        out = driver_output_path(c, input, o->output_path);
        if (!out || !check_output_path(c, out)) return 1;
    }

    src = source_load(&c->sources, input, &err);
    if (!src) {
        diag_report(&c->diag, DIAG_E0630, span_none(), "cannot read `%s`: %s", input, strerror(err));
        return 1;
    }

    strbuf_init(&sb, &c->arena);
    if (o->emit == EMIT_TOKENS) {
        lex_dump_tokens(c, src, &sb);
        if (!write_dump(c, dump_out, &sb)) return 1;
        return diag_has_errors(&c->diag) ? 1 : 0;
    }
    m = parse_module(c, src);
    if (o->emit == EMIT_AST) {
        ast_dump(m, &sb);
        if (!write_dump(c, dump_out, &sb)) return 1;
        return diag_has_errors(&c->diag) ? 1 : 0;
    }
    if (diag_has_errors(&c->diag)) return 1;
    if (!sema_check(c, m) || diag_has_errors(&c->diag)) return 1;
    p = lower_program(c, m);
    if (o->emit == EMIT_LIR) {
        lir_dump(p, &sb);
        if (!write_dump(c, dump_out, &sb)) return 1;
        return diag_has_errors(&c->diag) ? 1 : 0;
    }
    if (diag_has_errors(&c->diag)) return 1;
    if (o->command == CMD_CHECK) return 0;
    if (!emit_c_program(c, p, &sb) || diag_has_errors(&c->diag)) return 1;
    if (o->emit == EMIT_C) return write_dump(c, dump_out, &sb) ? 0 : 1;

    if (o->command == CMD_BUILD) {
        const char *keep = NULL;
        if (o->keep_c && !(keep = keep_c_path_for(c, input, out))) return 1;
        return build_executable(c, input, &sb, out, keep, keep_temp) ? 0 : 1;
    }

    /* CMD_RUN: build into the temp dir (or -o), then run. */
    {
        const char *tmp = driver_temp_dir(c);
        const char *exe, *keep = NULL;
        if (!tmp) return 1;
        if (o->output_path) {
            if (!(exe = driver_output_path(c, input, o->output_path)) || !check_output_path(c, exe)) return 1;
        } else {
            const char *pdir = program_dir(c, tmp);
            if (!pdir) return 1;
            exe = path_join(&c->arena, pdir, program_stem(c, input));
        }
        if (o->keep_c) {
            const char *derived = o->output_path ? exe : driver_output_path(c, input, NULL);
            if (!derived || !(keep = keep_c_path_for(c, input, derived))) return 1;
        }
        if (!build_executable(c, input, &sb, exe, keep, keep_temp)) return 1;
        return run_program(c, exe);
    }
}

static int print_runtime(Compiler *c, bool *keep_temp) {
    CcInfo cc;
    const char *tmp, *rt;
    if (!cc_probe(c, &cc)) return 1;
    tmp = driver_temp_dir(c);
    if (!tmp) return 1;
    rt = rtcache_runtime_object(c, &cc, tmp);
    if (!rt) return 1;
    /* A runtime built in the temp dir (no cache) must outlive this process. */
    if (strncmp(rt, tmp, strlen(tmp)) == 0) *keep_temp = true;
    printf("%s\n", rt);
    return fflush(stdout) == 0 ? 0 : 1;
}

static int not_in_this_milestone(Compiler *c, const char *what) {
    diag_report(&c->diag, DIAG_E0199, span_none(), "`%s` is not supported yet in this milestone", what);
    return 1;
}

int driver_run(Compiler *c) {
    bool keep_temp = false;
    int status, sig;
    sigset_t stop, old_mask;
    if (diag_has_errors(&c->diag)) return 1; /* e.g. unknown -W flag */
    /* SIGINT/SIGTERM/SIGHUP stay blocked while we work and are polled with
     * sigpending (proc_run forwards them to cc or the program), so the temp
     * dir and a half-built cache object are removed before the signal is
     * delivered. No handler, no global flag. */
    sigemptyset(&stop);
    sigaddset(&stop, SIGINT);
    sigaddset(&stop, SIGTERM);
    sigaddset(&stop, SIGHUP);
    sigprocmask(SIG_BLOCK, &stop, &old_mask);
    switch (c->opts.command) {
    case CMD_BUILD:
    case CMD_RUN:
    case CMD_CHECK: status = compile_file(c, &keep_temp); break;
    case CMD_PRINT_RUNTIME: status = print_runtime(c, &keep_temp); break;
    case CMD_FMT: status = not_in_this_milestone(c, "fmt"); break;
    case CMD_EXPLAIN: status = not_in_this_milestone(c, "explain"); break;
    case CMD_DECLAIM: status = declaim_command(c); break;
    case CMD_LIST_KEYWORDS:
    case CMD_HELP:
    case CMD_VERSION:
    default: status = 0; break; /* handled by main.c */
    }
    sig = proc_pending_stop_signal();
    if (c->temp_dir && (!keep_temp || sig)) {
        remove_tree(c, c->temp_dir);
        c->temp_dir = NULL;
    }
    /* A program's own status is passed through; compile errors are 1. */
    if (status == 0 && diag_has_errors(&c->diag)) status = 1;
    if (sig) {
        /* Interrupted: the default action of the pending signal ends us on
         * unblocking, unless the caller had it blocked too. */
        fflush(stdout);
        status = 128 + sig;
    }
    sigprocmask(SIG_SETMASK, &old_mask, NULL);
    return status;
}
