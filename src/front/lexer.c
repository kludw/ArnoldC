/* lexer.c - pull lexer (§4.1).
 *
 * Scanning rules, in the order lex_scan tries them:
 *   - horizontal whitespace (' ', '\t', '\r', '\v', '\f') is skipped;
 *   - '\n' ends a logical line: TK_NEWLINE, unless the line is empty (blank
 *     lines and leading blank lines produce nothing) or we are inside ( [ {;
 *   - `//` starts a comment that runs to the end of the line;
 *   - a word ([A-Za-z_][A-Za-z0-9_]*, plus an apostrophe between two letters)
 *     is matched against the keyword trie, longest match first, word by word;
 *     in-phrase punctuation (',') is a trie edge; a missing ',' is accepted
 *     with W0002. With no complete phrase the first word alone becomes an
 *     identifier (so a variable named GET works);
 *   - '@' starts an @-literal (@NO PROBLEMO, @I LIED);
 *   - digits start an integer literal (decimal only in M0);
 *   - '"' starts a string literal with C escapes. Raw newlines are allowed
 *     inside a literal because 1.x accepted them;
 *   - punctuation and symbol operators;
 *   - anything else is an error (E0003 for non-ASCII, E0006 otherwise).
 *
 * At end of input a TK_NEWLINE is synthesised if the last line had tokens
 * but no '\n', so every logical line, including the last, ends with
 * TK_NEWLINE before TK_EOF.
 */
#include "front/lexer.h"

#include <string.h>

#include "compiler.h"
#include "front/trie.h"
#include "util/utf8.h"
#include "util/vec.h"

/* ------------------------------------------------------------ keywords -- */

/* KeywordInfo.nwords cannot be computed from the phrase in a constant
 * initializer (C has no constant-expression string indexing), and a lazily
 * filled table would be a mutable global. So each phrase's word count is an
 * enum constant named after its token: a keywords.def entry without one here
 * fails to compile, and tests/unit/test_lexer.c checks every count against
 * its phrase. */
enum {
    KW_NWORDS_ITS_SHOWTIME = 2,
    KW_NWORDS_YOU_HAVE_BEEN_TERMINATED = 4,
    KW_NWORDS_LISTEN_TO_ME_VERY_CAREFULLY = 5,
    KW_NWORDS_I_NEED_YOUR_CLOTHES_YOUR_BOOTS_AND_YOUR_MOTORCYCLE = 9,
    KW_NWORDS_GIVE_THESE_PEOPLE_AIR = 4,
    KW_NWORDS_ILL_BE_BACK = 3,
    KW_NWORDS_HASTA_LA_VISTA_BABY = 4,
    KW_NWORDS_HEY_CHRISTMAS_TREE = 3,
    KW_NWORDS_YOU_SET_US_UP = 4,
    KW_NWORDS_TALK_TO_THE_HAND = 4,
    KW_NWORDS_GET_TO_THE_CHOPPER = 4,
    KW_NWORDS_HERE_IS_MY_INVITATION = 4,
    KW_NWORDS_ENOUGH_TALK = 2,
    KW_NWORDS_DO_IT_NOW = 3,
    KW_NWORDS_GET_YOUR_ASS_TO_MARS = 5,
    KW_NWORDS_I_WANT_TO_ASK_YOU_A_BUNCH_OF_QUESTIONS_AND_I_WANT_TO_HAVE_THEM_ANSWERED_IMMEDIATELY = 17,
    KW_NWORDS_BECAUSE_IM_GOING_TO_SAY_PLEASE = 6,
    KW_NWORDS_BULLSHIT = 1,
    KW_NWORDS_YOU_HAVE_NO_RESPECT_FOR_LOGIC = 6,
    KW_NWORDS_STICK_AROUND = 2,
    KW_NWORDS_CHILL = 1,
    KW_NWORDS_GET_UP = 2,
    KW_NWORDS_GET_DOWN = 2,
    KW_NWORDS_YOURE_FIRED = 2,
    KW_NWORDS_HE_HAD_TO_SPLIT = 4,
    KW_NWORDS_I_LET_HIM_GO = 4,
    KW_NWORDS_YOU_ARE_NOT_YOU_YOU_ARE_ME = 7,
    KW_NWORDS_LET_OFF_SOME_STEAM_BENNET = 5,
    KW_NWORDS_KNOCK_KNOCK = 2,
    KW_NWORDS_CONSIDER_THAT_A_DIVORCE = 4,
    KW_NWORDS_AT_NO_PROBLEMO = 2,
    KW_NWORDS_AT_I_LIED = 2,
    KW_NWORDS_WHAT_THE_FUCK_DID_I_DO_WRONG = 7
};

static const KeywordInfo keyword_table[] = {
#define X(tok, phrase, cls, since, conf, doc) {TK_##tok, #tok, phrase, cls, since, conf, doc, KW_NWORDS_##tok},
#include "front/keywords.def"
#undef X
};

static const char *const keyword_describe_table[] = {
#define X(tok, phrase, cls, since, conf, doc) "`" phrase "`",
#include "front/keywords.def"
#undef X
};

_Static_assert(sizeof keyword_table / sizeof keyword_table[0] == TK_KEYWORD_COUNT,
               "keyword table out of sync with the token enum");

static const KeywordInfo *keyword_entry(TokenKind k) { return &keyword_table[k - TK_KW_FIRST_ - 1]; }

const KeywordInfo *keyword_info(TokenKind k) {
    if (!tk_is_keyword(k)) return NULL;
    return keyword_entry(k);
}

/* A single-word phrase is soft (BULLSHIT, CHILL). */
bool keyword_is_soft(TokenKind k) { return tk_is_keyword(k) && keyword_entry(k)->nwords == 1; }

