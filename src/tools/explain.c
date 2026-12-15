/* explain.c - `arnoldc explain CODE` / `arnoldc explain --list` (explain.h).
 * Owner: P2 (M8).
 *
 * The explanation of a code is the Markdown file docs/diagnostics/<CODE>.md
 * (format: docs/diagnostics/README.md), embedded into the binary by
 * tools/embed.c. It is printed for a terminal (explain_render):
 *
 *   - `# CODE: text`       -> `CODE: text` (bold with colour)
 *   - `## Heading`         -> `Heading` underlined with dashes (bold)
 *   - fenced code blocks   -> the fence lines are dropped and the code is
 *                             indented by 4 spaces (cyan with colour);
 *                             leading and trailing blank lines of a block go
 *   - runner directives    -> dropped from code blocks: `// EXPECT-...`
 *                             (EXPECT-STDOUT-BEGIN ... -END blocks whole),
 *                             `// ARGS:`, `// ENV:`, `// STDIN...`,
 *                             `// XFAIL`, `// NO-SANITIZE`, `// MODE`, the
 *                             M6 materialisation and HOST-* directives,
 *                             also with a `[mode]` prefix; `// FLAGS: F`
 *                             becomes `// compile with: arnoldc F` (the
 *                             runner's `$TMP` / `$SRC` shown as `.`, the
 *                             directory of the files)
 *   - `// MODULE: f` ...   -> a second file of the example: a `---- f ----`
 *     `// END-MODULE`         line, then its lines without their `// `
 *   - `<!-- ... -->` lines -> dropped (the doctest skip comments)
 *   - runs of blank lines  -> one blank line
 *
 * Without --plain the text starts with the diagnostics banner (§7, the
 * flavour line that also heads a failed compile), and colour follows
 * --color (auto: when stdout is a terminal). --plain prints neither.
 *
 * An unknown or malformed code is E0640 with a did-you-mean: first the
 * code with its digits zero-padded and its letter fixed (E and W share one
 * number space, so `W0302` or `302` or `e302` mean E0302), else the codes
 * closest by Damerau-Levenshtein distance (at most 2, at most 3 shown).
 * The forms `error[E0302]` / `[E0302]` (pasted from a diagnostic) are
 * accepted as E0302.
 */
#include "tools/explain.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>

#include "compiler.h"
#include "driver/rtcache.h"
#include "util/strbuf.h"

const char *explain_doc(DiagCode code, size_t *len) {
    const DiagInfo *info = diag_info(code);
    char name[64];
    const EmbeddedFile *f;
    if (!info) return NULL;
    snprintf(name, sizeof name, "docs/diagnostics/%s.md", info->id);
    f = embedded_find(name);
    if (!f) return NULL;
    if (len) *len = f->len;
    return f->data;
}

/* ---- --list ---------------------------------------------------------------------- */

static int explain_list(void) {
    int i;
    for (i = 0; i < (int)DIAG_CODE_COUNT; i++) {
        const DiagInfo *info = diag_info((DiagCode)i);
        if (!info) continue;
        if (info->severity == SEV_WARNING)
            printf("%s  warning  [-W%s%s] %s\n", info->id, info->flag, info->default_on ? "" : ", off by default",
                   info->text);
        else
            printf("%s  error    %s\n", info->id, info->text);
    }
    return fflush(stdout) == 0 ? 0 : 1;
}

/* ---- rendering ------------------------------------------------------------------- */

#define ANSI_BOLD "\x1b[1m"
#define ANSI_CODE "\x1b[36m"
#define ANSI_BANNER "\x1b[1;31m"
#define ANSI_RESET "\x1b[0m"

typedef struct Render {
    StrBuf *out;
    bool color;
    bool any;           /* a non-blank line was emitted */
    bool blank_pending; /* a blank line is owed before the next line */
} Render;

static void r_blank(Render *r) {
    if (r->any) r->blank_pending = true;
}

