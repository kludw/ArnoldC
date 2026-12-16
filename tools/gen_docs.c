/* gen_docs.c - host tool: generate the documentation and editor files that
 * derive from the single sources of truth (M8, decision (h)). Owner: P4.
 *
 * Usage (from the repository root; `make docs` / `make check-docs`):
 *     gen_docs [--out DIR]     write every output below DIR (default ".")
 *     gen_docs --list          print the outputs' repo-relative paths
 *     gen_docs --check-quotes docs/QUOTES.md
 *                              exit 1 unless the quote audit's verdicts and
 *                              summary counts match the CONF_* fields (M9
 *                              review; part of `make check-docs`)
 * The language freeze (M9, decision (f); `make check-keyword-freeze` /
 * `make freeze-keywords`, see LOCK below):
 *     gen_docs --lock                      print the lock text to stdout
 *     gen_docs --check-lock FILE           exit 1 if anything FILE records
 *                                          was removed or changed
 *     gen_docs --freeze-lock FILE [--allow-breaking]
 *                                          the same check, then rewrite
 *                                          FILE (additions recorded;
 *                                          removals and changes only with
 *                                          --allow-breaking)
 * Adding a phrase: a statement- or block-level phrase also needs its entry
 * in GROUP_OF below (the KEYWORDS.md concept group), or every mode fails
 * with "has no concept group"; operators, types, @-literals and comments
 * are grouped by their class.
 *
 * Sources: src/front/keywords.def (phrases, the INTRINSIC table),
 * src/front/operators.def (operator roles, precedence and the phrase/symbol
 * pairs), src/diag/codes.def (diagnostics) - all compiled in through their
 * X-macros - and, read at run time, docs/DIAGNOSTICS.md.in (the
 * hand-written part of DIAGNOSTICS.md; its line `@CODES_TABLE@` is replaced
 * by the table of codes) and docs/LANGUAGE.md (hand-written, except the
 * regions between `<!-- gen_docs: NAME BEGIN -->` and `<!-- gen_docs: NAME
 * END -->` lines, which are regenerated in place: NAME `precedence`).
 *
 * Outputs (OUTPUTS below; check-docs compares each one with the committed
 * file, so every output is committed and regenerated with `make docs`):
 *     docs/DIAGNOSTICS.md      the .in template + the table of every code
 *     docs/KEYWORDS.md         every phrase, grouped by concept (§5), with
 *                              its symbol alias (operators.def), the type
 *                              aliases, the precedence table, the soft
 *                              keywords, contextual words, symbols and
 *                              intrinsics
 *     docs/LANGUAGE.md         the hand-written reference with its
 *                              generated regions refreshed
 *     editors/vscode/syntaxes/arnoldc.tmLanguage.json
 *     editors/vscode/package.json
 *     editors/vscode/language-configuration.json
 *                              a minimal installable VS Code extension
 *
 * What is NOT in keywords.def and therefore written down here (each list
 * names its source in the code): the contextual words (FROM UNTIL BY IN AS,
 * const volatile fn, THERE IS NO BATHROOM: the parser compares identifier
 * spellings, keywords.def's header says so), the primitive type names
 * (sema/check_decl.c), the symbol spellings of the operator tokens
 * (front/lexer.h) and the grouping of phrases into concepts (a table that
 * must name every phrase: a new phrase without a group fails the build of
 * the docs, so the docs can never silently miss one).
 *
 * The TextMate grammar uses only regex features that Oniguruma (VS Code,
 * TextMate, GitHub's linguist) and Python's `re` share: (?:), (?=), (?!),
 * (?<!) with fixed width, character classes, alternation and greedy
 * quantifiers, so tests/editors/check_grammar.py can run it.
 *
 * Output must be deterministic (no dates, no host paths) and byte-stable.
 * C11, no dependencies, built without sanitizers like tools/embed.c.
 * Each file is written to PATH.tmp and renamed into place.
 */
#if !defined(_POSIX_C_SOURCE) || _POSIX_C_SOURCE < 200809L
#  undef _POSIX_C_SOURCE
#  define _POSIX_C_SOURCE 200809L
#endif

#include <errno.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "compiler.h"        /* ARNOLDC_VERSION */
#include "front/lexer.h"     /* KeywordClass, KeywordSince, KeywordConfidence, TokenKind */
#include "front/operators.h" /* OpPrec, OpAssoc */

#if defined(__GNUC__) || defined(__clang__)
__attribute__((format(printf, 1, 2)))
#endif
_Noreturn static void fail(const char *fmt, ...);

_Noreturn static void fail(const char *fmt, ...) {
    va_list ap;
    fputs("gen_docs: ", stderr);
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
    exit(1);
}

/* ---- the sources of truth ---------------------------------------------------- */

typedef struct Keyword {
    TokenKind kind;
    const char *tok, *phrase;
    KeywordClass cls;
    KeywordSince since;
    KeywordConfidence conf;
    const char *doc;
} Keyword;

static const Keyword KEYWORDS[] = {
#define X(tok, phrase, cls, since, conf, doc) {TK_##tok, #tok, phrase, cls, since, conf, doc},
#include "front/keywords.def"
#undef X
};
#define NKEYWORDS (sizeof KEYWORDS / sizeof KEYWORDS[0])

typedef struct Intrinsic {
    const char *name, *role;
    int milestone;
    const char *doc;
} Intrinsic;

static const Intrinsic INTRINSICS[] = {
#define X(tok, phrase, cls, since, conf, doc)
#define INTRINSIC(name, role, milestone, doc) {#name, #role, milestone, doc},
#include "front/keywords.def"
#undef X
#undef INTRINSIC
};
#define NINTRINSICS (sizeof INTRINSICS / sizeof INTRINSICS[0])

typedef struct Op {
    TokenKind tok;
    OpPrec prec;
    OpAssoc assoc;
    int code;  /* BinOp or UnaryOp */
    int infix; /* 1 infix row, 0 prefix row */
} Op;

static const Op OPS[] = {
#define OP_INFIX(tok, prec, assoc, binop, ms) {TK_##tok, prec, assoc, (int)binop, 1},
#define OP_PREFIX(tok, unop, ms) {TK_##tok, PREC_PREFIX, ASSOC_RIGHT, (int)unop, 0},
#include "front/operators.def"
};
#define NOPS (sizeof OPS / sizeof OPS[0])

typedef struct Code {
    const char *id;
    int error; /* 1 error, 0 warning */
    int on;
    const char *flag, *text;
} Code;

#define ERROR 1
#define WARNING 0
static const Code CODES[] = {
#define X(id, sev, on, flag, text) {#id, sev, on, flag, text},
#include "diag/codes.def"
#undef X
};
#undef ERROR
#undef WARNING
#define NCODES (sizeof CODES / sizeof CODES[0])

/* The symbol spellings of the operator tokens (src/front/lexer.h). */
static const struct {
    TokenKind kind;
    const char *spelling;
} SYMBOLS[] = {
    {TK_PLUS, "+"},  {TK_MINUS, "-"}, {TK_STAR, "*"},    {TK_SLASH, "/"},  {TK_PERCENT, "%"},
    {TK_AMP, "&"},   {TK_PIPE, "|"},  {TK_CARET, "^"},   {TK_TILDE, "~"},  {TK_BANG, "!"},
    {TK_EQEQ, "=="}, {TK_NE, "!="},   {TK_LT, "<"},      {TK_LE, "<="},    {TK_GT, ">"},
    {TK_GE, ">="},   {TK_SHL, "<<"},  {TK_SHR, ">>"},    {TK_ANDAND, "&&"}, {TK_OROR, "||"},
};
#define NSYMBOLS (sizeof SYMBOLS / sizeof SYMBOLS[0])

/* The builtin type names of the universe scope (src/sema/check_decl.c: the
 * names no user type may take, E0220). */
static const char *const PRIMITIVE_TYPES[] = {
    "i8",      "i16",     "i32",      "i64",     "isize",      "u8",          "u16",
    "u32",     "u64",     "usize",    "int",     "bool",       "f32",         "f64",
    "str",     "void",    "c_char",   "c_schar", "c_uchar",    "c_short",     "c_ushort",
    "c_int",   "c_uint",  "c_long",   "c_ulong", "c_longlong", "c_ulonglong", "c_size",
    "c_ssize", "c_ptrdiff", "c_float", "c_double", "c_va_list",
};
#define NPRIMITIVE_TYPES (sizeof PRIMITIVE_TYPES / sizeof PRIMITIVE_TYPES[0])

/* THERE IS NO BATHROOM: the Arnold spelling of `void`, matched word by word
 * on four identifiers by src/front/parse_type.c (not a keywords.def phrase). */
#define VOID_ALIAS "THERE IS NO BATHROOM"

/* The contextual words (src/front/parse.c, parse_expr.c, parse_type.c compare
 * these identifier spellings; the "Contextual words" table of KEYWORDS.md
 * explains them) and the construct that reads each one: recorded in
 * tools/keywords.lock like the phrases, so a 2.x release cannot drop one. */
static const struct {
    const char *word, *where;
} CONTEXTUAL_WORDS[] = {
    {"FROM", "TWO WEEKS"}, {"UNTIL", "TWO WEEKS"},  {"BY", "TWO WEEKS"}, {"IN", "TWO WEEKS"},
    {"AS", "COME WITH ME IF YOU WANT TO LIVE"},     {"const", "type"},   {"volatile", "type"},
    {"fn", "type"},
};
#define NCONTEXTUAL_WORDS (sizeof CONTEXTUAL_WORDS / sizeof CONTEXTUAL_WORDS[0])

/* ---- concept groups (§5) ----------------------------------------------------- */

typedef enum Group {
    G_PROGRAM,
    G_VARS,
    G_IO,
    G_FLOW,
    G_SAFETY,
    G_OPS,
    G_LITS,
    G_MEM,
    G_TYPES,
    G_RECORDS,
    G_MODULES,
    G_COMMENTS,
    G_COUNT
} Group;

static const char *const GROUP_TITLE[G_COUNT] = {
    "Programs, functions and calls",
    "Variables, constants and assignment",
    "Input and output",
    "Control flow",
    "Defer, assertions and panics",
    "Operators",
    "Literals",
    "Casts, sizes and the heap",
    "Types",
    "Records, unions, enums and typedefs",
    "Modules and C",
    "Comments",
};

static const char *const GROUP_INTRO[G_COUNT] = {
    "A program is an optional `IT'S SHOWTIME` block (main) plus functions, "
    "which are called with `DO IT NOW` as a statement or as `f(a, b)` inside "
    "any expression.",
    "Locals and globals are declared with `HEY CHRISTMAS TREE`, constants with "
    "`IT CAN'T BE BARGAINED WITH`. `GET TO THE CHOPPER` assigns: as a one-liner, as a compound "
    "assignment or as the legacy chain that folds top to bottom.",
    "Every print statement takes one or more arguments and prints each by its "
    "static type.",
    "Every loop is closed by `CHILL`, except the do-while, which `DO IT AGAIN "
    "cond` closes. A switch never falls through, and `GET OUT` never leaves a "
    "switch, only loops.",
    "None of these run on `I WON'T BE BACK` or a panic: when the process is "
    "terminated, nobody cleans up.",
    "Every operator phrase has exactly one role (infix or prefix). The symbol "
    "column is its C spelling, which is accepted wherever the phrase is "
    "(`-Wsymbols` flags the symbols, `arnoldc fmt --arnold` replaces them).",
    "",
    "",
    "",
    "Declared at the top level only. Members of a record are `HEY CHRISTMAS "
    "TREE name: T` lines; enum members are bare names, one per line.",
    "",
    "",
};

