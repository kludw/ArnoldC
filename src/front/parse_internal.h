/* parse_internal.h - state and helpers shared by the parser files: parse.c
 * (top level, blocks, statements), parse_legacy.c (1.x shapes: atoms,
 * chains, calls, atom lists), parse_expr.c (the Pratt expression parser,
 * M2; calls and floats M3) and parse_type.c (types, M2; floats and void
 * M3). Private to the parser (see parse.h for
 * the M1 grammar and parse_expr.h for the M2 grammar).
 */
#ifndef ARNOLDC_FRONT_PARSE_INTERNAL_H
#define ARNOLDC_FRONT_PARSE_INTERNAL_H

#include <stdbool.h>

#include "compiler.h"
#include "front/ast.h"
#include "front/lexer.h"
#include "front/parse.h"
#include "front/parse_expr.h"
#include "front/fmt_trace.h"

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
    Span last_span;     /* span of the most recently consumed token (where
                           "expected ... after this" diagnostics point) */
    unsigned expr_nesting; /* parse_expr.c: current recursion depth */
    bool expr_too_deep; /* parse_expr.c: E0111 reported for this expression */
    /* M3: the TWO WEEKS header (parse_expr.h "M3 GRAMMAR"). While for_header
     * is set, an IDENT spelled FROM / UNTIL / BY / IN in operand position is
     * E0117 unless a bracket opened inside the header expression is still
     * open (hdr_brackets > 0: parentheses, call arguments, cast and
     * intrinsic parentheses), and phrase-typo recovery is off at bracket
     * depth 0 (the header words are ALL-CAPS identifiers). */
    bool for_header;
    unsigned hdr_brackets;
    /* M3: the function whose body is being parsed (NULL outside one): a
     * literal returned by I'LL BE BACK is a 1.x literal (W0005) only in a
     * multi-line (legacy) method header, the only place 1.x accepted it. */
    const FuncDecl *cur_func;
    /* M6: the top-level compile-time ifs being parsed, outermost first (a
     * vec of DECL_COMPTIME_IF; parse.c). While it is not empty, every
     * top-level declaration goes into the current (last) arm of its last
     * element instead of the module's vecs; each one also has its
     * BlockFrame on `blocks`. An explicit stack, so the top-level loop never
     * recurses into nested compile-time ifs. */
    Decl **ctifs;
    /* M8 (`arnoldc fmt`, fmt_trace.h): the trace being recorded (NULL for
     * every ordinary parse: then nothing below costs anything), and the
     * extra block depth of the lines being parsed that no BlockFrame
     * covers (legacy header lines under their opener, chain lines). */
    FmtTrace *trace;
    unsigned fmt_bias;
    /* M8 (fuzzing: phrase-typo recovery was quadratic on long lines): the
     * one line p_phrase_typo_if scanned to its end, [typo_scan_lo,
     * typo_scan_hi) in file typo_scan_file (0: none yet), and the start of
     * the last token on it the lexer already reported (typo_err_lo, valid
     * when typo_has_err). A line is scanned at most once. */
    uint32_t typo_scan_file, typo_scan_lo, typo_scan_hi, typo_err_lo;
    bool typo_has_err;
} Parser;

/* ---- M8: the fmt trace (parse.c; fmt_trace.h) ------------------------------- */

/* Record the role of the token at `t` (Span.lo key) when a trace is being
 * recorded; a no-op otherwise. */
void p_fmt_role(Parser *p, const Token *t, FmtRole role);
/* parse_module recording *trace (parse_module_traced, fmt_trace.c). */
AstModule *p_parse_module_traced(Compiler *c, const SourceFile *src, FmtTrace *trace);

/* ---- token helpers (parse.c) ------------------------------------------------ */

const Token *p_peek(Parser *p);
const Token *p_peek_at(Parser *p, unsigned k);
TokenKind p_kind(Parser *p);
Token p_advance(Parser *p);
static inline bool p_kind_at_eol(TokenKind k) { return k == TK_NEWLINE || k == TK_EOF; }
/* TK_ERROR: the lexer already reported this token. (In M1 a TK_CHAR was
 * reported too; from M2 it is a valid character literal.) */
static inline bool already_reported_tok(const Token *t) { return t->kind == TK_ERROR; }
bool p_at_eol(Parser *p);
/* Consume the rest of the current line including its NEWLINE. */
void p_skip_line(Parser *p);
/* p_peek, except that a soft keyword (CHILL, BULLSHIT) starting a physical
 * line inside an unclosed bracket first ends the logical line before it
 * (lexer_break_line_before_peek). Call it where a closing `)` (or other
 * in-bracket token) was expected and is missing, before reporting, so the
 * error says "found end of line" and the soft keyword is parsed as the next
 * statement instead of being skipped with the broken one. */
