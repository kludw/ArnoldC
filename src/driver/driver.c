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
#include <strings.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#include "compiler.h"
#include "driver/cc.h"
#include "driver/loader.h"
#include "driver/rtcache.h"
#include "emit/emit.h"
#include "front/ast.h"
#include "front/lexer.h"
#include "front/parse.h"
#include "lir/lir.h"
#include "sema/comptime.h"
#include "sema/sema.h"
#include "tools/declaim.h"
#include "tools/explain.h"
#include "tools/fmt.h"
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
    /* one file, no imports followed (the loader is driver_run's path) */
    AstModule *m = parse_module(c, src);
    AstProgram *prog;
    LProgram *p;
    (void)comptime_apply(c, m, compiler_build_config(c));
    if (diag_has_errors(&c->diag)) return false;
    prog = ast_program_single(&c->arena, m);
    m->canon_path = src->path;
    m->mangle_path = loader_natural_mangle_path(c, NULL, true, src->path);
    if (!sema_check_program(c, prog) || diag_has_errors(&c->diag)) return false;
    p = lower_program_ast(c, prog);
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

/* M6: no output may be a source file of the program. The root was checked
 * against before loading (driver_output_path & co.); since M6 every loaded
 * module is a source too (decision (b)), so every output path that exists
 * - -o (executable, object, dump), --emit-header, the --keep-c file - is
 * compared by identity (device and inode) with every file module (std
 * modules are embedded or under ARNOLDC_STD: never outputs). E0632 naming
 * the module, with a note at the import that loaded it. */
static bool outputs_spare_modules(Compiler *c, const AstProgram *prog, const char *const *outs, size_t nouts) {
    struct stat *ost;
    bool *have;
    size_t i, k, live = 0;
    bool ok = true;
    if (!prog) return true;
    ost = ARENA_NEW_ARRAY(&c->scratch, struct stat, nouts ? nouts : 1);
    have = ARENA_NEW_ARRAY(&c->scratch, bool, nouts ? nouts : 1);
    for (k = 0; k < nouts; k++) {
        have[k] = outs[k] && *outs[k] && strcmp(outs[k], "-") != 0 && stat(outs[k], &ost[k]) == 0;
        if (have[k]) live++;
    }
    if (!live) return true; /* an output that does not exist yet is no module */
    for (i = 0; i < vec_len(prog->modules); i++) {
        const AstModule *m = prog->modules[i];
        struct stat ms;
        if (m->is_std || m->is_root || !m->canon_path || stat(m->canon_path, &ms) != 0) continue;
        for (k = 0; k < nouts; k++) {
            Diagnostic *d;
            if (!have[k] || ost[k].st_dev != ms.st_dev || ost[k].st_ino != ms.st_ino) continue;
            d = diag_report(&c->diag, DIAG_E0632, span_none(),
                            "output `%s` is the source of module `%s`; refusing to overwrite the source", outs[k],
                            m->src && m->src->path ? m->src->path : m->canon_path);
            if (m->imported_from)
                diag_note(&c->diag, d, m->imported_from->import_.path_span, "the program imports it here");
            diag_help(&c->diag, d, "pick another output path");
            ok = false;
            have[k] = false; /* one error per output */
        }
    }
    return ok;
}

/* M6: the externs of a program for link-error translation (cc.h
 * CcExternSym): one entry per extern DECLARATION (duplicates included, so
 * E0610 can name them all), with its own @link libraries. */
