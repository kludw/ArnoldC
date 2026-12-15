/* test_explain.c - unit tests for `arnoldc explain` (src/tools/explain.c)
 * and the embedded explanations docs/diagnostics/<CODE>.md (M8, decision
 * (e); format: docs/diagnostics/README.md).
 *
 * Checks, for every embedded explanation:
 *   - it belongs to a code of codes.def (no stray file is embedded, and the
 *     format spec README.md is not);
 *   - line 1 is exactly `# <CODE>: <short text of codes.def>`, line 2 blank;
 *   - the headings `## Example` and `## Fix` are present, in that order,
 *     each followed by a fenced block; no `##` heading other than Example,
 *     Fix and Notes;
 *   - the first block after `## Example` is tagged `arnoldc` and asserts
 *     the code (EXPECT-ERROR / EXPECT-WARNING CODE), or is skipped with
 *     `<!-- doctest: skip (...) -->` (driver and environment codes);
 *   - rendered for the terminal (explain_render) it keeps no runner
 *     directive, no fence and no doctest comment.
 * Plus explain_lookup (case, pasted forms, unknown codes) and
 * explain_render on synthetic input.
 *
 *   test_explain                 the checks above; codes WITHOUT a file are
 *                                only counted (the writers add them)
 *   test_explain --require-all   also fails for every code without a file
 *                                (`make check-explain`)
 */
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "compiler.h"
#include "driver/rtcache.h"
#include "tools/explain.h"
#include "util/arena.h"
#include "util/strbuf.h"

typedef struct TestState {
    int checks;
    int failures;
} TestState;

#define CHECK(ts, cond)                                                              \
    do {                                                                             \
        (ts)->checks++;                                                              \
        if (!(cond)) {                                                               \
            (ts)->failures++;                                                        \
            fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
        }                                                                            \
    } while (0)

/* A failure about one explanation file, with a message. */
static void file_fail(TestState *ts, const char *id, const char *msg) {
    ts->failures++;
    fprintf(stderr, "docs/diagnostics/%s.md: %s\n", id, msg);
}

/* ---- a tiny line cursor over a NUL-terminated text ------------------------------- */

typedef struct Line {
    const char *s;
    size_t n;
    unsigned no; /* 1-based */
} Line;

static bool next_line(const char **p, Line *l) {
    const char *nl;
    if (!**p) return false;
    nl = strchr(*p, '\n');
    l->s = *p;
    l->n = nl ? (size_t)(nl - *p) : strlen(*p);
    if (l->n && l->s[l->n - 1] == '\r') l->n--;
    l->no++;
    *p = nl ? nl + 1 : *p + strlen(*p);
    return true;
}

static bool line_is(const Line *l, const char *s) {
    return l->n == strlen(s) && memcmp(l->s, s, l->n) == 0;
}

static bool line_starts(const Line *l, const char *s) {
    size_t k = strlen(s);
    return l->n >= k && memcmp(l->s, s, k) == 0;
}

static bool line_blank(const Line *l) {
    size_t i;
    for (i = 0; i < l->n; i++)
        if (l->s[i] != ' ' && l->s[i] != '\t') return false;
    return true;
}

/* A fence (``` or ~~~, >= 3, up to 3 spaces of indent): its char, length
 * and the info string's first word. */
static bool is_fence(const Line *l, char *ch, size_t *len, char *info, size_t cap) {
    size_t i = 0, k = 0, j = 0;
    while (i < l->n && i < 3 && l->s[i] == ' ') i++;
    if (i >= l->n || (l->s[i] != '`' && l->s[i] != '~')) return false;
    while (i + k < l->n && l->s[i + k] == l->s[i]) k++;
    if (k < 3) return false;
    *ch = l->s[i];
    *len = k;
    i += k;
    while (i < l->n && l->s[i] == ' ') i++;
    while (i < l->n && l->s[i] != ' ' && j + 1 < cap) info[j++] = l->s[i++];
    info[j] = '\0';
    return true;
}

static bool contains(const Line *l, const char *needle) {
    size_t k = strlen(needle), i;
    for (i = 0; i + k <= l->n; i++)
        if (memcmp(l->s + i, needle, k) == 0) return true;
    return false;
}

/* ---- one explanation file ---------------------------------------------------------- */

