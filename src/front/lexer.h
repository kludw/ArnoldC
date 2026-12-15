/* lexer.h - pull lexer (§3.1, §4.1).
 *
 * The parser pulls tokens on demand with lexer_next / lexer_peek. Keywords are
 * ALL-CAPS phrases matched greedily word by word through the trie (trie.h);
 * a partial phrase falls back to identifiers. Phrase tokens record the span of
 * every word so the parser can split them back into identifiers (lex_resplit).
 *
 * Token kinds:
 *   TK_<TOK>   one per keywords.def entry, e.g. TK_ITS_SHOWTIME,
 *              TK_TALK_TO_THE_HAND, TK_AT_NO_PROBLEMO, TK_BULLSHIT.
 *              They lie in (TK_KW_FIRST_, TK_KW_LAST_); use tk_is_keyword().
 *   TK_IDENT   [A-Za-z_][A-Za-z0-9_]*                       (v.s = name)
 *   TK_INT     integer literal, never signed               (v.i = magnitude,
 *              Token.radix = 10, 16 or 2)
 *              M2 forms: 42, 0xFF / 0XFF, 0b1010 / 0B1010, and `_` digit
 *              separators between digits in every base (1_000_000,
 *              0xFF_FF); a leading, trailing or doubled `_`, a prefix with
 *              no digits (`0x`), or a digit outside the base (`0b102`,
 *              `0xFG`) is E0008; a value over UINT64_MAX is E0008. Digits
 *              running into letters otherwise (`1VAR`) stay E0012. Float
 *              forms are TK_FLOAT from M3 (below). Leading zeros are
 *              decimal (`007` is 7, as in 1.x; there are no octal
 *              literals, `0o17` is E0012). A literal written with `_`
 *              carries TF_DIGIT_SEP (so --std=t1 can reject it, E0109,
 *              like radix != 10). Every malformed literal is one
 *              TK_ERROR token.
 *   TK_FLOAT   M3 floating-point literal, never signed (v.f = value as a
 *              double, Token.f32 = the same decimal text rounded directly to
 *              float). Grammar (decimal only):
 *                  digits '.' digits [exp]  |  digits exp
 *                  exp    := ('e' | 'E') ['+' | '-'] digits
 *                  digits := [0-9] ([0-9] | '_' [0-9])*     (`_` only between
 *                                                          two digits, as in
 *                                                          integers: TF_DIGIT_SEP)
 *              so 1.5, 1e9, 2.5e-3, 1_000.5, 1E+3 and 007.5 are floats. The
 *              value is computed by removing the `_` separators and calling
 *              strtod (v.f) and strtof (Token.f32) on the text: both are
 *              correctly rounded (round-to-nearest-even) on glibc and on
 *              macOS, so a literal converted to f32 is rounded ONCE, from
 *              the decimal text, never double-rounded through f64.
 *              Errors (each one TK_ERROR covering the whole malformed run of
 *              word characters, '.' and exponent sign, reported once):
 *                E0014  `1.` (a '.' after digits that is not followed by a
 *                       digit: write `1.0`), `.5` (a '.' immediately followed
 *                       by a digit where no operand ends before it: the
 *                       previous byte is not a word character, `)` or `]`;
 *                       write `0.5`), `1e`, `1e+` (exponent without digits),
 *                       a misplaced `_` (`1_.5`, `1._5`, `1.5_`), and a
 *                       finite literal whose value overflows f64 (strtod
 *                       returns +-HUGE_VAL: `1e400`); an underflow to a
 *                       subnormal or to zero (`1e-400`) is accepted silently,
 *                       as in C;
 *                E0012  a float running into letters (`1.5x`, `1e5f`; there
 *                       are no suffixes);
 *                E0008  hexadecimal floats (`0x1p3`: `p` is not a hex
 *                       digit), with a note that hex floats are not
 *                       supported.
 *              --std=t1 lexes floats too; the parser rejects them (E0109).
 *              The `-` of `-1.5` is a separate TK_MINUS (folded by the
 *              parser, see parse_expr.h). TF_DIGIT_AFTER is set on a TK_MINUS
 *              immediately followed by a digit whether an int or a float
 *              follows (the legacy atom-list rule only accepts TK_INT).
 *   TK_STRING  "..." with C escapes (\n \t \r \a \b \f \v \\ \" \' \?
 *              \ooo \xHH \uXXXX \UXXXXXXXX); a bad escape is E0010 and the
 *              token stays a TK_STRING. Raw newlines are allowed inside the
 *              literal (1.x accepted them). Other bytes are copied unchanged.
 *                                                          (v.s = decoded bytes;
 *                                                           intern_len(v.s) = length)
 *   TK_CHAR    'c' or '\escape' (§4.1 char literal, type u8)  (v.i = byte value
 *              0..255). Escapes as in strings (\n \t \0 \xHH \ooo ...;
 *              \u / \U only below U+0080). The closing `'` is searched on
 *              the same line. Content that is not one byte ('é',
 *              '\u00e9', 'AB', 'hello') is E0013 and a bad escape ('\q',
 *              '\x100') E0010; either way the whole literal is one
 *              TK_ERROR token. A single raw byte >= 0x80 that is not UTF-8
 *              (Latin-1 source) is kept with W0004, as in strings. An empty
 *              `''` is E0006 (one TK_ERROR); a `'` with no closing quote on
 *              its line is E0006 on the `'` alone, as in M1.
 *   TK_INTRINSIC `@` + lowercase name (`@min`, `@max`)         (v.s = name without
 *              the `@`). The lexer accepts any `@[a-z_][a-z0-9_]*`; the
 *              parser reports E0009 for unknown names and E0199 for
 *              intrinsics of later milestones. A lowercase start with an
 *              upper-case letter later (`@mIn`) is E0009 (TK_ERROR). `@` +
 *              upper case is still an @-literal phrase (@NO PROBLEMO) or
 *              E0009.
 *   punctuation and symbol operators (TK_LPAREN ... TK_OROR), see below.
 *   TK_NEWLINE end of a logical line (suppressed inside ( [ {, except that a
 *              line starting with a statement, block or banner phrase ends
 *              any unclosed brackets: the NEWLINE is produced before it and
 *              the nesting depth resets, so one stray `(` cannot swallow the
 *              rest of the file; the parser reports the unclosed bracket); consecutive
 *              blank lines produce a single TK_NEWLINE and leading blank lines
 *              none. A line with tokens always ends in TK_NEWLINE: one with an
 *              empty span at end of file is synthesised when the last line has
 *              no '\n', so the parser never sees TK_EOF mid-line.
 *   TK_EOF     end of input (repeated forever once reached).
 *   TK_ERROR   a lexical error that has already been reported; parsers should
 *              skip it (or the rest of the line) without reporting again.
 *
 * Lexical errors/warnings are reported by the lexer itself into c->diag:
 * E0003 (non-ASCII outside literals/comments), E0006, E0007, E0008, E0009,
 * E0010, E0012 (digits running into letters: `1VAR`), E0014 (malformed float
 * literal, M3), W0002 (missing comma, token still produced with TF_MISSING_PUNCT),
 * W0004 (invalid UTF-8 in a literal or comment), E0013 (char literal that is
 * not one byte). `//` comments are skipped.
 *
 * PHRASE TYPOS. An apostrophe word that starts no complete phrase (`IT'S
 * SHOWTME`, `I'LL BE BAK`) is TK_ERROR with E0006 on the `'`; the lexer
 * runs suggest_phrase over the ALL-CAPS words of its line and, when a phrase
 * is close, adds "did you mean `IT'S SHOWTIME`?" and a fix-it replacing the
 * mistyped words (which may start before the apostrophe word: `BECAUSE I'M
 * GOING TO SAY PLEAZE`). The parser should recover from such a line without
 * reporting it again (the error is already counted).
 *
 * COMMENTS (M2). `//` runs to the end of the line and produces no token.
 * `SHUT UP` (TK_SHUT_UP, KC_COMMENT) is a phrase token whose v.s is the
 * comment text (the rest of the line after the phrase, leading and trailing
 * blanks removed, without the '\n'; invalid UTF-8 in it is W0004); its span
 * covers the phrase only, word_spans
 * are SHUT and UP. The lexer consumes the comment text, so it is never
 * tokenised (an apostrophe in it is fine). The parser treats TK_SHUT_UP as
 * a comment at statement start or where a statement may end; in a legacy
 * atom list (`DO IT NOW f SHUT UP x`) it re-splits the token and calls
 * lexer_rescan_from(lx, word_spans[1].hi) so `x` is lexed after all.
 *
 * ADJACENT STRINGS. The lexer returns one TK_STRING per literal; the parser
 * concatenates adjacent ones (`"a" "b"`) into one EXPR_STRING.
 */