static CcExternSym *program_externs(Compiler *c, const LProgram *p) {
    CcExternSym *v = NULL;
    size_t i;
    if (p->ast) {
        for (i = 0; i < vec_len(p->ast->externs); i++) {
            const Decl *d = p->ast->externs[i];
            CcExternSym e;
            e.name = d->ext.c_name ? d->ext.c_name
                                   : (d->kind == DECL_EXTERN_FUNC ? d->func.name.name : d->var.name.name);
            e.span = span_is_none(d->ext.kw_span) ? d->span : d->ext.kw_span;
            e.libs = (const char *const *)d->ffi.links;
            vec_push(&c->arena, v, e);
        }
        return v;
    }
    for (i = 0; i < vec_len(p->funcs); i++) {
        const LFunc *f = p->funcs[i];
        CcExternSym e;
        if (f->linkage != LLINK_EXTERN) continue;
        e.name = f->c_name;
        e.span = f->span;
        e.libs = (const char *const *)f->links;
        vec_push(&c->arena, v, e);
    }
    for (i = 0; i < vec_len(p->globals); i++) {
        const LGlobal *g = &p->globals[i];
        CcExternSym e;
        if (g->linkage != LLINK_EXTERN) continue;
        e.name = g->c_name;
        e.span = g->span;
        e.libs = NULL;
        vec_push(&c->arena, v, e);
    }
    return v;
}

/* M6: -l libraries of the command line, then the program's @link ones,
 * deduplicated, first-seen order (cc.h LinkPlan). */
static const char **plan_libs(Compiler *c, const LProgram *p) {
    const char **v = NULL;
    size_t i, k;
    for (i = 0; i < c->opts.nlink_libs + vec_len(p->link_libs); i++) {
        const char *lib = i < c->opts.nlink_libs ? c->opts.link_libs[i] : p->link_libs[i - c->opts.nlink_libs];
        bool seen = false;
        if (!lib || !*lib) continue;
        for (k = 0; k < vec_len(v); k++)
            if (strcmp(v[k], lib) == 0) seen = true;
        if (!seen) vec_push(&c->arena, v, lib);
    }
    return v;
}

/* Write the generated C (to keep_c_path, or into the temp dir). NULL after
 * an error. */
static const char *write_c_file(Compiler *c, const char *input, const StrBuf *csrc, const char *keep_c_path) {
    const char *c_path;
    if (keep_c_path) {
        c_path = keep_c_path;
    } else {
        const char *tmp = driver_temp_dir(c), *pdir;
        if (!tmp || !(pdir = program_dir(c, tmp))) return NULL;
        c_path = path_join(&c->arena, pdir, arena_printf(&c->scratch, "%s.c", program_stem(c, input)));
    }
    if (!write_file(c_path, csrc->data ? csrc->data : "", csrc->len)) {
        diag_report(&c->diag, DIAG_E0631, span_none(), "cannot write `%s`: %s", c_path, strerror(errno));
        return NULL;
    }
    return c_path;
}

/* Build an executable at exe_path from C text; for --keep-c / ICE the .c
 * survives. *keep_temp is set when the temp dir must not be removed. M6:
 * the C is compiled to an object first (a rejection is the E0699 ICE),
 * then linked with -L / -l / @link libraries and libarnold_rt.a (a link
 * failure is E0610 / E0611, the user's). */
