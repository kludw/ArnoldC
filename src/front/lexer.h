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
 *   TK_INT     decimal digits; 0x/0b/1_000 and float forms  (v.i = magnitude)
 *              are E0199 until M2/M3; over UINT64_MAX is E0008
 *   TK_STRING  "..." with C escapes (\n \t \r \a \b \f \v \\ \" \' \?
 *              \ooo \xHH \uXXXX \UXXXXXXXX); a bad escape is E0010 and the
 *              token stays a TK_STRING. Raw newlines are allowed inside the
 *              literal (1.x accepted them). Other bytes are copied unchanged.
 *                                                          (v.s = decoded bytes;
 *                                                           intern_len(v.s) = length)
 *   TK_CHAR    'c' or '\escape' (§4.1 char literal, M2): recognised so that it
 *              gets E0199 "not supported yet" rather than E0006; no payload.
 *              A lone or unterminated `'` is still E0006.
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
 * E0010, E0012 (digits running into letters: `1VAR`), W0002 (missing comma, token still produced with TF_MISSING_PUNCT),
 * W0004 (invalid UTF-8 in a literal or comment). `//` comments are skipped.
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
    KC_BANNER  /* WHAT THE FUCK DID I DO WRONG */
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
    TK_STRING,
    TK_CHAR,      /* 'A', '\n': lexed (and reported E0199) until M2 */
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
    /* symbol operators (aliases of operator phrases; parsed from M2, lexed
     * from M0 so they get proper tokens and diagnostics) */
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
    TF_RESPLIT       = 1u << 4  /* token produced by lex_resplit */
};

typedef struct Token {
    TokenKind kind;
    uint16_t flags;      /* TF_* */
    uint16_t nwords;     /* keyword tokens: number of trie edges matched
                            (words and in-phrase punctuation); 1 otherwise */
    Span span;           /* whole token (for strings: including quotes) */
    const Span *word_spans; /* keyword tokens: nwords spans (arena); NULL otherwise.
                            For a missing-comma match there is no span for
                            the absent ','; nwords counts present edges only. */
    union {
        uint64_t i;      /* TK_INT: value (TK_INT never includes a sign) */
        double f;        /* reserved for float literals (M3) */
        StrId s;         /* TK_IDENT: name; TK_STRING: decoded bytes */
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
    unsigned npeeked;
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

/* Split a keyword token back into one token per trie edge: words that are
 * valid identifiers become TK_IDENT (flag TF_RESPLIT, v.s interned), ','
 * becomes TK_COMMA, '!' TK_BANG. A word that is not a valid identifier
 * (YOU'RE, @NO) yields TK_ERROR, and E0011 is reported once for the token.
 * Returns an arena array of *count tokens. Non-keyword tokens are returned
 * unchanged (count 1). */
Token *lex_resplit(struct Compiler *c, const Token *tok, size_t *count);

/* --emit=tokens: lex the whole file and append one line per token:
 *     <line>:<col>-<line>:<col> <KIND>[ <payload>]
 * where KIND is token_kind_name(), payload is: keyword phrase in quotes plus
 * " words=" and each word as line:col joined by ',' (plus " missing-punct"
 * when TF_MISSING_PUNCT); identifier name; integer value in decimal; string
 * bytes in quotes escaped with ESC_SHOW; for MINUS the flags " space-before"
 * and/or " digit-after". Columns of the end position are exclusive. The last
 * line is always EOF. Example:
 *     1:1-1:14 ITS_SHOWTIME "IT'S SHOWTIME" words=1:1,1:6
 *     1:14-2:1 NEWLINE
 *     2:18-2:31 STRING "hello world"
 */
void lex_dump_tokens(struct Compiler *c, const SourceFile *src, StrBuf *out);

#endif
