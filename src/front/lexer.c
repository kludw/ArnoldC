/* lexer.c - pull lexer (§4.1).
 *
 * Scanning rules, in the order lex_scan tries them:
 *   - horizontal whitespace (' ', '\t', '\r', '\v', '\f') is skipped;
 *   - '\n' ends a logical line: TK_NEWLINE, unless the line is empty (blank
 *     lines and leading blank lines produce nothing) or we are inside ( [ {;
 *   - `//` starts a comment that runs to the end of the line;
 *   - a word ([A-Za-z_][A-Za-z0-9_]*, plus an apostrophe between two letters)
 *     is matched against the keyword trie, longest match first, word by word;
 *     in-phrase punctuation (',' '!') is a trie edge; a missing ',' or '!'
 *     is accepted with W0002. With no complete phrase the first word alone becomes an
 *     identifier (so a variable named GET works);
 *     `SHUT UP` (a comment) also takes the rest of its line as its text;
 *   - '@' starts an @-literal (@NO PROBLEMO, @I LIED) or, followed by a
 *     lowercase letter or '_', an intrinsic (@min, @max);
 *   - digits start an integer literal: decimal, 0x hex or 0b binary, with
 *     `_` separators between digits (lex_number), or (M3) a decimal
 *     floating-point literal `1.5` / `1e9` / `2.5e-3` (lex_float); `1.` and
 *     `.5` are E0014 (write `1.0` / `0.5`), hexadecimal floats E0008;
 *   - '"' starts a string literal with C escapes. Raw newlines are allowed
 *     inside a literal because 1.x accepted them;
 *   - '\'' starts a char literal when a closing '\'' follows on the line;
 *   - punctuation and symbol operators, maximal munch (`<<` before `<=`
 *     before `<`); '-' is always TK_MINUS, flagged TF_SPACE_BEFORE /
 *     TF_DIGIT_AFTER (negative literals are the parser's business);
 *   - anything else is an error (E0003 for non-ASCII, E0006 otherwise).
 *
 * At end of input a TK_NEWLINE is synthesised if the last line had tokens
 * but no '\n', so every logical line, including the last, ends with
 * TK_NEWLINE before TK_EOF.
 */
#include "front/lexer.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "compiler.h"
#include "diag/suggest.h"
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
    KW_NWORDS_WHAT_THE_FUCK_DID_I_DO_WRONG = 7,
    /* M2 */
    KW_NWORDS_BULLSHIT_BECAUSE_IM_GOING_TO_SAY_PLEASE = 7,
    KW_NWORDS_ITS_TURBO_TIME = 3,
    KW_NWORDS_HELL_LIVE = 2,
    KW_NWORDS_WHISPER_TO_THE_HAND = 4,
    KW_NWORDS_DILLON_YOU_SON_OF_A_BITCH = 6, /* space-separated: "DILLON!" is one */
    KW_NWORDS_SHUT_UP = 2,
    KW_NWORDS_ITS_NOT_A_TUMOR = 4,
    KW_NWORDS_YOU_HIT_LIKE_A_VEGETARIAN = 5,
    KW_NWORDS_IM_AN_OBSOLETE_DESIGN = 4,
    KW_NWORDS_IM_OLD_NOT_OBSOLETE = 4,
    KW_NWORDS_THEY_WERE_ALL_BAD = 4,
    KW_NWORDS_COOL_PARTY = 2,
    KW_NWORDS_ONLY_THEIR_MOTHER_CAN_TELL_THEM_APART = 7,
    KW_NWORDS_WHAT_A_HOTHEAD = 3,
    KW_NWORDS_EVERYBODY_CHILL = 2,
    KW_NWORDS_NOT_TO_BE = 3,
    KW_NWORDS_TONIGHT_HELL_FREEZES_OVER = 4,
    KW_NWORDS_IF_IT_BLEEDS = 3,
    KW_NWORDS_WE_CAN_KILL_IT = 4,
    KW_NWORDS_IM_A_COP_YOU_IDIOT = 5,
    KW_NWORDS_MILK_IS_FOR_BABIES = 4,
    KW_NWORDS_YOURE_ONE_UGLY_MOTHERFUCKER = 4,
    KW_NWORDS_BIG_MISTAKE = 2,
    KW_NWORDS_TRUE_LIES = 2,
    /* M3 */
    KW_NWORDS_TWO_WEEKS = 2,
    KW_NWORDS_ONE_MORE_REP = 3,
    KW_NWORDS_COME_ON_DO_IT = 4,
    KW_NWORDS_DO_IT_AGAIN = 3,
    KW_NWORDS_GET_OUT = 2,
    KW_NWORDS_DONT_DISTURB_MY_FRIEND_HES_DEAD_TIRED = 7,
    KW_NWORDS_LETS_PARTY = 2,
    KW_NWORDS_WHO_IS_YOUR_DADDY_AND_WHAT_DOES_HE_DO = 9,
    KW_NWORDS_MY_DADDY_IS = 3,
    KW_NWORDS_YOU_LACK_DISCIPLINE = 3,
    KW_NWORDS_STOP_WHINING = 2,
    KW_NWORDS_I_WONT_BE_BACK = 4,
    KW_NWORDS_ICE_TO_SEE_YOU = 4,
    KW_NWORDS_THE_ICE_AGE = 3,
    /* M4 */
    KW_NWORDS_POINT_BLANK = 2,
    KW_NWORDS_EVERYTHING_FREEZES = 2,
    KW_NWORDS_PHASED_PLASMA_RIFLE_IN_THE = 5,
    KW_NWORDS_WATT_RANGE = 2,
    KW_NWORDS_SARAH_CONNOR = 2,
    KW_NWORDS_OPEN_YOUR_MIND = 3,
    KW_NWORDS_PUMPING_IRON = 2,
    KW_NWORDS_REMEMBER_IT_FOR_YOU_WHOLESALE = 5,
    KW_NWORDS_YOUVE_JUST_BEEN_ERASED = 4,
    KW_NWORDS_AT_PLAIN_ZERO = 2,
    /* M5 */
    KW_NWORDS_IM_A_CYBERNETIC_ORGANISM = 4,
    KW_NWORDS_IM_CYBERNETIC_ORGANISM = 3,
    KW_NWORDS_LIVING_TISSUE_OVER_A_METAL_ENDOSKELETON = 6,
    KW_NWORDS_WERE_TWINS = 2,
    KW_NWORDS_SEPARATED_AT_BIRTH = 3,
    KW_NWORDS_CRUSH_YOUR_ENEMIES = 3,
    KW_NWORDS_HEAR_THE_LAMENTATION_OF_THEIR_WOMEN = 6,
    KW_NWORDS_IF_IM_NOT_ME_THEN_WHO_THE_HELL_AM_I = 10,
    KW_NWORDS_IM_A_FRIEND_OF_SARAH_CONNOR = 6,
    /* M6 */
    KW_NWORDS_COME_WITH_ME_IF_YOU_WANT_TO_LIVE = 8,
    /* M7 */
    KW_NWORDS_TRUST_ME = 2,
    KW_NWORDS_STAY_HERE = 2,
    KW_NWORDS_SEE_YOU_AT_THE_PARTY = 5,
    KW_NWORDS_REMEMBER_WHEN_I_SAID_ID_KILL_YOU_LAST = 8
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

