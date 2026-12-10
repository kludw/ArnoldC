/* operators.c - lookup functions over operators.def (see operators.h). */
#include "front/operators.h"

#include <stddef.h>

static const OpInfo op_table[] = {
#define OP_INFIX(tok, prec, assoc, binop, ms) \
    {TK_##tok, OPR_INFIX, prec, assoc, binop, UN_NONE, ms, TK_##tok < TK_KW_FIRST_},
#define OP_PREFIX(tok, unop, ms) \
    {TK_##tok, OPR_PREFIX, PREC_PREFIX, ASSOC_RIGHT, BIN_NONE, unop, ms, TK_##tok < TK_KW_FIRST_},
#include "front/operators.def"
};

#define OP_TABLE_LEN (sizeof op_table / sizeof op_table[0])

static const OpInfo *op_find(TokenKind k, OpRole role) {
    size_t i;
    for (i = 0; i < OP_TABLE_LEN; i++)
        if (op_table[i].tok == k && op_table[i].role == role) return &op_table[i];
    return NULL;
}

const OpInfo *op_infix(TokenKind k) { return op_find(k, OPR_INFIX); }
const OpInfo *op_prefix(TokenKind k) { return op_find(k, OPR_PREFIX); }

/* First row of an opcode with the given symbol-ness. */
static const OpInfo *op_row(OpRole role, BinOp bin, UnaryOp un, bool symbol) {
    size_t i;
    for (i = 0; i < OP_TABLE_LEN; i++) {
        const OpInfo *o = &op_table[i];
        if (o->role != role || o->is_symbol != symbol) continue;
        if (role == OPR_INFIX ? o->bin == bin : o->un == un) return o;
    }
    return NULL;
}

OpPrec binop_prec(BinOp op) {
    const OpInfo *o = op_row(OPR_INFIX, op, UN_NONE, true);
    return o ? o->prec : PREC_NONE;
}

OpClass binop_class(BinOp op) {
    switch (op) {
    case BIN_ADD: case BIN_SUB: case BIN_MUL: case BIN_DIV: case BIN_MOD: return OPC_ARITH;
    case BIN_SHL: case BIN_SHR: return OPC_SHIFT;
    case BIN_LT: case BIN_LE: case BIN_GT: case BIN_GE: return OPC_REL;
    case BIN_EQ: case BIN_NE: return OPC_EQ;
    case BIN_BITAND: case BIN_BITOR: case BIN_BITXOR: return OPC_BITWISE;
    case BIN_LAND: case BIN_LOR: return OPC_LOGICAL;
    case BIN_NONE: case BIN_COUNT_: break;
    }
    return OPC_NONE;
}

bool binop_compound_ok(BinOp op) {
    OpClass k = binop_class(op);
    return k == OPC_ARITH || k == OPC_BITWISE || k == OPC_SHIFT;
}

TokenKind binop_phrase(BinOp op) {
    const OpInfo *o = op_row(OPR_INFIX, op, UN_NONE, false);
    return o ? o->tok : TK_NONE;
}

TokenKind binop_symbol(BinOp op) {
    const OpInfo *o = op_row(OPR_INFIX, op, UN_NONE, true);
    return o ? o->tok : TK_NONE;
}

TokenKind unop_phrase(UnaryOp op) {
    const OpInfo *o = op_row(OPR_PREFIX, BIN_NONE, op, false);
    return o ? o->tok : TK_NONE;
}

TokenKind unop_symbol(UnaryOp op) {
    const OpInfo *o = op_row(OPR_PREFIX, BIN_NONE, op, true);
    return o ? o->tok : TK_NONE;
}
