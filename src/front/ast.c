/* ast.c - operator tables for the AST (names for dumps, C spellings). */
#include "front/ast.h"

#include "front/operators.h"

BinOp binop_from_token(TokenKind k) {
    const OpInfo *o = op_infix(k);
    return o ? o->bin : BIN_NONE;
}

const char *binop_name(BinOp op) {
    switch (op) {
    case BIN_ADD: return "add";
    case BIN_SUB: return "sub";
    case BIN_MUL: return "mul";
    case BIN_DIV: return "div";
    case BIN_MOD: return "mod";
    case BIN_EQ: return "eq";
    case BIN_GT: return "gt";
    case BIN_LAND: return "land";
    case BIN_LOR: return "lor";
    case BIN_NE: return "ne";
    case BIN_LT: return "lt";
    case BIN_LE: return "le";
    case BIN_GE: return "ge";
    case BIN_BITAND: return "bitand";
    case BIN_BITOR: return "bitor";
    case BIN_BITXOR: return "bitxor";
    case BIN_SHL: return "shl";
    case BIN_SHR: return "shr";
    case BIN_NONE: case BIN_COUNT_: break;
    }
    return "?";
}

const char *binop_c_symbol(BinOp op) {
    switch (op) {
    case BIN_ADD: return "+";
    case BIN_SUB: return "-";
    case BIN_MUL: return "*";
    case BIN_DIV: return "/";
    case BIN_MOD: return "%";
    case BIN_EQ: return "==";
    case BIN_GT: return ">";
    case BIN_LAND: return "&&";
    case BIN_LOR: return "||";
    case BIN_NE: return "!=";
    case BIN_LT: return "<";
    case BIN_LE: return "<=";
    case BIN_GE: return ">=";
    case BIN_BITAND: return "&";
    case BIN_BITOR: return "|";
    case BIN_BITXOR: return "^";
    case BIN_SHL: return "<<";
    case BIN_SHR: return ">>";
    case BIN_NONE: case BIN_COUNT_: break;
    }
    return "?";
}

const char *unop_name(UnaryOp op) {
    switch (op) {
    case UN_NEG: return "neg";
    case UN_NOT: return "not";
    case UN_BITNOT: return "bitnot";
    case UN_ADDR: return "addr";
    case UN_DEREF: return "deref";
    case UN_NONE: case UN_COUNT_: break;
    }
    return "?";
}