/* Statement-level phrases by concept; operators, types, @-literals and the
 * comment are grouped by their class (group_of). */
static const struct {
    TokenKind kind;
    Group group;
} GROUP_OF[] = {
    {TK_ITS_SHOWTIME, G_PROGRAM},
    {TK_YOU_HAVE_BEEN_TERMINATED, G_PROGRAM},
    {TK_LISTEN_TO_ME_VERY_CAREFULLY, G_PROGRAM},
    {TK_I_NEED_YOUR_CLOTHES_YOUR_BOOTS_AND_YOUR_MOTORCYCLE, G_PROGRAM},
    {TK_GIVE_THESE_PEOPLE_AIR, G_PROGRAM},
    {TK_ILL_BE_BACK, G_PROGRAM},
    {TK_HASTA_LA_VISTA_BABY, G_PROGRAM},
    {TK_DO_IT_NOW, G_PROGRAM},
    {TK_GET_YOUR_ASS_TO_MARS, G_PROGRAM},
    {TK_I_WONT_BE_BACK, G_PROGRAM},
    {TK_HEY_CHRISTMAS_TREE, G_VARS},
    {TK_YOU_SET_US_UP, G_VARS},
    {TK_IT_CANT_BE_BARGAINED_WITH, G_VARS},
    {TK_STAY_HERE, G_VARS},
    {TK_GET_TO_THE_CHOPPER, G_VARS},
    {TK_HERE_IS_MY_INVITATION, G_VARS},
    {TK_ENOUGH_TALK, G_VARS},
    {TK_ITS_TURBO_TIME, G_VARS},
    {TK_HELL_LIVE, G_VARS},
    {TK_TALK_TO_THE_HAND, G_IO},
    {TK_WHISPER_TO_THE_HAND, G_IO},
    {TK_DILLON_YOU_SON_OF_A_BITCH, G_IO},
    {TK_I_WANT_TO_ASK_YOU_A_BUNCH_OF_QUESTIONS_AND_I_WANT_TO_HAVE_THEM_ANSWERED_IMMEDIATELY, G_IO},
    {TK_BECAUSE_IM_GOING_TO_SAY_PLEASE, G_FLOW},
    {TK_BULLSHIT_BECAUSE_IM_GOING_TO_SAY_PLEASE, G_FLOW},
    {TK_BULLSHIT, G_FLOW},
    {TK_YOU_HAVE_NO_RESPECT_FOR_LOGIC, G_FLOW},
    {TK_STICK_AROUND, G_FLOW},
    {TK_ONE_MORE_REP, G_FLOW},
    {TK_TWO_WEEKS, G_FLOW},
    {TK_COME_ON_DO_IT, G_FLOW},
    {TK_DO_IT_AGAIN, G_FLOW},
    {TK_CHILL, G_FLOW},
    {TK_GET_OUT, G_FLOW},
    {TK_DONT_DISTURB_MY_FRIEND_HES_DEAD_TIRED, G_FLOW},
    {TK_LETS_PARTY, G_FLOW},
    {TK_SEE_YOU_AT_THE_PARTY, G_FLOW},
    {TK_WHO_IS_YOUR_DADDY_AND_WHAT_DOES_HE_DO, G_FLOW},
    {TK_MY_DAD_IS, G_FLOW},
    {TK_YOU_LACK_DISCIPLINE, G_FLOW},
    {TK_STOP_WHINING, G_FLOW},
    {TK_REMEMBER_WHEN_I_SAID_ID_KILL_YOU_LAST, G_SAFETY},
    {TK_TRUST_ME, G_SAFETY},
    {TK_WHAT_THE_FUCK_DID_I_DO_WRONG, G_SAFETY},
    {TK_IM_A_COP_YOU_IDIOT, G_MEM},
    {TK_PUMPING_IRON, G_MEM},
    {TK_REMEMBER_IT_FOR_YOU_WHOLESALE, G_MEM},
    {TK_YOUVE_JUST_BEEN_ERASED, G_MEM},
    {TK_IM_A_CYBERNETIC_ORGANISM, G_RECORDS},
    {TK_LIVING_TISSUE_OVER_A_METAL_ENDOSKELETON, G_RECORDS},
    {TK_WERE_TWINS, G_RECORDS},
    {TK_WERE_BASICALLY_THE_SAME, G_RECORDS},
    {TK_CRUSH_YOUR_ENEMIES, G_RECORDS},
    {TK_HEAR_THE_LAMENTATION_OF_THEIR_WOMEN, G_RECORDS},
    {TK_IF_IM_NOT_ME_THEN_WHO_THE_HELL_AM_I, G_RECORDS},
    {TK_COME_WITH_ME_IF_YOU_WANT_TO_LIVE, G_MODULES},
    {TK_IM_A_FRIEND_OF_SARAH_CONNOR, G_MODULES},
};
#define NGROUP_OF (sizeof GROUP_OF / sizeof GROUP_OF[0])

static Group group_of(const Keyword *k) {
    size_t i;
    switch (k->cls) {
    case KC_BINOP:
    case KC_UNOP:
    case KC_TERNARY: return G_OPS;
    case KC_TYPE:
    case KC_TYPEOP: return G_TYPES;
    case KC_ATLIT: return G_LITS;
    case KC_COMMENT: return G_COMMENTS;
    default: break;
    }
    for (i = 0; i < NGROUP_OF; i++)
        if (GROUP_OF[i].kind == k->kind) return GROUP_OF[i].group;
    fail("the phrase `%s` (%s) has no concept group: add it to GROUP_OF in tools/gen_docs.c", k->phrase, k->tok);
}

/* ---- lookups ------------------------------------------------------------------- */

static const Keyword *kw(TokenKind kind) {
    size_t i;
    for (i = 0; i < NKEYWORDS; i++)
        if (KEYWORDS[i].kind == kind) return &KEYWORDS[i];
    fail("token kind %d is not a keywords.def phrase", (int)kind);
}

static const char *symbol_of(TokenKind kind) {
    size_t i;
    for (i = 0; i < NSYMBOLS; i++)
        if (SYMBOLS[i].kind == kind) return SYMBOLS[i].spelling;
    return NULL;
}

static bool is_keyword_kind(TokenKind kind) {
    size_t i;
    for (i = 0; i < NKEYWORDS; i++)
        if (KEYWORDS[i].kind == kind) return true;
    return false;
}

/* The spelling of an operator row's token: a phrase or a symbol. */
static const char *op_spelling(const Op *o) {
    const char *s = symbol_of(o->tok);
    if (s) return s;
    return kw(o->tok)->phrase;
}

/* The symbol row that is the alias of a phrase row (same role and opcode). */
static const Op *symbol_alias(const Op *phrase_row) {
    size_t i;
    for (i = 0; i < NOPS; i++)
        if (OPS[i].infix == phrase_row->infix && OPS[i].code == phrase_row->code && symbol_of(OPS[i].tok)) return &OPS[i];
    return NULL;
}

static void check_sources(void) {
    size_t i, j;
    for (i = 0; i < NOPS; i++)
        if (!symbol_of(OPS[i].tok) && !is_keyword_kind(OPS[i].tok))
            fail("operators.def row %zu names a token that is neither a phrase nor a known symbol", i);
    for (i = 0; i < NGROUP_OF; i++) {
        const Keyword *k = kw(GROUP_OF[i].kind);
        if (k->cls == KC_BINOP || k->cls == KC_UNOP || k->cls == KC_TERNARY || k->cls == KC_TYPE ||
            k->cls == KC_TYPEOP || k->cls == KC_ATLIT || k->cls == KC_COMMENT)
            fail("GROUP_OF lists `%s`, which is grouped by its class", k->phrase);
        for (j = i + 1; j < NGROUP_OF; j++)
            if (GROUP_OF[j].kind == GROUP_OF[i].kind) fail("GROUP_OF lists `%s` twice", k->phrase);
    }
    for (i = 0; i < NKEYWORDS; i++) (void)group_of(&KEYWORDS[i]);
}

/* ---- a growable text buffer -------------------------------------------------- */

typedef struct Out {
    char *data;
    size_t len, cap;
} Out;

static void out_add(Out *o, const char *s, size_t n) {
    if (o->len + n + 1 > o->cap) {
        size_t cap = o->cap ? o->cap : 4096;
        while (cap < o->len + n + 1) cap *= 2;
        o->data = realloc(o->data, cap);
        if (!o->data) fail("out of memory");
        o->cap = cap;
    }
    memcpy(o->data + o->len, s, n);
    o->len += n;
    o->data[o->len] = '\0';
}

static void out_puts(Out *o, const char *s) { out_add(o, s, strlen(s)); }

#if defined(__GNUC__) || defined(__clang__)
__attribute__((format(printf, 2, 3)))
#endif
static void out_printf(Out *o, const char *fmt, ...) {
    char tmp[4096];
    va_list ap;
    int n;
    va_start(ap, fmt);
    n = vsnprintf(tmp, sizeof tmp, fmt, ap);
    va_end(ap);
    if (n < 0) return;
    if ((size_t)n >= sizeof tmp) fail("out_printf: text too long");
    out_add(o, tmp, (size_t)n);
}

/* Text for a Markdown table cell: `|` escaped, nothing else changed. */
static void out_cell(Out *o, const char *s) {
    for (; *s; s++) {
        if (*s == '|') out_puts(o, "\\|");
        else out_add(o, s, 1);
    }
}

/* A JSON string literal. */
static void out_json_str(Out *o, const char *s) {
    out_puts(o, "\"");
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;
        if (c == '"' || c == '\\') {
            out_add(o, "\\", 1);
            out_add(o, s, 1);
        } else if (c < 0x20) {
            out_printf(o, "\\u%04x", c);
        } else {
            out_add(o, s, 1);
        }
    }
    out_puts(o, "\"");
}

static char *read_text(const char *path, size_t *len) {
    FILE *f = fopen(path, "rb");
    Out o = {0};
    char buf[4096];
    size_t n;
    if (!f) return NULL;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) out_add(&o, buf, n);
    fclose(f);
    if (!o.data) out_add(&o, "", 0);
    *len = o.len;
    return o.data;
}

/* mkdir -p of the directory part of path */
static int make_parents(const char *path) {
    char tmp[4096];
    size_t i, n = strlen(path);
    if (n >= sizeof tmp) return -1;
    memcpy(tmp, path, n + 1);
    for (i = 1; i < n; i++) {
        if (tmp[i] != '/') continue;
        tmp[i] = '\0';
        if (mkdir(tmp, 0777) != 0 && errno != EEXIST) return -1;
        tmp[i] = '/';
    }
    return 0;
}

