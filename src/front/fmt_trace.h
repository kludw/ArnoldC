/* fmt_trace.h - what `arnoldc fmt` needs from the front end (M8; decision
 * (b): a token-stream printer guided by the parser, never an AST
 * pretty-printer, so no comment can be lost). Owner: P1 (the src/front files and
 * src/tools/fmt*.c). Declared by the M8 contract step; P1 implements the
 * functions below (fmt_trace.c holds link-safe stubs until then) and may
 * ADD roles or fields, never repurpose one.
 *
 * THE PLAN
 *   fmt prints the file token by token from the RAW token stream (1), in
 *   source order, deciding the whitespace between two tokens itself, the
 *   indentation of each line from the LINE table (3) and the spacing and
 *   spelling of ambiguous tokens from the ROLE table (2). Everything between
 *   two raw tokens is whitespace, newlines and `//` comments (the comment
 *   text of a `SHUT UP` token, Token.v.s, is consumed by the lexer: it is in
 *   the gap right after that token's span), so comments come from the gaps,
 *   verbatim, with no lexer change:
 *
 *   (1) lex_tokens_quiet: the whole file lexed exactly like --emit=tokens
 *       (lexer_init + lexer_next to EOF, no parser re-splits or rescans),
 *       WITHOUT reporting any diagnostic (the parse in (2) already reported
 *       the lexical ones once). Spans index the NORMALISED text
 *       (source.h: BOM dropped, CRLF -> LF): fmt prints from src->text, so
 *       CRLF and a BOM disappear by construction. CAUTION: a string literal
 *       spanning lines keeps the CR of a CRLF at run time
 *       (source_lf_had_cr); fmt must re-insert those CRs inside string
 *       literals (the only bytes of a literal the normalisation touched),
 *       or refuse to touch such a file.
 *   (2) parse_module_traced: parse_module plus the trace below. The roles
 *       are recorded where the parser DECIDES them (Pratt nud/led,
 *       parse_type, the lvalue grammar, parse_legacy's atom lists, the
 *       W0413 call sites p_symbol_warning), keyed by the token's
 *       Span.lo, so they match the raw tokens of (1) by offset. A token
 *       with no entry is FR_NONE.
 *   (3) the line table: the block depth of every LOGICAL line (a line
 *       starting a statement, a declaration, a block opener / middle /
 *       closer, a case label, a record member, a chain step, a legacy
 *       header line ...), from the parser's BlockStack. Continuation lines
 *       inside brackets (raw tokens with TF_NL_BEFORE) are not entries:
 *       fmt indents them one level deeper than their logical line (a line
 *       whose first token is a closing bracket: at the logical line's
 *       depth).
 *
 * fmt never formats a file whose parse reported an error (decision (a)),
 * so the trace only needs to be right for error-free parses; it must
 * never crash on erroneous input (fuzz_fmt).
 *
 * AS IMPLEMENTED (M8, P1). Parser.trace is NULL for every ordinary parse
 * and nothing is recorded then. Roles: p_fmt_role at the parser's decision
 * points (pratt_loop FR_BINARY, prefix_expr FR_PREFIX / FR_NEG_LITERAL,
 * the lvalue derefs and the for-in `&` FR_PREFIX, call / compact-header /
 * `fn(` / legacy `DO IT NOW f(` parentheses FR_CALL_PAREN, index_or_slice
 * FR_INDEX_BRACKET + FR_SLICE_COLON, typed brace literals
 * FR_BRACE_ATTACHED, named brace fields FR_TYPE_COLON, parse_type FR_TYPE_STAR
 * and FR_TYPE_BRACKET (on the closing `]` / WATT RANGE too), compound
 * assignment FR_COMPOUND_OP, chain steps FR_CHAIN_OP, legacy negative atoms
 * FR_ATOM_NEG, re-split phrases (resplit_here, p_member_word) FR_RESPLIT);
 * the --arnold phrase in p_symbol_warning, before its -Wsymbols check. Any
 * other `:` is a type colon to the printer, which also attaches the `(` of
 * an intrinsic, a cast, PUMPING IRON and REMEMBER IT FOR YOU WHOLESALE by
 * token kind; FR_COMMENT_SHUT_UP is not recorded (the printer handles
 * TK_SHUT_UP by kind). Lines: p_advance records every consumed token with
 * TF_LINE_START (parse.c fmt_note_line): depth = the weight of the open
 * BlockFrames (a switch weighs 2) + Parser.fmt_bias (1 for main's and a
 * legacy method's header lines, for a chain's lines), minus the innermost
 * frame's weight for its closer and 1 for its middle phrase.
 */
#ifndef ARNOLDC_FRONT_FMT_TRACE_H
#define ARNOLDC_FRONT_FMT_TRACE_H

