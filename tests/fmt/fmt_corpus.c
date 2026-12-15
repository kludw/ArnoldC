/* fmt_corpus.c - the corpus invariants of `arnoldc fmt` (make test-fmt;
 * M8 decisions (b), (c), (m)). Owner: P1. A host tool linked with the
 * compiler library (it drives fmt_source in process, like the fuzzers).
 *
 *   fmt_corpus [--clean] [--arnold] [-v] PATH...
 *
 * Every *.arnoldc file below the PATHs (directories are walked, files are
 * taken as given) is checked in each dialect it parses in WITHOUT errors
 * (as a module: an empty file counts), default (t2) and --std=t1:
 *
 *   idempotent      fmt(fmt(x)) == fmt(x), in that dialect;
 *   AST-equivalent  the no-spans AST dump of fmt(x) equals x's, in that
 *                   dialect AND in the other one when x parses there too
 *                   (so a t1-valid file never becomes t1-invalid);
 *   --arnold        (with --arnold, default dialect) fmt --arnold of x:
 *                   AST-equivalent (the source text a TRUST ME quotes
 *                   included), idempotent under fmt --arnold, a fixed
 *                   point of plain fmt too, and no W0413 (-Wsymbols) left
 *                   outside TRUST ME conditions (--arnold keeps their
 *                   symbols: the failure message quotes them) but for
 *                   symbols kept to avoid a merge (the tool reports any);
 *   --clean         x is already canonical: fmt(x) == x (lib/std, examples).
 *
 * Files that do not parse in either dialect (the corpus's syntax-error
 * tests) are counted and skipped. Prints one line per failure and a
 * summary; exit status 1 on any failure.
 */
#if !defined(_POSIX_C_SOURCE) || _POSIX_C_SOURCE < 200809L
#undef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "compiler.h"
#include "front/ast.h"
#include "front/parse.h"
#include "tools/fmt.h"
#include "front/fmt_trace.h"
#include "tools/fmt_internal.h"
#include "driver/loader.h"
#include "sema/sema.h"
#include "util/vec.h"

static unsigned n_files, n_skipped, n_fail, n_checks;
static int verbose;

static void quiet_init(Compiler *c, LangStd std, bool wsymbols) {
    Options o;
    static const char *ws[] = {"symbols"};
    options_init(&o);
    o.plain = true;
    o.color = COLOR_NEVER;
    o.std = std;
    o.error_limit = 0;
    if (wsymbols) {
        o.wflags = ws;
        o.nwflags = 1;
    }
    compiler_init(c, &o);
}

/* Does `text` parse as a module without errors in `std`? */
static bool parses(const char *text, size_t len, LangStd std) {
    Compiler c;
    const SourceFile *s;
    bool ok;
    quiet_init(&c, std, false);
    s = source_add(&c.sources, "x.arnoldc", text, len);
    (void)parse_imported_module(&c, s);
    ok = !diag_has_errors(&c.diag);
    compiler_free(&c);
    return ok;
}

/* AST dump (no spans), malloc'd; NULL on parse errors. */
static char *ast_ex(const char *text, size_t len, LangStd std, unsigned flags) {
    Compiler c;
    const SourceFile *s;
    AstModule *m;
    StrBuf sb;
    char *r = NULL;
    quiet_init(&c, std, false);
    s = source_add(&c.sources, "x.arnoldc", text, len);
    m = parse_imported_module(&c, s);
    if (!diag_has_errors(&c.diag)) {
        strbuf_init(&sb, &c.arena);
        ast_dump_ex(m, &sb, flags);
        r = malloc(sb.len + 1);
        memcpy(r, strbuf_cstr(&sb), sb.len + 1);
    }
    compiler_free(&c);
    return r;
}

static char *ast(const char *text, size_t len, LangStd std) { return ast_ex(text, len, std, AST_DUMP_NO_SPANS); }