static int write_out(const char *dir, const char *rel, const Out *o) {
    char path[4096], tmp[4200];
    FILE *f;
    if ((size_t)snprintf(path, sizeof path, "%s/%s", dir, rel) >= sizeof path) return -1;
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    if (make_parents(path) != 0) {
        fprintf(stderr, "gen_docs: cannot create the directory of %s: %s\n", path, strerror(errno));
        return -1;
    }
    f = fopen(tmp, "wb");
    if (!f || fwrite(o->data ? o->data : "", 1, o->len, f) != o->len || fclose(f) != 0) {
        fprintf(stderr, "gen_docs: cannot write %s: %s\n", tmp, strerror(errno));
        if (f) remove(tmp);
        return -1;
    }
    if (rename(tmp, path) != 0) {
        fprintf(stderr, "gen_docs: cannot rename %s: %s\n", tmp, strerror(errno));
        remove(tmp);
        return -1;
    }
    return 0;
}

/* ---- docs/DIAGNOSTICS.md -------------------------------------------------------- */

static int gen_diagnostics(Out *o) {
    size_t len, i, nerr = 0, nwarn = 0;
    char *in = read_text("docs/DIAGNOSTICS.md.in", &len);
    const char *p, *mark = "@CODES_TABLE@";
    const char *at;
    if (!in) {
        fprintf(stderr, "gen_docs: cannot read docs/DIAGNOSTICS.md.in: %s\n", strerror(errno));
        return -1;
    }
    at = strstr(in, mark);
    if (!at) {
        fprintf(stderr, "gen_docs: docs/DIAGNOSTICS.md.in has no %s line\n", mark);
        free(in);
        return -1;
    }
    for (i = 0; i < NCODES; i++) {
        if (CODES[i].error) nerr++;
        else nwarn++;
    }
    out_add(o, in, (size_t)(at - in));
    out_printf(o, "%zu codes: %zu errors and %zu warnings.\n\n", NCODES, nerr, nwarn);
    out_puts(o, "| Code | Severity | Default | Flag | Short text |\n");
    out_puts(o, "|---|---|---|---|---|\n");
    for (i = 0; i < NCODES; i++) {
        const Code *c = &CODES[i];
        out_printf(o, "| [%s](diagnostics/%s.md) | %s | %s | %s%s%s | ", c->id, c->id, c->error ? "error" : "warning",
                   c->error ? "always" : c->on ? "on" : "off", *c->flag ? "`-W" : "", c->flag, *c->flag ? "`" : "");
        out_cell(o, c->text);
        out_puts(o, " |\n");
    }
    p = at + strlen(mark);
    if (*p == '\n') p++;
    out_puts(o, p);
    free(in);
    return 0;
}

/* ---- names -------------------------------------------------------------------- */

static const char *class_name(KeywordClass k) {
    switch (k) {
    case KC_OPEN: return "block opener";
    case KC_MID: return "block middle";
    case KC_CLOSE: return "block closer";
    case KC_STMT: return "statement";
    case KC_CLAUSE: return "clause";
    case KC_BINOP: return "operator";
    case KC_ATLIT: return "@-literal";
    case KC_BANNER: return "banner, statement";
    case KC_UNOP: return "prefix operator";
    case KC_TERNARY: return "ternary";
    case KC_EXPR: return "expression";
    case KC_TYPE: return "type alias";
    case KC_COMMENT: return "comment";
    case KC_TYPEOP: return "type constructor";
    }
    return "?";
}

static const char *conf_name(KeywordConfidence c) {
    switch (c) {
    case CONF_V: return "verified";
    case CONF_L: return "close"; /* QUOTES.md's CLOSE (M9 review: was "likely") */
    case CONF_P: return "paraphrase";
    case CONF_I: return "invented";
    }
    return "?";
}

static const char *since_name(KeywordSince s) { return s == SINCE_T1 ? "1.x" : "2"; }

static const char *assoc_name(OpAssoc a) {
    switch (a) {
    case ASSOC_LEFT: return "left";
    case ASSOC_RIGHT: return "right";
    case ASSOC_NONASSOC: return "non-associative";
    }
    return "?";
}

/* The precedence levels of operators.def, high to low (PREC_PREFIX first). */
static const OpPrec PREC_ORDER[] = {PREC_PREFIX, PREC_MUL,    PREC_ADD,    PREC_SHIFT, PREC_REL, PREC_EQ,
                                    PREC_BITAND, PREC_BITXOR, PREC_BITOR, PREC_LAND,  PREC_LOR};
#define NPREC_ORDER (sizeof PREC_ORDER / sizeof PREC_ORDER[0])

static const char *prec_title(OpPrec p) {
    switch (p) {
    case PREC_PREFIX: return "prefix";
    case PREC_MUL: return "multiplicative";
    case PREC_ADD: return "additive";
    case PREC_SHIFT: return "shift";
    case PREC_REL: return "relational";
    case PREC_EQ: return "equality";
    case PREC_BITAND: return "bitwise and";
    case PREC_BITXOR: return "bitwise xor";
    case PREC_BITOR: return "bitwise or";
    case PREC_LAND: return "logical and (short-circuit)";
    case PREC_LOR: return "logical or (short-circuit)";
    default: return "?";
    }
}

static const char *unop_title(int code) {
    switch ((UnaryOp)code) {
    case UN_NEG: return "negation";
    case UN_NOT: return "logical not";
    case UN_BITNOT: return "bitwise not";
    case UN_ADDR: return "address-of";
    case UN_DEREF: return "dereference";
    default: return "?";
    }
}

/* ---- the precedence table (KEYWORDS.md and LANGUAGE.md) ----------------------- */

static void gen_precedence(Out *o) {
    size_t lv, i, j;
    int level = 3;
    for (i = 0; i < NOPS; i++) {
        bool known = false;
        for (lv = 0; lv < NPREC_ORDER; lv++) known = known || OPS[i].prec == PREC_ORDER[lv];
        if (!known) fail("operators.def row %zu has a precedence gen_docs does not know", i);
    }
    out_puts(o, "| Level | Operators: phrase / symbol | Associativity |\n"
                "|---|---|---|\n");
    out_printf(o, "| 0 primary | `%s(T, e)` (cast), `%s(T)` (size of T, a `usize`), `%s(T)` / `%s(T, n)` "
                  "(zeroed heap allocation), `( e )` | n/a |\n",
               kw(TK_IM_A_COP_YOU_IDIOT)->phrase, kw(TK_PUMPING_IRON)->phrase, kw(TK_REMEMBER_IT_FOR_YOU_WHOLESALE)->phrase,
               kw(TK_REMEMBER_IT_FOR_YOU_WHOLESALE)->phrase);
    out_puts(o, "| 1 postfix | call `f(a, b)`, index `a[i]`, slice `a[lo:hi]`, member `s.f` (punctuation only) | left |\n");
    for (lv = 0; lv < NPREC_ORDER; lv++) {
        OpPrec p = PREC_ORDER[lv];
        bool first = true;
        OpAssoc assoc = ASSOC_LEFT;
        out_printf(o, "| %d %s | ", lv == 0 ? 2 : level++, prec_title(p));
        for (i = 0; i < NOPS; i++) {
            const Op *ph = &OPS[i];
            bool seen = false;
            if (ph->prec != p || symbol_of(ph->tok)) continue;
            /* one entry per opcode: the phrase row (canonical, first) */
            for (j = 0; j < i; j++)
                if (OPS[j].prec == p && OPS[j].infix == ph->infix && OPS[j].code == ph->code && !symbol_of(OPS[j].tok))
                    seen = true;
            if (seen) continue;
            {
                const Op *sym = symbol_alias(ph);
                out_printf(o, "%s`", first ? "" : ", ");
                out_cell(o, op_spelling(ph));
                out_puts(o, "`");
                if (sym) {
                    out_puts(o, " / `");
                    out_cell(o, op_spelling(sym));
                    out_puts(o, "`");
                }
            }
            assoc = ph->assoc;
            first = false;
        }
        out_printf(o, " | %s |\n", assoc_name(assoc));
    }
    out_printf(o, "| %d ternary | `%s c %s a %s b` (no symbol form) | right |\n", level, kw(TK_IF_IT_BLEEDS)->phrase,
               kw(TK_WE_CAN_KILL_IT)->phrase, kw(TK_BULLSHIT)->phrase);
}

/* ---- docs/KEYWORDS.md ------------------------------------------------------------ */

/* "`+`", "`-` (prefix and infix)" ... or NULL when the phrase has no symbol. */
static void symbol_cell(Out *o, const Keyword *k) {
    const char *in_sym = NULL, *pre_sym = NULL;
    bool in_row = false, pre_row = false;
    size_t i;
    for (i = 0; i < NOPS; i++) {
        const Op *s;
        if (OPS[i].tok != k->kind) continue;
        s = symbol_alias(&OPS[i]);
        if (OPS[i].infix) {
            in_row = true;
            if (s) in_sym = op_spelling(s);
        } else {
            pre_row = true;
            if (s) pre_sym = op_spelling(s);
        }
    }
    if (k->cls == KC_TYPEOP) {
        /* the doc of a type constructor starts with its symbol form */
        size_t n = strcspn(k->doc, " ");
        char sym[32];
        if (n >= sizeof sym) n = sizeof sym - 1;
        memcpy(sym, k->doc, n);
        sym[n] = '\0';
        out_puts(o, "`");
        out_cell(o, sym);
        out_puts(o, "`");
        return;
    }
    if (in_sym && pre_sym && strcmp(in_sym, pre_sym) == 0) {
        out_puts(o, "`");
        out_cell(o, in_sym);
        out_puts(o, "` (infix and prefix)");
    } else if (in_sym || pre_sym) {
        out_puts(o, "`");
        out_cell(o, in_sym ? in_sym : pre_sym);
        out_puts(o, in_sym ? "` (infix)" : "` (prefix)");
    } else {
        (void)in_row;
        (void)pre_row;
        out_puts(o, "none");
    }
}

static void anchor(Out *o, const char *title) {
    const char *s;
    for (s = title; *s; s++) {
        char c = *s;
        if (c >= 'A' && c <= 'Z') out_printf(o, "%c", c - 'A' + 'a');
        else if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_') out_add(o, s, 1);
        else if (c == ' ') out_puts(o, "-");
    }
}

static void phrase_row(Out *o, const Keyword *k, bool with_symbol) {
    out_puts(o, "| `");
    out_cell(o, k->phrase);
    out_puts(o, "` | ");
    if (with_symbol) {
        symbol_cell(o, k);
        out_puts(o, " | ");
    }
    out_printf(o, "%s | %s | %s | ", class_name(k->cls), since_name(k->since), conf_name(k->conf));
    out_cell(o, k->doc);
    out_puts(o, " |\n");
}