bool keyword_word_is_soft(const char *word) {
    size_t i;
    if (!word) return false;
    for (i = 0; i < sizeof keyword_table / sizeof keyword_table[0]; i++)
        if (keyword_table[i].nwords == 1 && strcmp(keyword_table[i].phrase, word) == 0) return true;
    return false;
}

const char *token_kind_name(TokenKind k) {
    switch (k) {
    case TK_NONE: return "NONE";
    case TK_EOF: return "EOF";
    case TK_NEWLINE: return "NEWLINE";
    case TK_ERROR: return "ERROR";
    case TK_IDENT: return "IDENT";
    case TK_INT: return "INT";
    case TK_FLOAT: return "FLOAT";
    case TK_STRING: return "STRING";
    case TK_CHAR: return "CHAR";
    case TK_INTRINSIC: return "INTRINSIC";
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
    case TK_FLOAT: return "floating-point literal";
    case TK_STRING: return "string literal";
    case TK_CHAR: return "character literal";
    case TK_INTRINSIC: return "intrinsic";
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

/* The `did you mean` help for an apostrophe word that starts no complete
 * phrase (IT'S SHOWTME, I'LL BE BAK): the run of ALL-CAPS words on its line
 * that contains the word goes through suggest_phrase (§7 "Phrase typos"),
 * starting at the word or at any earlier word of the run (BECAUSE I'M GOING
 * TO SAY PLEAZE is reported at I'M but is a typo of the whole phrase). The
 * closest phrase that covers the word gets a help line and a fix-it over
 * the words it replaces; otherwise the first phrase starting with the word
 * is named, as in M1. The token stays TK_ERROR either way: the parser
 * recovers from the line (gap (c)) and must not report the typo again. */
#define LEX_TYPO_MAX_WORDS 24
#define LEX_TYPO_WINDOW 512u
#define LEX_TYPO_MAX_LEAD 2u
#define LEX_TYPO_MAX_SPAN 20u
static bool caps_word(const Lexer *lx, uint32_t lo, uint32_t hi) {
    uint32_t k;
    for (k = lo; k < hi; k++) {
        int ch = at(lx, k);
        if (!((ch >= 'A' && ch <= 'Z') || ch == '\'' || is_digit(ch))) return false;
    }
    return true;
}

static void apostrophe_typo_help(Lexer *lx, Diagnostic *d, uint32_t start, StrId w) {
    SuggestWord words[LEX_TYPO_MAX_WORDS];
    uint32_t lo[LEX_TYPO_MAX_WORDS], hi[LEX_TYPO_MAX_WORDS];
    size_t n = 0, idx = SIZE_MAX, s0;
    uint32_t q = start;
    PhraseSuggestion best, sug;
    size_t best_s0 = 0;
    bool have = false;
    const char *p;
    memset(&best, 0, sizeof best);
    if (!d) return; /* dropped (error limit): no work */
    /* the line around `start`, at most LEX_TYPO_WINDOW bytes either side
     * (keeps a pathological one-line file linear) */
    while (q > 0 && lx->src->text[q - 1] != '\n' && start - q < LEX_TYPO_WINDOW) q--;
    while (q < lx->src->len && lx->src->text[q] != '\n' && (q <= start || q - start < LEX_TYPO_WINDOW)) {
        int ch = at(lx, q);
        if (is_hspace(ch) || ch == ',' || ch == '!') { /* blanks, in-phrase punctuation */
            q++;
            continue;
        }
        if (is_ident_start(ch)) {
            uint32_t e = scan_word(lx, q);
            if (caps_word(lx, q, e)) {
                if (n == LEX_TYPO_MAX_WORDS) {
                    if (q > start) break;
                    n = 0;
                }
                if (q == start) idx = n;
                words[n].text = lx->src->text + q;
                words[n].len = e - q;
                lo[n] = q;
                hi[n] = e;
                n++;
            } else if (q < start) {
                n = 0;
            } else {
                break;
            }
            q = e;
            continue;
        }
        if (q > start) break;
        n = 0;
        q++;
    }
    if (idx != SIZE_MAX) {
        /* an apostrophe word is at most the third word of a phrase
         * (BULLSHIT BECAUSE I'M ...); phrases have at most 17 words */
        for (s0 = idx > LEX_TYPO_MAX_LEAD ? idx - LEX_TYPO_MAX_LEAD : 0; s0 <= idx; s0++) {
            size_t m = n - s0 < LEX_TYPO_MAX_SPAN ? n - s0 : LEX_TYPO_MAX_SPAN;
            if (!suggest_phrase(words + s0, m, compiler_dialect(lx->c).t1, &sug)) continue;
            if (sug.words_used <= idx - s0 || sug.words_used > m) continue; /* must cover the word */
            if (!have || sug.distance < best.distance) {
                best = sug;
                best_s0 = s0;
                have = true;
            }
        }
    }
    if (have) {
        const char *ph = keyword_info(best.kind)->phrase;
        diag_help(&lx->c->diag, d, "did you mean `%s`?", ph);
        diag_fixit(&lx->c->diag, d, sp(lx, lo[best_s0], hi[best_s0 + best.words_used - 1]), ph);
        return;
    }
    p = phrase_starting_with(lx, w);
    if (p) diag_help(&lx->c->diag, d, "did you mean `%s`?", p);
}

/* SHUT UP (§4.1): the token carries the rest of the line as its comment
 * text (leading and trailing blanks removed, no '\n'; tok->v.text, the
 * byte range), and the lexer skips it, so comment text is never
 * tokenised. tok->span stays the phrase.
 *
 * Linear in the line however often it is re-lexed: a legacy atom list
 * re-splits every SHUT UP into two names and re-lexes from after UP
 * (lexer_rescan_from), so `DO IT NOW f SHUT UP SHUT UP ...` meets the rest
 * of one line once per SHUT UP. The line's end, its trimmed end and its
 * first invalid UTF-8 byte are therefore cached per line (Lexer.cm_*), the
 * text is not interned here (lex_comment_text_of), and W0004 is reported
 * once per byte. (Review fix: all three used to be redone per SHUT UP,
 * quadratic in time and memory; found by fuzz_check.) */
static void lex_comment_text(Lexer *lx, Token *tok) {
    const char *text = lx->src->text;
    uint32_t q = lx->pos, e, end;
    while (q < lx->src->len && is_hspace((unsigned char)text[q])) q++;
    if (lx->cm_valid && q >= lx->cm_from && q <= lx->cm_end) {
        end = lx->cm_end; /* no '\n' in [cm_from, cm_end) */
    } else {
        uint32_t t;
        end = q;
        while (end < lx->src->len && text[end] != '\n') end++;
        t = end;
        while (t > q && is_hspace((unsigned char)text[t - 1])) t--;
        lx->cm_valid = true;
        lx->cm_from = q;
        lx->cm_end = end;
        lx->cm_trim = t;
        lx->u8_from = q;
        lx->u8_bad = UINT32_MAX;
        lx->u8_known = false;
    }
    /* the bytes in [cm_trim, cm_end) are blanks, the one before cm_trim is
     * not (or cm_trim == cm_from) */
    e = lx->cm_trim > q ? lx->cm_trim : q;
    tok->v.text.lo = q;
    tok->v.text.hi = e;
    if (!lx->u8_known || q < lx->u8_from || lx->u8_bad < q) {
        /* q is a code point boundary (after a blank or the P of UP) */
        size_t bad;
        lx->u8_from = q;
        lx->u8_bad = utf8_valid(text + q, e - q, &bad) ? UINT32_MAX : q + (uint32_t)bad;
        lx->u8_known = true;
    }
    if (lx->u8_bad < e && lx->u8_bad + 1u != lx->u8_reported) {
        uint32_t b = lx->u8_bad;
        lx->u8_reported = b + 1u;
        diag_report(&lx->c->diag, DIAG_W0004, sp(lx, b, b + 1), "invalid UTF-8 in comment (byte 0x%02X)",
                    (unsigned)at(lx, b));
    }
    lx->pos = end;
}

StrId lex_comment_text_of(Compiler *c, const Token *tok) {
    const SourceFile *f = source_get(&c->sources, tok->span.file);
    uint32_t lo = tok->v.text.lo, hi = tok->v.text.hi;
    if (!f || tok->kind != TK_SHUT_UP || hi > f->len || lo > hi) return intern(&c->strs, "", 0);
    return intern(&c->strs, f->text + lo, hi - lo);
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
        if (best == TK_SHUT_UP) lex_comment_text(lx, &tok);
        return tok;
    }

    /* No phrase: back off to the first word alone. */
    lx->pos = first_end;
    if (at(lx, start) == '@') {
        StrId w = lx_intern(lx, start, first_end);
        Diagnostic *d;
        int c1 = at(lx, start + 1);
        if (c1 == '_' || (c1 >= 'a' && c1 <= 'z')) {
            /* @intrinsic: `@` + [a-z_][a-z0-9_]* (the parser knows the names) */
            uint32_t i;
            for (i = start + 1; i < first_end; i++) {
                int ch = at(lx, i);
                if (!(ch == '_' || (ch >= 'a' && ch <= 'z') || is_digit(ch))) break;
            }
            if (i == first_end) {
                tok = make_tok(TK_INTRINSIC, sp(lx, start, first_end));
                tok.v.s = lx_intern(lx, start + 1, first_end);
                return tok;
            }
            tok = make_tok(TK_ERROR, sp(lx, start, first_end));
            d = diag_report(&lx->c->diag, DIAG_E0009, tok.span, "malformed intrinsic name `%s`", w);
            diag_primary_label(&lx->c->diag, d, "intrinsic names are lowercase");
            diag_help(&lx->c->diag, d, "intrinsics are `@` followed by lowercase letters, digits and `_`, e.g. `@max`");
            return tok;
        }
        tok = make_tok(TK_ERROR, sp(lx, start, first_end));
        if (first_end == start + 1) {
            d = diag_report(&lx->c->diag, DIAG_E0009, tok.span, "expected an @-literal or intrinsic after `@`");
            diag_help(&lx->c->diag, d, "the @-literals are `@NO PROBLEMO` (true) and `@I LIED` (false)");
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
                Diagnostic *d;
                tok = make_tok(TK_ERROR, sp(lx, start, first_end));
                d = diag_report(&lx->c->diag, DIAG_E0006, sp(lx, i, i + 1), "unexpected character `'` in `%s`", w);
                diag_primary_label(&lx->c->diag, d, "apostrophes only appear inside keyword phrases");
                apostrophe_typo_help(lx, d, start, w);
                return tok;
            }
        }
    }
    tok = make_tok(TK_IDENT, sp(lx, start, first_end));
    tok.v.s = lx_intern(lx, start, first_end);
    return tok;
}

