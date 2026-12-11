/* operators.h - the Pratt table (§4.4), generated from operators.def.
 * Owner: parser (P2). The table is a shared contract: lexer goldens,
 * sema messages and fmt use the same rows.
 *
 * Binding powers. For a Pratt loop `parse_expr(min_bp)`:
 *     lhs = nud();
 *     while ((op = op_infix(peek)) && op_left_bp(op) >= min_bp) {
 *         advance; rhs = parse_expr(op_right_bp(op)); lhs = binary(op, lhs, rhs);
 *     }
 *   left-assoc   lbp = 2*prec, rbp = 2*prec + 1
 *   non-assoc    same as left; the parser reports E0402 when an operand of a
 *                comparison (PREC_REL or PREC_EQ) is itself an
 *                unparenthesised comparison (`a < b < c`, `a < b == c`)
 *   right-assoc  lbp = 2*prec, rbp = 2*prec (unused by the infix rows today)
 *   prefix       the operand is parsed with OP_PREFIX_BP
 *   ternary      prefix-introduced; cond and then are parsed with
 *                OP_LOWEST_BP (full expressions, ending at WE CAN KILL IT /
 *                BULLSHIT, which are not infix operators), and the else
 *                branch with OP_LOWEST_BP too, so it extends to the end of the
 *                enclosing expression. A ternary in an operand position that
 *                requires more than OP_LOWEST_BP (any binary or prefix
 *                operand) is E0408.
 */
#ifndef ARNOLDC_FRONT_OPERATORS_H
#define ARNOLDC_FRONT_OPERATORS_H

#include <stdbool.h>
#include <stdint.h>

#include "front/ast.h"
#include "front/lexer.h"

typedef enum OpPrec {
    PREC_NONE = 0,
    PREC_TERNARY,   /* 13 in the §4.4 table (lowest) */
    PREC_LOR,       /* || CONSIDER THAT A DIVORCE */
    PREC_LAND,      /* && KNOCK KNOCK */
    PREC_BITOR,     /* |  COOL PARTY */
    PREC_BITXOR,    /* ^  ONLY THEIR MOTHER CAN TELL THEM APART */
    PREC_BITAND,    /* &  THEY WERE ALL BAD */
    PREC_EQ,        /* == != (non-assoc) */
    PREC_REL,       /* < <= > >= (non-assoc) */
    PREC_SHIFT,     /* << >> */
    PREC_ADD,       /* + - */
    PREC_MUL,       /* * / % */
    PREC_PREFIX,    /* - ! ~ & * (prefix) */
    PREC_POSTFIX    /* call (M3), index, slice, member (M4): parse_expr.c's postfix
                       loop, not operators.def rows */
} OpPrec;

typedef enum OpAssoc { ASSOC_LEFT, ASSOC_RIGHT, ASSOC_NONASSOC } OpAssoc;
typedef enum OpRole { OPR_INFIX, OPR_PREFIX } OpRole;

/* Coarse operator classes (type rules in sema/conv.h; compound-assignment
 * legality E0115; E0405 / W0406 groupings). */
typedef enum OpClass {
    OPC_NONE,
    OPC_ARITH,      /* + - * / % */
    OPC_SHIFT,      /* << >> */
    OPC_REL,        /* < <= > >= */
    OPC_EQ,         /* == != */
    OPC_BITWISE,    /* & | ^ */
    OPC_LOGICAL     /* && || */
} OpClass;

typedef struct OpInfo {
    TokenKind tok;
    OpRole role;
    OpPrec prec;
    OpAssoc assoc;
    BinOp bin;          /* OPR_INFIX */
    UnaryOp un;         /* OPR_PREFIX */
    uint8_t milestone;  /* E0199 above the current milestone */
    bool is_symbol;     /* a C symbol alias (TK_PLUS ...), not a phrase */
} OpInfo;

#define OP_LOWEST_BP 1u                       /* a full expression, ternary included */
#define OP_PREFIX_BP (2u * (unsigned)PREC_PREFIX)
#define OP_TERNARY_BP (2u * (unsigned)PREC_TERNARY) /* min_bp at which a ternary may start */

/* NULL if `k` has no row of that role. */
const OpInfo *op_infix(TokenKind k);
const OpInfo *op_prefix(TokenKind k);

static inline unsigned op_left_bp(const OpInfo *o) { return 2u * (unsigned)o->prec; }
static inline unsigned op_right_bp(const OpInfo *o) {
    return o->assoc == ASSOC_RIGHT ? 2u * (unsigned)o->prec : 2u * (unsigned)o->prec + 1u;
}

/* Per-opcode queries (PREC_NONE / OPC_NONE / TK_NONE for BIN_NONE). */
OpPrec binop_prec(BinOp op);
OpClass binop_class(BinOp op);
/* Compound assignment exists for OPC_ARITH, OPC_BITWISE and OPC_SHIFT only
 * (§4.4); anything else after `GET TO THE CHOPPER x` is E0115. */
bool binop_compound_ok(BinOp op);
/* Canonical phrase token (TK_GET_UP) and C symbol token (TK_PLUS) of an
 * opcode: fix-its, `fmt --arnold`, -Wsymbols, messages. */
TokenKind binop_phrase(BinOp op);
TokenKind binop_symbol(BinOp op);
TokenKind unop_phrase(UnaryOp op);   /* TK_GET_DOWN, TK_NOT_TO_BE, ...; M4: TK_SARAH_CONNOR, TK_OPEN_YOUR_MIND */
TokenKind unop_symbol(UnaryOp op);   /* TK_MINUS, TK_BANG, TK_TILDE, TK_AMP, TK_STAR */

#endif