static int gen_keywords(Out *o) {
    size_t i, nt1 = 0, nt2 = 0;
    int g;
    for (i = 0; i < NKEYWORDS; i++) {
        if (KEYWORDS[i].since == SINCE_T1) nt1++;
        else nt2++;
    }
    out_puts(o, "<!-- Generated by tools/gen_docs.c from src/front/keywords.def and src/front/operators.def:\n"
                "     do not edit (make docs; make check-docs fails when this file is stale). -->\n"
                "# ArnoldC keywords\n\n");
    out_printf(o,
               "Every Arnold phrase the compiler knows: %zu phrases, %zu of them from ArnoldC 1.x (the 32 "
               "legacy phrases and the error banner) and %zu new in ArnoldC 2. The single source of truth is "
               "`src/front/keywords.def`; operator roles, precedence and the C symbol of each operator phrase "
               "come from `src/front/operators.def`. The language itself is described in "
               "[LANGUAGE.md](LANGUAGE.md), the plan behind the phrases in [REWRITE_PLAN.md](REWRITE_PLAN.md) "
               "§5.\n\n",
               NKEYWORDS, nt1, nt2);
    out_puts(o, "How to read the tables:\n\n"
                "- **Phrase**: the exact spelling. Phrases are ALL CAPS and matched whole word by whole word, "
                "longest match first; blanks between the words may be any run of spaces and tabs. An apostrophe "
                "between letters belongs to its word (`I'LL`). The comma of `HASTA LA VISTA, BABY` and the `!` of "
                "`DILLON! YOU SON OF A BITCH` belong to their phrases: written without them the phrase is still "
                "recognised, with warning W0002 and a fix-it (`arnoldc fmt` puts them back). A run of words that "
                "is not a complete phrase is a run of identifiers, so a 1.x variable named `GET` still works.\n"
                "- **Kind**: the phrase's syntactic role (block opener, statement, operator, ...).\n"
                "- **Since**: `1.x` for the ArnoldC 1.x phrases, which `--std=t1` accepts; `2` for the ArnoldC 2 "
                "phrases. Those are recognised in both dialects (so in a 1.x `DO IT NOW f TRUE LIES` they are "
                "split back into identifiers, with warning W0001), but `--std=t1` rejects them as keywords "
                "(E0109).\n"
                "- **Quote**: how faithful the phrase is to the films, as rated by the quote audit "
                "([QUOTES.md](QUOTES.md), which gives the film, the scene, the speaker and the sources of every "
                "phrase): `verified`, the words are spoken in the film in this order (possibly as part of a longer "
                "line, and by any character); `close`, a real line with a small change in wording; `paraphrase`, "
                "the idea is from the film but nobody says these words (a tagline counts); `invented`, no line in "
                "the film matches (titles and puns). Legacy phrases are kept exactly as 1.x spelled them, whatever "
                "their rating.\n\n");
    out_puts(o, "## Contents\n\n");
    for (g = 0; g < G_COUNT; g++) {
        out_printf(o, "- [%s](#", GROUP_TITLE[g]);
        anchor(o, GROUP_TITLE[g]);
        out_puts(o, ")\n");
    }
    out_puts(o, "- [Operator precedence](#operator-precedence)\n"
                "- [Soft keywords](#soft-keywords)\n"
                "- [Contextual words](#contextual-words)\n"
                "- [Symbols](#symbols)\n"
                "- [Intrinsics](#intrinsics)\n\n");

    for (g = 0; g < G_COUNT; g++) {
        out_printf(o, "## %s\n\n", GROUP_TITLE[g]);
        if (*GROUP_INTRO[g]) out_printf(o, "%s\n\n", GROUP_INTRO[g]);
        if (g == G_TYPES) {
            out_puts(o, "### Type aliases\n\n"
                        "An alias is exactly its canonical type: `BIG MISTAKE` and `i64` are the same type everywhere "
                        "a type is written (declarations, parameters, results, record fields, casts, `PUMPING IRON`, "
                        "`@min` / `@max`, nested inside constructors). Formatting never changes which spelling you "
                        "chose.\n\n"
                        "| Phrase | Type | Since | Quote |\n"
                        "|---|---|---|---|\n");
            for (i = 0; i < NKEYWORDS; i++) {
                const Keyword *k = &KEYWORDS[i];
                if (k->cls != KC_TYPE) continue;
                out_puts(o, "| `");
                out_cell(o, k->phrase);
                out_printf(o, "` | `%s` | %s | %s |\n", k->doc, since_name(k->since), conf_name(k->conf));
            }
            out_printf(o, "| `%s` | `void` | 2 | verified |\n\n", VOID_ALIAS);
            out_printf(o, "`%s` is not a phrase token: the type parser matches its four words on identifiers, so "
                          "1.x variables named `THERE` or `BATHROOM` keep working (see "
                          "[Contextual words](#contextual-words)).\n\n",
                       VOID_ALIAS);
            out_puts(o, "### Type constructors and qualifiers\n\n"
                        "Valid in type position only; anywhere else they are a syntax error (E0112 \"expected an "
                        "expression\", or E0106 in a 1.x operand slot).\n\n"
                        "| Phrase | Symbol form | Kind | Since | Quote | Meaning |\n"
                        "|---|---|---|---|---|---|\n");
            for (i = 0; i < NKEYWORDS; i++)
                if (KEYWORDS[i].cls == KC_TYPEOP) phrase_row(o, &KEYWORDS[i], true);
            out_printf(o, "\nSo `%s 4 %s %s` is `[4]i64`, and `%s %s %s` is `*const i8`. The size is any constant "
                          "expression, and the whole array phrase stays on one line.\n\n",
                       kw(TK_PHASED_PLASMA_RIFLE_IN_THE)->phrase, kw(TK_WATT_RANGE)->phrase, kw(TK_BIG_MISTAKE)->phrase,
                       kw(TK_POINT_BLANK)->phrase, kw(TK_EVERYTHING_FREEZES)->phrase, kw(TK_MILK_IS_FOR_BABIES)->phrase);
            continue;
        }
        if (g == G_OPS) {
            out_puts(o, "| Phrase | Symbol | Kind | Since | Quote | Meaning |\n"
                        "|---|---|---|---|---|---|\n");
        } else {
            out_puts(o, "| Phrase | Kind | Since | Quote | Meaning |\n"
                        "|---|---|---|---|---|\n");
        }
        for (i = 0; i < NKEYWORDS; i++)
            if ((int)group_of(&KEYWORDS[i]) == g) phrase_row(o, &KEYWORDS[i], g == G_OPS);
        if (g == G_OPS)
            out_printf(o, "\nThe ternary's separator is the soft keyword `%s` (see below). There is no symbol "
                          "form of the ternary and no `?:`.\n",
                       kw(TK_BULLSHIT)->phrase);
        out_puts(o, "\n");
    }

    out_puts(o, "## Operator precedence\n\n"
                "C's own table, highest first (generated from `src/front/operators.def`). A phrase and its symbol "
                "are interchangeable within their role. Mixing a bitwise operator with a comparison without "
                "parentheses is error E0405, `a < b < c` is error E0402, and mixing `&&` and `||` without "
                "parentheses is warning W0406. A legacy chain (one operator per line, `ENOUGH TALK` at the end) "
                "folds strictly top to bottom instead, whatever the precedence.\n\n");
    gen_precedence(o);
    out_puts(o, "\n");

    out_puts(o, "## Soft keywords\n\n"
                "Single-word phrases are keywords only at the start of a statement (and `BULLSHIT` as the "
                "ternary's separator while a ternary is open). Everywhere else they are identifiers, as 1.x "
                "allowed: `HEY CHRISTMAS TREE CHILL` and `TALK TO THE HAND BULLSHIT` still work, and so do enum "
                "members named after them.\n\n");
    for (i = 0; i < NKEYWORDS; i++) {
        const Keyword *k = &KEYWORDS[i];
        if (strchr(k->phrase, ' ') || k->phrase[0] == '@') continue;
        out_printf(o, "- `%s`: ", k->phrase);
        out_cell(o, k->doc);
        out_puts(o, "\n");
    }
    out_puts(o, "\n");

    out_printf(o,
               "## Contextual words\n\n"
               "These are ordinary identifiers that one construct reads as words of its own. Anywhere else they "
               "are names like any other, so a variable may be called `UNTIL`, `AS`, `const` or `fn`.\n\n"
               "| Words | Where | Meaning |\n"
               "|---|---|---|\n"
               "| `FROM`, `UNTIL`, `BY`, `IN` | a `%s` header | the parts of a counting loop (`%s i FROM a UNTIL "
               "b BY s`) and of a for-in loop (`%s x IN xs`). In the header, an operand spelled like one of them "
               "must be parenthesised: `%s i FROM (UNTIL) UNTIL n` |\n"
               "| `AS` | after the path string of `%s` | names the module's qualifier |\n"
               "| `const`, `volatile` | at the start of a type | type qualifiers (`*const u8`); `%s` is the phrase "
               "of `const` |\n"
               "| `fn` | at the start of a type, directly followed by `(` | a function type `fn(A, B) R` (the "
               "result type is mandatory) |\n"
               "| `%s` | a type | `void` (four identifier words, matched together) |\n\n",
               kw(TK_TWO_WEEKS)->phrase, kw(TK_TWO_WEEKS)->phrase, kw(TK_TWO_WEEKS)->phrase,
               kw(TK_TWO_WEEKS)->phrase, kw(TK_COME_WITH_ME_IF_YOU_WANT_TO_LIVE)->phrase,
               kw(TK_EVERYTHING_FREEZES)->phrase, VOID_ALIAS);
    out_puts(o, "The builtin type names are identifiers too, looked up in the universe scope only in type "
                "position: ");
    for (i = 0; i < NPRIMITIVE_TYPES; i++) out_printf(o, "%s`%s`", i ? ", " : "", PRIMITIVE_TYPES[i]);
    out_puts(o, ".\n\n");

    out_puts(o, "## Symbols\n\n"
                "Every C symbol operator is an exact alias of the phrase with the same role. `*`, `&` and `-` "
                "serve several roles and are resolved by position: `*` is multiplication after an operand, "
                "dereference before one and the pointer constructor in a type; `&` is bitwise and or address-of; "
                "`-` is subtraction or negation (and a `-` directly before a number is part of the literal).\n\n"
                "| Symbol | Role | Phrase |\n"
                "|---|---|---|\n");
    for (i = 0; i < NOPS; i++) {
        const Op *s = &OPS[i];
        size_t j;
        if (!symbol_of(s->tok)) continue;
        for (j = 0; j < NOPS; j++) {
            if (OPS[j].infix != s->infix || OPS[j].code != s->code || symbol_of(OPS[j].tok)) continue;
            out_puts(o, "| `");
            out_cell(o, op_spelling(s));
            out_printf(o, "` | %s, %s | `", s->infix ? "infix" : "prefix",
                       s->infix ? prec_title(s->prec) : unop_title(s->code));
            out_cell(o, op_spelling(&OPS[j]));
            out_puts(o, "` |\n");
            break;
        }
    }
    out_puts(o, "\nPunctuation is structure only and has no phrase: `( ) [ ] { } , . : ...` (calls and grouping, "
                "indexing and slices, literals, separators, members and qualified names, type annotations, "
                "variadic parameters). Comments are `//` to the end of the line, or the phrase `SHUT UP`.\n\n");

    out_puts(o, "## Intrinsics\n\n"
                "`@` followed by a lowercase name. Intrinsics live in their own namespace and never collide "
                "with user names; an unknown name is error E0009.\n\n"
                "| Intrinsic | Kind | Since | Meaning |\n"
                "|---|---|---|---|\n");
    for (i = 0; i < NINTRINSICS; i++) {
        const Intrinsic *in = &INTRINSICS[i];
        const char *kind = strcmp(in->role, "IR_ATTR") == 0       ? "attribute line"
                           : strcmp(in->role, "IR_COMPTIME") == 0 ? "build constant"
                                                                    : "expression";
        /* every intrinsic of milestone <= 9 (the 2.0.0 release) is in the
         * language; a later one would be documented as planned (M9 fix:
         * this said `<= 8`, so @inline / @noreturn read "planned (M9)") */
        out_printf(o, "| `@%s` | %s | %s | ", in->name, kind,
                   in->milestone <= 9 ? "2" : "planned");
        out_cell(o, in->doc);
        out_puts(o, " |\n");
    }
    return 0;
}