/* One output line: `indent`, then text[0..n) wrapped in `esc` with colour. */
static void r_line(Render *r, const char *indent, const char *esc, const char *text, size_t n) {
    if (r->blank_pending) strbuf_push(r->out, '\n');
    r->blank_pending = false;
    r->any = true;
    strbuf_puts(r->out, indent);
    if (r->color && esc && n) strbuf_puts(r->out, esc);
    strbuf_append(r->out, text, n);
    if (r->color && esc && n) strbuf_puts(r->out, ANSI_RESET);
    strbuf_push(r->out, '\n');
}

static bool is_blank(const char *s, size_t n) {
    size_t i;
    for (i = 0; i < n; i++)
        if (s[i] != ' ' && s[i] != '\t' && s[i] != '\r') return false;
    return true;
}

static bool has_prefix(const char *s, size_t n, const char *pre) {
    size_t k = strlen(pre);
    return n >= k && memcmp(s, pre, k) == 0;
}

/* A fence line: up to 3 spaces, then >= 3 of ` or ~. Sets *ch, *len. */
static bool fence_open(const char *s, size_t n, char *ch, size_t *len) {
    size_t i = 0, k = 0;
    while (i < n && i < 3 && s[i] == ' ') i++;
    if (i >= n || (s[i] != '`' && s[i] != '~')) return false;
    while (i + k < n && s[i + k] == s[i]) k++;
    if (k < 3) return false;
    *ch = s[i];
    *len = k;
    return true;
}

/* The closing fence of a block opened with `len` x `ch`. */
static bool fence_close(const char *s, size_t n, char ch, size_t len) {
    size_t i = 0, k = 0;
    while (i < n && i < 3 && s[i] == ' ') i++;
    while (i + k < n && s[i + k] == ch) k++;
    if (k < len) return false;
    return is_blank(s + i + k, n - i - k);
}

typedef enum DirKind {
    DIR_NONE,  /* not a runner directive: printed */
    DIR_DROP,  /* dropped */
    DIR_BEGIN, /* EXPECT-STDOUT-BEGIN / EXPECT-STDERR-BEGIN: drop up to -END */
    DIR_END,   /* EXPECT-STDOUT-END / EXPECT-STDERR-END */
    DIR_FLAGS, /* FLAGS: shown as "compile with" */
    DIR_MODULE, /* MODULE: *val / *vlen is the file name */
    DIR_END_MODULE
} DirKind;

/* Classify a code line as a tests/runner.c directive (`// [mode] NAME...`).
 * For DIR_FLAGS, *val / *vlen is the flag text. */
static DirKind directive_kind(const char *s, size_t n, const char **val, size_t *vlen) {
    static const char *const dropped[] = {
        "EXPECT-", "ARGS:", "ENV:", "STDIN:", "STDIN-NO-EOL:", "XFAIL", "NO-SANITIZE", "MODE ",
        "NOT-A-TEST", "ROOT:", "MKDIR:", "SYMLINK:", "CHMOD:", "HOST-",
    };
    size_t i = 0, k;
    while (i < n && (s[i] == ' ' || s[i] == '\t')) i++;
    if (!has_prefix(s + i, n - i, "//")) return DIR_NONE;
    i += 2;
    while (i < n && s[i] == ' ') i++;
    if (i < n && s[i] == '[') { /* `// [mode] DIRECTIVE` */
        size_t j = i + 1;
        while (j < n && (isalnum((unsigned char)s[j]) || s[j] == '_' || s[j] == '-')) j++;
        if (j == i + 1 || j >= n || s[j] != ']') return DIR_NONE;
        i = j + 1;
        while (i < n && s[i] == ' ') i++;
    }
    s += i;
    n -= i;
    while (n && (s[n - 1] == ' ' || s[n - 1] == '\r')) n--;
    if (has_prefix(s, n, "EXPECT-STDOUT-BEGIN") || has_prefix(s, n, "EXPECT-STDERR-BEGIN")) return DIR_BEGIN;
    if (has_prefix(s, n, "EXPECT-STDOUT-END") || has_prefix(s, n, "EXPECT-STDERR-END")) return DIR_END;
    if (has_prefix(s, n, "END-MODULE")) return DIR_END_MODULE;
    if (has_prefix(s, n, "MODULE:")) {
        k = 7;
        while (k < n && s[k] == ' ') k++;
        *val = s + k;
        *vlen = n - k;
        return DIR_MODULE;
    }
    if (has_prefix(s, n, "FLAGS:")) {
        k = 6;
        while (k < n && s[k] == ' ') k++;
        *val = s + k;
        *vlen = n - k;
        return DIR_FLAGS;
    }
    for (k = 0; k < sizeof dropped / sizeof dropped[0]; k++)
        if (has_prefix(s, n, dropped[k])) return DIR_DROP;
    return DIR_NONE;
}