#ifndef ARNOLDC_FRONT_LEXER_H
#define ARNOLDC_FRONT_LEXER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "front/source.h"
#include "util/intern.h"
#include "util/strbuf.h"

struct Compiler;
struct Trie;

typedef enum KeywordClass {
    KC_OPEN,   /* block opener: IT'S SHOWTIME, LISTEN TO ME..., BECAUSE..., STICK AROUND */
    KC_MID,    /* block middle: BULLSHIT */
    KC_CLOSE,  /* block closer: YOU HAVE BEEN TERMINATED, HASTA LA VISTA, BABY, ENOUGH TALK, ... */
    KC_STMT,   /* statement starter: HEY CHRISTMAS TREE, TALK TO THE HAND, ... */
    KC_CLAUSE, /* clause inside a statement: YOU SET US UP, HERE IS MY INVITATION, ... */
    KC_BINOP,  /* operator phrase: GET UP, KNOCK KNOCK, ... */
    KC_ATLIT,  /* @-literal: @NO PROBLEMO, @I LIED */
    KC_BANNER, /* WHAT THE FUCK DID I DO WRONG */
    /* M2 */
    KC_UNOP,   /* prefix-only operator phrase: NOT TO BE, TONIGHT HELL FREEZES OVER
                  (GET DOWN is KC_BINOP but also prefix, see operators.def) */
    KC_TERNARY,/* IF IT BLEEDS, WE CAN KILL IT (the separator is soft BULLSHIT) */
    KC_EXPR,   /* other expression-level phrase: I'M A COP YOU IDIOT (cast) */
    KC_TYPE,   /* type alias: MILK IS FOR BABIES, ... (doc = canonical type name) */
    KC_COMMENT,/* SHUT UP */
    /* M4 */
    KC_TYPEOP  /* type constructor / qualifier phrase, valid only in type
                  position (parse_type.c): POINT BLANK (*), EVERYTHING FREEZES
                  (const), PHASED PLASMA RIFLE IN THE ... WATT RANGE ([N]).
                  doc = the symbol form, NOT a type name (unlike KC_TYPE) */
} KeywordClass;