/* ---- docs/LANGUAGE.md (generated regions) ---------------------------------------- */

static int gen_language(Out *o) {
    size_t len;
    char *in = read_text("docs/LANGUAGE.md", &len);
    const char *p, *begin_mark = "<!-- gen_docs: precedence BEGIN -->\n", *end_mark = "<!-- gen_docs: precedence END -->";
    const char *b, *e;
    if (!in) {
        fprintf(stderr, "gen_docs: cannot read docs/LANGUAGE.md: %s\n", strerror(errno));
        return -1;
    }
    b = strstr(in, begin_mark);
    e = b ? strstr(b, end_mark) : NULL;
    if (!b || !e) {
        fprintf(stderr, "gen_docs: docs/LANGUAGE.md has no `<!-- gen_docs: precedence BEGIN/END -->` region\n");
        free(in);
        return -1;
    }
    p = b + strlen(begin_mark);
    out_add(o, in, (size_t)(p - in));
    gen_precedence(o);
    out_puts(o, e);
    free(in);
    return 0;
}

/* ---- the TextMate grammar ----------------------------------------------------------- */

/* Scopes, in pattern order (a phrase that is a word-prefix of a longer phrase
 * of another scope must come later: checked in check_shadowing). */
enum { S_COMMENT, S_CONTROL, S_OPERATOR, S_TYPE, S_CONSTANT, S_COUNT };
static const char *const SCOPE_NAME[S_COUNT] = {
    "comment.line.shut-up.arnoldc", "keyword.control.arnoldc", "keyword.operator.word.arnoldc",
    "storage.type.arnoldc", "constant.language.arnoldc",
};

static int scope_of(KeywordClass c) {
    switch (c) {
    case KC_OPEN:
    case KC_MID:
    case KC_CLOSE:
    case KC_STMT:
    case KC_CLAUSE:
    case KC_BANNER: return S_CONTROL;
    case KC_BINOP:
    case KC_UNOP:
    case KC_TERNARY:
    case KC_EXPR: return S_OPERATOR;
    case KC_TYPE:
    case KC_TYPEOP: return S_TYPE;
    case KC_ATLIT: return S_CONSTANT;
    case KC_COMMENT: return S_COMMENT;
    }
    return S_CONTROL;
}

#define WORD_BEFORE "(?<![A-Za-z0-9_'@])"
#define WORD_AFTER "(?![A-Za-z0-9_'])"
#define BLANKS "[ \\t]+"

static bool phrase_punct(char c) { return c == ',' || c == '!'; }

/* The regex of a phrase: words separated by blanks; an in-phrase `,` / `!`
 * may also be missing (W0002: the lexer accepts the phrase without it). */
static void phrase_regex(Out *o, const char *phrase) {
    const char *s;
    for (s = phrase; *s; s++) {
        if (*s == ' ') {
            out_puts(o, BLANKS);
        } else if (phrase_punct(*s)) {
            if (s[1] == ' ') {
                out_printf(o, "(?:[ \\t]*%c[ \\t]*|[ \\t]+)", *s);
                s++;
            } else {
                out_printf(o, "[ \\t]*%c", *s);
            }
        } else if (strchr("\\.^$|?*+()[]{}", *s)) {
            out_printf(o, "\\%c", *s);
        } else {
            out_add(o, s, 1);
        }
    }
}

/* The words of a phrase with in-phrase punctuation as its own words
 * ("VISTA," -> "VISTA" ","), joined by single spaces into buf. */
static void phrase_edges(const char *phrase, char *buf, size_t n) {
    size_t j = 0;
    const char *s;
    for (s = phrase; *s && j + 3 < n; s++) {
        if (phrase_punct(*s)) {
            buf[j++] = ' ';
            buf[j++] = *s;
        } else {
            buf[j++] = *s;
        }
    }
    buf[j] = '\0';
}

static bool word_prefix(const char *a, const char *b) {
    char ea[512], eb[512];
    size_t n;
    phrase_edges(a, ea, sizeof ea);
    phrase_edges(b, eb, sizeof eb);
    n = strlen(ea);
    return strlen(eb) > n && strncmp(ea, eb, n) == 0 && eb[n] == ' ';
}

static void check_shadowing(void) {
    size_t i, j;
    for (i = 0; i < NKEYWORDS; i++)
        for (j = 0; j < NKEYWORDS; j++) {
            const Keyword *a = &KEYWORDS[i], *b = &KEYWORDS[j];
            if (i == j || !word_prefix(a->phrase, b->phrase)) continue;
            if (scope_of(a->cls) < scope_of(b->cls))
                fail("grammar: `%s` (%s) would shadow the longer `%s` (%s): reorder SCOPE_NAME", a->phrase,
                     SCOPE_NAME[scope_of(a->cls)], b->phrase, SCOPE_NAME[scope_of(b->cls)]);
        }
}

/* Phrases of one scope, longest first (ties in keywords.def order). */
static size_t scope_phrases(int scope, const char **out, size_t cap) {
    size_t n = 0, i, j;
    for (i = 0; i < NKEYWORDS; i++) {
        if (scope_of(KEYWORDS[i].cls) != scope || n == cap) continue;
        out[n++] = KEYWORDS[i].phrase;
    }
    if (scope == S_TYPE && n < cap) out[n++] = VOID_ALIAS;
    /* stable insertion sort by length, descending */
    for (i = 1; i < n; i++) {
        const char *x = out[i];
        for (j = i; j > 0 && strlen(out[j - 1]) < strlen(x); j--) out[j] = out[j - 1];
        out[j] = x;
    }
    return n;
}

static void json_regex(Out *o, const char *key, const Out *re) {
    out_printf(o, "\"%s\": ", key);
    out_json_str(o, re->data ? re->data : "");
}

static void grammar_phrase_pattern(Out *o, int scope, const char *comment) {
    const char *list[256];
    size_t n = scope_phrases(scope, list, 256), i;
    Out re = {0};
    out_puts(&re, WORD_BEFORE "(?:");
    for (i = 0; i < n; i++) {
        if (i) out_puts(&re, "|");
        phrase_regex(&re, list[i]);
    }
    out_puts(&re, ")" WORD_AFTER);
    out_printf(o, "    \"%s\": {\n      \"comment\": ", comment);
    out_json_str(o, "generated from src/front/keywords.def: every phrase of this scope, longest first");
    out_puts(o, ",\n      \"name\": ");
    out_json_str(o, SCOPE_NAME[scope]);
    out_puts(o, ",\n      ");
    json_regex(o, "match", &re);
    out_puts(o, "\n    }");
    free(re.data);
}

/* A phrase followed by a name: the phrase keeps its scope, the name gets
 * name_scope. tail: extra regex after the name (a lookahead) or "". */
static void grammar_named(Out *o, const char *key, const TokenKind *kinds, size_t nk, const char *name_scope,
                          const char *tail) {
    Out re = {0};
    size_t i;
    out_puts(&re, WORD_BEFORE "(");
    for (i = 0; i < nk; i++) {
        if (i) out_puts(&re, "|");
        phrase_regex(&re, kw(kinds[i])->phrase);
    }
    out_puts(&re, ")" BLANKS "([A-Za-z_][A-Za-z0-9_]*)");
    out_puts(&re, tail);
    out_puts(&re, WORD_AFTER);
    out_printf(o, "    \"%s\": {\n      ", key);
    json_regex(o, "match", &re);
    out_puts(o, ",\n      \"captures\": {\n        \"1\": { \"name\": ");
    out_json_str(o, SCOPE_NAME[scope_of(kw(kinds[0])->cls)]);
    out_puts(o, " },\n        \"2\": { \"name\": ");
    out_json_str(o, name_scope);
    out_puts(o, " }\n      }\n    }");
    free(re.data);
}