static void check_file(TestState *ts, const DiagInfo *info, const char *doc, size_t len) {
    const char *p = doc;
    Line l, prev_nonblank;
    char title[512];
    int section = 0; /* 0 intro, 1 Example, 2 Fix, 3 Notes */
    bool in_fence = false, saw_example = false, saw_fix = false;
    bool first_block_pending = false, example_block_done = false, fix_block_done = false;
    char fch = 0, info_word[32];
    size_t flen = 0;
    (void)len;
    memset(&l, 0, sizeof l);
    memset(&prev_nonblank, 0, sizeof prev_nonblank);
    snprintf(title, sizeof title, "# %s: %s", info->id, info->text);
    if (!next_line(&p, &l) || !line_is(&l, title)) {
        char msg[700];
        snprintf(msg, sizeof msg, "line 1 must be exactly `%s` (the short text of codes.def)", title);
        file_fail(ts, info->id, msg);
    }
    ts->checks++;
    if (!next_line(&p, &l) || !line_blank(&l)) file_fail(ts, info->id, "line 2 must be blank");
    ts->checks++;
    while (next_line(&p, &l)) {
        char c2;
        size_t l2;
        if (in_fence) {
            if (is_fence(&l, &c2, &l2, info_word, sizeof info_word) && c2 == fch && l2 >= flen &&
                info_word[0] == '\0') {
                in_fence = false;
                if (section == 1) example_block_done = true;
                if (section == 2) fix_block_done = true;
            }
            continue;
        }
        if (is_fence(&l, &fch, &flen, info_word, sizeof info_word)) {
            bool skipped = prev_nonblank.s && line_starts(&prev_nonblank, "<!-- doctest: skip (");
            in_fence = true;
            if (info_word[0] == '\0') file_fail(ts, info->id, "an untagged code block (tag it arnoldc, "
                                                              "arnoldc-fragment or text)");
            if (first_block_pending && section == 1) {
                /* THE example: arnoldc asserting the code, or skipped */
                ts->checks++;
                if (strcmp(info_word, "arnoldc") == 0 && !skipped) {
                    const char *q = p;
                    Line m = l;
                    bool asserts = false;
                    char want[40];
                    snprintf(want, sizeof want, "EXPECT-%s %s", info->severity == SEV_WARNING ? "WARNING" : "ERROR",
                             info->id);
                    while (next_line(&q, &m)) {
                        char c3;
                        size_t l3;
                        char w3[32];
                        if (is_fence(&m, &c3, &l3, w3, sizeof w3) && c3 == fch && l3 >= flen) break;
                        if (contains(&m, want)) asserts = true;
                    }
                    if (!asserts) {
                        char msg[160];
                        snprintf(msg, sizeof msg, "the example block does not assert `// %s @L:C`", want);
                        file_fail(ts, info->id, msg);
                    }
                } else if (!skipped) {
                    file_fail(ts, info->id, "the example block must be tagged `arnoldc` (or be a skipped "
                                            "`text` block for a driver/environment code)");
                }
            }
            if (first_block_pending && section == 2) {
                ts->checks++;
                if (strcmp(info_word, "arnoldc") != 0 && !skipped)
                    file_fail(ts, info->id, "the fix block must be tagged `arnoldc` (or be skipped)");
            }
            first_block_pending = false;
            continue;
        }
        if (!line_blank(&l)) prev_nonblank = l;
        if (line_starts(&l, "## ")) {
            if (line_is(&l, "## Example")) {
                if (saw_example || section != 0) file_fail(ts, info->id, "`## Example` out of place");
                saw_example = true;
                section = 1;
                first_block_pending = true;
            } else if (line_is(&l, "## Fix")) {
                if (saw_fix || section != 1) file_fail(ts, info->id, "`## Fix` must follow `## Example`");
                saw_fix = true;
                section = 2;
                first_block_pending = true;
            } else if (line_is(&l, "## Notes")) {
                if (section != 2) file_fail(ts, info->id, "`## Notes` must follow `## Fix`");
                section = 3;
            } else {
                file_fail(ts, info->id, "a `##` heading other than Example, Fix and Notes");
            }
        } else if (line_starts(&l, "# ")) {
            file_fail(ts, info->id, "a second `#` heading");
        }
    }
    ts->checks += 4;
    if (in_fence) file_fail(ts, info->id, "an unclosed code block");
    if (!saw_example) file_fail(ts, info->id, "no `## Example` heading");
    if (!saw_fix) file_fail(ts, info->id, "no `## Fix` heading");
    if ((saw_example && !example_block_done) || (saw_fix && !fix_block_done))
        file_fail(ts, info->id, "`## Example` and `## Fix` each need a fenced block");
}