static bool build_executable(Compiler *c, const char *input, const LProgram *p, const StrBuf *csrc,
                             const char *exe_path, const char *keep_c_path, bool user_exe, bool *keep_temp) {
    CcInfo cc;
    const char *tmp, *rt, *c_path, *obj, *pdir;
    LinkPlan plan;
    CcExternSym *ext;
    size_t i;
    bool apple_debug;
    if (!cc_probe(c, &cc)) return false;
    tmp = driver_temp_dir(c);
    if (!tmp) return false;
    rt = rtcache_runtime_archive(c, &cc, tmp);
    if (!rt) return false;
    /* An environment warning promoted by -Werror (W0638): stop before cc, so
     * no artifact is left behind (or run) under a failing status. */
    if (diag_has_errors(&c->diag)) return false;
    if (!(c_path = write_c_file(c, input, csrc, keep_c_path))) return false;
    if (!(pdir = program_dir(c, tmp))) return false;
    obj = path_join(&c->arena, pdir, arena_printf(&c->scratch, "%s.o", program_stem(c, input)));
    if (!cc_compile_object(c, &cc, c_path, obj)) {
        if (!keep_c_path) *keep_temp = true; /* §7: the .c is always kept when cc fails */
        return false;
    }
    memset(&plan, 0, sizeof plan);
    vec_push(&c->arena, plan.inputs, obj);
    for (i = 0; i < c->opts.nlib_dirs; i++) vec_push(&c->arena, plan.lib_dirs, c->opts.lib_dirs[i]);
    plan.libs = plan_libs(c, p);
    plan.runtime = rt;
    plan.need_libm = true;
    /* -g on Apple: the executable's debug map points into the temp dir
     * (relative to it, timestamps 0: deterministic), and the DWARF is
     * collected into OUT.dSYM below while the object still exists */
    apple_debug = c->opts.debug_info && cc_targets_apple(&cc);
    plan.oso_prefix = apple_debug ? tmp : NULL;
    ext = program_externs(c, p);
    if (!cc_link(c, &cc, &plan, exe_path, ext, vec_len(ext))) return false;
    if (apple_debug && user_exe) {
        const char *dsym = arena_printf(&c->arena, "%s.dSYM", exe_path);
        bool missing = false;
        const char *why = cc_make_dsym(c, &cc, exe_path, dsym, tmp, &missing);
        if (why) {
            Diagnostic *d = diag_report(&c->diag, DIAG_W0628, span_none(),
                                        "no debug symbols for `%s`: %s", exe_path, why);
            diag_note(&c->diag, d, span_none(),
                      "on macOS the debug info of an executable lives in `%s`, which dsymutil writes from the "
                      "program's temporary object", dsym);
            if (missing)
                diag_help(&c->diag, d, "install the command line tools (`xcode-select --install`), which provide "
                                       "dsymutil");
            else
                diag_help(&c->diag, d, "dsymutil was found but failed: repair or replace it (arnoldc uses the one "
                                       "next to the C compiler, else the one in PATH), or build without `-g`; "
                                       "`-Wno-debug-symbols` silences this");
            if (diag_has_errors(&c->diag)) { /* -Werror: no artifact under a failing status */
                unlink(exe_path);
                return false;
            }
        }
    }
    return true;
}

/* M6 -c: compile the generated C to an object at obj_path (no link). */
static bool build_object(Compiler *c, const char *input, const StrBuf *csrc, const char *obj_path,
                         const char *keep_c_path, bool *keep_temp) {
    CcInfo cc;
    const char *c_path;
    if (!cc_probe(c, &cc)) return false;
    if (!(c_path = write_c_file(c, input, csrc, keep_c_path))) return false;
    if (!cc_compile_object(c, &cc, c_path, obj_path)) {
        if (!keep_c_path) *keep_temp = true;
        return false;
    }
    return true;
}

/* M6 -c: the default object path, the input's stem + ".o" next to it
 * ("<input>.o" for an input without .arnoldc); never the input itself. */
static const char *object_output_path(Compiler *c, const char *input, const char *explicit_out) {
    const char *out;
    if (explicit_out) return driver_output_path(c, input, explicit_out);
    out = path_has_extension(input, ".arnoldc") ? arena_printf(&c->arena, "%s.o", path_strip_extension(&c->arena, input))
                                                : arena_printf(&c->arena, "%s.o", input);
    if (names_same_file(c, out, input)) {
        Diagnostic *d = diag_report(&c->diag, DIAG_E0632, span_none(),
                                    "derived output `%s` names the input file; refusing to overwrite the source", out);
        diag_help(&c->diag, d, "pick an output name with `-o`");
        return NULL;
    }
    return out;
}