/* ------------------------------------------------------------ numbers -- */

/* Integer literals (§4.1, M2):
 *   decimal  [0-9][0-9_]*            (leading zeros are decimal: 007 is 7,
 *                                     as in 1.x; there are no octal literals)
 *   hex      0x / 0X then [0-9A-Fa-f_]+
 *   binary   0b / 0B then [01_]+
 * `_` may only stand between two digits: a `_` right after the prefix
 * (0x_FF), at the end (1_) or doubled (1__0) is E0008. A prefix without
 * digits (0x, 0b_), a digit outside the base (0b102, 0xFG, 0b1V) and a
 * value over UINT64_MAX are E0008 too. A decimal literal running into
 * letters (1VAR, 0o17) is E0012 as in M1; float forms are TK_FLOAT (M3,
 * lex_float above), hexadecimal floats E0008.
 * Every malformed literal becomes one TK_ERROR token covering the whole
 * run of word characters, so the parser does not report it again. */
static bool digit_in_base(int ch, unsigned radix) {
    if (radix == 2) return ch == '0' || ch == '1';
    if (radix == 16) return is_hex(ch);
    return is_digit(ch);
}

static const char *radix_name(unsigned radix) {
    return radix == 16 ? "hexadecimal" : radix == 2 ? "binary" : "decimal";
}