const Token *p_peek_bracket_recover(Parser *p);
/* Skip NEWLINE tokens and whole-line `SHUT UP` comments (a comment line is
 * a blank line, exactly like a `//` line; under --std=t1 each one is E0109
 * and then skipped). Call at the start of a line. */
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
/* Symbol operators and operator phrases of any role (infix or prefix). */
bool p_is_operator(TokenKind k);
/* Can `k` start an expression (operand or prefix operator)? parse_expr.c. */
bool p_can_start_expr(TokenKind k);
/* Spelling of a token kind for messages and fix-its, without backticks:
 * the phrase of a keyword ("GET UP") or the symbol ("+"). */
const char *p_spelling(TokenKind k);
/* The source text of a span as one line for a message (span_one_line:
 * line breaks and `//` comments become one space; arena, NUL-terminated). */
const char *p_span_str(Parser *p, Span s);
/* The same, shortened for a diagnostic message: text longer than
 * P_SHORT_TEXT bytes keeps its start and end around " ... ", so a message
 * quoting an expression stays bounded however long the line is. */
#define P_SHORT_TEXT 60u
const char *p_span_str_short(Parser *p, Span s);
/* An expression's span including the parentheses written around it. */
static inline Span p_outer_span(const Expr *e) { return e->parens ? e->paren_span : e->span; }

/* E0102 unless the current token ends the line; consumes through NEWLINE.
 * `after` describes what came before ("the `TALK TO THE HAND` operand").
 * A `SHUT UP` comment may end the line (default dialect; E0109 under
 * --std=t1). Under --std=t1, tokens that continue the line as an expression
 * (an operator, `(`, ...) get E0109 instead, since they are ArnoldC 2
 * syntax. Returns true if the line ended cleanly. */
bool p_expect_eol(Parser *p, const char *after);
/* E0109 "<what> is not part of ArnoldC 1.x (--std=t1)" at `span`. */
void p_t1_reject(Parser *p, Span span, const char *what);
/* W0413 (-Wsymbols, off by default) when `t` is a C symbol operator whose
 * Arnold phrase is `phrase` (fix-it: the phrase). parse_expr.c. */
void p_symbol_warning(Parser *p, const Token *t, TokenKind phrase);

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
 * E0110 and replace those words by a synthesised token of the suggested
 * phrase, so parsing continues as if it had been spelled correctly; returns
 * true. The run may contain apostrophe words that are not phrases (`IT'S
 * SHOWTME`, `BECAUSE I'M GOING TO SAY PLEAZE`): the lexer already reported
 * those (E0006 with the suggestion and its fix-it), so the parser only
 * recovers, without a second error. Any other lexical error on the line
 * disables the suggestion. Otherwise nothing is consumed and it returns
 * false. */
bool p_try_phrase_typo(Parser *p);
/* The same at any position of a line (the run of words starts at the
 * current token), accepting only suggestions for which `accept` is true
 * (NULL: any phrase). Used for misspelt top-level openers and, inside
 * expressions, misspelt operator phrases (`a GET UPP b`). */
bool p_phrase_typo_if(Parser *p, bool (*accept)(TokenKind));

/* Single-name slot (§4.1): IDENT, or BULLSHIT / CHILL as names. A
 * multi-word phrase keeps its phrase meaning and is E0107. `after` is the
 * keyword phrase before the slot. On error returns false (reported, nothing
 * consumed beyond the bad token). */
bool p_parse_name(Parser *p, TokenKind after, Span after_span, Ident *out);

/* ---- legacy shapes (parse_legacy.c) ------------------------------------------ */

/* atom := INT | '-'INT | name | @NO PROBLEMO | @I LIED. `context` names the
 * slot for messages ("after `GET UP`"); `ctx_span` is the phrase before the
 * operand (for "missing operand" spans). Returns NULL after reporting.
 * Under --std=t1 every ArnoldC 2 operand form (`(`, prefix operators,
 * character, hexadecimal and binary literals, `_` separators, intrinsics,
 * the ternary, casts) is E0109. Integer atoms are legacy literals. */
Expr *parse_atom(Parser *p, const char *context, Span ctx_span);
/* Integer literal from an INT token (optionally negated by a preceding '-'
 * token span). A plain decimal literal is a legacy literal: range-checked to
 * i32 (E0008) and marked int_lit.legacy; a hexadecimal, binary or `_`
 * literal (default dialect only) follows the ArnoldC 2 rules (sema).
 * NULL after reporting. */
Expr *parse_int_literal(Parser *p, bool negative, Span minus_span);
/* A legacy literal check for an operand that is a lone, unparenthesised,
 * plain decimal EXPR_INT (the only literal 1.x had): marks it
 * int_lit.legacy, range-checks it to i32 (E0008, M1 wording) and sets
 * int_lit.value. Any other expression (character, hexadecimal, binary or
 * `_` literals included) is left alone. Returns false after reporting
 * E0008. */