/* fmt of text in std with modes; malloc'd, *olen set; NULL on failure
 * (the diagnostics are printed when `report`). */
static char *fmt(const char *path, const char *text, size_t len, LangStd std, unsigned modes, size_t *olen,
                 bool report) {
    Compiler c;
    const SourceFile *s;
    StrBuf sb;
    char *r = NULL;
    quiet_init(&c, std, false);
    s = source_add(&c.sources, path, text, len);
    strbuf_init(&sb, &c.arena);
    if (fmt_source(&c, s, modes, &sb)) {
        r = malloc(sb.len + 1);
        memcpy(r, sb.data ? sb.data : "", sb.len);
        r[sb.len] = '\0';
        *olen = sb.len;
    } else if (report) {
        diag_flush(&c.diag, stdout);
    }
    compiler_free(&c);
    return r;
}

/* W0413 count when `text` is parsed with -Wsymbols, leaving out the
 * symbols of TRUST ME conditions (the verbatim ranges of the fmt trace),
 * which --arnold keeps on purpose. */
static unsigned symbol_warnings(const char *text, size_t len) {
    Compiler c;
    const SourceFile *s;
    FmtTrace tr;
    size_t i, k;
    unsigned n = 0;
    quiet_init(&c, STD_T2, true);
    s = source_add(&c.sources, "x.arnoldc", text, len);
    memset(&tr, 0, sizeof tr);
    (void)parse_module_traced(&c, s, &tr);
    for (i = 0; i < vec_len(c.diag.diags); i++) {
        const Diagnostic *d = c.diag.diags[i];
        bool kept = false;
        if (d->code != DIAG_W0413) continue;
        for (k = 0; k < vec_len(tr.verbatim); k++)
            if (d->span.lo >= tr.verbatim[k].lo && d->span.hi <= tr.verbatim[k].hi) kept = true;
        if (!kept) n++;
    }
    compiler_free(&c);
    return n;
}

static void fail(const char *path, const char *what) {
    printf("FAIL %s: %s\n", path, what);
    n_fail++;
}

static const char *std_name(LangStd s) { return s == STD_T1 ? "t1" : "default"; }

static bool same(const char *a, size_t al, const char *b, size_t bl) { return al == bl && memcmp(a, b, al) == 0; }