/* Floating-point literals (M3, lexer.h TK_FLOAT):
 *   digits '.' digits [exp]  |  digits exp      exp := [eE] [+-] digits
 * with `_` only between two digits of a digit run. Called by lex_number
 * when a decimal digit run is followed by '.' or by an exponent marker that
 * begins an exponent (a digit or `_`, possibly after a sign); `1.` with no
 * fraction digit, `1e` / `1e+` with no exponent digit are E0014 too (see
 * float_exp_missing). The whole malformed run (word characters, '.', the
 * exponent sign) becomes one TK_ERROR token. The value is strtod / strtof of
 * the text without `_`: both round correctly (to nearest, ties to even) on
 * glibc and macOS, so an f32 literal is rounded once from its decimal text.
 * The compiler never calls setlocale, so the decimal point is '.'. */
static bool float_digit_or_sep(int ch) { return is_digit(ch) || ch == '_'; }

/* At `e` (just after the mantissa) an exponent marker begins an exponent. */
static bool float_exp_starts(const Lexer *lx, uint32_t e) {
    int c0 = at(lx, e), c1 = at(lx, e + 1), c2 = at(lx, e + 2);
    if (c0 != 'e' && c0 != 'E') return false;
    if (float_digit_or_sep(c1)) return true;
    return (c1 == '+' || c1 == '-') && float_digit_or_sep(c2);
}

/* `1e`, `1e+`, `1E-` followed by something that is not part of a word: an
 * exponent with no digits (E0014). `1Ex` stays E0012 (a malformed name). */
static bool float_exp_missing(const Lexer *lx, uint32_t e) {
    int c0 = at(lx, e), c1 = at(lx, e + 1);
    if (c0 != 'e' && c0 != 'E') return false;
    if (c1 == '+' || c1 == '-') return true;
    return c1 < 0 || !is_ident_char(c1);
}

static Token float_error(Lexer *lx, uint32_t start, uint32_t end, Span at_span, const char *msg, const char *label,
                         const char *help, Span fix_at, const char *fix) {
    Compiler *c = lx->c;
    Token tok = make_tok(TK_ERROR, sp(lx, start, end));
    Diagnostic *d = diag_report(&c->diag, DIAG_E0014, at_span, msg, (int)(end - start), lx->src->text + start);
    lx->pos = end;
    if (label) diag_primary_label(&c->diag, d, "%s", label);
    if (span_is_none(at_span) || at_span.lo != tok.span.lo || at_span.hi != tok.span.hi)
        diag_label(&c->diag, d, tok.span, "in this literal");
    if (help) diag_help(&c->diag, d, "%s", help);
    if (fix) diag_fixit(&c->diag, d, fix_at, fix);
    return tok;
}