/* M6 --emit-header=FILE. */
static bool write_header(Compiler *c, const LProgram *p) {
    StrBuf hb;
    const char *path = c->opts.emit_header_path;
    if (!path) return true;
    if (!*path) {
        diag_report(&c->diag, DIAG_E0631, span_none(), "the --emit-header path is empty");
        return false;
    }
    if (c->opts.input_path && names_same_file(c, path, c->opts.input_path)) {
        diag_report(&c->diag, DIAG_E0632, span_none(),
                    "--emit-header `%s` names the input file; refusing to overwrite the source", path);
        return false;
    }
    strbuf_init(&hb, &c->arena);
    if (!emit_header(c, p, path, &hb) || diag_has_errors(&c->diag)) return false;
    if (!write_file(path, hb.data ? hb.data : "", hb.len)) {
        diag_report(&c->diag, DIAG_E0631, span_none(), "cannot write `%s`: %s", path, strerror(errno));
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

/* OUT.dSYM: what -g writes next to an executable on macOS (cc.h
 * cc_make_dsym; the host is the target in M6), NULL elsewhere or without
 * -g / an executable. */
static const char *dsym_path(Compiler *c, const char *exe) {
#if defined(__APPLE__)
    if (exe && c->opts.debug_info && !c->opts.compile_only && c->opts.emit == EMIT_EXE)
        return arena_printf(&c->arena, "%s.dSYM", exe);
#else
    (void)c;
    (void)exe;
#endif
    return NULL;
}

/* What identifies the file an output path will be: the realpath of an
 * existing file (symlinks and `..` resolved), else the realpath of its
 * directory plus the name (a dangling symlink: of its target), else the
 * lexically normalised absolute path. */
static const char *output_identity(Compiler *c, const char *p) {
    const char *r = path_realpath(&c->scratch, p);
    const char *base;
    struct stat st;
    int hops;
    if (r) return r;
    /* a dangling symlink: writing it creates its target */
    for (hops = 0; hops < 40 && lstat(p, &st) == 0 && S_ISLNK(st.st_mode); hops++) {
        char buf[4096];
        ssize_t n = readlink(p, buf, sizeof buf - 1);
        if (n <= 0) break;
        buf[n] = '\0';
        p = buf[0] == '/' ? arena_strdup(&c->scratch, buf) : path_join(&c->scratch, path_dirname(&c->scratch, p), buf);
    }
    base = path_basename(p);
    if (*base && strcmp(base, ".") != 0 && strcmp(base, "..") != 0) {
        const char *d = path_realpath(&c->scratch, path_dirname(&c->scratch, p));
        if (d) return path_join(&c->scratch, d, base);
    }
    if (p[0] != '/') {
        const char *cwd = path_realpath(&c->scratch, ".");
        if (cwd) return path_normalize(&c->scratch, path_join(&c->scratch, cwd, p));
    }
    return path_normalize(&c->scratch, p);
}

/* Do two output identities (output_identity: an existing directory's
 * realpath plus a name) name one file that does not exist yet on a volume
 * that ignores case (macOS APFS / HFS+ by default: `-o out.o
 * --emit-header=OUT.O`)? Same directory (by identity), names equal but for
 * ASCII case, and pathconf says the directory is case-insensitive. Only
 * where _PC_CASE_SENSITIVE exists (Darwin); elsewhere names are compared
 * exactly (an existing file is caught by device + inode anyway). */
static bool same_name_ignoring_case(Compiler *c, const char *a, const char *b) {
#if defined(_PC_CASE_SENSITIVE)
    const char *da = path_dirname(&c->scratch, a), *db = path_dirname(&c->scratch, b);
    if (strcasecmp(path_basename(a), path_basename(b)) != 0) return false;
    if (strcmp(da, db) != 0 && !path_same_file(da, db)) return false;
    return pathconf(da, _PC_CASE_SENSITIVE) == 0;
#else
    (void)c;
    (void)a;
    (void)b;
    return false;
#endif
}

/* M6: no two outputs of one run may name the same file (E0637: -o x.h
 * --emit-header=x.h, -o p --keep-c --emit-header=p.c, ...), compared by
 * identity (output_identity, device + inode when both exist, and names
 * that differ only in case on a case-insensitive volume); the
 * .dSYM of -g on macOS must not name the input either (E0632). */
static bool outputs_distinct(Compiler *c, const char *input, const char *dump_out, const char *out,
                             const char *keep) {
    const Options *o = &c->opts;
    const char *path[5], *what[5], *id[5];
    size_t n = 0, i, k;
    const char *dsym = dsym_path(c, out);
    bool ok = true;
    if (dump_out) {
        path[n] = dump_out;
        what[n++] = arena_printf(&c->scratch, "the --emit=%s output (-o)",
                                 o->emit == EMIT_TOKENS ? "tokens" : o->emit == EMIT_AST ? "ast"
                                                                   : o->emit == EMIT_LIR ? "lir" : "c");
    }
    if (out) {
        path[n] = out;
        what[n++] = o->compile_only ? (o->output_path ? "the object (-o)" : "the object (default name)")
                                    : (o->output_path ? "the executable (-o)" : "the executable (default name)");
    }
    if (o->emit_header_path) {
        path[n] = o->emit_header_path;
        what[n++] = "the header (--emit-header)";
    }
    if (keep) {
        path[n] = keep;
        what[n++] = "the generated C (--keep-c)";
    }
    if (dsym) {
        if (names_same_file(c, dsym, input)) {
            Diagnostic *d = diag_report(&c->diag, DIAG_E0632, span_none(),
                                        "-g would write the debug symbols `%s`, which is the input file; refusing "
                                        "to overwrite the source", dsym);
            diag_help(&c->diag, d, "pick a different name with `-o`");
            return false;
        }
        path[n] = dsym;
        what[n++] = "the debug symbols (-g)";
    }
    for (i = 0; i < n; i++) id[i] = output_identity(c, path[i]);
    for (i = 0; i < n; i++)
        for (k = i + 1; k < n; k++) {
            Diagnostic *d;
            if (strcmp(id[i], id[k]) != 0 && !path_same_file(path[i], path[k]) &&
                !same_name_ignoring_case(c, id[i], id[k]))
                continue;
            d = diag_report(&c->diag, DIAG_E0637, span_none(), "%s `%s` and %s `%s` are the same file", what[i],
                            path[i], what[k], path[k]);
            diag_note(&c->diag, d, span_none(), "one would overwrite the other");
            diag_help(&c->diag, d, "give each output its own path");
            ok = false;
        }
    return ok;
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

/* M8 test hook (docs/DEBUGGING.md "Test hooks"; tests/cli/e0699_ice.sh):
 * with ARNOLDC_INTERNAL_TEST=ice in the environment the compiler reports an
 * internal compiler error right after lowering, exactly as a broken sema
 * guarantee would (E0699, exit status 1, no C and no executable), so the ICE
 * path can be tested without a compiler bug. Compiled into every build; it
 * costs one getenv per compilation. Any other value is ignored. */
static void internal_test_hook(Compiler *c) {
    const char *h = getenv("ARNOLDC_INTERNAL_TEST");
    Diagnostic *d;
    if (!h || strcmp(h, "ice") != 0) return;
    d = diag_report(&c->diag, DIAG_E0699, span_none(),
                    "I'M A CYBORG, NOT PERFECT: internal compiler error: lowering: injected by the test hook "
                    "ARNOLDC_INTERNAL_TEST=ice");
    diag_note(&c->diag, d, span_none(), "unset ARNOLDC_INTERNAL_TEST to compile normally");
    diag_help(&c->diag, d, "this is a bug in arnoldc, not in your program; please report it with the source file");
}

/* ---- M9 (decision (g)): the phase timer, ARNOLDC_TIME_PHASES=1 ---------------------
 * (docs/DEBUGGING.md "Phase timer"). Wall-clock milliseconds per phase of
 * one compilation, printed to stderr when it ends (whatever the outcome;
 * under `arnoldc run`, before the program starts, so the run is not timed):
 * load (lexing, parsing, imports and compile-time ifs of every module:
 * the lexer runs on demand inside the parser), sema, lir (lowering), emit
 * (C emission, and the --emit-header header), and for a build cc (the C
 * compiler, the link and the runtime cache). Lexing alone is measured by a
 * SEPARATE lex-only pass over the loaded sources after the compilation (a
 * scratch Compiler, so its diagnostics are not reported twice); `parse` is
 * load minus that. Also: lines, tokens, bytes of C and the peak resident
 * set size. Costs one getenv when off. */
typedef enum Phase { PH_LOAD, PH_SEMA, PH_LIR, PH_EMIT, PH_CC, PH_COUNT } Phase;

typedef struct PhaseTimer {
    bool on;
    double start, mark;
    double ms[PH_COUNT];
    bool ran[PH_COUNT];
    const AstProgram *prog; /* for the lex pass and the line count */
    size_t c_bytes;         /* bytes of C emitted (0: none) */
    bool reported;          /* `arnoldc run`: reported before the program ran */
} PhaseTimer;

static double now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1e3 + (double)ts.tv_nsec / 1e6;
}

static void phase_end(PhaseTimer *pt, Phase ph) {
    double t;
    if (!pt->on) return;
    t = now_ms();
    pt->ms[ph] += t - pt->mark;
    pt->ran[ph] = true;
    pt->mark = t;
}

/* Peak resident set size in bytes (ru_maxrss: bytes on macOS, KiB on
 * Linux and the BSDs); 0 when unknown. */
static double peak_rss_bytes(void) {
    struct rusage ru;
    if (getrusage(RUSAGE_SELF, &ru) != 0) return 0;
#if defined(__APPLE__)
    return (double)ru.ru_maxrss;
#else
    return (double)ru.ru_maxrss * 1024.0;
#endif
}

/* The lex-only pass: every loaded module's source through a fresh lexer of
 * a scratch Compiler; returns the milliseconds, *ntok the tokens. */
static double lex_pass_ms(const Compiler *c, const AstProgram *prog, size_t *ntok, size_t *nlines) {
    Compiler scratch;
    double t0, total = 0;
    size_t i, j;
    *ntok = 0;
    *nlines = 0;
    compiler_init(&scratch, &c->opts);
    for (i = 0; i < vec_len(prog->modules); i++) {
        const SourceFile *orig = prog->modules[i] ? prog->modules[i]->src : NULL;
        const SourceFile *src;
        Lexer lx;
        if (!orig) continue;
        for (j = 0; j < orig->len; j++)
            if (orig->text[j] == '\n') (*nlines)++;
        if (orig->len && orig->text[orig->len - 1] != '\n') (*nlines)++;
        src = source_add(&scratch.sources, orig->path, orig->text, orig->len);
        lexer_init(&lx, &scratch, src);
        t0 = now_ms();
        for (;;) {
            Token t = lexer_next(&lx);
            (*ntok)++;
            if (t.kind == TK_EOF) break;
        }
        total += now_ms() - t0;
    }
    compiler_free(&scratch);
    return total;
}

static void phase_report(const Compiler *c, PhaseTimer *pt) {
    static const char *const names[PH_COUNT] = {"load", "sema", "lir", "emit", "cc"};
    double total = now_ms() - pt->start, lex = 0;
    size_t ntok = 0, nlines = 0, nmod = pt->prog ? vec_len(pt->prog->modules) : 0;
    int k;
    if (pt->prog) lex = lex_pass_ms(c, pt->prog, &ntok, &nlines);
    fprintf(stderr, "arnoldc: phase times (ARNOLDC_TIME_PHASES; wall clock, ms):\n");
    if (pt->prog)
        fprintf(stderr, "  lex     %9.1f  (a separate lex-only pass: %zu modules, %zu lines, %zu tokens)\n", lex, nmod,
                nlines, ntok);
    for (k = 0; k < PH_COUNT; k++) {
        if (!pt->ran[k]) continue;
        if (k == PH_LOAD) {
            fprintf(stderr, "  parse   %9.1f  (load %.1f minus lex: parsing, imports, compile-time ifs)\n",
                    pt->ms[k] > lex ? pt->ms[k] - lex : 0.0, pt->ms[k]);
            continue;
        }
        fprintf(stderr, "  %-7s %9.1f", names[k], pt->ms[k]);
        if (k == PH_EMIT && pt->c_bytes) fprintf(stderr, "  (%.1f MB of C)", (double)pt->c_bytes / 1e6);
        fputc('\n', stderr);
    }
    fprintf(stderr, "  total   %9.1f  (the compilation, without the lex-only pass)\n", total);
    fprintf(stderr, "  peak RSS %8.1f MB  (arena: %.1f MB handed out)\n", peak_rss_bytes() / 1e6,
            (double)c->arena.total_allocated / 1e6);
}

static int compile_phases(Compiler *c, bool *keep_temp, PhaseTimer *pt);

static int compile_file(Compiler *c, bool *keep_temp) {
    PhaseTimer pt;
    const char *env = getenv("ARNOLDC_TIME_PHASES");
    int status;
    memset(&pt, 0, sizeof pt);
    pt.on = env && *env && strcmp(env, "0") != 0;
    if (pt.on) pt.start = pt.mark = now_ms();
    status = compile_phases(c, keep_temp, &pt);
    if (pt.on && !pt.reported) phase_report(c, &pt);
    return status;
}

static int compile_phases(Compiler *c, bool *keep_temp, PhaseTimer *pt) {
    const Options *o = &c->opts;
    const char *input = o->input_path;
    const char *out = NULL;
    const char *dump_out = NULL;
    const SourceFile *src;
    AstProgram *prog;
    LProgram *p;
    StrBuf sb;
    int err = 0;
    /* M6: --emit-header alone (a build without -o, -c or --emit; main.c
     * sets Options.header_only) writes only the header */
    bool header_only = o->header_only;
    const char *keep = NULL;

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
    } else if (o->command == CMD_BUILD && o->compile_only) {
        out = object_output_path(c, input, o->output_path); /* M6 -c */
        if (!out || !check_output_path(c, out)) return 1;
    } else if (o->command == CMD_BUILD && !header_only) {
        out = driver_output_path(c, input, o->output_path);
        if (!out || !check_output_path(c, out)) return 1;
    } else if (o->command == CMD_RUN && o->output_path) {
        if (!(out = driver_output_path(c, input, o->output_path)) || !check_output_path(c, out)) return 1;
    }
    if (o->keep_c && o->emit == EMIT_EXE && (o->command == CMD_BUILD || o->command == CMD_RUN) && !header_only) {
        /* `run` without -o keeps the C next to the derived name */
        const char *derived = out ? out : driver_output_path(c, input, NULL);
        if (!derived || !(keep = keep_c_path_for(c, input, derived))) return 1;
    }
    if (!outputs_distinct(c, input, dump_out, out, keep)) return 1;

    strbuf_init(&sb, &c->arena);
    if (o->emit == EMIT_TOKENS || o->emit == EMIT_AST) {
        /* the ROOT file only, imports are not loaded (driver/loader.h) */
        src = source_load(&c->sources, input, &err);
        if (!src) {
            diag_report(&c->diag, DIAG_E0630, span_none(), "cannot read `%s`: %s", input, strerror(err));
            return 1;
        }
        if (o->emit == EMIT_TOKENS) lex_dump_tokens(c, src, &sb);
        else ast_dump_ex(parse_module(c, src), &sb, o->ast_no_spans ? AST_DUMP_NO_SPANS : 0u);
        if (!write_dump(c, dump_out, &sb)) return 1;
        return diag_has_errors(&c->diag) ? 1 : 0;
    }
    /* M6: the whole program (loader: parse + comptime per module, imports
     * followed), then sema, lowering and emission of one TU */
    if (pt->on) pt->mark = now_ms(); /* the output checks above are not a phase */
    prog = loader_load_program(c, input);
    phase_end(pt, PH_LOAD);
    pt->prog = prog;
    if (!prog || diag_has_errors(&c->diag)) return 1;
    {
        /* M6: the outputs, against every imported module's source */
        const char *outs[5];
        size_t n = 0;
        outs[n++] = dump_out;
        outs[n++] = out;
        outs[n++] = o->emit_header_path;
        outs[n++] = keep;
        outs[n++] = dsym_path(c, out);
        if (!outputs_spare_modules(c, prog, outs, n)) return 1;
    }
    if (pt->on) pt->mark = now_ms();
    if (!sema_check_program(c, prog) || diag_has_errors(&c->diag)) {
        phase_end(pt, PH_SEMA);
        return 1;
    }
    phase_end(pt, PH_SEMA);
    p = lower_program_ast(c, prog);
    phase_end(pt, PH_LIR);
    internal_test_hook(c);
    if (o->emit == EMIT_LIR) {
        lir_dump(p, &sb);
        if (!write_dump(c, dump_out, &sb)) return 1;
        return diag_has_errors(&c->diag) ? 1 : 0;
    }
    if (diag_has_errors(&c->diag)) return 1;
    if (o->command == CMD_CHECK) return 0;
    if (pt->on) pt->mark = now_ms();
    if (!emit_c_program(c, p, &sb) || diag_has_errors(&c->diag)) return 1;
    if (!write_header(c, p)) return 1;
    phase_end(pt, PH_EMIT);
    pt->c_bytes = sb.len;
    if (o->emit == EMIT_C) return write_dump(c, dump_out, &sb) ? 0 : 1;
    if (header_only) return 0;

    if (o->command == CMD_BUILD) {
        bool ok;
        if (o->compile_only) ok = build_object(c, input, &sb, out, keep, keep_temp);
        else ok = build_executable(c, input, p, &sb, out, keep, true, keep_temp);
        phase_end(pt, PH_CC);
        return ok ? 0 : 1;
    }

    /* CMD_RUN: build into the temp dir (or -o), then run. */
    {
        const char *tmp = driver_temp_dir(c);
        const char *exe = out;
        if (!tmp) return 1;
        if (!exe) {
            const char *pdir = program_dir(c, tmp);
            if (!pdir) return 1;
            exe = path_join(&c->arena, pdir, program_stem(c, input));
        }
        if (!build_executable(c, input, p, &sb, exe, keep, out != NULL, keep_temp)) return 1;
        phase_end(pt, PH_CC);
        /* M9 review: the report (and its total) is the compilation's, so it
         * goes out before the program runs, not after (tests/cli
         * phase_timer_run.sh) */
        if (pt->on) {
            phase_report(c, pt);
            pt->reported = true;
        }
        return run_program(c, exe);
    }
}

static int print_runtime(Compiler *c, bool *keep_temp) {
    CcInfo cc;
    const char *tmp, *rt;
    if (!cc_probe(c, &cc)) return 1;
    tmp = driver_temp_dir(c);
    if (!tmp) return 1;
    rt = rtcache_runtime_archive(c, &cc, tmp); /* M6: libarnold_rt.a */
    if (!rt) return 1;
    /* A runtime built in the temp dir (no cache) must outlive this process. */
    if (strncmp(rt, tmp, strlen(tmp)) == 0) *keep_temp = true;
    printf("%s\n", rt);
    return fflush(stdout) == 0 ? 0 : 1;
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
    case CMD_FMT: status = fmt_main(c); break;         /* M8: src/tools/fmt.h */
    case CMD_EXPLAIN: status = explain_main(c); break; /* M8: src/tools/explain.h */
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