static void check_text(const char *path, const char *text, size_t len, bool clean, bool arnold) {
    LangStd stds[2] = {STD_T2, STD_T1};
    bool ok[2];
    int d, e;
    char msg[256];
    ok[0] = parses(text, len, STD_T2);
    ok[1] = parses(text, len, STD_T1);
    n_files++;
    if (!ok[0] && !ok[1]) {
        n_skipped++;
        if (clean) fail(path, "does not parse");
        return;
    }
    for (d = 0; d < 2; d++) {
        size_t l1, l2;
        char *o1, *o2;
        if (!ok[d]) continue;
        n_checks++;
        o1 = fmt(path, text, len, stds[d], 0, &l1, true);
        if (!o1) {
            snprintf(msg, sizeof msg, "fmt failed (%s dialect)", std_name(stds[d]));
            fail(path, msg);
            continue;
        }
        if (clean && d == 0 && !same(o1, l1, text, len)) fail(path, "not fmt-clean (run arnoldc fmt on it)");
        o2 = fmt(path, o1, l1, stds[d], 0, &l2, true);
        if (!o2 || !same(o1, l1, o2, l2)) {
            snprintf(msg, sizeof msg, "fmt is not idempotent (%s dialect)", std_name(stds[d]));
            fail(path, msg);
            if (verbose && o2) printf("---- fmt(x)\n%s---- fmt(fmt(x))\n%s----\n", o1, o2);
        }
        for (e = 0; e < 2; e++) {
            char *a1, *a2;
            if (!ok[e]) continue;
            a1 = ast(text, len, stds[e]);
            a2 = ast(o1, l1, stds[e]);
            if (!a1 || !a2 || strcmp(a1, a2) != 0) {
                snprintf(msg, sizeof msg, "fmt (%s dialect) changes the %s-dialect AST", std_name(stds[d]),
                         std_name(stds[e]));
                fail(path, msg);
            }
            free(a1);
            free(a2);
        }
        free(o1);
        free(o2);
    }
    if (arnold && ok[0]) {
        size_t l1, l2, l3;
        char *o1, *o2, *o3, *a1, *a2;
        unsigned nw;
        n_checks++;
        o1 = fmt(path, text, len, STD_T2, FMT_ARNOLD, &l1, true);
        if (!o1) {
            fail(path, "fmt --arnold failed");
            return;
        }
        a1 = ast_ex(text, len, STD_T2, AST_DUMP_NO_SPANS);
        a2 = ast_ex(o1, l1, STD_T2, AST_DUMP_NO_SPANS);
        if (!a1 || !a2 || strcmp(a1, a2) != 0) fail(path, "fmt --arnold changes the AST");
        free(a1);
        free(a2);
        o2 = fmt(path, o1, l1, STD_T2, FMT_ARNOLD, &l2, true);
        if (!o2 || !same(o1, l1, o2, l2)) fail(path, "fmt --arnold is not idempotent");
        o3 = fmt(path, o1, l1, STD_T2, 0, &l3, true);
        if (!o3 || !same(o1, l1, o3, l3)) fail(path, "fmt --arnold output is not a fixed point of plain fmt");
        nw = symbol_warnings(o1, l1);
        if (nw) {
            snprintf(msg, sizeof msg, "%u symbol operator(s) left after fmt --arnold (W0413)", nw);
            fail(path, msg);
        }
        free(o1);
        free(o2);
        free(o3);
    }
}

/* --migrated: x is the output of fmt --migrate. Migrating it again changes
 * nothing, it is canonical, and the whole program (imports followed) has no
 * error and none of the legacy warnings W0001 W0002 W0005 W0407 W0502 -
 * except W0001 in a legacy call --migrate had to keep because a value of
 * the callee's name is in scope (`f(...)` would not call the method): its
 * re-split words have no other spelling inside an atom list (its 16-bit
 * literals do: --migrate writes them in hexadecimal, so W0005 is never
 * exempt; review fix). */
static bool migrated_mode;

/* Is offset `lo` on a `DO IT NOW name atoms` line (a legacy call: no `(`)? */
static bool in_legacy_call(const SourceFile *s, uint32_t lo) {
    uint32_t a = lo, e = lo;
    const char *t = s->text;
    while (a > 0 && t[a - 1] != '\n') a--;
    while (e < s->len && t[e] != '\n') e++;
    while (a < e && (t[a] == ' ' || t[a] == '\t')) a++;
    return e - a > 10 && strncmp(t + a, "DO IT NOW ", 10) == 0 && memchr(t + a, '(', e - a) == NULL;
}