static Token lex_float(Lexer *lx, uint32_t start) {
    Compiler *c = lx->c;
    uint32_t q = start, end, i, mant_end, exp_digits = 0;
    bool has_frac = false, has_exp = false, sep = false;
    Token tok;
    while (float_digit_or_sep(at(lx, q))) q++;
    mant_end = q;
    if (at(lx, q) == '.') {
        if (!float_digit_or_sep(at(lx, q + 1))) {
            /* `1.`: the whole run, through any word characters after the dot */
            end = q + 1;
            while (end < lx->src->len && is_ident_char(at(lx, end))) end++;
            return float_error(lx, start, end, sp(lx, q, q + 1), "malformed floating-point literal `%.*s`",
                               "a `.` must be followed by digits", "write the fraction explicitly, e.g. `1.0`",
                               sp(lx, q + 1, q + 1), "0");
        }
        has_frac = true;
        q++;
        while (float_digit_or_sep(at(lx, q))) q++;
    }
    if (float_exp_starts(lx, q)) {
        has_exp = true;
        q++;
        if (at(lx, q) == '+' || at(lx, q) == '-') q++;
        exp_digits = q;
        while (float_digit_or_sep(at(lx, q))) q++;
    } else if (float_exp_missing(lx, q)) {
        uint32_t m = q + 1;
        if (at(lx, m) == '+' || at(lx, m) == '-') m++;
        end = m;
        return float_error(lx, start, end, sp(lx, q, m), "malformed floating-point literal `%.*s`",
                           "the exponent has no digits", "write the exponent's digits, e.g. `1e9` or `2.5e-3`",
                           span_none(), NULL);
    }
    (void)has_exp;
    /* a float running into letters (`1.5x`, `1e5f`): there are no suffixes */
    end = q;
    while (end < lx->src->len && is_ident_char(at(lx, end))) end++;
    if (end > q) {
        Diagnostic *d;
        lx->pos = end;
        tok = make_tok(TK_ERROR, sp(lx, start, end));
        d = diag_report(&c->diag, DIAG_E0012, tok.span, "malformed number `%.*s`", (int)(end - start),
                        lx->src->text + start);
        diag_primary_label(&c->diag, d, "a number cannot run into letters");
        diag_help(&c->diag, d, "floating-point literals have no suffixes (`1.5`, `2e9`); names must start with a letter "
                               "or `_`");
        return tok;
    }
    /* `_` only between two digits */
    for (i = start; i < q; i++) {
        if (at(lx, i) != '_') continue;
        sep = true;
        if (i == start || !is_digit(at(lx, i - 1)) || !is_digit(at(lx, i + 1)))
            return float_error(lx, start, q, sp(lx, i, i + 1), "misplaced `_` in floating-point literal `%.*s`",
                               "`_` must stand between two digits",
                               "use single `_` separators between digits, e.g. `1_000.5`", span_none(), NULL);
    }
    (void)mant_end;
    (void)exp_digits;
    (void)has_frac;
    {
        ArenaMark mark = arena_mark(&c->scratch);
        char *buf = ARENA_NEW_ARRAY(&c->scratch, char, (size_t)(q - start) + 1);
        size_t n = 0;
        double v;
        for (i = start; i < q; i++)
            if (at(lx, i) != '_') buf[n++] = (char)at(lx, i);
        buf[n] = '\0';
        v = strtod(buf, NULL);
        if (isinf(v)) {
            arena_reset_to(&c->scratch, mark);
            tok = float_error(lx, start, q, sp(lx, start, q), "floating-point literal `%.*s` is out of range",
                              "too large for f64",
                              "the largest finite f64 is about 1.7976931348623157e308; `@max(f64)` names it",
                              span_none(), NULL);
            return tok;
        }
        tok = make_tok(TK_FLOAT, sp(lx, start, q));
        tok.v.f = v;
        tok.f32 = strtof(buf, NULL); /* +-inf when it overflows f32: sema's E0310 */
        arena_reset_to(&c->scratch, mark);
    }
    if (sep) tok.flags |= TF_DIGIT_SEP;
    lx->pos = q;
    return tok;
}

/* `.5`: a '.' immediately followed by a digit where no operand ends right
 * before it (lexer.h): E0014 over the whole would-be number. */
static bool dot_starts_number(const Lexer *lx, uint32_t s) {
    int prev = s > 0 ? at(lx, s - 1) : -1;
    if (!is_digit(at(lx, s + 1))) return false;
    return !(prev >= 0 && (is_ident_char(prev) || prev == ')' || prev == ']'));
}

static Token lex_dot_number(Lexer *lx) {
    uint32_t s = lx->pos, q = s + 1;
    while (float_digit_or_sep(at(lx, q))) q++;
    if (float_exp_starts(lx, q)) {
        q++;
        if (at(lx, q) == '+' || at(lx, q) == '-') q++;
    }
    while (q < lx->src->len && is_ident_char(at(lx, q))) q++;
    return float_error(lx, s, q, sp(lx, s, q), "malformed floating-point literal `%.*s`",
                       "a number cannot start with `.`", "write the leading zero, e.g. `0.5`", sp(lx, s, s), "0");
}

/* Hexadecimal floats (`0x1p3`, `0x1.8p3`) are not supported: E0008 with a
 * note. `end` is the end of the hex run of word characters; the run is
 * extended over a `.` fraction and an exponent sign. Returns false (nothing
 * reported) when the literal does not look like a hex float. */
static bool hex_float_error(Lexer *lx, uint32_t start, uint32_t body, uint32_t *end, Token *tok) {
    uint32_t e = *end, i;
    bool hexf = false;
    if (at(lx, e) == '.' && is_hex(at(lx, e + 1))) {
        hexf = true;
        e++;
        while (e < lx->src->len && is_ident_char(at(lx, e))) e++;
    }
    for (i = body; i < e; i++)
        if (at(lx, i) == 'p' || at(lx, i) == 'P') hexf = true;
    if (!hexf) return false;
    if ((at(lx, e - 1) == 'p' || at(lx, e - 1) == 'P') && (at(lx, e) == '+' || at(lx, e) == '-')) {
        e++;
        while (e < lx->src->len && is_ident_char(at(lx, e))) e++;
    }
    {
        Diagnostic *d;
        lx->pos = e;
        *end = e;
        *tok = make_tok(TK_ERROR, sp(lx, start, e));
        d = diag_report(&lx->c->diag, DIAG_E0008, tok->span, "hexadecimal floating-point literal `%.*s` is not supported",
                        (int)(e - start), lx->src->text + start);
        diag_primary_label(&lx->c->diag, d, "not a valid literal");
        diag_note(&lx->c->diag, d, span_none(),
                  "hexadecimal floats are not supported; write the value in decimal (`1.5`, `2e9`)");
    }
    return true;
}