static int gen_grammar(Out *o) {
    static const TokenKind func_kinds[] = {TK_LISTEN_TO_ME_VERY_CAREFULLY};
    static const TokenKind extern_kinds[] = {TK_IM_A_FRIEND_OF_SARAH_CONNOR};
    static const TokenKind type_kinds[] = {TK_IM_A_CYBERNETIC_ORGANISM, TK_WERE_TWINS, TK_CRUSH_YOUR_ENEMIES,
                                           TK_IF_IM_NOT_ME_THEN_WHO_THE_HELL_AM_I};
    static const char *const escape =
        "\\\\(?:[ntrabfv\\\\\"'?]|[0-7]{1,3}|x[0-9A-Fa-f]+|u[0-9A-Fa-f]{4}|U[0-9A-Fa-f]{8})";
    size_t i;
    Out re = {0};
    check_shadowing();
    out_puts(o, "{\n"
                "  \"$schema\": \"https://raw.githubusercontent.com/martinring/tmlanguage/master/tmlanguage.json\",\n"
                "  \"comment\": \"Generated by tools/gen_docs.c from src/front/keywords.def and "
                "src/front/operators.def: do not edit (make docs).\",\n"
                "  \"name\": \"ArnoldC\",\n"
                "  \"scopeName\": \"source.arnoldc\",\n"
                "  \"fileTypes\": [\"arnoldc\"],\n"
                "  \"patterns\": [\n"
                "    { \"include\": \"#comments\" },\n"
                "    { \"include\": \"#strings\" },\n"
                "    { \"include\": \"#chars\" },\n"
                "    { \"include\": \"#function-names\" },\n"
                "    { \"include\": \"#extern-names\" },\n"
                "    { \"include\": \"#type-names\" },\n"
                "    { \"include\": \"#control\" },\n"
                "    { \"include\": \"#operator-words\" },\n"
                "    { \"include\": \"#type-words\" },\n"
                "    { \"include\": \"#constants\" },\n"
                "    { \"include\": \"#intrinsics\" },\n"
                "    { \"include\": \"#primitive-types\" },\n"
                "    { \"include\": \"#numbers\" },\n"
                "    { \"include\": \"#operator-symbols\" },\n"
                "    { \"include\": \"#punctuation\" }\n"
                "  ],\n"
                "  \"repository\": {\n");

    /* comments: `//` and SHUT UP, each to the end of the line */
    out_puts(o, "    \"comments\": {\n      \"patterns\": [\n"
                "        { \"name\": \"comment.line.double-slash.arnoldc\", \"match\": \"//.*\" },\n"
                "        {\n          ");
    out_puts(&re, WORD_BEFORE "(");
    phrase_regex(&re, kw(TK_SHUT_UP)->phrase);
    out_puts(&re, ")" WORD_AFTER ".*");
    json_regex(o, "match", &re);
    re.len = 0;
    out_puts(o, ",\n          \"name\": ");
    out_json_str(o, SCOPE_NAME[S_COMMENT]);
    out_puts(o, ",\n          \"captures\": { \"1\": { \"name\": \"punctuation.definition.comment.arnoldc\" } }\n"
                "        }\n      ]\n    },\n");

    /* strings: C escapes; a raw newline is allowed inside */
    out_puts(o, "    \"strings\": {\n"
                "      \"name\": \"string.quoted.double.arnoldc\",\n"
                "      \"begin\": \"\\\"\",\n"
                "      \"end\": \"\\\"\",\n"
                "      \"patterns\": [\n        { \"name\": \"constant.character.escape.arnoldc\", ");
    out_puts(&re, escape);
    json_regex(o, "match", &re);
    re.len = 0;
    out_puts(o, " },\n        { \"name\": \"invalid.illegal.escape.arnoldc\", \"match\": \"\\\\\\\\.\" }\n"
                "      ]\n    },\n");

    /* character literals: 'c' or '\escape' (a `'` inside a phrase word is
     * preceded by a letter, so the lookbehind keeps I'LL out); one match,
     * with the escape scoped like a string's (capture 1) and any other
     * backslash sequence marked invalid (capture 2) (review fix: the whole
     * literal used to be one string token) */
    out_puts(o, "    \"chars\": {\n      \"name\": \"string.quoted.single.arnoldc\",\n      ");
    out_printf(&re, "(?<![A-Za-z0-9_])'(?:(%s)|(\\\\[^'\\n])|[^'\\\\\\n])'", escape);
    json_regex(o, "match", &re);
    re.len = 0;
    out_puts(o, ",\n      \"captures\": {\n"
                "        \"1\": { \"name\": \"constant.character.escape.arnoldc\" },\n"
                "        \"2\": { \"name\": \"invalid.illegal.escape.arnoldc\" }\n"
                "      }\n    },\n");

    grammar_named(o, "function-names", func_kinds, 1, "entity.name.function.arnoldc", "");
    out_puts(o, ",\n");
    grammar_named(o, "extern-names", extern_kinds, 1, "entity.name.function.arnoldc", "(?=[ \\t]*\\()");
    out_puts(o, ",\n");
    grammar_named(o, "type-names", type_kinds, sizeof type_kinds / sizeof type_kinds[0], "entity.name.type.arnoldc",
                  "");
    out_puts(o, ",\n");
    grammar_phrase_pattern(o, S_CONTROL, "control");
    out_puts(o, ",\n");
    grammar_phrase_pattern(o, S_OPERATOR, "operator-words");
    out_puts(o, ",\n");
    grammar_phrase_pattern(o, S_TYPE, "type-words");
    out_puts(o, ",\n");
    grammar_phrase_pattern(o, S_CONSTANT, "constants");
    out_puts(o, ",\n");

    out_puts(o, "    \"intrinsics\": {\n      \"name\": \"support.function.arnoldc\",\n      \"match\": "
                "\"(?<![A-Za-z0-9_'@])@[a-z_][a-z0-9_]*(?![A-Za-z0-9_])\"\n    },\n");

    out_puts(&re, "(?<![A-Za-z0-9_'@.])(?:");
    for (i = 0; i < NPRIMITIVE_TYPES; i++) out_printf(&re, "%s%s", i ? "|" : "", PRIMITIVE_TYPES[i]);
    out_puts(&re, ")(?![A-Za-z0-9_'])");
    out_puts(o, "    \"primitive-types\": {\n      \"patterns\": [\n        { \"name\": \"storage.type.primitive.arnoldc\", ");
    json_regex(o, "match", &re);
    re.len = 0;
    out_puts(o, " },\n        { \"name\": \"storage.modifier.arnoldc\", \"match\": "
                "\"(?<![A-Za-z0-9_'@.])(?:const|volatile)(?![A-Za-z0-9_'])\" },\n"
                "        { \"name\": \"storage.type.function.arnoldc\", \"match\": "
                "\"(?<![A-Za-z0-9_'@.])fn(?=[ \\\\t]*\\\\()\" }\n      ]\n    },\n");

    out_puts(o, "    \"numbers\": {\n      \"patterns\": [\n");
    out_puts(o, "        { \"name\": \"constant.numeric.hex.arnoldc\", \"match\": "
                "\"(?<![A-Za-z0-9_])0[xX][0-9A-Fa-f](?:_?[0-9A-Fa-f])*(?![A-Za-z0-9_])\" },\n");
    out_puts(o, "        { \"name\": \"constant.numeric.binary.arnoldc\", \"match\": "
                "\"(?<![A-Za-z0-9_])0[bB][01](?:_?[01])*(?![A-Za-z0-9_])\" },\n");
    out_puts(o, "        { \"name\": \"constant.numeric.float.arnoldc\", \"match\": "
                "\"(?<![A-Za-z0-9_])[0-9](?:_?[0-9])*(?:\\\\.[0-9](?:_?[0-9])*(?:[eE][+-]?[0-9](?:_?[0-9])*)?|"
                "[eE][+-]?[0-9](?:_?[0-9])*)(?![A-Za-z0-9_])\" },\n");
    out_puts(o, "        { \"name\": \"constant.numeric.decimal.arnoldc\", \"match\": "
                "\"(?<![A-Za-z0-9_])[0-9](?:_?[0-9])*(?![A-Za-z0-9_])\" }\n      ]\n    },\n");

    /* every symbol of operators.def, longest first */
    {
        const char *syms[NSYMBOLS];
        size_t n = 0, j;
        for (i = 0; i < NOPS; i++) {
            const char *s = symbol_of(OPS[i].tok);
            bool dup = false;
            if (!s) continue;
            for (j = 0; j < n; j++) dup = dup || strcmp(syms[j], s) == 0;
            if (!dup) syms[n++] = s;
        }
        for (i = 1; i < n; i++) {
            const char *x = syms[i];
            for (j = i; j > 0 && strlen(syms[j - 1]) < strlen(x); j--) syms[j] = syms[j - 1];
            syms[j] = x;
        }
        for (i = 0; i < n; i++) {
            const char *s;
            if (i) out_puts(&re, "|");
            for (s = syms[i]; *s; s++) {
                if (strchr("\\.^$|?*+()[]{}", *s)) out_add(&re, "\\", 1);
                out_add(&re, s, 1);
            }
        }
    }
    out_puts(o, "    \"operator-symbols\": {\n      \"comment\": ");
    out_json_str(o, "generated from src/front/operators.def: every symbol alias, longest first");
    out_puts(o, ",\n      \"name\": \"keyword.operator.symbol.arnoldc\",\n      ");
    json_regex(o, "match", &re);
    re.len = 0;
    out_puts(o, "\n    },\n");

    out_puts(o, "    \"punctuation\": {\n      \"patterns\": [\n"
                "        { \"name\": \"punctuation.separator.ellipsis.arnoldc\", \"match\": \"\\\\.\\\\.\\\\.\" },\n"
                "        { \"name\": \"punctuation.separator.comma.arnoldc\", \"match\": \",\" },\n"
                "        { \"name\": \"punctuation.accessor.arnoldc\", \"match\": \"\\\\.\" },\n"
                "        { \"name\": \"punctuation.separator.colon.arnoldc\", \"match\": \":\" },\n"
                "        { \"name\": \"punctuation.section.brackets.arnoldc\", \"match\": \"[\\\\[\\\\](){}]\" }\n"
                "      ]\n    }\n"
                "  }\n}\n");
    free(re.data);
    return 0;
}

static int gen_vscode_package(Out *o) {
    out_puts(o, "{\n"
                "  \"name\": \"arnoldc\",\n"
                "  \"displayName\": \"ArnoldC\",\n"
                "  \"description\": \"Syntax highlighting for ArnoldC, the programming language based on the "
                "one-liners of Arnold Schwarzenegger (generated by tools/gen_docs.c).\",\n");
    out_printf(o, "  \"version\": \"%s\",\n", ARNOLDC_VERSION);
    out_puts(o, "  \"publisher\": \"arnoldc\",\n"
                "  \"license\": \"Apache-2.0\",\n"
                "  \"engines\": { \"vscode\": \"^1.60.0\" },\n"
                "  \"categories\": [\"Programming Languages\"],\n"
                "  \"contributes\": {\n"
                "    \"languages\": [\n"
                "      {\n"
                "        \"id\": \"arnoldc\",\n"
                "        \"aliases\": [\"ArnoldC\", \"arnoldc\"],\n"
                "        \"extensions\": [\".arnoldc\"],\n"
                "        \"configuration\": \"./language-configuration.json\"\n"
                "      }\n"
                "    ],\n"
                "    \"grammars\": [\n"
                "      {\n"
                "        \"language\": \"arnoldc\",\n"
                "        \"scopeName\": \"source.arnoldc\",\n"
                "        \"path\": \"./syntaxes/arnoldc.tmLanguage.json\"\n"
                "      }\n"
                "    ]\n"
                "  }\n"
                "}\n");
    return 0;
}

/* Indentation rules: openers and middles indent the next line, closers and
 * middles dedent their own (ENOUGH TALK is left out: chain steps are not
 * indented). */
static void indent_regex(Out *re, bool openers) {
    size_t i, n = 0;
    out_puts(re, "^\\s*(?:");
    for (i = 0; i < NKEYWORDS; i++) {
        const Keyword *k = &KEYWORDS[i];
        bool take = openers ? (k->cls == KC_OPEN || k->cls == KC_MID) : (k->cls == KC_CLOSE || k->cls == KC_MID);
        if (!take || k->kind == TK_ENOUGH_TALK) continue;
        if (n++) out_puts(re, "|");
        phrase_regex(re, k->phrase);
    }
    out_puts(re, ")(?![A-Za-z0-9_'])");
}

static int gen_vscode_config(Out *o) {
    Out re = {0};
    out_puts(o, "{\n"
                "  \"comments\": { \"lineComment\": \"//\" },\n"
                "  \"brackets\": [[\"(\", \")\"], [\"[\", \"]\"], [\"{\", \"}\"]],\n"
                "  \"autoClosingPairs\": [\n"
                "    { \"open\": \"(\", \"close\": \")\" },\n"
                "    { \"open\": \"[\", \"close\": \"]\" },\n"
                "    { \"open\": \"{\", \"close\": \"}\" },\n"
                "    { \"open\": \"\\\"\", \"close\": \"\\\"\", \"notIn\": [\"string\", \"comment\"] }\n"
                "  ],\n"
                "  \"surroundingPairs\": [[\"(\", \")\"], [\"[\", \"]\"], [\"{\", \"}\"], [\"\\\"\", \"\\\"\"]],\n"
                "  \"wordPattern\": \"[A-Za-z_][A-Za-z0-9_]*\",\n"
                "  \"indentationRules\": {\n    ");
    indent_regex(&re, true);
    json_regex(o, "increaseIndentPattern", &re);
    re.len = 0;
    out_puts(o, ",\n    ");
    indent_regex(&re, false);
    json_regex(o, "decreaseIndentPattern", &re);
    out_puts(o, "\n  }\n}\n");
    free(re.data);
    return 0;
}