typedef enum KeywordSince { SINCE_T1, SINCE_T2 } KeywordSince;
typedef enum KeywordConfidence { CONF_V, CONF_L, CONF_P, CONF_I } KeywordConfidence;

typedef enum TokenKind {
    TK_NONE = 0,  /* "no token" sentinel (never returned by the lexer) */
    TK_EOF,
    TK_NEWLINE,
    TK_ERROR,
    TK_IDENT,
    TK_INT,
    TK_FLOAT,     /* M3: 1.5, 1e9 (v.f, Token.f32) */
    TK_STRING,
    TK_CHAR,      /* 'A', '\n' (v.i = byte value) */
    TK_INTRINSIC, /* @min, @max (v.s = name without '@') */
    /* punctuation */
    TK_LPAREN,    /* ( */
    TK_RPAREN,    /* ) */
    TK_LBRACKET,  /* [ */
    TK_RBRACKET,  /* ] */
    TK_LBRACE,    /* { */
    TK_RBRACE,    /* } */
    TK_COMMA,     /* , */
    TK_DOT,       /* . */
    TK_COLON,     /* : */
    TK_ELLIPSIS,  /* ... */
    /* symbol operators: exact aliases of the operator phrases, per role
     * (src/front/operators.def). `*` `&` `-` serve several roles and are
     * resolved by the parser from their position. */
    TK_PLUS,      /* + */
    TK_MINUS,     /* - (flags: TF_SPACE_BEFORE, TF_DIGIT_AFTER) */
    TK_STAR,      /* * */
    TK_SLASH,     /* / */
    TK_PERCENT,   /* % */
    TK_AMP,       /* & */
    TK_PIPE,      /* | */
    TK_CARET,     /* ^ */
    TK_TILDE,     /* ~ */
    TK_BANG,      /* ! */
    TK_EQEQ,      /* == */
    TK_NE,        /* != */
    TK_LT,        /* < */
    TK_LE,        /* <= */
    TK_GT,        /* > */
    TK_GE,        /* >= */
    TK_SHL,       /* << */
    TK_SHR,       /* >> */
    TK_ANDAND,    /* && */
    TK_OROR,      /* || */
    /* keywords from keywords.def */
    TK_KW_FIRST_,
#define X(tok, phrase, cls, since, conf, doc) TK_##tok,
#include "front/keywords.def"
#undef X
    TK_KW_LAST_,
    TK_COUNT
} TokenKind;

#define TK_KEYWORD_COUNT ((size_t)(TK_KW_LAST_ - TK_KW_FIRST_ - 1))

static inline bool tk_is_keyword(TokenKind k) { return k > TK_KW_FIRST_ && k < TK_KW_LAST_; }