bool p_finish_legacy_literal(Parser *p, Expr *e);
/* M3: EXPR_FLOAT from a TK_FLOAT token, negated (and its span extended
 * over the `-` / GET DOWN at `minus_span`) when `negative`. parse_expr.c. */
Expr *p_float_expr(Parser *p, const Token *ft, bool negative, Span minus_span);
/* M4: a full expression (ternary included) INSIDE a construct that is
 * itself part of an expression or a type (an array size): it shares the
 * enclosing expression's nesting bound (MAX_EXPR_DEPTH, E0111 once) and
 * stores its tree height in *depth. Never NULL (EXPR_ERROR after
 * reporting). parse_expr.c. */
Expr *p_parse_subexpr(Parser *p, const char *context, unsigned *depth);
/* M4: parse_type for a type written inside an expression (a cast, @min,
 * PUMPING IRON, REMEMBER IT FOR YOU WHOLESALE): *size_depth receives the
 * largest height of an array-size expression in it (0 if none), which the
 * caller adds to its own height. parse_type is this at statement level
 * (it starts a fresh E0111 budget). parse_type.c. */
TypeExpr *p_parse_type_in_expr(Parser *p, unsigned *size_depth);
/* Every expression node is one level of recursion in sema and lowering, and
 * every nesting (parentheses, prefix operators, ternary parts, brace
 * literals; M5: `fn(` parameter lists) one in the parser: both are bounded,
 * like nested blocks (E0111), so a pathological line cannot overflow the
 * stack. Real expressions stay far below. (M5: moved here from
 * parse_expr.c so parse_type.c bounds fn types with the same counter.) */
#define MAX_EXPR_DEPTH PARSE_MAX_EXPR_DEPTH
/* M4/M5: E0111 "expression nested too deeply", once per statement-level
 * expression (Parser.expr_too_deep); returns an EXPR_ERROR. parse_expr.c. */
Expr *p_too_deep(Parser *p, Span at);
void p_type_too_deep(Parser *p, Span at);
/* M5: a member word (parse_expr.h "M5 GRAMMAR": after `.`, on an enum
 * member line, in an @offset_of path) at the cursor: an IDENT, a soft
 * keyword (CHILL, BULLSHIT), or the FIRST word of a multi-word phrase
 * token when that word is an identifier - the phrase is consumed and the
 * lexer rescans the line right after its first word, so the rest is lexed
 * afresh (`s.KNOCK KNOCK KNOCK t` is s.KNOCK && t). Fills *out and returns
 * true; false (nothing consumed, nothing reported) for anything else.
 * parse_expr.c. */
bool p_member_word(Parser *p, Ident *out);
/* M5: the `DO IT NOW <postfix>` statement form: with `e` NULL the cursor is
 * at `(` and a parenthesised expression is parsed first; otherwise `e` (a
 * name or a call already parsed) is the start. Then the postfix chain
 * (calls, index, slice, member, composite literal). Starts a fresh E0111
 * budget. Never NULL (EXPR_ERROR after reporting). parse_expr.c. */
Expr *p_postfix_stmt(Parser *p, Expr *e);
/* M5: is `t` an attribute intrinsic (TK_INTRINSIC named packed or align;
 * M6: also export, link, and the later inline / noreturn, which an
 * attribute line reports as E0199)? parse.c. */
bool p_is_attr_token(const Token *t);
/* M3: is `t` the IDENT `word` (exact spelling; the contextual words FROM,
 * UNTIL, BY, IN of the TWO WEEKS header)? parse_expr.c. */
bool p_ident_is(const Token *t, const char *word);
/* M3: is `t` one of the TWO WEEKS header words (FROM UNTIL BY IN)? */
bool p_is_header_word(const Token *t);
/* EXPR_NAME from an IDENT or soft-keyword token; EXPR_BOOL from an
 * @-literal token. */
Expr *p_name_expr(Parser *p, const Token *t);
Expr *p_bool_expr(Parser *p, const Token *t);

/* Chain mode of GET TO THE CHOPPER (the cursor is at the end of the
 * `GET TO THE CHOPPER x` line; `s` is the STMT_ASSIGN with its target):
 * HERE IS MY INVITATION a / <op> b ... / ENOUGH TALK. */
Stmt *parse_chain_body(Parser *p, const Token *kw, Stmt *s);
/* [GET YOUR ASS TO MARS r /] DO IT NOW (callee atoms | callee(atoms) | / read-int) */
Stmt *parse_call_stmt(Parser *p);
/* Space-separated atoms up to the end of the line, re-splitting phrases
 * (W0001 is reported by the caller from `resplit_spans`). Returns false
 * after reporting an error (the rest of the line is not consumed). */
bool parse_atom_list(Parser *p, Expr ***args, Span **resplit_spans);

#endif
