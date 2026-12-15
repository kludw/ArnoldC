/* fmt.c - `arnoldc fmt` (fmt.h, fmt_internal.h). Owner: P1.
 *
 * THE PIPELINE (fmt_source), for one file:
 *   1. parse with the trace (parse_module_traced; as a module: an empty or
 *      comment-only file is no E0108). Any error: the file is refused.
 *   2. --migrate: fmt_migrate rewrites the legacy forms (fmt_migrate.c; it
 *      loads and checks the whole program first and refuses a file sema
 *      reports errors for); the result is parsed again with the trace.
 *   3. the canonical printer (fmt_print.c), with --arnold's phrases.
 *   4. SAFETY NET: the output is parsed again in a fresh compiler and its
 *      no-spans AST dump must equal the one of the printer's input; if
 *      not, E0699 (an internal error naming fmt) and nothing is written.
 *      For --migrate the printer's input is the migrated text, so the net
 *      checks the layout; the migration itself is checked by fmt_migrate
 *      (the migrated program must pass sema with none of the legacy
 *      warnings) and by the test suite (make test-fmt: all 89 legacy
 *      programs, make gen-migrate: fresh random ones, run before and
 *      after).
 *
 * THE COMMAND (fmt_main): each file is formatted with its own Compiler
 * (its own arenas, error limit and diagnostics: one file's errors never
 * hide another's), in command-line order. A file whose formatting fails
 * gets its diagnostics printed (to standard error, in the format of
 * --diag-format) and is left untouched; a file that formats prints
 * nothing (fmt does not report warnings). Rewriting is atomic: the text
 * goes to a temporary file in the file's own directory, which gets the
 * file's permission bits and is renamed over it; an unchanged file is not
 * touched at all; a symbolic link is followed (its target is rewritten).
 * `-` (or no file) is standard input to standard output.
 */
#if !defined(_POSIX_C_SOURCE) || _POSIX_C_SOURCE < 200809L
#undef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#if !defined(_XOPEN_SOURCE) || _XOPEN_SOURCE < 700
#undef _XOPEN_SOURCE
#define _XOPEN_SOURCE 700 /* realpath (glibc) */
#endif
#ifndef _DARWIN_C_SOURCE
#define _DARWIN_C_SOURCE 1
#endif

#include "tools/fmt.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "compiler.h"
#include "front/ast.h"
#include "front/parse.h"
#include "tools/fmt_internal.h"
#include "util/vec.h"

/* ---- helpers ------------------------------------------------------------------------- */

/* The bytes of src as a file would hold them again: the normalised text
 * with the CR of every CRLF put back (so a fresh source_add normalises
 * it to the same text AND the same CRLF table). */
static const char *raw_bytes(Compiler *c, const SourceFile *src, size_t *len) {
    StrBuf b;
    size_t i, k = 0, ncr = vec_len(src->crlf_lf);
    if (ncr == 0) {
        *len = src->len;
        return src->text;
    }
    strbuf_init(&b, &c->arena);
    for (i = 0; i < src->len; i++) {
        if (src->text[i] == '\n' && k < ncr && src->crlf_lf[k] == i) {
            strbuf_push(&b, '\r');
            k++;
        }
        strbuf_push(&b, src->text[i]);
    }
    *len = b.len;
    return strbuf_cstr(&b);
}

const char *fmt_apply_edits(Compiler *c, const SourceFile *src, FmtEdit *edits, size_t *len) {
    StrBuf b;
    size_t n = vec_len(edits), i, j;
    uint32_t pos = 0;
    size_t k = 0, ncr = vec_len(src->crlf_lf);
    /* insertion sort by lo (few edits per file; stable for equal lo) */
    for (i = 1; i < n; i++) {
        FmtEdit e = edits[i];
        j = i;
        while (j > 0 && edits[j - 1].lo > e.lo) {
            edits[j] = edits[j - 1];
            j--;
        }
        edits[j] = e;
    }
    strbuf_init(&b, &c->arena);
    for (i = 0; i <= n; i++) {
        uint32_t end = i < n ? edits[i].lo : src->len;
        uint32_t q;
        if (end < pos) end = pos; /* overlapping edits are a bug; keep going */
        for (q = pos; q < end; q++) {
            while (k < ncr && src->crlf_lf[k] < q) k++;
            if (src->text[q] == '\n' && k < ncr && src->crlf_lf[k] == q) strbuf_push(&b, '\r');
            strbuf_push(&b, src->text[q]);
        }
        if (i == n) break;
        strbuf_puts(&b, edits[i].text);
        pos = edits[i].hi > end ? edits[i].hi : end;
    }
    *len = b.len;
    return strbuf_cstr(&b);
}