static Token lex_number(Lexer *lx) {
    Compiler *c = lx->c;
    uint32_t start = lx->pos, body = start, i, end;
    unsigned radix = 10;
    uint64_t v = 0;
    bool overflow = false;
    Token tok;
    Diagnostic *d;
    int p1 = at(lx, start + 1);
    if (at(lx, start) == '0' && (p1 == 'x' || p1 == 'X' || p1 == 'b' || p1 == 'B')) {
        radix = (p1 == 'x' || p1 == 'X') ? 16u : 2u;
        body = start + 2;
    }
    if (radix == 10) {
        /* float forms: 1.5, 1e9, 1.5e-3, 1_000.5 (and the malformed `1.`, `1e`) */
        uint32_t e = start;
        while (float_digit_or_sep(at(lx, e))) e++;
        if (at(lx, e) == '.' || float_exp_starts(lx, e) || float_exp_missing(lx, e)) return lex_float(lx, start);
    }
    end = body;
    while (is_ident_char(at(lx, end))) end++;
    lx->pos = end;
    tok = make_tok(TK_ERROR, sp(lx, start, end));
    /* 1VAR: a decimal literal running into letters is a malformed name */
    if (radix == 10) {
        for (i = start; i < end; i++) {
            if (is_alpha(at(lx, i))) {
                size_t n;
                const char *s = span_text(lx->src, tok.span, &n);
                d = diag_report(&c->diag, DIAG_E0012, tok.span, "malformed identifier `%.*s`", (int)n, s);
                diag_primary_label(&c->diag, d, "names cannot start with a digit");
                diag_help(&c->diag, d, "names must start with a letter or `_`; numbers contain only digits");
                if (end > start + 1 && at(lx, start) == '0' && (at(lx, start + 1) == 'o' || at(lx, start + 1) == 'O'))
                    diag_note(&c->diag, d, span_none(), "there are no octal literals; integer literals are decimal, "
                                                        "`0x` hexadecimal or `0b` binary");
                return tok;
            }
        }
    }
    if (radix == 16 && hex_float_error(lx, start, body, &end, &tok)) return tok;
    /* digits outside the base */
    for (i = body; i < end; i++) {
        int ch = at(lx, i);
        if (ch != '_' && !digit_in_base(ch, radix)) {
            d = diag_report(&c->diag, DIAG_E0008, sp(lx, i, i + 1), "invalid digit `%c` in %s literal `%.*s`", ch,
                            radix_name(radix), (int)(end - start), lx->src->text + start);
            diag_primary_label(&c->diag, d, "not a %s digit", radix_name(radix));
            diag_label(&c->diag, d, tok.span, "in this literal");
            diag_help(&c->diag, d, radix == 2 ? "binary digits are 0 and 1" : "hexadecimal digits are 0-9 and A-F");
            return tok;
        }
    }
    /* a prefix needs at least one digit */
    {
        bool any = false;
        for (i = body; i < end; i++)
            if (at(lx, i) != '_') any = true;
        if (!any) {
            d = diag_report(&c->diag, DIAG_E0008, tok.span, "%s literal `%.*s` has no digits", radix_name(radix),
                            (int)(end - start), lx->src->text + start);
            diag_help(&c->diag, d, radix == 16 ? "write hexadecimal literals as `0xFF`" : "write binary literals as `0b1010`");
            return tok;
        }
    }
    /* `_` only between two digits */
    for (i = body; i < end; i++) {
        if (at(lx, i) == '_' && (i == body || at(lx, i - 1) == '_' || i + 1 == end || at(lx, i + 1) == '_')) {
            d = diag_report(&c->diag, DIAG_E0008, sp(lx, i, i + 1), "misplaced `_` in integer literal `%.*s`",
                            (int)(end - start), lx->src->text + start);
            diag_primary_label(&c->diag, d, "`_` must stand between two digits");
            diag_help(&c->diag, d, "use single `_` separators between digits, e.g. `1_000_000` or `0xFF_FF`");
            return tok;
        }
    }
    for (i = body; i < end; i++) {
        int ch = at(lx, i);
        unsigned dv;
        if (ch == '_') continue;
        dv = (unsigned)hex_val(ch);
        if (v > (UINT64_MAX - dv) / radix) overflow = true;
        v = v * radix + dv;
    }
    if (overflow) {
        d = diag_report(&c->diag, DIAG_E0008, tok.span, "integer literal `%.*s` is too large", (int)(end - start),
                        lx->src->text + start);
        diag_note(&c->diag, d, span_none(),
                  "the largest integer literal is 18446744073709551615 (0xFFFF_FFFF_FFFF_FFFF)");
        return tok;
    }
    tok.kind = TK_INT;
    tok.radix = (uint8_t)radix;
    for (i = body; i < end; i++)
        if (at(lx, i) == '_') tok.flags |= TF_DIGIT_SEP;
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

/* Char literal (§4.1, type u8): `'` one byte or one escape `'`.
 * The closing quote is searched on the same line (a backslash skips the
 * next byte). Without one, or for an empty `''`, the `'` is E0006 as in
 * M1 (lex_symbol). Otherwise the whole literal is one token:
 *   - TK_CHAR (v.i = byte value) for a printable/raw ASCII byte, an escape
 *     of the string set (\n \t \r \a \b \f \v \\ \" \' \? \ooo \xHH, and
 *     \u / \U naming a code point below 0x80), or a single raw byte >= 0x80
 *     that is not valid UTF-8 (a Latin-1 file: W0004, the byte is kept, as in
 *     strings);
 *   - TK_ERROR with E0013 when the content is not one byte: a multi-byte
 *     UTF-8 character ('é'), a \u escape >= 0x80 ('é'), or more than
 *     one character ('AB', 'hello');
 *   - TK_ERROR with E0010 for an invalid or out-of-range escape ('\q',
 *     '\x', '\x100', '\400').
 * Returns false (nothing consumed) when `'` does not start a literal. */
static bool lex_char(Lexer *lx, Token *out) {
    Compiler *c = lx->c;
    uint32_t s = lx->pos, i = s + 1, close;
    int ch;
    uint64_t v = 0;
    bool ok = true; /* content decoded to one value so far */
    Diagnostic *d;
    /* find the closing quote on this line */
    close = s + 1;
    for (;;) {
        int k = at(lx, close);
        if (k < 0 || k == '\n') return false;
        if (k == '\\') {
            if (at(lx, close + 1) < 0 || at(lx, close + 1) == '\n') return false;
            close += 2;
            continue;
        }
        if (k == '\'') break;
        close++;
    }
    if (close == s + 1) {
        /* '' */
        lx->pos = close + 1;
        *out = make_tok(TK_ERROR, sp(lx, s, close + 1));
        d = diag_report(&c->diag, DIAG_E0006, out->span, "empty character literal");
        diag_help(&c->diag, d, "a character literal holds one byte, e.g. `'A'` or `'\\n'`; strings use `\"`");
        return true;
    }
    lx->pos = close + 1;
    *out = make_tok(TK_ERROR, sp(lx, s, close + 1));
    ch = at(lx, i);
    if (ch == '\\') {
        uint32_t esc = i;
        int e = at(lx, i + 1);
        i += 2;
        switch (e) {
        case 'n': v = '\n'; break;
        case 't': v = '\t'; break;
        case 'r': v = '\r'; break;
        case 'a': v = '\a'; break;
        case 'b': v = '\b'; break;
        case 'f': v = '\f'; break;
        case 'v': v = '\v'; break;
        case '\\': v = '\\'; break;
        case '"': v = '"'; break;
        case '\'': v = '\''; break;
        case '?': v = '?'; break;
        case 'x': {
            unsigned nd = 0;
            while (i < close && is_hex(at(lx, i))) {
                if (v <= 0xFFF) v = v * 16 + (unsigned)hex_val(at(lx, i));
                nd++;
                i++;
            }
            if (nd == 0) {
                d = diag_report(&c->diag, DIAG_E0010, sp(lx, esc, i), "`\\x` escape without hexadecimal digits");
                diag_help(&c->diag, d, "write a byte as `\\xHH`, e.g. `'\\x41'`");
                return true;
            }
            if (v > 0xFF) {
                diag_report(&c->diag, DIAG_E0010, sp(lx, esc, i), "hexadecimal escape is out of range for a byte");
                return true;
            }
            break;
        }
        case 'u':
        case 'U': {
            unsigned want = e == 'u' ? 4u : 8u, nd = 0;
            while (nd < want && i < close && is_hex(at(lx, i))) {
                v = v * 16 + (unsigned)hex_val(at(lx, i));
                nd++;
                i++;
            }
            if (nd < want) {
                diag_report(&c->diag, DIAG_E0010, sp(lx, esc, i), "`\\%c` escape needs exactly %u hexadecimal digits",
                            e, want);
                return true;
            }
            if ((v >= 0xD800 && v <= 0xDFFF) || v > 0x10FFFF) {
                diag_report(&c->diag, DIAG_E0010, sp(lx, esc, i), "`\\%c` escape is not a valid Unicode scalar value",
                            e);
                return true;
            }
            if (v >= 0x80) {
                d = diag_report(&c->diag, DIAG_E0013, out->span,
                                "character literal `%.*s` is not a single byte", (int)(close + 1 - s),
                                lx->src->text + s);
                diag_primary_label(&c->diag, d, "U+%04X takes more than one byte in UTF-8", (unsigned)v);
                diag_help(&c->diag, d, "character literals are bytes (u8); use a string for other characters");
                return true;
            }
            break;
        }
        default:
            if (e >= '0' && e <= '7') {
                unsigned nd = 1;
                v = (unsigned)(e - '0');
                while (nd < 3 && i < close && at(lx, i) >= '0' && at(lx, i) <= '7') {
                    v = v * 8 + (unsigned)(at(lx, i) - '0');
                    nd++;
                    i++;
                }
                if (v > 0xFF) {
                    diag_report(&c->diag, DIAG_E0010, sp(lx, esc, i), "octal escape is out of range for a byte");
                    return true;
                }
            } else {
                uint32_t ehi = esc + 2;
                if (e >= 0x80) {
                    uint32_t cp;
                    size_t adv;
                    if (utf8_decode(lx->src->text + esc + 1, lx->src->len - (esc + 1), &cp, &adv)) ehi = esc + 1 + (uint32_t)adv;
                }
                if (e > 0x20 && e < 0x7f)
                    d = diag_report(&c->diag, DIAG_E0010, sp(lx, esc, ehi), "invalid escape sequence `\\%c`", e);
                else
                    d = diag_report(&c->diag, DIAG_E0010, sp(lx, esc, ehi),
                                    "invalid escape sequence: `\\` followed by byte 0x%02X", (unsigned)e);
                diag_help(&c->diag, d, "valid escapes are \\n \\t \\r \\0 \\\\ \\\" \\' \\a \\b \\f \\v \\xHH \\ooo");
                return true;
            }
            break;
        }
    } else if (ch >= 0x80) {
        uint32_t cp;
        size_t adv;
        if (utf8_decode(lx->src->text + i, close - i, &cp, &adv) && adv > 1) {
            if (i + adv == close) {
                d = diag_report(&c->diag, DIAG_E0013, out->span, "character literal `%.*s` is not a single byte",
                                (int)(close + 1 - s), lx->src->text + s);
                diag_primary_label(&c->diag, d, "U+%04X takes %u bytes in UTF-8", (unsigned)cp, (unsigned)adv);
                diag_help(&c->diag, d, "character literals are bytes (u8); use a string for other characters");
                return true;
            }
            ok = false; /* more than one character */
        } else {
            /* a lone byte that is not UTF-8 (Latin-1 source): kept, W0004 */
            v = (unsigned)ch;
            i++;
            if (i == close) {
                d = diag_report(&c->diag, DIAG_W0004, sp(lx, i - 1, i),
                                "invalid UTF-8 in character literal (byte 0x%02X)", (unsigned)ch);
                diag_note(&c->diag, d, span_none(), "the byte is used unchanged");
            }
        }
    } else {
        v = (unsigned)ch;
        i++;
    }
    if (!ok || i != close) {
        d = diag_report(&c->diag, DIAG_E0013, out->span, "character literal `%.*s` holds more than one character",
                        (int)(close + 1 - s), lx->src->text + s);
        diag_primary_label(&c->diag, d, "a character literal is one byte");
        diag_help(&c->diag, d, "strings use double quotes: `\"%.*s\"`", (int)(close - s - 1), lx->src->text + s + 1);
        return true;
    }
    out->kind = TK_CHAR;
    out->v.i = v;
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
        if (dot_starts_number(lx, s)) return lex_dot_number(lx); /* `.5`: E0014 */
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
    if (valid && cp == 0x201C) {
        /* M8: `“I'll be back”` (a word processor's curly quotes): one error
         * for the whole quoted text, with a fix-it, instead of a cascade
         * (E0003 for each quote, E0006 for the apostrophe word between) */
        static const char close_q[] = "\xE2\x80\x9D";
        uint32_t j = s + (uint32_t)adv, e = j;
        while (e < lx->src->len && lx->src->text[e] != '\n' &&
               !(e + 3 <= lx->src->len && memcmp(lx->src->text + e, close_q, 3) == 0))
            e++;
        if (e + 3 <= lx->src->len && memcmp(lx->src->text + e, close_q, 3) == 0) {
            bool plain = true;
            uint32_t k;
            for (k = j; k < e; k++)
                if (lx->src->text[k] == '"' || lx->src->text[k] == '\\') plain = false;
            lx->pos = e + 3;
            tok = make_tok(TK_ERROR, sp(lx, s, e + 3));
            d = diag_report(&lx->c->diag, DIAG_E0003, sp(lx, s, e + 3),
                            "curly quotes `\xE2\x80\x9C...\xE2\x80\x9D` outside a string literal or comment");
            diag_primary_label(&lx->c->diag, d, "these are U+201C and U+201D, not `\"`");
            diag_help(&lx->c->diag, d, "string literals use straight double quotes: \"...\"");
            if (plain)
                diag_fixit(&lx->c->diag, d, sp(lx, s, e + 3),
                           arena_printf(&lx->c->arena, "\"%.*s\"", (int)(e - j), lx->src->text + j));
            return tok;
        }
    }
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
            tok.flags |= TF_NL_BEFORE;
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
        lx->consumed_nesting = lx->peeked_nesting[0];
        for (i = 1; i < lx->npeeked; i++) {
            lx->peeked[i - 1] = lx->peeked[i];
            lx->peeked_nesting[i - 1] = lx->peeked_nesting[i];
        }
        lx->npeeked--;
        return t;
    }
    t = lex_scan(lx);
    lx->consumed_nesting = lx->nesting;
    return t;
}