/* ---- the language freeze: tools/keywords.lock (M9, decision (f)) ------------- */

/* LOCK. tools/keywords.lock records, one entry per line, everything a 2.x
 * release may never remove or change (docs/LANGUAGE.md, "Stability"):
 *
 *   phrase<TAB>PHRASE<TAB>CLASS<TAB>SINCE<TAB>MEANING
 *       every keywords.def phrase: its exact spelling, its KC_* class, its
 *       SINCE_T1 / SINCE_T2 and its meaning where keywords.def or
 *       operators.def fixes one: the type a KC_TYPE alias stands for
 *       ("type:i64"), the symbol a KC_TYPEOP phrase spells ("typeop:*"),
 *       and every operator role with its symbol alias, precedence level and
 *       associativity ("infix:-:PREC_ADD:ASSOC_LEFT;prefix:-"); "-" otherwise
 *       THERE IS NO BATHROOM (matched on identifiers by parse_type.c, not
 *       a keywords.def phrase) is recorded the same way ("type:void")
 *   word<TAB>WORD<TAB>contextual:CONSTRUCT
 *       every contextual word (CONTEXTUAL_WORDS) and the construct that
 *       reads it
 *   intrinsic<TAB>@NAME<TAB>ROLE
 *       every INTRINSIC of keywords.def and its IR_* role
 *   code<TAB>ID<TAB>SEVERITY<TAB>FLAG
 *       every codes.def code: its number, error or warning, and its -W
 *       flag name ("-" for errors). The short text is not locked: it may be
 *       reworded, the meaning may not (codes.def: never reuse or renumber)
 *
 * The first two fields are the key. `--check-lock` fails for an entry of
 * the lock whose key is gone (a phrase, intrinsic or code removed or
 * renamed) or whose other fields differ (a changed meaning); an entry of
 * the sources that the lock does not have yet is an ADDITION, allowed and
 * listed, and recorded by `--freeze-lock`. Lines starting with '#' and
 * empty lines are comments. The text is deterministic (sources order). */

static const char *lock_class(KeywordClass k) {
    switch (k) {
    case KC_OPEN: return "KC_OPEN";
    case KC_MID: return "KC_MID";
    case KC_CLOSE: return "KC_CLOSE";
    case KC_STMT: return "KC_STMT";
    case KC_CLAUSE: return "KC_CLAUSE";
    case KC_BINOP: return "KC_BINOP";
    case KC_ATLIT: return "KC_ATLIT";
    case KC_BANNER: return "KC_BANNER";
    case KC_UNOP: return "KC_UNOP";
    case KC_TERNARY: return "KC_TERNARY";
    case KC_EXPR: return "KC_EXPR";
    case KC_TYPE: return "KC_TYPE";
    case KC_COMMENT: return "KC_COMMENT";
    case KC_TYPEOP: return "KC_TYPEOP";
    }
    fail("keywords.def uses a KeywordClass the lock does not know");
}

/* The enumerator names (not the doc titles, which may be reworded). */
static const char *lock_prec(OpPrec p) {
    switch (p) {
    case PREC_PREFIX: return "PREC_PREFIX";
    case PREC_MUL: return "PREC_MUL";
    case PREC_ADD: return "PREC_ADD";
    case PREC_SHIFT: return "PREC_SHIFT";
    case PREC_REL: return "PREC_REL";
    case PREC_EQ: return "PREC_EQ";
    case PREC_BITAND: return "PREC_BITAND";
    case PREC_BITXOR: return "PREC_BITXOR";
    case PREC_BITOR: return "PREC_BITOR";
    case PREC_LAND: return "PREC_LAND";
    case PREC_LOR: return "PREC_LOR";
    default: break;
    }
    fail("operators.def uses a precedence the lock does not know");
}

static const char *lock_assoc(OpAssoc a) {
    switch (a) {
    case ASSOC_LEFT: return "ASSOC_LEFT";
    case ASSOC_RIGHT: return "ASSOC_RIGHT";
    case ASSOC_NONASSOC: return "ASSOC_NONASSOC";
    }
    fail("operators.def uses an associativity the lock does not know");
}

static void lock_meaning(Out *o, const Keyword *k) {
    size_t i, n = 0;
    if (k->cls == KC_TYPE) {
        out_printf(o, "type:%s", k->doc);
        return;
    }
    if (k->cls == KC_TYPEOP) {
        size_t w = strcspn(k->doc, " ");
        out_puts(o, "typeop:");
        out_add(o, k->doc, w);
        return;
    }
    for (i = 0; i < NOPS; i++) {
        const Op *op = &OPS[i], *sym;
        if (op->tok != k->kind) continue;
        sym = symbol_alias(op);
        if (!sym) fail("operator phrase `%s` has no symbol alias in operators.def", k->phrase);
        if (n++) out_puts(o, ";");
        if (op->infix) out_printf(o, "infix:%s:%s:%s", op_spelling(sym), lock_prec(op->prec), lock_assoc(op->assoc));
        else out_printf(o, "prefix:%s", op_spelling(sym));
    }
    if (!n) out_puts(o, "-");
}

static void gen_lock(Out *o) {
    size_t i;
    out_puts(o, "# tools/keywords.lock - the ArnoldC 2 language freeze (specification 2.0).\n"
                "#\n"
                "# GENERATED by tools/gen_docs.c (`make freeze-keywords`); do not edit by hand.\n"
                "# `make check-keyword-freeze` (part of `make test`) fails when\n"
                "# src/front/keywords.def, operators.def or src/diag/codes.def removes or\n"
                "# changes anything recorded here. Additions are allowed: record them\n"
                "# deliberately with `make freeze-keywords`. Format: tools/gen_docs.c, LOCK.\n"
                "#\n"
                "# kind\tkey\tvalue...\n");
    for (i = 0; i < NKEYWORDS; i++) {
        const Keyword *k = &KEYWORDS[i];
        if (strchr(k->phrase, '\t') || strchr(k->phrase, '\n')) fail("phrase with a tab or newline: %s", k->phrase);
        out_printf(o, "phrase\t%s\t%s\t%s\t", k->phrase, lock_class(k->cls), k->since == SINCE_T1 ? "SINCE_T1" : "SINCE_T2");
        lock_meaning(o, k);
        out_puts(o, "\n");
    }
    out_printf(o, "phrase\t%s\tKC_TYPE\tSINCE_T2\ttype:void\n", VOID_ALIAS);
    for (i = 0; i < NCONTEXTUAL_WORDS; i++)
        out_printf(o, "word\t%s\tcontextual:%s\n", CONTEXTUAL_WORDS[i].word, CONTEXTUAL_WORDS[i].where);
    for (i = 0; i < NINTRINSICS; i++) out_printf(o, "intrinsic\t@%s\t%s\n", INTRINSICS[i].name, INTRINSICS[i].role);
    for (i = 0; i < NCODES; i++)
        out_printf(o, "code\t%s\t%s\t%s\n", CODES[i].id, CODES[i].error ? "error" : "warning",
                   CODES[i].flag[0] ? CODES[i].flag : "-");
}

/* One lock line split at its second tab: key = "kind\tname", value = rest. */
typedef struct LockEntry {
    char *key, *value;
    int line;
    bool matched;
} LockEntry;

typedef struct Lock {
    LockEntry *v;
    size_t n, cap;
    char *text;
} Lock;

static void lock_parse(Lock *l, char *text, const char *path) {
    char *s = text;
    int line = 0;
    l->text = text;
    while (*s) {
        char *nl = strchr(s, '\n'), *t1, *t2;
        line++;
        if (nl) *nl = '\0';
        if (*s && *s != '#') {
            t1 = strchr(s, '\t');
            t2 = t1 ? strchr(t1 + 1, '\t') : NULL;
            if (!t2) fail("%s:%d: malformed line (expected kind<TAB>key<TAB>value)", path, line);
            *t2 = '\0';
            if (l->n == l->cap) {
                l->cap = l->cap ? l->cap * 2 : 512;
                l->v = realloc(l->v, l->cap * sizeof *l->v);
                if (!l->v) fail("out of memory");
            }
            l->v[l->n++] = (LockEntry){s, t2 + 1, line, false};
        }
        if (!nl) break;
        s = nl + 1;
    }
}

static LockEntry *lock_find(Lock *l, const char *key) {
    size_t i;
    for (i = 0; i < l->n; i++)
        if (strcmp(l->v[i].key, key) == 0) return &l->v[i];
    return NULL;
}

/* A lock value for a message: its tabs printed as spaces. */
static void lock_print_value(FILE *f, const char *value) {
    for (; *value; value++) fputc(*value == '\t' ? ' ' : *value, f);
}

static void lock_print_entry(FILE *f, const char *key, const char *value) {
    const char *tab = strchr(key, '\t');
    fprintf(f, "%.*s `%s` (", (int)(tab - key), key, tab + 1);
    lock_print_value(f, value);
    fputc(')', f);
}

/* Compare the lock FILE with the sources. Returns the number of breaking
 * differences (removed or changed entries) and prints them and the
 * additions. */
static int lock_compare(const char *path, int *additions) {
    size_t len, i;
    char *text = read_text(path, &len);
    Lock old = {0}, cur = {0};
    Out now = {0};
    int breaking = 0;
    *additions = 0;
    if (!text) fail("cannot read %s: %s (create it with `make freeze-keywords`)", path, strerror(errno));
    lock_parse(&old, text, path);
    gen_lock(&now);
    lock_parse(&cur, now.data, "(sources)");
    for (i = 0; i < old.n; i++) {
        LockEntry *c = lock_find(&cur, old.v[i].key);
        if (lock_find(&old, old.v[i].key) != &old.v[i]) fail("%s:%d: duplicate entry", path, old.v[i].line);
        if (!c) {
            fprintf(stderr, "check-keyword-freeze: REMOVED: ");
            lock_print_entry(stderr, old.v[i].key, old.v[i].value);
            fprintf(stderr, " is in %s:%d but no longer in the sources\n", path, old.v[i].line);
            breaking++;
            continue;
        }
        c->matched = true;
        if (strcmp(c->value, old.v[i].value) != 0) {
            const char *tab = strchr(old.v[i].key, '\t');
            fprintf(stderr, "check-keyword-freeze: CHANGED: %.*s `%s` was `", (int)(tab - old.v[i].key), old.v[i].key,
                    tab + 1);
            lock_print_value(stderr, old.v[i].value);
            fprintf(stderr, "` (%s:%d), is now `", path, old.v[i].line);
            lock_print_value(stderr, c->value);
            fputs("`\n", stderr);
            breaking++;
        }
    }
    for (i = 0; i < cur.n; i++) {
        if (cur.v[i].matched) continue;
        fprintf(stderr, "check-keyword-freeze: added (not in the lock yet): ");
        lock_print_entry(stderr, cur.v[i].key, cur.v[i].value);
        fputc('\n', stderr);
        (*additions)++;
    }
    free(old.v);
    free(cur.v);
    free(old.text);
    free(now.data);
    return breaking;
}