/* A quiet compiler with c's dialect: nothing it reports reaches c. */
static void quiet_compiler(Compiler *q, const Compiler *c) {
    Options o;
    options_init(&o);
    o.plain = true;
    o.color = COLOR_NEVER;
    o.std = c->opts.std;
    o.error_limit = 0;
    compiler_init(q, &o);
}

const char *fmt_ast_of(Compiler *c, const char *text, size_t len, unsigned flags) {
    Compiler q;
    const SourceFile *src;
    AstModule *m;
    StrBuf sb;
    const char *res = NULL;
    quiet_compiler(&q, c);
    src = source_add(&q.sources, "fmt.arnoldc", text, len);
    m = parse_imported_module(&q, src);
    if (!diag_has_errors(&q.diag)) {
        strbuf_init(&sb, &q.arena);
        ast_dump_ex(m, &sb, flags);
        res = arena_printf(&c->arena, "%s", strbuf_cstr(&sb));
    }
    compiler_free(&q);
    return res;
}

static void internal_error(Compiler *c, const SourceFile *src, const char *what) {
    Diagnostic *d = diag_report(&c->diag, DIAG_E0699, span_none(),
                                "I'M A CYBORG, NOT PERFECT: internal compiler error: `arnoldc fmt` %s `%s`", what,
                                src->path);
    diag_note(&c->diag, d, span_none(), "the file was left unchanged");
    diag_help(&c->diag, d, "please report this with the file; `arnoldc fmt --stdout` shows nothing for it");
}

/* ---- the pipeline -------------------------------------------------------------------- */

bool fmt_source(Compiler *c, const SourceFile *src, unsigned modes, StrBuf *out) {
    FmtTrace tr;
    AstModule *m;
    const SourceFile *cur = src;
    StrBuf printed;
    const char *before, *after, *bytes;
    size_t nbytes;
    memset(&tr, 0, sizeof tr);
    m = parse_module_traced(c, src, &tr);
    if (diag_has_errors(&c->diag)) return false;
    if (modes & FMT_MIGRATE) {
        StrBuf mig;
        strbuf_init(&mig, &c->arena);
        if (!fmt_migrate(c, src, m, &mig)) return false;
        cur = source_add(&c->sources, src->path, mig.data ? mig.data : "", mig.len);
        memset(&tr, 0, sizeof tr);
        {
            /* the migrated text parses quietly: its warnings are no news */
            Compiler q;
            const SourceFile *qs;
            bool bad;
            quiet_compiler(&q, c);
            qs = source_add(&q.sources, src->path, mig.data ? mig.data : "", mig.len);
            (void)parse_imported_module(&q, qs);
            bad = diag_has_errors(&q.diag);
            compiler_free(&q);
            if (bad) {
                internal_error(c, src, "--migrate produced text that does not parse for");
                return false;
            }
        }
        {
            size_t nd = vec_len(c->diag.diags);
            uint32_t ne = c->diag.error_count, nw = c->diag.warning_count;
            (void)parse_module_traced(c, cur, &tr);
            vec_truncate(c->diag.diags, nd);
            c->diag.error_count = ne;
            c->diag.warning_count = nw;
        }
    }
    strbuf_init(&printed, &c->arena);
    if (!fmt_print(c, cur, &tr, (modes & FMT_ARNOLD) != 0, &printed)) {
        internal_error(c, src, "lost track of the tokens of");
        return false;
    }
    bytes = raw_bytes(c, cur, &nbytes);
    {
        unsigned fl = AST_DUMP_NO_SPANS;
        before = fmt_ast_of(c, bytes, nbytes, fl);
        after = fmt_ast_of(c, printed.data ? printed.data : "", printed.len, fl);
    }
    if (!before || !after || strcmp(before, after) != 0) {
        internal_error(c, src, after ? "would change the program in" : "would break the syntax of");
        return false;
    }
    strbuf_append(out, printed.data ? printed.data : "", printed.len);
    return true;
}

/* ---- the command --------------------------------------------------------------------- */

static bool read_all(FILE *f, Arena *a, char **data, size_t *len) {
    StrBuf b;
    char buf[65536];
    size_t n;
    strbuf_init(&b, a);
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) strbuf_append(&b, buf, n);
    if (ferror(f)) return false;
    *data = (char *)strbuf_cstr(&b);
    *len = b.len;
    return true;
}

/* Write `text` over `path` atomically, keeping its permission bits. A
 * symbolic link is followed: its target is rewritten (in the target's own
 * directory), the link stays a link. */
