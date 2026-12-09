/* parse_internal.h - state and helpers shared by parse.c and parse_legacy.c.
 * Private to the parser (see parse.h for the grammar and the file split).
 */
#ifndef ARNOLDC_FRONT_PARSE_INTERNAL_H
#define ARNOLDC_FRONT_PARSE_INTERNAL_H

#include <stdbool.h>

#include "compiler.h"
#include "front/ast.h"
#include "front/lexer.h"
#include "front/parse.h"

/* One open block on the BlockStack (§7): {opener, span, expected closer}. */
typedef struct BlockFrame {
    TokenKind opener;   /* IT'S SHOWTIME, LISTEN TO ME..., BECAUSE..., STICK AROUND */
    Span span;          /* the opener phrase */
    TokenKind closer;   /* expected closer */
    TokenKind mid;      /* TK_BULLSHIT while an if is in its then-part, else TK_NONE */
    /* Memo of own_closer_follows (parse.c): the answer was decided by the
     * line starting at source offset scan_until (0: nothing cached;
     * src->len + 1: decided by the end of the file), so it holds for every
     * later stray closer before that line. */
    uint32_t scan_until;
    bool scan_answer;
} BlockFrame;

typedef struct Parser {
    Compiler *c;
    Lexer lx;
    const SourceFile *src;
    AstModule *m;
    Dialect dialect;
    BlockFrame *blocks; /* vec: the BlockStack of blocks being parsed */
    bool eof_swallowed; /* a token the lexer already reported (an unterminated
                           string) ran to the end of the file: the blocks left
                           open there are not reported again (E0103) */
} Parser;

/* ---- token helpers (parse.c) ------------------------------------------------ */

const Token *p_peek(Parser *p);
const Token *p_peek_at(Parser *p, unsigned k);
TokenKind p_kind(Parser *p);
Token p_advance(Parser *p);
static inline bool p_kind_at_eol(TokenKind k) { return k == TK_NEWLINE || k == TK_EOF; }
/* TK_ERROR / TK_CHAR: the lexer already reported this token. */
static inline bool already_reported_tok(const Token *t) { return t->kind == TK_ERROR || t->kind == TK_CHAR; }
bool p_at_eol(Parser *p);
/* Consume the rest of the current line including its NEWLINE. */
void p_skip_line(Parser *p);
void p_skip_newlines(Parser *p);
/* Empty span just after `s` (where something missing was expected). */
Span p_after(Span s);
LineCol p_line_col(Parser *p, Span s);

/* Phrase text of a keyword ("IT'S SHOWTIME"), or the token kind's name. */
const char *p_phrase(TokenKind k);
/* Human description of a token for "found X" messages. */
const char *p_describe(Parser *p, const Token *t);
/* Is `k` a multi-word keyword phrase other than an @-literal (a token that
 * an atom list re-splits)? */
bool p_is_phrase(TokenKind k);
/* Symbol operators and operator phrases (expression syntax: E0199 in M1). */
bool p_is_operator(TokenKind k);

/* E0102 unless the current token ends the line; consumes through NEWLINE.
 * `after` describes what came before ("the `TALK TO THE HAND` operand").
 * Tokens that continue the line as an expression (an operator, `(`, ...)
 * get E0199 instead, since they are M2+ syntax. Returns true if the line
 * ended cleanly. */
bool p_expect_eol(Parser *p, const char *after);

Stmt *p_error_stmt(Parser *p, Span span);
Expr *p_error_expr(Parser *p, Span span);

/* After an error inside a statement: skip the rest of the line, then the
 * continuation lines that cannot start a construct (chain steps, YOU SET US
 * UP, ...), silently. */
void p_recover(Parser *p);
/* The second half of p_recover: skip whole continuation lines (the current
 * token must be at a line start). */
void p_skip_orphans(Parser *p);
/* E0103 for a block (or chain) opened by `opener` at `open_span`; `at` is
 * where its closer was expected (EOF: end of file). */
void p_report_unclosed(Parser *p, TokenKind opener, Span open_span, TokenKind closer, const Token *at);
/* A line that is not valid where it appears: E0101 "expected <expected>"
 * (silent if the lexer already reported an error on it). Consumes the line
 * up to, not including, its NEWLINE. */
void p_unknown_line(Parser *p, const char *expected);
/* Skip a chain's remaining lines up to and including ENOUGH TALK, stopping
 * early (without consuming) at a line that starts a construct. */
void p_skip_chain_rest(Parser *p);
/* Does a line starting with `k` begin something the block parser must see? */
bool p_starts_construct(TokenKind k);

/* E0199 "%s not supported yet in this milestone" at `span`, with a note on
 * what M1 accepts. */
void p_unsupported(Parser *p, Span span, const char *what, const char *milestone);

/* Phrase typo at the start of a line (§7). If the current line starts with
 * a run of ALL-CAPS words that is close to a phrase in keywords.def, report
 * E0110 (unless the lexer already reported an error on the line) and
 * replace those words by a synthesised token of the suggested phrase, so
 * parsing continues as if it had been spelled correctly; returns true. A
 * line that the lexer already broke (TK_ERROR) and that is followed by a
 * `YOU SET US UP` line is treated as a declaration of its last name (the
 * legacy `RIGHT? WRONG! VAR` test). Otherwise nothing is consumed and it
 * returns false. */
bool p_try_phrase_typo(Parser *p);

/* Single-name slot (§4.1): IDENT, or BULLSHIT / CHILL as names. A
 * multi-word phrase keeps its phrase meaning and is E0107. `after` is the
 * keyword phrase before the slot. On error returns false (reported, nothing
 * consumed beyond the bad token). */
bool p_parse_name(Parser *p, TokenKind after, Span after_span, Ident *out);

/* ---- legacy shapes (parse_legacy.c) ------------------------------------------ */

/* atom := INT | '-'INT | name | @NO PROBLEMO | @I LIED. `context` names the
 * slot for messages ("after `GET UP`"); `ctx_span` is the phrase before the
 * operand (for "missing operand" spans). Returns NULL after reporting. */
Expr *parse_atom(Parser *p, const char *context, Span ctx_span);
/* Integer literal from an INT token (optionally negated by a preceding '-'
 * token span), range-checked (E0008). NULL after reporting. */
Expr *parse_int_literal(Parser *p, bool negative, Span minus_span);

/* GET TO THE CHOPPER x / HERE IS MY INVITATION a / <op> b ... / ENOUGH TALK */
Stmt *parse_chain_assign(Parser *p);
/* [GET YOUR ASS TO MARS r /] DO IT NOW (callee atoms | callee(atoms) | / read-int) */
Stmt *parse_call_stmt(Parser *p);
/* Space-separated atoms up to the end of the line, re-splitting phrases
 * (W0001 is reported by the caller from `resplit_spans`). Returns false
 * after reporting an error (the rest of the line is not consumed). */
bool parse_atom_list(Parser *p, Expr ***args, Span **resplit_spans);

#endif