/* Token flags. */
enum {
    TF_SPACE_BEFORE  = 1u << 0, /* whitespace (or start of line) right before */
    TF_LINE_START    = 1u << 1, /* first token on its line */
    TF_DIGIT_AFTER   = 1u << 2, /* TK_MINUS immediately followed by a digit */
    TF_MISSING_PUNCT = 1u << 3, /* phrase accepted without its ',' / '!' (W0002 reported) */
    TF_RESPLIT       = 1u << 4, /* token produced by lex_resplit */
    TF_DIGIT_SEP     = 1u << 5, /* TK_INT / TK_FLOAT written with `_` separators (1_000) */
    TF_NL_BEFORE     = 1u << 6  /* first token of a physical line whose NEWLINE
                                   was suppressed (inside an open bracket) */
};

typedef struct Token {
    TokenKind kind;
    uint16_t flags;      /* TF_* */
    uint16_t nwords;     /* keyword tokens: number of trie edges matched
                            (words and in-phrase punctuation); 1 otherwise */
    uint8_t radix;       /* TK_INT: 10, 16 or 2 (0 in hand-made tokens means 10) */
    float f32;           /* TK_FLOAT (M3): the literal's text rounded directly to
                            float by strtof (+-inf when it overflows f32 although
                            v.f is finite: sema reports E0310 if the constant is
                            converted to f32). 0 for other tokens. */
    Span span;           /* whole token (for strings: including quotes) */
    const Span *word_spans; /* keyword tokens: nwords spans (arena); NULL otherwise.
                            For a missing-comma match there is no span for
                            the absent ','; nwords counts present edges only. */
    union {
        uint64_t i;      /* TK_INT: value (TK_INT never includes a sign);
                            TK_CHAR: byte value 0..255 */
        double f;        /* TK_FLOAT (M3): value (strtod of the text without
                            `_`; finite, >= 0) */
        StrId s;         /* TK_IDENT: name; TK_STRING: decoded bytes
                            (intern_len = length, may contain NUL);
                            TK_INTRINSIC: name without '@' */
        struct {
            uint32_t lo, hi; /* TK_SHUT_UP: the comment text's byte range in
                                the token's file (lex_comment_text_of): not
                                interned while lexing, since a legacy atom
                                list re-lexes the rest of a line after every
                                re-split SHUT UP (review fix: interning made
                                that quadratic in time and memory) */
        } text;
    } v;
} Token;

/* Static keyword information generated from keywords.def. */
typedef struct KeywordInfo {
    TokenKind kind;
    const char *name;     /* "ITS_SHOWTIME" */
    const char *phrase;   /* "IT'S SHOWTIME" */
    KeywordClass cls;
    KeywordSince since;
    KeywordConfidence conf;
    const char *doc;
    unsigned nwords;      /* number of space-separated words in phrase */
} KeywordInfo;

/* NULL unless tk_is_keyword(k). */
const KeywordInfo *keyword_info(TokenKind k);
/* Single-word phrase (BULLSHIT, CHILL): keyword only at statement start. */
bool keyword_is_soft(TokenKind k);
/* M5: is `word` the spelling of a soft keyword (a type cannot be named so:
 * type position reads the keyword token, never a name)? */
bool keyword_word_is_soft(const char *word);
/* "IDENT", "INT", "NEWLINE", "ITS_SHOWTIME", ... (stable; used by --emit=tokens). */
const char *token_kind_name(TokenKind k);
/* Human spelling for messages: "`IT'S SHOWTIME`", "identifier", "end of line",
 * "`(`" ... */
const char *token_kind_describe(TokenKind k);

#define LEX_MAX_PEEK 4

typedef struct Lexer {
    struct Compiler *c;
    const SourceFile *src;
    const struct Trie *trie;
    uint32_t pos;          /* next byte to scan */
    int nesting;           /* depth of ( [ {; NEWLINE suppressed when > 0 */
    bool nl_suppressed;    /* a '\n' was skipped because nesting > 0 ... */
    uint32_t nl_pos;       /* ... at this offset (the first such '\n') */
    bool has_stash;        /* stash is returned by the next scan */
    Token stash;
    bool at_line_start;
    bool emitted_eof;
    Token *pending;        /* vec: tokens pushed back by the parser (LIFO end
                              = next token); served before scanning */
    Token peeked[LEX_MAX_PEEK];
    int peeked_nesting[LEX_MAX_PEEK]; /* `nesting` right after scanning peeked[i] */
    unsigned npeeked;
    int consumed_nesting;  /* `nesting` right after the last token lexer_next
                              returned from a scan: lexer_rescan_from restores
                              it, undoing brackets of discarded lookahead */
    /* SHUT UP comment text cache for the current line (lex_comment_text) */
    bool cm_valid;
    uint32_t cm_from, cm_end, cm_trim;
    bool u8_known;
    uint32_t u8_from, u8_bad; /* first invalid UTF-8 byte at or after u8_from
                                 in the comment (UINT32_MAX: none) */
    uint32_t u8_reported;     /* last W0004 offset + 1 (0: none) */
} Lexer;