/* The rendered text keeps no runner directive, fence or doctest comment. */
static void check_rendered(TestState *ts, const DiagInfo *info, const char *doc, size_t len) {
    Arena a;
    StrBuf sb;
    const char *p, *s;
    Line l;
    arena_init(&a, 0);
    strbuf_init(&sb, &a);
    explain_render(doc, len, 0, &sb);
    s = strbuf_cstr(&sb);
    p = s;
    memset(&l, 0, sizeof l);
    ts->checks++;
    while (next_line(&p, &l)) {
        char ch, w[32];
        size_t n;
        if (contains(&l, "// EXPECT-") || contains(&l, "// ARGS:") || contains(&l, "// FLAGS:") ||
            contains(&l, "// ENV:") || contains(&l, "// STDIN") || contains(&l, "<!-- doctest") ||
            is_fence(&l, &ch, &n, w, sizeof w)) {
            char msg[300];
            snprintf(msg, sizeof msg, "rendered line %u keeps markup: %.*s", l.no, (int)(l.n > 200 ? 200 : l.n),
                     l.s);
            file_fail(ts, info->id, msg);
            break;
        }
    }
    /* the first line is the title without its `# ` */
    {
        char want[512];
        snprintf(want, sizeof want, "%s: %s\n", info->id, info->text);
        ts->checks++;
        if (strncmp(s, want, strlen(want)) != 0) file_fail(ts, info->id, "the rendering does not start with "
                                                                          "the title");
    }
    arena_free(&a);
}

static void test_files(TestState *ts, bool require_all) {
    int i, have = 0, missing = 0;
    size_t k;
    for (i = 0; i < (int)DIAG_CODE_COUNT; i++) {
        const DiagInfo *info = diag_info((DiagCode)i);
        size_t len = 0;
        const char *doc;
        if (!info) continue;
        doc = explain_doc((DiagCode)i, &len);
        if (!doc) {
            missing++;
            if (require_all) file_fail(ts, info->id, "missing (every code of codes.def needs an explanation)");
            continue;
        }
        have++;
        check_file(ts, info, doc, len);
        check_rendered(ts, info, doc, len);
    }
    /* every embedded docs/diagnostics file is a code's */
    for (k = 0; k < embedded_files_count; k++) {
        const char *name = embedded_files[k].name;
        DiagCode code;
        char id[16];
        size_t n;
        if (!name || strncmp(name, "docs/", 5) != 0) continue;
        ts->checks++;
        n = strlen(name);
        if (strncmp(name, "docs/diagnostics/", 17) != 0 || n != 17 + 8 || strcmp(name + n - 3, ".md") != 0) {
            fprintf(stderr, "embedded file %s is not docs/diagnostics/<CODE>.md\n", name);
            ts->failures++;
            continue;
        }
        memcpy(id, name + 17, 5);
        id[5] = '\0';
        if (!diag_code_from_id(id, &code)) {
            fprintf(stderr, "embedded file %s names no code of codes.def\n", name);
            ts->failures++;
        }
    }
    CHECK(ts, embedded_find("docs/diagnostics/README.md") == NULL);
    printf("test_explain: %d of %d codes have an explanation%s\n", have, have + missing,
           missing && !require_all ? " (--require-all fails for the rest)" : "");
}