static void check_migrated(const char *path, const char *text, size_t len) {
    Compiler c;
    Options o;
    const SourceFile *s;
    AstProgram *prog;
    size_t i, l1;
    char *o1;
    n_files++;
    n_checks++;
    o1 = fmt(path, text, len, STD_T2, FMT_MIGRATE, &l1, true);
    if (!o1) {
        fail(path, "fmt --migrate refuses its own output");
        return;
    }
    if (!same(o1, l1, text, len)) {
        fail(path, "fmt --migrate is not idempotent (or the file is not canonical)");
        if (verbose) printf("---- x\n%s---- migrate(x)\n%s----\n", text, o1);
    }
    free(o1);
    options_init(&o);
    o.plain = true;
    o.color = COLOR_NEVER;
    o.error_limit = 0;
    o.command = CMD_CHECK;
    compiler_init(&c, &o);
    s = source_add(&c.sources, path, text, len);
    prog = loader_load_program_src(&c, s, parse_imported_module(&c, s));
    if (!diag_has_errors(&c.diag)) (void)sema_check_program(&c, prog);
    for (i = 0; i < vec_len(c.diag.diags); i++) {
        const Diagnostic *d = c.diag.diags[i];
        char msg[300];
        if (d->code == DIAG_W0001 && d->span.file == s->id && in_legacy_call(s, d->span.lo))
            continue; /* a legacy call --migrate had to keep (a value of its callee's name is in scope) */
        if (d->severity == SEV_ERROR || d->code == DIAG_W0001 || d->code == DIAG_W0002 || d->code == DIAG_W0005 ||
            d->code == DIAG_W0407 || d->code == DIAG_W0502) {
            LineCol lc = d->span.file ? source_line_col(source_get(&c.sources, d->span.file), d->span.lo)
                                      : source_line_col(s, 0);
            snprintf(msg, sizeof msg, "%s at %u:%u after fmt --migrate: %.200s", diag_info(d->code)->id,
                     (unsigned)lc.line, (unsigned)lc.col, d->msg);
            fail(path, msg);
        }
    }
    compiler_free(&c);
}

static void check_file(const char *path, bool clean, bool arnold) {
    FILE *f = fopen(path, "rb");
    char *buf;
    long n;
    if (!f) {
        fail(path, "cannot read");
        return;
    }
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    fseek(f, 0, SEEK_SET);
    buf = malloc((size_t)n + 1);
    if (n > 0 && fread(buf, 1, (size_t)n, f) != (size_t)n) {
        fclose(f);
        free(buf);
        fail(path, "cannot read");
        return;
    }
    fclose(f);
    buf[n] = '\0';
    if (verbose) printf("%s\n", path);
    if (migrated_mode) {
        /* a compile-error case (X.diag sidecar) is refused, not migrated */
        char dpath[4096];
        struct stat st;
        snprintf(dpath, sizeof dpath, "%.*s.diag", (int)(strlen(path) - 8), path);
        if (stat(dpath, &st) == 0) {
            n_files++;
            n_skipped++;
        } else {
            check_migrated(path, buf, (size_t)n);
        }
    } else {
        check_text(path, buf, (size_t)n, clean, arnold);
    }
    free(buf);
}

