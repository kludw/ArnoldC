/* fuzz_fmt.c - fuzz target: `arnoldc fmt` properties (M8, decisions (b),
 * (c), (j); fuzz_common.h).
 *
 * Per input and dialect, for the plain canonical format and for --arnold
 * (fmt_source, tools/fmt.h):
 *   - fmt never crashes, whatever the input;
 *   - if the input parses without errors, fmt succeeds, and its output
 *     parses without errors, is a fixed point (fmt(out) == out) and has
 *     the same span-free AST dump (AST_DUMP_NO_SPANS) as the input, the
 *     source text a TRUST ME condition quotes included (--arnold leaves
 *     its symbols alone, fmt.h).
 * Inputs and outputs are parsed the way fmt parses them, as a module
 * (parse_imported_module): a comment-only file is valid fmt input.
 * --migrate (default dialect only; it runs sema and may follow imports, so
 * run from an empty directory): never crashes; when it succeeds, its output
 * parses without errors and migrating it again changes nothing.
 * A violated property prints the texts involved and abort()s, so the input
 * is saved as a crash artifact. While fmt is still the contract stub (it
 * reports E0199), the properties are skipped.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fuzz_common.h"

static bool has_code(const Compiler *c, DiagCode code) {
    size_t i;
    for (i = 0; i < vec_len(c->diag.diags); i++)
        if (c->diag.diags[i]->code == code) return true;
    return false;
}

static void dump_diags(Compiler *c) {
    StrBuf sb;
    size_t i;
    strbuf_init(&sb, &c->scratch);
    for (i = 0; i < vec_len(c->diag.diags); i++) diag_render_human(&c->diag, c->diag.diags[i], &sb, false);
    fprintf(stderr, "%.*s", (int)sb.len, strbuf_cstr(&sb));
}

static void fail(const char *what, const char *mode, const char *a, size_t na, const char *b, size_t nb) {
    fprintf(stderr, "fuzz_fmt: %s (%s)\n--- first\n%.*s\n--- second\n%.*s\n---\n", what, mode, (int)na, a, (int)nb,
            b);
    abort();
}

/* Parse text as a module in dialect std; on success copy its AST dump
 * (flags: AST_DUMP_*) into a malloc'd buffer (*dump, *ndump) and return
 * true. */
static bool parse_dump(const char *text, size_t len, LangStd std, unsigned flags, char **dump, size_t *ndump) {
    Compiler c;
    const SourceFile *src;
    AstModule *m;
    StrBuf sb;
    bool ok;

    fuzz_compiler_init(&c, std);
    src = fuzz_source(&c, (const uint8_t *)text, len);
    m = parse_imported_module(&c, src);
    ok = m && !diag_has_errors(&c.diag);
    if (ok && dump) {
        strbuf_init(&sb, &c.scratch);
        ast_dump_ex(m, &sb, flags);
        *ndump = sb.len;
        *dump = malloc(*ndump + 1);
        if (!*dump) abort();
        memcpy(*dump, strbuf_cstr(&sb), *ndump + 1);
    }
    fuzz_render_diags(&c);
    compiler_free(&c);
    return ok;
}

/* fmt_source over text; on success a malloc'd copy of the output. Returns
 * 1 ok, 0 failed (errors reported), -1 not implemented (E0199). */
static int run_fmt(const char *text, size_t len, LangStd std, unsigned modes, char **out, size_t *nout,
                   bool *ice) {
    Compiler c;
    const SourceFile *src;
    StrBuf sb;
    int r;

    fuzz_compiler_init(&c, std);
    src = fuzz_source(&c, (const uint8_t *)text, len);
    strbuf_init(&sb, &c.arena);
    if (fmt_source(&c, src, modes, &sb)) {
        *nout = sb.len;
        *out = malloc(*nout + 1);
        if (!*out) abort();
        memcpy(*out, strbuf_cstr(&sb), *nout + 1);
        r = 1;
    } else {
        r = has_code(&c, DIAG_E0199) ? -1 : 0;
    }
    *ice = has_code(&c, DIAG_E0699);
    if (*ice) dump_diags(&c);
    fuzz_render_diags(&c);
    compiler_free(&c);
    return r;
}

static void fmt_props(const char *in, size_t nin, LangStd std, unsigned modes, const char *mode) {
    char *in_dump = NULL, *out = NULL, *out2 = NULL, *out_dump = NULL;
    size_t nin_dump = 0, nout = 0, nout2 = 0, nout_dump = 0;
    bool parses, ice = false;
    unsigned flags = AST_DUMP_NO_SPANS;
    int r;

    parses = parse_dump(in, nin, std, flags, &in_dump, &nin_dump);
    r = run_fmt(in, nin, std, modes, &out, &nout, &ice);
    if (ice) fail("fmt reported an internal compiler error (E0699: its safety net tripped)", mode, in, nin, "", 0);
    if (r < 0 || !parses) goto done; /* stub, or an input with errors: only "no crash" */
    if (r == 0) fail("fmt failed on an input that parses without errors", mode, in, nin, "", 0);
    if (!parse_dump(out, nout, std, flags, &out_dump, &nout_dump))
        fail("fmt output does not parse without errors", mode, in, nin, out, nout);
    if (nout_dump != nin_dump || memcmp(in_dump, out_dump, nin_dump) != 0)
        fail("fmt changed the AST (no-spans dumps differ)", mode, in_dump, nin_dump, out_dump, nout_dump);
    if (run_fmt(out, nout, std, modes, &out2, &nout2, &ice) != 1)
        fail("fmt fails on its own output", mode, out, nout, "", 0);
    if (nout2 != nout || memcmp(out, out2, nout) != 0) fail("fmt is not idempotent", mode, out, nout, out2, nout2);
done:
    free(in_dump);
    free(out);
    free(out2);
    free(out_dump);
}

static void migrate_props(const char *in, size_t nin) {
    char *out = NULL, *out2 = NULL;
    size_t nout = 0, nout2 = 0;
    bool ice = false;
    int r = run_fmt(in, nin, STD_T2, FMT_MIGRATE, &out, &nout, &ice);
    if (ice) fail("fmt --migrate reported an internal compiler error (E0699)", "migrate", in, nin, "", 0);
    if (r == 1) {
        if (!parse_dump(out, nout, STD_T2, 0u, NULL, NULL))
            fail("fmt --migrate output does not parse without errors", "migrate", in, nin, out, nout);
        r = run_fmt(out, nout, STD_T2, FMT_MIGRATE, &out2, &nout2, &ice);
        if (r != 1) fail("fmt --migrate fails on its own output", "migrate", out, nout, "", 0);
        if (nout2 != nout || memcmp(out, out2, nout) != 0)
            fail("fmt --migrate is not idempotent", "migrate", out, nout, out2, nout2);
    }
    free(out);
    free(out2);
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    const char *in = (const char *)data;
    fmt_props(in, size, STD_T2, 0u, "plain");
    fmt_props(in, size, STD_T2, FMT_ARNOLD, "--arnold");
    fmt_props(in, size, STD_T1, 0u, "plain --std=t1");
    migrate_props(in, size);
    return 0;
}