static int lock_main(int argc, char **argv) {
    int additions = 0, breaking;
    if (argc == 2 && strcmp(argv[1], "--lock") == 0) {
        Out o = {0};
        gen_lock(&o);
        fputs(o.data, stdout);
        free(o.data);
        return fflush(stdout) == 0 ? 0 : 1;
    }
    if (argc == 3 && strcmp(argv[1], "--check-lock") == 0) {
        breaking = lock_compare(argv[2], &additions);
        if (breaking) {
            fprintf(stderr,
                    "check-keyword-freeze: FAIL: %d frozen entr%s removed or changed (%s). ArnoldC 2 is frozen: within 2.x\n"
                    "  no phrase, intrinsic or diagnostic code is removed, renamed or given another meaning\n"
                    "  (docs/LANGUAGE.md, \"Stability\"). Restore it, or add the new form NEXT TO the old one.\n",
                    breaking, breaking == 1 ? "y" : "ies", argv[2]);
            return 1;
        }
        if (additions)
            printf("check-keyword-freeze: OK: nothing frozen was removed or changed; %d addition%s not recorded yet "
                   "(record %s with `make freeze-keywords`)\n",
                   additions, additions == 1 ? "" : "s", additions == 1 ? "it" : "them");
        else
            printf("check-keyword-freeze: OK: the phrases, intrinsics and codes match %s\n", argv[2]);
        return 0;
    }
    if ((argc == 3 || argc == 4) && strcmp(argv[1], "--freeze-lock") == 0) {
        bool allow = argc == 4 && strcmp(argv[3], "--allow-breaking") == 0;
        Out o = {0};
        FILE *f;
        if (argc == 4 && !allow) return -1;
        f = fopen(argv[2], "rb");
        if (f) {
            fclose(f);
            breaking = lock_compare(argv[2], &additions);
        } else {
            breaking = 0;
        }
        if (breaking && !allow) {
            fprintf(stderr,
                    "freeze-keywords: REFUSED: %d frozen entr%s would be removed or changed. Within 2.x the freeze\n"
                    "  is final. Only before the 2.0.0 tag (the quote-audit renames) may the lock be\n"
                    "  rewritten: make freeze-keywords FREEZE_ALLOW_BREAKING=yes\n",
                    breaking, breaking == 1 ? "y" : "ies");
            return 1;
        }
        gen_lock(&o);
        {
            char tmp[4200];
            FILE *w;
            snprintf(tmp, sizeof tmp, "%s.tmp", argv[2]);
            w = fopen(tmp, "wb");
            if (!w || fwrite(o.data, 1, o.len, w) != o.len || fclose(w) != 0) fail("cannot write %s: %s", tmp, strerror(errno));
            if (rename(tmp, argv[2]) != 0) fail("cannot rename %s: %s", tmp, strerror(errno));
        }
        printf("freeze-keywords: wrote %s (%zu phrases + %s, %zu contextual words, %zu intrinsics, %zu codes; %d "
               "addition%s recorded%s)\n",
               argv[2], NKEYWORDS, VOID_ALIAS, NCONTEXTUAL_WORDS, NINTRINSICS, NCODES, additions, additions == 1 ? "" : "s",
               breaking ? ", BREAKING CHANGES ACCEPTED" : "");
        free(o.data);
        return 0;
    }
    return -1;
}

/* ---- QUOTES.md against keywords.def (M9 review) ---------------------------------
 * `gen_docs --check-quotes docs/QUOTES.md` (part of `make check-docs`): the
 * quote audit and the CONF_* fields must agree. Every phrase of
 * keywords.def has exactly one row in QUOTES.md's per-film tables (the
 * rows of 8 or more cells whose first cell is the `PHRASE`), its Verdict
 * cell (the fifth) is the name of its CONF_* (VERIFIED, CLOSE, PARAPHRASE,
 * INVENTED), every such row names a phrase of keywords.def, and the Summary
 * table's rows (`| VERDICT | 1.x | 2 | total |`) are the counts by
 * verdict and SINCE_*. Exit 0 when they agree, 1 otherwise (each mismatch
 * on stderr). */

static const char *conf_verdict(KeywordConfidence c) {
    switch (c) {
    case CONF_V: return "VERIFIED";
    case CONF_L: return "CLOSE";
    case CONF_P: return "PARAPHRASE";
    case CONF_I: return "INVENTED";
    }
    return "?";
}

#define QUOTE_MAX_CELLS 16

/* Split a table row `| a | b \| c | d |` into trimmed cells (an escaped
 * `\|` is not a separator); the text is modified in place. Returns the
 * count of cells between the outer bars. */
static size_t split_row(char *line, char **cells) {
    size_t n = 0;
    char *p = line, *start;
    if (*p != '|') return 0;
    start = ++p;
    for (; *p; p++) {
        if (*p == '\\' && p[1] == '|') {
            p++;
            continue;
        }
        if (*p != '|') continue;
        *p = '\0';
        if (n < QUOTE_MAX_CELLS) {
            char *b = start, *e = p;
            while (*b == ' ') b++;
            while (e > b && e[-1] == ' ') e--;
            *e = '\0';
            cells[n++] = b;
        }
        start = p + 1;
    }
    return n;
}

static int quotes_main(const char *path) {
    size_t len, i, k, nrows = 0, cap = 0;
    char *text = read_text(path, &len), *line, *next;
    struct QuoteRow {
        char *phrase, *verdict;
        bool used;
    } *rows = NULL;
    long counts[4][2] = {{0}}, summary[4][3];
    bool have_summary[4] = {false, false, false, false};
    int bad = 0;
    if (!text) {
        fprintf(stderr, "check-quotes: cannot read %s: %s\n", path, strerror(errno));
        return 1;
    }
    for (line = text; line && *line; line = next) {
        char *cells[QUOTE_MAX_CELLS];
        size_t n;
        next = strchr(line, '\n');
        if (next) *next++ = '\0';
        if (line[0] != '|') continue;
        n = split_row(line, cells);
        if (n == 4) {
            for (k = 0; k < 4; k++)
                if (strcmp(cells[0], conf_verdict((KeywordConfidence)k)) == 0) {
                    have_summary[k] = true;
                    summary[k][0] = strtol(cells[1], NULL, 10);
                    summary[k][1] = strtol(cells[2], NULL, 10);
                    summary[k][2] = strtol(cells[3], NULL, 10);
                }
            continue;
        }
        if (n < 8 || cells[0][0] != '`') continue;
        {
            size_t pl = strlen(cells[0]);
            if (pl < 3 || cells[0][pl - 1] != '`') continue;
            cells[0][pl - 1] = '\0';
        }
        if (nrows == cap) {
            cap = cap ? cap * 2 : 128;
            rows = realloc(rows, cap * sizeof *rows);
            if (!rows) fail("out of memory");
        }
        rows[nrows].phrase = cells[0] + 1;
        rows[nrows].verdict = cells[4];
        rows[nrows].used = false;
        nrows++;
    }
    for (i = 0; i < NKEYWORDS; i++) {
        const Keyword *kw = &KEYWORDS[i];
        size_t found = 0, at = 0;
        for (k = 0; k < nrows; k++)
            if (strcmp(rows[k].phrase, kw->phrase) == 0) {
                found++;
                at = k;
                rows[k].used = true;
            }
        if (found != 1) {
            fprintf(stderr, "check-quotes: `%s` has %zu rows in %s (want 1)\n", kw->phrase, found, path);
            bad = 1;
            continue;
        }
        if (strcmp(rows[at].verdict, conf_verdict(kw->conf)) != 0) {
            fprintf(stderr, "check-quotes: `%s` is %s in %s but %s in keywords.def\n", kw->phrase, rows[at].verdict,
                    path, conf_verdict(kw->conf));
            bad = 1;
        }
        counts[kw->conf][kw->since == SINCE_T1 ? 0 : 1]++;
    }
    for (k = 0; k < nrows; k++)
        if (!rows[k].used) {
            fprintf(stderr, "check-quotes: %s audits `%s`, which is not a phrase of keywords.def\n", path,
                    rows[k].phrase);
            bad = 1;
        }
    for (k = 0; k < 4; k++) {
        long t1 = counts[k][0], t2 = counts[k][1];
        if (!have_summary[k]) {
            fprintf(stderr, "check-quotes: %s has no Summary row for %s\n", path, conf_verdict((KeywordConfidence)k));
            bad = 1;
        } else if (summary[k][0] != t1 || summary[k][1] != t2 || summary[k][2] != t1 + t2) {
            fprintf(stderr, "check-quotes: the Summary row %s says %ld | %ld | %ld, keywords.def has %ld | %ld | %ld\n",
                    conf_verdict((KeywordConfidence)k), summary[k][0], summary[k][1], summary[k][2], t1, t2, t1 + t2);
            bad = 1;
        }
    }
    if (!bad)
        printf("check-quotes: %s agrees with keywords.def (%zu phrases: %ld VERIFIED, %ld CLOSE, %ld PARAPHRASE, "
               "%ld INVENTED)\n",
               path, (size_t)NKEYWORDS, counts[0][0] + counts[0][1], counts[1][0] + counts[1][1],
               counts[2][0] + counts[2][1], counts[3][0] + counts[3][1]);
    free(rows);
    free(text);
    return bad;
}

/* ---- driver -------------------------------------------------------------------- */

typedef struct Output {
    const char *path;
    int (*gen)(Out *);
} Output;

static const Output OUTPUTS[] = {
    {"docs/DIAGNOSTICS.md", gen_diagnostics},
    {"docs/KEYWORDS.md", gen_keywords},
    {"docs/LANGUAGE.md", gen_language},
    {"editors/vscode/syntaxes/arnoldc.tmLanguage.json", gen_grammar},
    {"editors/vscode/package.json", gen_vscode_package},
    {"editors/vscode/language-configuration.json", gen_vscode_config},
};
#define NOUTPUTS (sizeof OUTPUTS / sizeof OUTPUTS[0])

int main(int argc, char **argv) {
    const char *dir = ".";
    size_t i;
    int a, status = 0;
    if (argc > 1 && strncmp(argv[1], "--", 2) == 0 && strstr(argv[1], "lock")) {
        check_sources();
        status = lock_main(argc, argv);
        if (status >= 0) return status;
        fputs("usage: gen_docs --lock | --check-lock FILE | --freeze-lock FILE [--allow-breaking]\n", stderr);
        return 2;
    }
    if (argc == 3 && strcmp(argv[1], "--check-quotes") == 0) {
        check_sources();
        return quotes_main(argv[2]);
    }
    for (a = 1; a < argc; a++) {
        if (strcmp(argv[a], "--list") == 0) {
            for (i = 0; i < NOUTPUTS; i++) puts(OUTPUTS[i].path);
            return 0;
        } else if (strcmp(argv[a], "--out") == 0 && a + 1 < argc) {
            dir = argv[++a];
        } else {
            fputs("usage: gen_docs [--out DIR] | --list | --check-quotes QUOTES.md | --lock | --check-lock FILE | "
                  "--freeze-lock FILE [--allow-breaking]\n",
                  stderr);
            return 2;
        }
    }
    check_sources();
    for (i = 0; i < NOUTPUTS; i++) {
        Out o = {0};
        if (OUTPUTS[i].gen(&o) != 0 || write_out(dir, OUTPUTS[i].path, &o) != 0) status = 1;
        free(o.data);
    }
    return status;
}