static int cmp_str(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

static void walk(const char *path, bool clean, bool arnold) {
    struct stat st;
    DIR *d;
    struct dirent *de;
    char **names = NULL;
    size_t n = 0, cap = 0, i;
    if (stat(path, &st) != 0) {
        fail(path, "no such file or directory");
        return;
    }
    if (!S_ISDIR(st.st_mode)) {
        check_file(path, clean, arnold);
        return;
    }
    d = opendir(path);
    if (!d) return;
    while ((de = readdir(d)) != NULL) {
        if (de->d_name[0] == '.') continue;
        if (n == cap) {
            cap = cap ? cap * 2 : 64;
            names = realloc(names, cap * sizeof *names);
        }
        names[n] = malloc(strlen(path) + strlen(de->d_name) + 2);
        sprintf(names[n], "%s/%s", path, de->d_name);
        n++;
    }
    closedir(d);
    if (n) qsort(names, n, sizeof *names, cmp_str);
    for (i = 0; i < n; i++) {
        size_t l = strlen(names[i]);
        if (stat(names[i], &st) == 0 && S_ISDIR(st.st_mode)) walk(names[i], clean, arnold);
        else if (l > 8 && strcmp(names[i] + l - 8, ".arnoldc") == 0) check_file(names[i], clean, arnold);
        free(names[i]);
    }
    free(names);
}

/* --raw [--arnold] FILE: the printer's output without the safety net
 * (debugging aid). */
static int raw(const char *path, bool arnold) {
    Compiler c;
    FILE *f = fopen(path, "rb");
    char buf[1 << 20];
    size_t n;
    const SourceFile *s;
    FmtTrace tr;
    StrBuf sb;
    if (!f) return 1;
    n = fread(buf, 1, sizeof buf, f);
    fclose(f);
    quiet_init(&c, STD_T2, false);
    s = source_add(&c.sources, path, buf, n);
    memset(&tr, 0, sizeof tr);
    (void)parse_module_traced(&c, s, &tr);
    strbuf_init(&sb, &c.arena);
    if (!fmt_print(&c, s, &tr, arnold, &sb)) return 1;
    fwrite(sb.data ? sb.data : "", 1, sb.len, stdout);
    compiler_free(&c);
    return 0;
}

/* --goldens DIR [--update]: every DIR/X.arnoldc against its expected
 * outputs, each one optional but at least one present:
 *   X.expected          fmt X                 (default dialect)
 *   X.t1.expected       fmt --std=t1 X
 *   X.arnold.expected   fmt --arnold X
 *   X.migrate.expected  fmt --migrate X
 *   X.fail              fmt X must refuse it; the file holds the expected
 *                       code (the first diagnostic's), e.g. `E0103`
 * Every expected output must also be a fixed point of its own mode (and
 * parse). --update rewrites the existing expected files instead. */
static char *slurp(const char *path, size_t *len) {
    FILE *f = fopen(path, "rb");
    char *buf;
    long n;
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    fseek(f, 0, SEEK_SET);
    buf = malloc((size_t)n + 1);
    if (n > 0 && fread(buf, 1, (size_t)n, f) != (size_t)n) n = 0;
    fclose(f);
    buf[n] = '\0';
    *len = (size_t)n;
    return buf;
}

/* The first diagnostic's code when fmt refuses text, or NULL if it formats. */
static const char *refusal(const char *path, const char *text, size_t len) {
    Compiler c;
    const SourceFile *s;
    StrBuf sb;
    static char code[8];
    const char *r = NULL;
    quiet_init(&c, STD_T2, false);
    s = source_add(&c.sources, path, text, len);
    strbuf_init(&sb, &c.arena);
    if (!fmt_source(&c, s, 0, &sb)) {
        size_t i;
        for (i = 0; i < vec_len(c.diag.diags); i++)
            if (c.diag.diags[i]->severity == SEV_ERROR) break;
        snprintf(code, sizeof code, "%s", i < vec_len(c.diag.diags) ? diag_info(c.diag.diags[i]->code)->id : "?");
        r = code;
    }
    compiler_free(&c);
    return r;
}

static void golden(const char *in, const char *text, size_t len, const char *suffix, LangStd std, unsigned modes,
                   bool update, int *found) {
    char path[4096];
    size_t el, ol, l2;
    char *exp, *out, *again;
    char msg[600];
    snprintf(path, sizeof path, "%.*s%s", (int)(strlen(in) - 8), in, suffix);
    exp = slurp(path, &el);
    if (!exp) return;
    (*found)++;
    n_checks++;
    out = fmt(in, text, len, std, modes, &ol, true);
    if (!out) {
        snprintf(msg, sizeof msg, "fmt refuses it (expected %.500s)", path);
        fail(in, msg);
        free(exp);
        return;
    }
    if (update) {
        FILE *f = fopen(path, "wb");
        if (f) {
            fwrite(out, 1, ol, f);
            fclose(f);
        }
    } else if (!same(out, ol, exp, el)) {
        snprintf(msg, sizeof msg, "output differs from %.500s", path);
        fail(in, msg);
        if (verbose) printf("---- got\n%s---- expected\n%s----\n", out, exp);
    }
    again = fmt(path, out, ol, std, modes, &l2, true);
    if (!again || !same(again, l2, out, ol)) {
        snprintf(msg, sizeof msg, "%.500s is not a fixed point of its mode", path);
        fail(in, msg);
    }
    free(again);
    free(out);
    free(exp);
}

static void goldens(const char *dir, bool update) {
    DIR *d = opendir(dir);
    struct dirent *de;
    char **names = NULL;
    size_t n = 0, cap = 0, i;
    if (!d) {
        fail(dir, "cannot open the goldens directory");
        return;
    }
    while ((de = readdir(d)) != NULL) {
        size_t l = strlen(de->d_name);
        if (l <= 8 || strcmp(de->d_name + l - 8, ".arnoldc") != 0) continue;
        if (n == cap) {
            cap = cap ? cap * 2 : 64;
            names = realloc(names, cap * sizeof *names);
        }
        names[n] = malloc(strlen(dir) + l + 2);
        sprintf(names[n], "%s/%s", dir, de->d_name);
        n++;
    }
    closedir(d);
    if (n) qsort(names, n, sizeof *names, cmp_str);
    for (i = 0; i < n; i++) {
        size_t len, fl;
        char *text = slurp(names[i], &len), *want, fpath[4096];
        int found = 0;
        n_files++;
        if (!text) {
            fail(names[i], "cannot read");
            continue;
        }
        golden(names[i], text, len, ".expected", STD_T2, 0, update, &found);
        golden(names[i], text, len, ".t1.expected", STD_T1, 0, update, &found);
        golden(names[i], text, len, ".arnold.expected", STD_T2, FMT_ARNOLD, update, &found);
        golden(names[i], text, len, ".migrate.expected", STD_T2, FMT_MIGRATE, update, &found);
        snprintf(fpath, sizeof fpath, "%.*s.fail", (int)(strlen(names[i]) - 8), names[i]);
        want = slurp(fpath, &fl);
        if (want) {
            const char *got = refusal(names[i], text, len);
            char msg[300];
            found++;
            n_checks++;
            while (fl > 0 && (want[fl - 1] == '\n' || want[fl - 1] == ' ')) want[--fl] = '\0';
            if (!got || strcmp(got, want) != 0) {
                snprintf(msg, sizeof msg, "fmt should refuse it with %.100s, got %.20s", want, got ? got : "success");
                fail(names[i], msg);
            }
            free(want);
        }
        if (!found) fail(names[i], "no expected output (X.expected, X.t1.expected, X.arnold.expected, "
                                   "X.migrate.expected or X.fail)");
        free(text);
        free(names[i]);
    }
    free(names);
}

int main(int argc, char **argv) {
    bool clean = false, arnold = false;
    int i;
    if (argc >= 3 && strcmp(argv[1], "--goldens") == 0) {
        bool update = argc >= 4 && strcmp(argv[3], "--update") == 0;
        if (argc >= 4 && strcmp(argv[argc - 1], "-v") == 0) verbose = 1;
        goldens(argv[2], update);
        printf("fmt_corpus: %u golden inputs, %u expectations, %u failure(s)%s\n", n_files, n_checks, n_fail,
               update ? " [--update]" : "");
        return n_fail ? 1 : 0;
    }
    if (argc >= 3 && strcmp(argv[1], "--raw") == 0) {
        bool a = argc >= 4 && strcmp(argv[2], "--arnold") == 0;
        return raw(argv[a ? 3 : 2], a);
    }
    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--clean") == 0) clean = true;
        else if (strcmp(argv[i], "--arnold") == 0) arnold = true;
        else if (strcmp(argv[i], "-v") == 0) verbose = 1;
        else if (strcmp(argv[i], "--migrated") == 0) migrated_mode = true;
        else walk(argv[i], clean, arnold);
    }
    if (migrated_mode)
        printf("fmt_corpus: %u files, %u migrated programs checked, %u compile-error cases (X.diag) skipped, "
               "%u failure(s) [--migrated]\n",
               n_files, n_checks, n_skipped, n_fail);
    else
        printf("fmt_corpus: %u files, %u checked dialect runs, %u not parsing (skipped), %u failure(s)%s\n", n_files,
               n_checks, n_skipped, n_fail, clean ? " [--clean]" : "");
    return n_fail ? 1 : 0;
}