const Token *lexer_peek(Lexer *lx, unsigned k) {
    size_t np = vec_len(lx->pending);
    unsigned k2;
    if (k < np) return &lx->pending[np - 1 - k];
    k2 = (unsigned)(k - np);
    if (k2 >= LEX_MAX_PEEK) k2 = LEX_MAX_PEEK - 1; /* contract: k < LEX_MAX_PEEK */
    while (lx->npeeked <= k2) {
        lx->peeked[lx->npeeked] = lex_scan(lx);
        lx->peeked_nesting[lx->npeeked++] = lx->nesting;
    }
    return &lx->peeked[k2];
}

void lexer_rescan_from(Lexer *lx, uint32_t pos) {
    lx->nesting = lx->consumed_nesting;
    lx->npeeked = 0;
    lx->has_stash = false;
    lx->nl_suppressed = false;
    lx->emitted_eof = false;
    lx->at_line_start = false;
    lx->pos = pos <= lx->src->len ? pos : lx->src->len;
}

bool lexer_break_line_before_peek(Lexer *lx) {
    const char *text = lx->src->text;
    const Token *t;
    uint32_t i;
    if (vec_len(lx->pending) > 0 || lx->npeeked != 1 || lx->has_stash) return false;
    t = &lx->peeked[0];
    if (!(t->flags & TF_NL_BEFORE) || t->span.file != lx->src->id) return false;
    i = t->span.lo;
    while (i > 0 && is_hspace((unsigned char)text[i - 1])) i--;
    if (i == 0 || text[i - 1] != '\n') return false;
    lx->npeeked = 0;
    lx->nl_suppressed = false;
    lx->emitted_eof = false;
    lx->at_line_start = false;
    lx->nesting = 0;
    lx->consumed_nesting = 0;
    lx->pos = i - 1;
    return true;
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
            d = diag_report(&c->diag, DIAG_E0011, s, "the words of %s cannot be used as identifiers: `%.*s` is not a valid name",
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
            if (t.kind == TK_SHUT_UP) {
                strbuf_puts(out, " text=\"");
                strbuf_append_escaped(out, src->text + t.v.text.lo, t.v.text.hi - t.v.text.lo, ESC_SHOW);
                strbuf_push(out, '"');
            }
        } else if (t.kind == TK_IDENT) {
            strbuf_printf(out, " %s", t.v.s);
        } else if (t.kind == TK_INT) {
            strbuf_printf(out, " %llu", (unsigned long long)t.v.i);
            if (t.radix == 16) strbuf_puts(out, " hex");
            else if (t.radix == 2) strbuf_puts(out, " bin");
        } else if (t.kind == TK_FLOAT) {
            strbuf_printf(out, " %.17g f32=%.9g", t.v.f, (double)t.f32);
        } else if (t.kind == TK_CHAR) {
            strbuf_printf(out, " %llu", (unsigned long long)t.v.i);
        } else if (t.kind == TK_INTRINSIC) {
            strbuf_printf(out, " @%s", t.v.s);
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