static bool write_atomic(Compiler *c, const char *path, const char *text, size_t len) {
    struct stat st;
    char *tmp, *real;
    const char *slash;
    int fd;
    FILE *f;
    bool ok;
    real = realpath(path, NULL);
    if (real) {
        path = arena_printf(&c->arena, "%s", real);
        free(real);
    }
    slash = strrchr(path, '/');
    if (stat(path, &st) != 0) {
        diag_report(&c->diag, DIAG_E0631, span_none(), "cannot write `%s`: %s", path, strerror(errno));
        return false;
    }
    if (access(path, W_OK) != 0) {
        /* the rename below only needs a writable directory: a
         * write-protected file would be replaced silently, which no
         * editor or formatter does */
        Diagnostic *d = diag_report(&c->diag, DIAG_E0631, span_none(), "cannot write `%s`: %s", path,
                                    errno == EACCES ? "the file is read-only" : strerror(errno));
        diag_help(&c->diag, d, "fmt does not rewrite a write-protected file: make it writable, or print the "
                               "result with --stdout");
        return false;
    }
    tmp = slash ? arena_printf(&c->arena, "%.*s/.%s.fmt-XXXXXX", (int)(slash - path), path, slash + 1)
                : arena_printf(&c->arena, ".%s.fmt-XXXXXX", path);
    fd = mkstemp(tmp);
    if (fd < 0) {
        diag_report(&c->diag, DIAG_E0631, span_none(), "cannot write `%s`: cannot create a temporary file next to it: %s",
                    path, strerror(errno));
        return false;
    }
    f = fdopen(fd, "wb");
    if (!f) {
        int err = errno;
        close(fd);
        unlink(tmp);
        diag_report(&c->diag, DIAG_E0631, span_none(), "cannot write `%s`: %s", path, strerror(err));
        return false;
    }
    ok = fwrite(text, 1, len, f) == len;
    ok = fflush(f) == 0 && ok;
    ok = fchmod(fileno(f), st.st_mode & 07777) == 0 && ok;
    ok = fclose(f) == 0 && ok;
    if (!ok || rename(tmp, path) != 0) {
        int err = errno;
        unlink(tmp);
        diag_report(&c->diag, DIAG_E0631, span_none(), "cannot write `%s`: %s", path, strerror(err));
        return false;
    }
    return true;
}

/* Format one input; returns its exit status contribution (0 or 1). */
static int fmt_one(Compiler *c, const char *path) {
    const Options *o = &c->opts;
    bool is_stdin = strcmp(path, "-") == 0;
    const char *name = is_stdin ? "<stdin>" : path;
    char *data = NULL;
    size_t len = 0;
    Compiler sub;
    const SourceFile *src;
    StrBuf out;
    unsigned modes = (o->fmt_migrate ? FMT_MIGRATE : 0u) | (o->fmt_arnold ? FMT_ARNOLD : 0u);
    bool changed;
    int status = 0;
    if (is_stdin) {
        if (!read_all(stdin, &c->arena, &data, &len)) {
            diag_report(&c->diag, DIAG_E0630, span_none(), "cannot read standard input: %s", strerror(errno));
            return 1;
        }
    } else {
        struct stat st;
        FILE *f;
        if (stat(path, &st) == 0 && S_ISDIR(st.st_mode)) {
            diag_report(&c->diag, DIAG_E0630, span_none(), "cannot read `%s`: %s", path, strerror(EISDIR));
            return 1;
        }
        f = fopen(path, "rb");
        if (!f) {
            diag_report(&c->diag, DIAG_E0630, span_none(), "cannot read `%s`: %s", path, strerror(errno));
            return 1;
        }
        if (!read_all(f, &c->arena, &data, &len)) {
            int err = errno;
            fclose(f);
            diag_report(&c->diag, DIAG_E0630, span_none(), "cannot read `%s`: %s", path, strerror(err));
            return 1;
        }
        fclose(f);
    }
    compiler_init(&sub, o);
    sub.opts.input_path = is_stdin ? NULL : path;
    src = source_add(&sub.sources, name, data, len);
    strbuf_init(&out, &sub.arena);
    if (!fmt_source(&sub, src, modes, &out)) {
        diag_flush(&sub.diag, stderr);
        compiler_free(&sub);
        return 1;
    }
    changed = out.len != len || (len > 0 && memcmp(out.data, data, len) != 0);
    if (o->fmt_check) {
        if (changed) {
            printf("%s\n", name);
            status = 1;
        }
    } else if (is_stdin || o->fmt_stdout) {
        if (out.len > 0 && fwrite(out.data, 1, out.len, stdout) != out.len) {
            diag_report(&c->diag, DIAG_E0631, span_none(), "cannot write standard output: %s", strerror(errno));
            status = 1;
        }
    } else if (changed) {
        if (!write_atomic(c, path, out.data ? out.data : "", out.len)) status = 1;
    }
    compiler_free(&sub);
    return status;
}

int fmt_main(Compiler *c) {
    const Options *o = &c->opts;
    int status = 0;
    size_t i;
    if (o->ninputs == 0) return fmt_one(c, "-");
    for (i = 0; i < o->ninputs; i++)
        if (fmt_one(c, o->inputs[i]) != 0) status = 1;
    if (fflush(stdout) != 0) status = 1;
    return status;
}