void explain_render(const char *md, size_t len, unsigned flags, StrBuf *out) {
    Render r;
    const char *p = md, *end = md + len;
    bool in_fence = false, in_expect = false, in_module = false, code_started = false;
    size_t code_blanks = 0; /* blank lines inside a block, owed before its next line */
    char fch = 0;
    size_t flen = 0;
    memset(&r, 0, sizeof r);
    r.out = out;
    r.color = (flags & EXPLAIN_COLOR) != 0;
    while (p < end) {
        const char *nl = memchr(p, '\n', (size_t)(end - p));
        const char *s = p;
        size_t n = nl ? (size_t)(nl - p) : (size_t)(end - p);
        p = nl ? nl + 1 : end;
        if (n && s[n - 1] == '\r') n--;
        if (in_fence) {
            const char *val = NULL;
            size_t vlen = 0;
            DirKind dk;
            if (fence_close(s, n, fch, flen)) {
                in_fence = in_expect = in_module = false;
                r_blank(&r);
                continue;
            }
            dk = directive_kind(s, n, &val, &vlen);
            if (in_module) { /* a line of a second file: `// text` */
                size_t i = 0;
                if (dk == DIR_END_MODULE) {
                    in_module = false;
                    code_blanks = 1; /* what follows is not part of that file */
                    continue;
                }
                while (i < n && (s[i] == ' ' || s[i] == '\t')) i++;
                if (has_prefix(s + i, n - i, "//")) {
                    i += 2;
                    if (i < n && s[i] == ' ') i++;
                    if (is_blank(s + i, n - i)) {
                        code_blanks++;
                    } else {
                        if (code_blanks) r_blank(&r);
                        code_blanks = 0;
                        r_line(&r, "    ", ANSI_CODE, s + i, n - i);
                    }
                }
                continue;
            }
            if (in_expect) {
                if (dk == DIR_END) in_expect = false;
                continue;
            }
            if (dk == DIR_BEGIN) {
                in_expect = true;
                continue;
            }
            if (dk == DIR_DROP || dk == DIR_END || dk == DIR_END_MODULE) continue;
            if (dk == DIR_MODULE) {
                StrBuf t;
                strbuf_init(&t, out->arena);
                strbuf_printf(&t, "---- %.*s ----", (int)vlen, val);
                r_blank(&r);
                r_line(&r, "    ", ANSI_CODE, t.data, t.len);
                code_blanks = 0;
                code_started = true;
                in_module = true;
                continue;
            }
            if (is_blank(s, n)) {
                if (code_started) code_blanks++;
                continue;
            }
            if (code_blanks) r_blank(&r);
            code_blanks = 0;
            code_started = true;
            if (dk == DIR_FLAGS) {
                StrBuf t;
                strbuf_init(&t, out->arena);
                size_t i;
                strbuf_printf(&t, "// compile with: arnoldc ");
                for (i = 0; i < vlen; i++) { /* the runner's $TMP / $SRC: the files' directory */
                    if (val[i] == '$' && (has_prefix(val + i, vlen - i, "$TMP") || has_prefix(val + i, vlen - i, "$SRC")) &&
                        (i + 4 == vlen || !(isalnum((unsigned char)val[i + 4]) || val[i + 4] == '_'))) {
                        strbuf_push(&t, '.');
                        i += 3;
                    } else {
                        strbuf_push(&t, val[i]);
                    }
                }
                r_line(&r, "    ", ANSI_CODE, t.data, t.len);
            } else {
                r_line(&r, "    ", ANSI_CODE, s, n);
            }
            continue;
        }
        if (fence_open(s, n, &fch, &flen)) {
            in_fence = true;
            in_expect = false;
            code_started = false;
            code_blanks = 0;
            r_blank(&r);
            continue;
        }
        if (is_blank(s, n)) {
            r_blank(&r);
            continue;
        }
        {
            /* a whole-line HTML comment (`<!-- doctest: skip (...) -->`) */
            size_t i = 0, m = n;
            while (i < m && s[i] == ' ') i++;
            while (m > i && s[m - 1] == ' ') m--;
            if (has_prefix(s + i, m - i, "<!--") && m - i >= 7 && memcmp(s + m - 3, "-->", 3) == 0) continue;
        }
        if (has_prefix(s, n, "# ")) {
            r_line(&r, "", ANSI_BOLD, s + 2, n - 2);
        } else if (has_prefix(s, n, "## ")) {
            size_t i;
            StrBuf u;
            r_line(&r, "", ANSI_BOLD, s + 3, n - 3);
            strbuf_init(&u, out->arena);
            for (i = 3; i < n; i++) strbuf_push(&u, '-');
            r_line(&r, "", NULL, u.data, u.len);
        } else {
            r_line(&r, "", NULL, s, n);
        }
    }
}