static void test_lookup(TestState *ts) {
    DiagCode c;
    CHECK(ts, explain_lookup("E0302", &c) && strcmp(diag_info(c)->id, "E0302") == 0);
    CHECK(ts, explain_lookup("e0302", &c) && strcmp(diag_info(c)->id, "E0302") == 0);
    CHECK(ts, explain_lookup("w0407", &c) && strcmp(diag_info(c)->id, "W0407") == 0);
    CHECK(ts, explain_lookup("error[E0302]", &c) && strcmp(diag_info(c)->id, "E0302") == 0);
    CHECK(ts, explain_lookup("warning[w0407]:", &c) && strcmp(diag_info(c)->id, "W0407") == 0);
    CHECK(ts, explain_lookup(" E0101 ", &c) && strcmp(diag_info(c)->id, "E0101") == 0);
    CHECK(ts, !explain_lookup("W0302", &c)); /* E0302: one number space */
    CHECK(ts, !explain_lookup("E9999", &c));
    CHECK(ts, !explain_lookup("302", &c));
    CHECK(ts, !explain_lookup("", &c));
    CHECK(ts, !explain_lookup("E030212345678901234567890", &c));
    CHECK(ts, !explain_lookup(NULL, &c));
}

static void expect_render(TestState *ts, const char *md, unsigned flags, const char *want) {
    Arena a;
    StrBuf sb;
    arena_init(&a, 0);
    strbuf_init(&sb, &a);
    explain_render(md, strlen(md), flags, &sb);
    ts->checks++;
    if (strcmp(strbuf_cstr(&sb), want) != 0) {
        ts->failures++;
        fprintf(stderr, "explain_render:\n--- got ---\n%s--- want ---\n%s---\n", strbuf_cstr(&sb), want);
    }
    arena_free(&a);
}

static void test_render(TestState *ts) {
    expect_render(ts,
                  "# W9999: a title\n"
                  "\n"
                  "Some `text`.\n"
                  "\n"
                  "\n"
                  "## Example\n"
                  "\n"
                  "```arnoldc\n"
                  "IT'S SHOWTIME\n"
                  "\n"
                  "TALK TO THE HAND 1 // EXPECT-not a directive here\n"
                  "YOU HAVE BEEN TERMINATED\n"
                  "// EXPECT-WARNING W9999 @2:1\n"
                  "// FLAGS: -Wsomething\n"
                  "// ARGS: a b\n"
                  "// [fast] EXPECT-STDOUT: 1\n"
                  "// EXPECT-STDOUT-BEGIN\n"
                  "// 1\n"
                  "// EXPECT-STDOUT-END\n"
                  "// STDIN: x\n"
                  "// ENV: A=B\n"
                  "// a plain comment\n"
                  "\n"
                  "```\n"
                  "\n"
                  "<!-- doctest: skip (because) -->\n"
                  "~~~text\n"
                  "$ arnoldc x\n"
                  "~~~\n"
                  "## Fix\n"
                  "Done.\r\n",
                  0,
                  "W9999: a title\n"
                  "\n"
                  "Some `text`.\n"
                  "\n"
                  "Example\n"
                  "-------\n"
                  "\n"
                  "    IT'S SHOWTIME\n"
                  "\n"
                  "    TALK TO THE HAND 1 // EXPECT-not a directive here\n"
                  "    YOU HAVE BEEN TERMINATED\n"
                  "    // compile with: arnoldc -Wsomething\n"
                  "    // a plain comment\n"
                  "\n"
                  "    $ arnoldc x\n"
                  "\n"
                  "Fix\n"
                  "---\n"
                  "Done.\n");
    /* colour: bold headings, cyan code */
    expect_render(ts, "# E1: t\n\n## Fix\n\n```arnoldc\nX\n```\n", EXPLAIN_COLOR,
                  "\x1b[1mE1: t\x1b[0m\n\n\x1b[1mFix\x1b[0m\n---\n\n    \x1b[36mX\x1b[0m\n");
    /* a longer fence holds a shorter one; nothing is lost at EOF */
    expect_render(ts, "````markdown\n```arnoldc\nA\n```\n````\nend", 0, "    ```arnoldc\n    A\n    ```\n\nend\n");
    expect_render(ts, "", 0, "");
}

int main(int argc, char **argv) {
    TestState ts = {0, 0};
    bool require_all = argc > 1 && strcmp(argv[1], "--require-all") == 0;
    if (argc > 1 && !require_all) {
        fprintf(stderr, "usage: test_explain [--require-all]\n");
        return 2;
    }
    test_lookup(&ts);
    test_render(&ts);
    test_files(&ts, require_all);
    printf("test_explain: %d checks, %d failures\n", ts.checks, ts.failures);
    return ts.failures ? 1 : 0;
}