#include <stddef.h>
#include <stdint.h>

#include "front/ast.h"
#include "front/lexer.h"
#include "front/source.h"

struct Compiler;

/* Role of a token where the token alone does not say how to print it. */
typedef enum FmtRole {
    FR_NONE = 0,       /* default spacing for the token kind */
    FR_BINARY,         /* infix operator, phrase or symbol (`a - b`, `a * b`, `a & b`) */
    FR_PREFIX,         /* prefix operator (`-x`, `!x`, `~x`, `*p`, `&x`, `GET DOWN x`,
                          `OPEN YOUR MIND p`, lvalue deref prefixes); symbols attach
                          to their operand, phrases are followed by one space */
    FR_NEG_LITERAL,    /* a `-` folded into a numeric literal (`-5`, `-1.5`): attached,
                          never an operator for --arnold */
    FR_ATOM_NEG,       /* a legacy atom-list negative literal (`DO IT NOW f a -1`):
                          blank before, attached to the digits; NEVER `a - 1` */
    FR_COMPOUND_OP,    /* the operator of a compound assignment
                          (`GET TO THE CHOPPER x + 1`, `... x GET UP 1`) */
    FR_CHAIN_OP,       /* the operator starting a legacy chain step line */
    FR_CALL_PAREN,     /* `(` of a call, intrinsic, cast, PUMPING IRON, ...: attached
                          to what precedes it */
    FR_INDEX_BRACKET,  /* `[` of an index or slice: attached to its operand */
    FR_SLICE_COLON,    /* `:` of `a[lo:hi]`: no blanks */
    FR_TYPE_COLON,     /* `:` of `x: T` (declarations, parameters, record members, enum
                          base, named composite-literal fields `{x: 1}`): `x: T` */
    FR_BRACE_ATTACHED, /* `{` of a typed composite literal `T{...}`: attached to T */
    FR_TYPE_STAR,      /* `*` in type position (`*T`): attached to T, never rewritten
                          by --arnold (W0413 does not flag it) */
    FR_TYPE_BRACKET,   /* `[` of an array / slice type (`[N]T`, `[]T`) */
    FR_RESPLIT,        /* a phrase token the parser re-split into identifiers (legacy
                          atom lists, single-name slots, member words): print its
                          words exactly as written, one blank between them; never
                          canonicalise its punctuation (no W0002 comma) */
    FR_COMMENT_SHUT_UP /* a `SHUT UP` token used as a comment (not re-split) */
} FmtRole;

/* One role entry. */
typedef struct FmtTok {
    uint32_t lo;       /* Span.lo of the raw token (key) */
    uint8_t role;      /* FmtRole */
    uint16_t phrase;   /* --arnold: for a C symbol operator that W0413 (-Wsymbols)
                          would flag, the TokenKind of its Arnold phrase in this
                          role (operators.def binop_phrase / unop_phrase), else
                          TK_NONE */
} FmtTok;

/* One logical line. */
typedef struct FmtLine {
    uint32_t lo;       /* Span.lo of the line's first raw token */
    uint16_t depth;    /* block depth: 0 for top-level declarations and their
                          openers/closers, +1 inside each function body, if/else
                          arm, loop body, record/union/enum body, compile-time if
                          arm, switch (MY DADDY IS lines at switch depth + 1,
                          case bodies + 2), legacy method parameter lines and
                          chain step lines (+1 under their opener) */
} FmtLine;

/* A source range whose text the AST keeps (M8 addition): the condition of
 * TRUST ME (AssertInfo.cond_text, printed by a failing assertion). fmt
 * keeps every blank (or its absence) between two of its tokens as written
 * and never rewrites a symbol in it (--arnold): the message would change. */
typedef struct FmtSpan {
    uint32_t lo, hi;
} FmtSpan;

typedef struct FmtTrace {
    FmtTok *toks;      /* vec (arena); not necessarily sorted: fmt sorts by lo, a
                          later entry for the same lo wins */
    FmtLine *lines;    /* vec (arena), same rule */
    FmtSpan *verbatim; /* vec (arena): ranges kept as written (above) */
} FmtTrace;

/* (1) Every raw token of src (as --emit=tokens), the final TK_EOF
 * included, in an arena array; *n receives the count. Reports nothing. */
Token *lex_tokens_quiet(struct Compiler *c, const SourceFile *src, size_t *n);

/* (2)+(3) parse_module(c, src), filling *trace (zeroed by the caller).
 * Diagnostics as parse_imported_module: a file with no declaration at all
 * (empty, or only comments) is no E0108 here, since fmt formats modules as
 * well as programs. */
AstModule *parse_module_traced(struct Compiler *c, const SourceFile *src, FmtTrace *trace);

#endif