/* ---- lookup ---------------------------------------------------------------------- */

/* Optimal string alignment (restricted Damerau-Levenshtein) distance of two
 * short strings (codes: at most 15 bytes; longer input is cut). */
static unsigned osa_distance(const char *a, const char *b) {
    enum { MAXL = 16 };
    unsigned d[MAXL + 1][MAXL + 1];
    size_t la = strlen(a), lb = strlen(b), i, j;
    if (la > MAXL) la = MAXL;
    if (lb > MAXL) lb = MAXL;
    for (i = 0; i <= la; i++) d[i][0] = (unsigned)i;
    for (j = 0; j <= lb; j++) d[0][j] = (unsigned)j;
    for (i = 1; i <= la; i++) {
        for (j = 1; j <= lb; j++) {
            unsigned cost = a[i - 1] == b[j - 1] ? 0u : 1u;
            unsigned v = d[i - 1][j] + 1;
            if (d[i][j - 1] + 1 < v) v = d[i][j - 1] + 1;
            if (d[i - 1][j - 1] + cost < v) v = d[i - 1][j - 1] + cost;
            if (i > 1 && j > 1 && a[i - 1] == b[j - 2] && a[i - 2] == b[j - 1] && d[i - 2][j - 2] + 1 < v)
                v = d[i - 2][j - 2] + 1;
            d[i][j] = v;
        }
    }
    return d[la][lb];
}

/* `error[E0302]` / `[E0302]` -> `E0302`; upper-cased into id (size cap). */
static void normalize_arg(const char *arg, char *id, size_t cap) {
    const char *lb = strchr(arg, '['), *rb = lb ? strchr(lb, ']') : NULL;
    const char *s = arg;
    size_t n = strlen(arg), i;
    if (lb && rb && rb > lb + 1) {
        s = lb + 1;
        n = (size_t)(rb - s);
    }
    while (n && isspace((unsigned char)*s)) s++, n--;
    while (n && isspace((unsigned char)s[n - 1])) n--;
    if (n >= cap) n = 0; /* far too long: no code */
    for (i = 0; i < n; i++) id[i] = (char)toupper((unsigned char)s[i]);
    id[n] = '\0';
}

/* The code meant by a malformed id: [EW]?digits{1,4} with the digits
 * zero-padded, E or W (one number space). */