const char *token_kind_name(TokenKind k) {
    switch (k) {
    case TK_NONE: return "NONE";
    case TK_EOF: return "EOF";
    case TK_NEWLINE: return "NEWLINE";
    case TK_ERROR: return "ERROR";
    case TK_IDENT: return "IDENT";
    case TK_INT: return "INT";
    case TK_STRING: return "STRING";
    case TK_CHAR: return "CHAR";
    case TK_LPAREN: return "LPAREN";
    case TK_RPAREN: return "RPAREN";
    case TK_LBRACKET: return "LBRACKET";
    case TK_RBRACKET: return "RBRACKET";
    case TK_LBRACE: return "LBRACE";
    case TK_RBRACE: return "RBRACE";
    case TK_COMMA: return "COMMA";
    case TK_DOT: return "DOT";
    case TK_COLON: return "COLON";
    case TK_ELLIPSIS: return "ELLIPSIS";
    case TK_PLUS: return "PLUS";
    case TK_MINUS: return "MINUS";
    case TK_STAR: return "STAR";
    case TK_SLASH: return "SLASH";
    case TK_PERCENT: return "PERCENT";
    case TK_AMP: return "AMP";
    case TK_PIPE: return "PIPE";
    case TK_CARET: return "CARET";
    case TK_TILDE: return "TILDE";
    case TK_BANG: return "BANG";
    case TK_EQEQ: return "EQEQ";
    case TK_NE: return "NE";
    case TK_LT: return "LT";
    case TK_LE: return "LE";
    case TK_GT: return "GT";
    case TK_GE: return "GE";
    case TK_SHL: return "SHL";
    case TK_SHR: return "SHR";
    case TK_ANDAND: return "ANDAND";
    case TK_OROR: return "OROR";
    case TK_KW_FIRST_:
    case TK_KW_LAST_:
    case TK_COUNT: return "?";
    default: break;
    }
    if (tk_is_keyword(k)) return keyword_entry(k)->name;
    return "?";
}

const char *token_kind_describe(TokenKind k) {
    switch (k) {
    case TK_NONE: return "nothing";
    case TK_EOF: return "end of file";
    case TK_NEWLINE: return "end of line";
    case TK_ERROR: return "invalid token";
    case TK_IDENT: return "identifier";
    case TK_INT: return "integer literal";
    case TK_STRING: return "string literal";
    case TK_CHAR: return "character literal";
    case TK_LPAREN: return "`(`";
    case TK_RPAREN: return "`)`";
    case TK_LBRACKET: return "`[`";
    case TK_RBRACKET: return "`]`";
    case TK_LBRACE: return "`{`";
    case TK_RBRACE: return "`}`";
    case TK_COMMA: return "`,`";
    case TK_DOT: return "`.`";
    case TK_COLON: return "`:`";
    case TK_ELLIPSIS: return "`...`";
    case TK_PLUS: return "`+`";
    case TK_MINUS: return "`-`";
    case TK_STAR: return "`*`";
    case TK_SLASH: return "`/`";
    case TK_PERCENT: return "`%`";
    case TK_AMP: return "`&`";
    case TK_PIPE: return "`|`";
    case TK_CARET: return "`^`";
    case TK_TILDE: return "`~`";
    case TK_BANG: return "`!`";
    case TK_EQEQ: return "`==`";
    case TK_NE: return "`!=`";
    case TK_LT: return "`<`";
    case TK_LE: return "`<=`";
    case TK_GT: return "`>`";
    case TK_GE: return "`>=`";
    case TK_SHL: return "`<<`";
    case TK_SHR: return "`>>`";
    case TK_ANDAND: return "`&&`";
    case TK_OROR: return "`||`";
    case TK_KW_FIRST_:
    case TK_KW_LAST_:
    case TK_COUNT: return "?";
    default: break;
    }
    if (tk_is_keyword(k)) return keyword_describe_table[k - TK_KW_FIRST_ - 1];
    return "?";
}

/* ------------------------------------------------------- char classes -- */