void lexer_init(Lexer *lx, struct Compiler *c, const SourceFile *src);
/* Consume and return the next token. */
Token lexer_next(Lexer *lx);
/* Look ahead without consuming: k = 0 is the token lexer_next would return.
 * k < LEX_MAX_PEEK. The pointer is valid until the next lexer call. */
const Token *lexer_peek(Lexer *lx, unsigned k);
/* Push tokens back so that toks[0] is returned next, then toks[1], ...
 * (used after lex_resplit to re-inject identifiers). */
void lexer_push_front(Lexer *lx, const Token *toks, size_t n);
/* Discard every token already scanned but not consumed (peeked tokens and
 * the internal stash; tokens pushed back with lexer_push_front are kept)
 * and continue scanning at byte offset `pos` of the same line, as if the
 * previous token had ended there. Used after re-splitting a TK_SHUT_UP in a
 * legacy atom list: lexer_rescan_from(lx, shut_up.word_spans[1].hi). `pos`
 * must not be before the end of the last consumed token. The bracket depth
 * (NEWLINE suppression) is restored to its value after the last consumed
 * token, so a discarded peeked `(` does not leak. M2 (lexer.c). */
void lexer_rescan_from(Lexer *lx, uint32_t pos);
/* Error recovery for an unclosed bracket: if the next token (lexer_peek 0,
 * the only token scanned ahead, nothing pushed back) starts a physical line
 * whose NEWLINE was suppressed (TF_NL_BEFORE), end the logical line there:
 * the unclosed brackets are dropped (nesting 0) and scanning restarts at
 * that '\n', so the next token is TK_NEWLINE and the old one follows it
 * with TF_LINE_START. This is what the lexer itself does for a line that
 * starts with a statement phrase; the parser asks for it when the line
 * starts with a soft keyword (CHILL, BULLSHIT), which the lexer cannot tell
 * from a name. Returns false (and changes nothing) otherwise. M2. */
bool lexer_break_line_before_peek(Lexer *lx);

/* Split a keyword token back into one token per trie edge: words that are
 * valid identifiers become TK_IDENT (flag TF_RESPLIT, v.s interned), ','
 * becomes TK_COMMA, '!' TK_BANG. A word that is not a valid identifier
 * (YOU'RE, @NO) yields TK_ERROR, and E0011 is reported once for the token.
 * Returns an arena array of *count tokens. Non-keyword tokens are returned
 * unchanged (count 1). */
Token *lex_resplit(struct Compiler *c, const Token *tok, size_t *count);

/* The comment text of a TK_SHUT_UP token (leading and trailing blanks
 * removed, no '\n'; may contain NUL: intern_len), interned on demand from
 * the token's file in c->sources. */
StrId lex_comment_text_of(struct Compiler *c, const Token *tok);

/* --emit=tokens: lex the whole file and append one line per token:
 *     <line>:<col>-<line>:<col> <KIND>[ <payload>]
 * where KIND is token_kind_name(), payload is: keyword phrase in quotes plus
 * " words=" and each word as line:col joined by ',' (plus " missing-punct"
 * when TF_MISSING_PUNCT); identifier name; integer value in decimal (plus
 * " hex" / " bin" for radix 16 / 2); FLOAT (M3): the value printed with
 * "%.17g" (deterministic on glibc and macOS) plus " f32=" and Token.f32
 * printed with "%.9g"; CHAR: the byte value in decimal;
 * INTRINSIC: "@name"; SHUT_UP: the keyword payload plus " text=" and the
 * comment in quotes (ESC_SHOW); string
 * bytes in quotes escaped with ESC_SHOW; for MINUS the flags " space-before"
 * and/or " digit-after". Columns of the end position are exclusive. The last
 * line is always EOF. Example:
 *     1:1-1:14 ITS_SHOWTIME "IT'S SHOWTIME" words=1:1,1:6
 *     1:14-2:1 NEWLINE
 *     2:18-2:31 STRING "hello world"
 */
void lex_dump_tokens(struct Compiler *c, const SourceFile *src, StrBuf *out);

#endif