static bool padded_code(const char *id, DiagCode *out) {
    const char *d = id;
    char typed = 0, order[2], buf[6];
    size_t n, i;
    if (*d == 'E' || *d == 'W') typed = *d++;
    n = strlen(d);
    if (n == 0 || n > 4) return false;
    for (i = 0; i < n; i++)
        if (!isdigit((unsigned char)d[i])) return false;
    order[0] = typed ? typed : 'E';
    order[1] = order[0] == 'E' ? 'W' : 'E';
    for (i = 0; i < 2; i++) {
        buf[0] = order[i];
        memset(buf + 1, '0', 4 - n);
        memcpy(buf + 1 + (4 - n), d, n);
        buf[5] = '\0';
        if (diag_code_from_id(buf, out)) return true;
    }
    return false;
}

/* Fill `sb` with the did-you-mean candidates for an unknown id ("" if none). */
static void suggest_codes(const char *id, StrBuf *sb) {
    DiagCode code;
    unsigned best = 3;
    int i, shown = 0;
    if (*id && padded_code(id, &code)) {
        strbuf_printf(sb, "`%s`", diag_info(code)->id);
        return;
    }
    if (!*id) return;
    for (i = 0; i < (int)DIAG_CODE_COUNT; i++) {
        const DiagInfo *info = diag_info((DiagCode)i);
        unsigned dd;
        if (!info) continue;
        dd = osa_distance(id, info->id);
        if (dd < best) best = dd;
    }
    if (best > 2) return;
    for (i = 0; i < (int)DIAG_CODE_COUNT && shown < 3; i++) {
        const DiagInfo *info = diag_info((DiagCode)i);
        if (!info || osa_distance(id, info->id) != best) continue;
        strbuf_printf(sb, "%s`%s`", shown ? ", " : "", info->id);
        shown++;
    }
}

bool explain_lookup(const char *arg, DiagCode *out) {
    char id[16];
    normalize_arg(arg ? arg : "", id, sizeof id);
    return *id && diag_code_from_id(id, out);
}

/* ---- the command ----------------------------------------------------------------- */

int explain_main(Compiler *c) {
    const char *arg = c->opts.explain_code;
    DiagCode code;
    const DiagInfo *info;
    const char *doc;
    size_t len = 0;
    unsigned flags = 0;
    bool plain = c->opts.plain;
    StrBuf sb;
    if (c->opts.explain_list) return explain_list();
    if (!arg) return 1; /* main.c reports E0637 */
    if (!explain_lookup(arg, &code)) {
        char id[16];
        StrBuf sug;
        Diagnostic *d = diag_report(&c->diag, DIAG_E0640, span_none(), "unknown diagnostic code `%s`", arg);
        normalize_arg(arg, id, sizeof id);
        strbuf_init(&sug, &c->arena);
        suggest_codes(id, &sug);
        if (sug.len) diag_help(&c->diag, d, "did you mean %s?", strbuf_cstr(&sug));
        diag_note(&c->diag, d, span_none(),
                  "a code is E or W and four digits, as in `error[E0302]` (E and W share one number space)");
        diag_help(&c->diag, d, "`arnoldc explain --list` lists every code");
        return 1;
    }
    info = diag_info(code);
    if (!plain && (c->opts.color == COLOR_ALWAYS ||
                   (c->opts.color == COLOR_AUTO && diag_stream_wants_color(stdout))))
        flags |= EXPLAIN_COLOR;
    strbuf_init(&sb, &c->arena);
    if (!plain) {
        if (flags & EXPLAIN_COLOR) strbuf_puts(&sb, ANSI_BANNER DIAG_BANNER ANSI_RESET "\n\n");
        else strbuf_puts(&sb, DIAG_BANNER "\n\n");
    }
    doc = explain_doc(code, &len);
    if (doc) {
        explain_render(doc, len, flags, &sb);
    } else {
        StrBuf md;
        strbuf_init(&md, &c->arena);
        strbuf_printf(&md, "# %s: %s\n\nNo explanation has been written for %s yet.\n", info->id, info->text,
                      info->id);
        explain_render(md.data, md.len, flags, &sb);
    }
    if (!strbuf_write(&sb, stdout) || fflush(stdout) != 0) {
        diag_report(&c->diag, DIAG_E0631, span_none(), "cannot write to standard output");
        return 1;
    }
    return 0;
}