static bool is_alpha(int ch) { return (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z'); }
static bool is_digit(int ch) { return ch >= '0' && ch <= '9'; }
static bool is_ident_start(int ch) { return is_alpha(ch) || ch == '_'; }
static bool is_ident_char(int ch) { return is_alpha(ch) || is_digit(ch) || ch == '_'; }
static bool is_hspace(int ch) { return ch == ' ' || ch == '\t' || ch == '\r' || ch == '\v' || ch == '\f'; }
static bool is_space(int ch) { return is_hspace(ch) || ch == '\n'; }
static bool is_hex(int ch) { return is_digit(ch) || (ch >= 'a' && ch <= 'f') || (ch >= 'A' && ch <= 'F'); }
static int hex_val(int ch) {
    if (is_digit(ch)) return ch - '0';
    if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
    return ch - 'A' + 10;
}
/* Punctuation that can be an edge inside a phrase. */
static bool is_phrase_punct(int ch) { return ch == ',' || ch == '!'; }

static bool valid_identifier(const char *s, size_t n) {
    size_t i;
    if (n == 0 || !is_ident_start((unsigned char)s[0])) return false;
    for (i = 1; i < n; i++)
        if (!is_ident_char((unsigned char)s[i])) return false;
    return true;
}

/* ----------------------------------------------------------- helpers -- */

static int at(const Lexer *lx, uint32_t i) { return i < lx->src->len ? (unsigned char)lx->src->text[i] : -1; }

static Span sp(const Lexer *lx, uint32_t lo, uint32_t hi) { return span_make(lx->src->id, lo, hi); }

static Token make_tok(TokenKind k, Span s) {
    Token t;
    memset(&t, 0, sizeof t);
    t.kind = k;
    t.nwords = 1;
    t.span = s;
    return t;
}

/* End of a word starting at `i` (which must be an ident-start character or
 * '@'): [A-Za-z0-9_]* plus apostrophes that sit between two letters. */
static uint32_t scan_word(const Lexer *lx, uint32_t i) {
    if (at(lx, i) == '@') i++;
    for (;;) {
        int ch = at(lx, i);
        if (ch >= 0 && is_ident_char(ch)) {
            i++;
        } else if (ch == '\'' && i > 0 && is_alpha(at(lx, i - 1)) && is_alpha(at(lx, i + 1))) {
            i++;
        } else {
            return i;
        }
    }
}

static StrId lx_intern(Lexer *lx, uint32_t lo, uint32_t hi) {
    return intern(&lx->c->strs, lx->src->text + lo, hi - lo);
}

/* Description of the character at i for messages: "`#`", "byte 0x01". */
static const char *describe_char(Lexer *lx, uint32_t i) {
    int ch = at(lx, i);
    if (ch > 0x20 && ch < 0x7f) return arena_printf(&lx->c->arena, "`%c`", ch);
    if (ch == 0) return "NUL byte";
    return arena_printf(&lx->c->arena, "byte 0x%02X", (unsigned)ch);
}

/* -------------------------------------------------------------- words -- */

#define LEX_MAX_PHRASE_EDGES 64
#define LEX_MAX_MISSING 8

/* First phrase in keywords.def whose first word is `w` (for help texts). */
static const char *phrase_starting_with(Lexer *lx, StrId w) {
    size_t i, n = intern_len(w);
    (void)lx;
    for (i = 0; i < TK_KEYWORD_COUNT; i++) {
        const char *p = keyword_table[i].phrase;
        if (strncmp(p, w, n) == 0 && (p[n] == ' ' || p[n] == ',' || p[n] == '\0')) return p;
    }
    return NULL;
}

/* Word or phrase starting at lx->pos (an ident-start character or '@'). */
static Token lex_word(Lexer *lx) {
    const Trie *t = lx->trie;
    uint32_t start = lx->pos;
    uint32_t first_end = scan_word(lx, start);
    Span edges[LEX_MAX_PHRASE_EDGES];
    uint32_t missing_at[LEX_MAX_MISSING];
    StrId missing_what[LEX_MAX_MISSING];
    unsigned nmissing = 0;
    unsigned nedges = 0;
    TrieNodeId node = TRIE_ROOT;
    uint32_t lo = start, hi = first_end; /* current edge candidate */
    /* best complete phrase so far */
    TokenKind best = TK_NONE;
    unsigned best_edges = 0, best_missing = 0;
    uint32_t best_end = 0;
    Token tok;

    for (;;) {
        StrId w = lx_intern(lx, lo, hi);
        TrieNodeId next = trie_step(t, node, w);
        if (next == TRIE_NONE && nedges > 0 && is_ident_start(at(lx, lo))) {
            /* A missing punctuation edge: VISTA BABY for VISTA, BABY. */
            const TrieNode *n = &t->nodes[node];
            size_t i;
            for (i = 0; i < vec_len(n->edges); i++) {
                StrId lab = n->edges[i].word;
                TrieNodeId via;
                if (!is_phrase_punct((unsigned char)lab[0]) || lab[1] != '\0') continue;
                via = trie_step(t, n->edges[i].child, w);
                if (via != TRIE_NONE && nmissing < LEX_MAX_MISSING) {
                    missing_at[nmissing] = edges[nedges - 1].hi;
                    missing_what[nmissing] = lab;
                    nmissing++;
                    next = via;
                    break;
                }
            }
        }
        if (next == TRIE_NONE || nedges >= LEX_MAX_PHRASE_EDGES) break;
        edges[nedges++] = sp(lx, lo, hi);
        node = next;
        if (trie_terminal(t, node) != TK_NONE) {
            best = trie_terminal(t, node);
            best_edges = nedges;
            best_missing = nmissing;
            best_end = hi;
        }
        /* next edge candidate: optional horizontal blanks, then punctuation
         * or a word (a word needs a separator, which the maximal word scan
         * guarantees). */
        {
            uint32_t q = hi;
            int ch;
            while (at(lx, q) == ' ' || at(lx, q) == '\t') q++;
            ch = at(lx, q);
            if (ch >= 0 && is_phrase_punct(ch)) {
                lo = q;
                hi = q + 1;
            } else if (ch >= 0 && is_ident_start(ch)) {
                lo = q;
                hi = scan_word(lx, q);
            } else {
                break;
            }
        }
    }

    if (best != TK_NONE) {
        Span *ws = ARENA_NEW_ARRAY(&lx->c->arena, Span, best_edges);
        unsigned i;
        memcpy(ws, edges, sizeof(Span) * best_edges);
        tok = make_tok(best, sp(lx, start, best_end));
        tok.nwords = (uint16_t)best_edges;
        tok.word_spans = ws;
        if (best_missing > 0) {
            tok.flags |= TF_MISSING_PUNCT;
            for (i = 0; i < best_missing; i++) {
                /* the word right before the missing punctuation */
                Span before = sp(lx, missing_at[i], missing_at[i]);
                Diagnostic *d;
                unsigned k;
                for (k = 0; k < best_edges; k++)
                    if (ws[k].hi == missing_at[i]) before = ws[k];
                d = diag_report(&lx->c->diag, DIAG_W0002, before, "%s is missing its `%s`",
                                token_kind_describe(best), missing_what[i]);
                diag_primary_label(&lx->c->diag, d, "expected `%s` after this word", missing_what[i]);
                diag_help(&lx->c->diag, d, "write it as %s", token_kind_describe(best));
                diag_fixit(&lx->c->diag, d, sp(lx, missing_at[i], missing_at[i]), missing_what[i]);
            }
        }
        lx->pos = best_end;
        return tok;
    }

    /* No phrase: back off to the first word alone. */
    lx->pos = first_end;
    if (at(lx, start) == '@') {
        StrId w = lx_intern(lx, start, first_end);
        Diagnostic *d;
        tok = make_tok(TK_ERROR, sp(lx, start, first_end));
        if (first_end == start + 1) {
            d = diag_report(&lx->c->diag, DIAG_E0009, tok.span, "expected an @-literal after `@`");
            diag_help(&lx->c->diag, d, "the @-literals are `@NO PROBLEMO` (true) and `@I LIED` (false)");
        } else if (is_alpha(at(lx, start + 1)) && at(lx, start + 1) >= 'a') {
            d = diag_report(&lx->c->diag, DIAG_E0009, tok.span, "unknown intrinsic `%s`", w);
            diag_note(&lx->c->diag, d, span_none(), "intrinsics are not supported yet in this milestone");
        } else {
            const char *p = phrase_starting_with(lx, w);
            d = diag_report(&lx->c->diag, DIAG_E0009, tok.span, "unknown @-literal `%s`", w);
            if (p)
                diag_help(&lx->c->diag, d, "did you mean `%s`?", p);
            else
                diag_help(&lx->c->diag, d, "the @-literals are `@NO PROBLEMO` (true) and `@I LIED` (false)");
        }
        return tok;
    }
    {
        /* An apostrophe word that does not start a complete phrase (IT'S
         * alone, DON'T) is not an identifier. */
        uint32_t i;
        for (i = start; i < first_end; i++) {
            if (at(lx, i) == '\'') {
                StrId w = lx_intern(lx, start, first_end);
                const char *p = phrase_starting_with(lx, w);
                Diagnostic *d;
                tok = make_tok(TK_ERROR, sp(lx, start, first_end));
                d = diag_report(&lx->c->diag, DIAG_E0006, sp(lx, i, i + 1), "unexpected character `'` in `%s`", w);
                diag_primary_label(&lx->c->diag, d, "apostrophes only appear inside keyword phrases");
                if (p) diag_help(&lx->c->diag, d, "did you mean `%s`?", p);
                return tok;
            }
        }
    }
    tok = make_tok(TK_IDENT, sp(lx, start, first_end));
    tok.v.s = lx_intern(lx, start, first_end);
    return tok;
}

/* ------------------------------------------------------------ numbers -- */

static Token lex_number(Lexer *lx) {
    uint32_t start = lx->pos, i = start, end;
    uint64_t v = 0;
    bool overflow = false;
    Token tok;
    while (is_digit(at(lx, i))) {
        unsigned d = (unsigned)(at(lx, i) - '0');
        if (v > (UINT64_MAX - d) / 10) overflow = true;
        v = v * 10 + d;
        i++;
    }
    end = i;
    /* float-looking: 1.5, 1e9, 1.5e-3 */
    if ((at(lx, end) == '.' && is_digit(at(lx, end + 1))) ||
        ((at(lx, end) == 'e' || at(lx, end) == 'E') &&
         (is_digit(at(lx, end + 1)) || ((at(lx, end + 1) == '+' || at(lx, end + 1) == '-') && is_digit(at(lx, end + 2)))))) {
        if (at(lx, end) == '.') {
            end++;
            while (is_digit(at(lx, end))) end++;
        }
        if (at(lx, end) == 'e' || at(lx, end) == 'E') {
            end++;
            if (at(lx, end) == '+' || at(lx, end) == '-') end++;
        }
        while (is_ident_char(at(lx, end))) end++;
        lx->pos = end;
        tok = make_tok(TK_ERROR, sp(lx, start, end));
        diag_report(&lx->c->diag, DIAG_E0199, tok.span, "floating-point literals are not supported yet in this milestone");
        return tok;
    }
    if (is_ident_char(at(lx, end))) {
        /* digits run into letters or '_': 0x1F, 0b101, 1_000, 1VAR */
        Diagnostic *d;
        bool hexbin = end == start + 1 && at(lx, start) == '0' &&
                      (at(lx, end) == 'x' || at(lx, end) == 'X' || at(lx, end) == 'b' || at(lx, end) == 'B');
        bool separators = true;
        while (is_ident_char(at(lx, end))) {
            if (!is_digit(at(lx, end)) && at(lx, end) != '_') separators = false;
            end++;
        }
        lx->pos = end;
        tok = make_tok(TK_ERROR, sp(lx, start, end));
        if (hexbin) {
            diag_report(&lx->c->diag, DIAG_E0199, tok.span, "%s literals are not supported yet in this milestone",
                        (at(lx, start + 1) == 'x' || at(lx, start + 1) == 'X') ? "hexadecimal" : "binary");
        } else if (separators) {
            diag_report(&lx->c->diag, DIAG_E0199, tok.span,
                        "digit separators in integer literals are not supported yet in this milestone");
        } else {
            size_t n;
            const char *s = span_text(lx->src, tok.span, &n);
            d = diag_report(&lx->c->diag, DIAG_E0012, tok.span, "malformed identifier `%.*s`", (int)n, s);
            diag_primary_label(&lx->c->diag, d, "names cannot start with a digit");
            diag_help(&lx->c->diag, d, "names must start with a letter or `_`; numbers contain only digits");
        }
        return tok;
    }
    lx->pos = end;
    if (overflow) {
        Diagnostic *d;
        tok = make_tok(TK_ERROR, sp(lx, start, end));
        d = diag_report(&lx->c->diag, DIAG_E0008, tok.span, "integer literal `%.*s` is too large",
                        (int)(end - start), lx->src->text + start);
        diag_note(&lx->c->diag, d, span_none(), "the largest integer literal is 18446744073709551615");
        return tok;
    }
    tok = make_tok(TK_INT, sp(lx, start, end));
    tok.v.i = v;
    return tok;
}

/* ------------------------------------------------------------ strings -- */

static Token lex_string(Lexer *lx) {
    Compiler *c = lx->c;
    uint32_t start = lx->pos, i = start + 1;
    uint32_t first_nl = UINT32_MAX;
    ArenaMark mark = arena_mark(&c->scratch);
    StrBuf sb;
    Token tok;
    strbuf_init(&sb, &c->scratch);
    for (;;) {
        int ch = at(lx, i);
        if (ch < 0) {
            /* unterminated */
            Diagnostic *d;
            uint32_t fix = first_nl != UINT32_MAX ? first_nl : lx->src->len;
            lx->pos = lx->src->len;
            tok = make_tok(TK_ERROR, sp(lx, start, lx->src->len));
            d = diag_report(&c->diag, DIAG_E0007, sp(lx, start, start + 1), "unterminated string literal");
            diag_primary_label(&c->diag, d, "the string starts here");
            if (first_nl != UINT32_MAX)
                diag_label(&c->diag, d, sp(lx, first_nl, first_nl + 1),
                           "the string continues past the end of this line");
            diag_help(&c->diag, d, "close the string with `\"`");
            diag_fixit(&c->diag, d, sp(lx, fix, fix), "\"");
            arena_reset_to(&c->scratch, mark);
            return tok;
        }
        if (ch == '"') {
            i++;
            break;
        }
        if (ch == '\n' && first_nl == UINT32_MAX) first_nl = i;
        if (ch != '\\') {
            /* a line break inside the literal keeps the file's own bytes:
             * CRLF stays CRLF, as in 1.x (Source.mkString kept the CR) */
            if (ch == '\n' && lx->src->had_crlf && source_lf_had_cr(lx->src, i)) strbuf_push(&sb, '\r');
            strbuf_push(&sb, (char)ch);
            i++;
            continue;
        }
        /* escape sequence */
        {
            uint32_t esc = i;
            int e = at(lx, i + 1);
            i += 2;
            switch (e) {
            case 'n': strbuf_push(&sb, '\n'); break;
            case 't': strbuf_push(&sb, '\t'); break;
            case 'r': strbuf_push(&sb, '\r'); break;
            case 'a': strbuf_push(&sb, '\a'); break;
            case 'b': strbuf_push(&sb, '\b'); break;
            case 'f': strbuf_push(&sb, '\f'); break;
            case 'v': strbuf_push(&sb, '\v'); break;
            case '\\': strbuf_push(&sb, '\\'); break;
            case '"': strbuf_push(&sb, '"'); break;
            case '\'': strbuf_push(&sb, '\''); break;
            case '?': strbuf_push(&sb, '?'); break;
            case 'x': {
                unsigned v = 0, nd = 0;
                bool big = false;
                while (is_hex(at(lx, i))) {
                    v = v * 16 + (unsigned)hex_val(at(lx, i));
                    if (v > 0xFF) {
                        big = true;
                        v = 0x100;
                    }
                    nd++;
                    i++;
                }
                if (nd == 0) {
                    Diagnostic *d = diag_report(&c->diag, DIAG_E0010, sp(lx, esc, i),
                                                "`\\x` escape without hexadecimal digits");
                    diag_help(&c->diag, d, "write a byte as `\\xHH`, e.g. `\\x41`");
                } else if (big) {
                    diag_report(&c->diag, DIAG_E0010, sp(lx, esc, i), "hexadecimal escape is out of range for a byte");
                } else {
                    strbuf_push(&sb, (char)v);
                }
                break;
            }
            case 'u':
            case 'U': {
                unsigned want = e == 'u' ? 4u : 8u, nd = 0;
                uint32_t cp = 0;
                char buf[4];
                size_t n = 0;
                while (nd < want && is_hex(at(lx, i))) {
                    cp = cp * 16 + (uint32_t)hex_val(at(lx, i));
                    nd++;
                    i++;
                }
                if (nd < want) {
                    diag_report(&c->diag, DIAG_E0010, sp(lx, esc, i), "`\\%c` escape needs exactly %u hexadecimal digits",
                                e, want);
                } else if ((cp >= 0xD800 && cp <= 0xDFFF) || cp > 0x10FFFF || (n = utf8_encode(cp, buf)) == 0) {
                    diag_report(&c->diag, DIAG_E0010, sp(lx, esc, i), "`\\%c` escape is not a valid Unicode scalar value",
                                e);
                } else {
                    strbuf_append(&sb, buf, n);
                }
                break;
            }
            default:
                if (e >= '0' && e <= '7') {
                    unsigned v = (unsigned)(e - '0'), nd = 1;
                    while (nd < 3 && at(lx, i) >= '0' && at(lx, i) <= '7') {
                        v = v * 8 + (unsigned)(at(lx, i) - '0');
                        nd++;
                        i++;
                    }
                    if (v > 0xFF)
                        diag_report(&c->diag, DIAG_E0010, sp(lx, esc, i), "octal escape is out of range for a byte");
                    else
                        strbuf_push(&sb, (char)v);
                } else if (e < 0) {
                    i = esc + 1; /* let the loop report the missing quote */
                } else {
                    Diagnostic *d;
                    uint32_t ehi = esc + 2;
                    bool shown = e >= 0x20 && e < 0x7f; /* quote the escape only if it is printable */
                    if (e >= 0x80) { /* include a whole UTF-8 sequence in the span */
                        uint32_t cp;
                        size_t adv;
                        shown = utf8_decode(lx->src->text + esc + 1, lx->src->len - (esc + 1), &cp, &adv) &&
                                cp >= 0xA0;
                        ehi = esc + 1 + (uint32_t)adv;
                        i = ehi;
                    }
                    if (e == '\n') {
                        d = diag_report(&c->diag, DIAG_E0010, sp(lx, esc, esc + 1),
                                        "backslash at the end of a line inside a string literal");
                        if (first_nl == UINT32_MAX) first_nl = esc + 1;
                    } else if (shown) {
                        d = diag_report(&c->diag, DIAG_E0010, sp(lx, esc, ehi), "invalid escape sequence `\\%.*s`",
                                        (int)(ehi - esc - 1), lx->src->text + esc + 1);
                    } else {
                        d = diag_report(&c->diag, DIAG_E0010, sp(lx, esc, ehi),
                                        "invalid escape sequence: `\\` followed by byte 0x%02X", (unsigned)e);
                    }
                    diag_help(&c->diag, d, "write `\\\\` for a backslash; valid escapes are "
                                           "\\n \\t \\r \\0 \\\\ \\\" \\' \\a \\b \\f \\v \\xHH \\ooo \\uXXXX \\UXXXXXXXX");
                    strbuf_push(&sb, '\\');
                    if (e == '\n') strbuf_push(&sb, '\n');
                }
                break;
            }
        }
    }
    lx->pos = i;
    tok = make_tok(TK_STRING, sp(lx, start, i));
    tok.v.s = intern(&c->strs, sb.data ? sb.data : "", sb.len);
    arena_reset_to(&c->scratch, mark);
    {
        /* invalid UTF-8 in the raw literal: warning only, bytes pass through */
        size_t bad;
        if (!utf8_valid(lx->src->text + start + 1, i - start - 2, &bad)) {
            uint32_t b = start + 1 + (uint32_t)bad;
            Diagnostic *d = diag_report(&c->diag, DIAG_W0004, sp(lx, b, b + 1),
                                        "invalid UTF-8 in string literal (byte 0x%02X)", (unsigned)at(lx, b));
            diag_note(&c->diag, d, span_none(), "the bytes are copied into the program unchanged");
        }
    }
    return tok;
}

/* ------------------------------------------------------- punctuation -- */

/* 'c' / '\n' / '\x41' / '\101' / '\u00e9' / a UTF-8 character: a char
 * literal (M2). Returns false (nothing consumed) if `'` does not start a
 * well-formed one, so lex_symbol reports E0006 as before. */
static bool lex_char(Lexer *lx, Token *out) {
    uint32_t s = lx->pos, i = s + 1;
    int ch = at(lx, i);
    Diagnostic *d;
    if (ch < 0 || ch == '\n' || ch == '\r' || ch == '\'') return false;
    if (ch == '\\') {
        int e = at(lx, i + 1);
        if (e < 0 || e == '\n' || e == '\r') return false;
        i += 2;
        if (e == 'x' || e == 'u' || e == 'U') {
            while (is_hex(at(lx, i))) i++;
        } else if (e >= '0' && e <= '7') {
            while (i < s + 5 && at(lx, i) >= '0' && at(lx, i) <= '7') i++;
        } else if (e >= 0x80) {
            return false;
        }
    } else if (ch >= 0x80) {
        uint32_t cp;
        size_t adv;
        if (!utf8_decode(lx->src->text + i, lx->src->len - i, &cp, &adv)) return false;
        i += (uint32_t)adv;
    } else {
        i++;
    }
    if (at(lx, i) != '\'') return false;
    lx->pos = i + 1;
    *out = make_tok(TK_CHAR, sp(lx, s, i + 1));
    d = diag_report(&lx->c->diag, DIAG_E0199, out->span, "character literals are not supported yet in this milestone");
    diag_primary_label(&lx->c->diag, d, "not supported yet");
    return true;
}

static Token lex_symbol(Lexer *lx) {
    uint32_t s = lx->pos;
    int ch = at(lx, s), n1 = at(lx, s + 1);
    TokenKind k = TK_NONE;
    uint32_t len = 1;
    Token tok;
    switch (ch) {
    case '(': k = TK_LPAREN; break;
    case ')': k = TK_RPAREN; break;
    case '[': k = TK_LBRACKET; break;
    case ']': k = TK_RBRACKET; break;
    case '{': k = TK_LBRACE; break;
    case '}': k = TK_RBRACE; break;
    case ',': k = TK_COMMA; break;
    case ':': k = TK_COLON; break;
    case '.':
        if (n1 == '.' && at(lx, s + 2) == '.') k = TK_ELLIPSIS, len = 3;
        else k = TK_DOT;
        break;
    case '+': k = TK_PLUS; break;
    case '-': k = TK_MINUS; break;
    case '*': k = TK_STAR; break;
    case '/': k = TK_SLASH; break;
    case '%': k = TK_PERCENT; break;
    case '^': k = TK_CARET; break;
    case '~': k = TK_TILDE; break;
    case '&':
        if (n1 == '&') k = TK_ANDAND, len = 2;
        else k = TK_AMP;
        break;
    case '|':
        if (n1 == '|') k = TK_OROR, len = 2;
        else k = TK_PIPE;
        break;
    case '!':
        if (n1 == '=') k = TK_NE, len = 2;
        else k = TK_BANG;
        break;
    case '=':
        if (n1 == '=') k = TK_EQEQ, len = 2;
        break;
    case '<':
        if (n1 == '=') k = TK_LE, len = 2;
        else if (n1 == '<') k = TK_SHL, len = 2;
        else k = TK_LT;
        break;
    case '>':
        if (n1 == '=') k = TK_GE, len = 2;
        else if (n1 == '>') k = TK_SHR, len = 2;
        else k = TK_GT;
        break;
    default: break;
    }
    if (k == TK_NONE) {
        Diagnostic *d;
        tok = make_tok(TK_ERROR, sp(lx, s, s + 1));
        lx->pos = s + 1;
        d = diag_report(&lx->c->diag, DIAG_E0006, tok.span, "unexpected character %s", describe_char(lx, s));
        if (ch == '=')
            diag_help(&lx->c->diag, d, "assign with `GET TO THE CHOPPER`; compare with `YOU ARE NOT YOU YOU ARE ME`");
        else if (ch == ';')
            diag_help(&lx->c->diag, d, "statements end at the end of the line; no `;` is needed");
        else if (ch == '\'')
            diag_help(&lx->c->diag, d, "strings use double quotes: `\"text\"`");
        else if (ch == '#')
            diag_help(&lx->c->diag, d, "comments start with `//`");
        return tok;
    }
    lx->pos = s + len;
    tok = make_tok(k, sp(lx, s, s + len));
    if (k == TK_MINUS && is_digit(at(lx, s + 1))) tok.flags |= TF_DIGIT_AFTER;
    if (k == TK_LPAREN || k == TK_LBRACKET || k == TK_LBRACE) lx->nesting++;
    if ((k == TK_RPAREN || k == TK_RBRACKET || k == TK_RBRACE) && lx->nesting > 0) lx->nesting--;
    return tok;
}

/* `'`: a char literal if well-formed, else E0006 from lex_symbol. */
static Token lex_quote(Lexer *lx) {
    Token tok;
    memset(&tok, 0, sizeof tok);
    if (lex_char(lx, &tok)) return tok;
    return lex_symbol(lx);
}

/* ----------------------------------------------------------- non-ASCII -- */

static Token lex_non_ascii(Lexer *lx) {
    uint32_t s = lx->pos, i = s;
    uint32_t cp;
    size_t adv;
    bool valid;
    Diagnostic *d;
    Token tok;
    valid = utf8_decode(lx->src->text + s, lx->src->len - s, &cp, &adv);
    while (at(lx, i) >= 0x80) i++;
    lx->pos = i;
    tok = make_tok(TK_ERROR, sp(lx, s, i));
    if (valid) {
        d = diag_report(&lx->c->diag, DIAG_E0003, sp(lx, s, s + (uint32_t)adv),
                        "non-ASCII character `%.*s` (U+%04X) outside a string literal or comment", (int)adv,
                        lx->src->text + s, (unsigned)cp);
    } else {
        d = diag_report(&lx->c->diag, DIAG_E0003, sp(lx, s, s + 1),
                        "non-ASCII byte 0x%02X outside a string literal or comment", (unsigned)at(lx, s));
    }
    diag_help(&lx->c->diag, d, "names and keywords are ASCII; put other text inside a \"string literal\"");
    return tok;
}

/* -------------------------------------------------------------- scan -- */

static void skip_comment(Lexer *lx) {
    uint32_t s = lx->pos, i = s + 2;
    size_t bad;
    while (i < lx->src->len && lx->src->text[i] != '\n') i++;
    lx->pos = i;
    if (!utf8_valid(lx->src->text + s, i - s, &bad)) {
        uint32_t b = s + (uint32_t)bad;
        diag_report(&lx->c->diag, DIAG_W0004, sp(lx, b, b + 1), "invalid UTF-8 in comment (byte 0x%02X)",
                    (unsigned)at(lx, b));
    }
}

/* Phrases that only ever start a line (statement starters, block openers,
 * middles and closers, the banner); soft single-word phrases (BULLSHIT,
 * CHILL) are names elsewhere and do not count. */
static bool starts_logical_line(TokenKind k) {
    const KeywordInfo *ki;
    if (!tk_is_keyword(k) || keyword_is_soft(k)) return false;
    ki = keyword_info(k);
    if (!ki) return false;
    return ki->cls == KC_OPEN || ki->cls == KC_MID || ki->cls == KC_CLOSE || ki->cls == KC_STMT ||
           ki->cls == KC_BANNER;
}

static Token lex_scan(Lexer *lx) {
    const SourceFile *src = lx->src;
    Token tok;
    int ch;
    for (;;) {
        if (lx->has_stash) {
            lx->has_stash = false;
            return lx->stash;
        }
        if (lx->emitted_eof) return make_tok(TK_EOF, sp(lx, src->len, src->len));
        while (lx->pos < src->len && is_hspace((unsigned char)src->text[lx->pos])) lx->pos++;
        if (lx->pos >= src->len) {
            if (!lx->at_line_start) {
                /* last line without a final '\n' */
                lx->at_line_start = true;
                return make_tok(TK_NEWLINE, sp(lx, src->len, src->len));
            }
            lx->emitted_eof = true;
            return make_tok(TK_EOF, sp(lx, src->len, src->len));
        }
        ch = (unsigned char)src->text[lx->pos];
        if (ch == '\n') {
            uint32_t s = lx->pos++;
            if (lx->at_line_start) continue;
            if (lx->nesting > 0) {
                if (!lx->nl_suppressed) lx->nl_pos = s;
                lx->nl_suppressed = true;
                continue;
            }
            lx->at_line_start = true;
            return make_tok(TK_NEWLINE, sp(lx, s, s + 1));
        }
        if (ch == '/' && at(lx, lx->pos + 1) == '/') {
            skip_comment(lx);
            continue;
        }
        break;
    }
    {
        uint32_t s = lx->pos;
        if (is_ident_start(ch) || ch == '@') tok = lex_word(lx);
        else if (is_digit(ch)) tok = lex_number(lx);
        else if (ch == '"') tok = lex_string(lx);
        else if (ch >= 0x80) tok = lex_non_ascii(lx);
        else if (ch == '\'') tok = lex_quote(lx);
        else tok = lex_symbol(lx);
        if (s == 0 || is_space((unsigned char)src->text[s - 1])) tok.flags |= TF_SPACE_BEFORE;
        if (lx->at_line_start) tok.flags |= TF_LINE_START;
        lx->at_line_start = false;
        if (lx->nl_suppressed) {
            lx->nl_suppressed = false;
            if (starts_logical_line(tok.kind)) {
                /* An unclosed bracket must not swallow the next statement. */
                lx->nesting = 0;
                tok.flags |= TF_LINE_START;
                lx->stash = tok;
                lx->has_stash = true;
                return make_tok(TK_NEWLINE, sp(lx, lx->nl_pos, lx->nl_pos + 1));
            }
        }
    }
    return tok;
}

/* ---------------------------------------------------------------- API -- */

void lexer_init(Lexer *lx, struct Compiler *c, const SourceFile *src) {
    memset(lx, 0, sizeof *lx);
    lx->c = c;
    lx->src = src;
    lx->trie = trie_get(c);
    lx->pos = 0;
    lx->nesting = 0;
    lx->at_line_start = true;
    lx->emitted_eof = false;
    lx->pending = NULL;
    lx->npeeked = 0;
}

Token lexer_next(Lexer *lx) {
    Token t;
    if (vec_len(lx->pending) > 0) return vec_pop(lx->pending);
    if (lx->npeeked > 0) {
        unsigned i;
        t = lx->peeked[0];
        for (i = 1; i < lx->npeeked; i++) lx->peeked[i - 1] = lx->peeked[i];
        lx->npeeked--;
        return t;
    }
    return lex_scan(lx);
}

const Token *lexer_peek(Lexer *lx, unsigned k) {
    size_t np = vec_len(lx->pending);
    unsigned k2;
    if (k < np) return &lx->pending[np - 1 - k];
    k2 = (unsigned)(k - np);
    if (k2 >= LEX_MAX_PEEK) k2 = LEX_MAX_PEEK - 1; /* contract: k < LEX_MAX_PEEK */
    while (lx->npeeked <= k2) lx->peeked[lx->npeeked++] = lex_scan(lx);
    return &lx->peeked[k2];
}

void lexer_push_front(Lexer *lx, const Token *toks, size_t n) {
    size_t i;
    for (i = n; i > 0; i--) vec_push(&lx->c->arena, lx->pending, toks[i - 1]);
}

Token *lex_resplit(struct Compiler *c, const Token *tok, size_t *count) {
    const SourceFile *src = source_get(&c->sources, tok->span.file);
    Token *out;
    size_t i, n;
    bool reported = false;
    if (!tk_is_keyword(tok->kind) || !tok->word_spans || !src) {
        out = ARENA_NEW(&c->arena, Token);
        *out = *tok;
        *count = 1;
        return out;
    }
    n = tok->nwords;
    out = ARENA_NEW_ARRAY(&c->arena, Token, n);
    for (i = 0; i < n; i++) {
        Span s = tok->word_spans[i];
        size_t len;
        const char *text = span_text(src, s, &len);
        Token t = make_tok(TK_ERROR, s);
        t.flags = TF_RESPLIT;
        if (i == 0) t.flags |= (uint16_t)(tok->flags & (TF_SPACE_BEFORE | TF_LINE_START));
        else if (s.lo > 0 && is_space((unsigned char)src->text[s.lo - 1])) t.flags |= TF_SPACE_BEFORE;
        if (valid_identifier(text, len)) {
            t.kind = TK_IDENT;
            t.v.s = intern(&c->strs, text, len);
        } else if (len == 1 && text[0] == ',') {
            t.kind = TK_COMMA;
        } else if (len == 1 && text[0] == '!') {
            t.kind = TK_BANG;
        } else if (!reported) {
            Diagnostic *d;
            reported = true;
            d = diag_report(&c->diag, DIAG_E0011, s, "%s cannot be used as identifiers: `%.*s` is not a valid name",
                            token_kind_describe(tok->kind), (int)len, text);
            diag_primary_label(&c->diag, d, "not an identifier");
            diag_label(&c->diag, d, tok->span, "this phrase is in a position that only takes names");
            diag_help(&c->diag, d, "names are letters, digits and `_`, starting with a letter or `_`");
        }
        out[i] = t;
    }
    *count = n;
    return out;
}

void lex_dump_tokens(struct Compiler *c, const SourceFile *src, StrBuf *out) {
    Lexer lx;
    lexer_init(&lx, c, src);
    for (;;) {
        Token t = lexer_next(&lx);
        LineCol a = source_line_col(src, t.span.lo), b = source_line_col(src, t.span.hi);
        strbuf_printf(out, "%u:%u-%u:%u %s", (unsigned)a.line, (unsigned)a.col, (unsigned)b.line, (unsigned)b.col,
                      token_kind_name(t.kind));
        if (tk_is_keyword(t.kind)) {
            unsigned i;
            strbuf_printf(out, " \"%s\" words=", keyword_entry(t.kind)->phrase);
            for (i = 0; i < t.nwords; i++) {
                LineCol w = source_line_col(src, t.word_spans[i].lo);
                strbuf_printf(out, "%s%u:%u", i ? "," : "", (unsigned)w.line, (unsigned)w.col);
            }
            if (t.flags & TF_MISSING_PUNCT) strbuf_puts(out, " missing-punct");
        } else if (t.kind == TK_IDENT) {
            strbuf_printf(out, " %s", t.v.s);
        } else if (t.kind == TK_INT) {
            strbuf_printf(out, " %llu", (unsigned long long)t.v.i);
        } else if (t.kind == TK_STRING) {
            strbuf_puts(out, " \"");
            strbuf_append_escaped(out, t.v.s, intern_len(t.v.s), ESC_SHOW);
            strbuf_push(out, '"');
        } else if (t.kind == TK_MINUS) {
            if (t.flags & TF_SPACE_BEFORE) strbuf_puts(out, " space-before");
            if (t.flags & TF_DIGIT_AFTER) strbuf_puts(out, " digit-after");
        }
        strbuf_push(out, '\n');
        if (t.kind == TK_EOF) break;
    }
}
