/* ast.c - operator tables for the AST (names for dumps, C spellings). */
#include "front/ast.h"

BinOp binop_from_token(TokenKind k) {
    switch (k) {
    case TK_GET_UP: case TK_PLUS: return BIN_ADD;
    case TK_GET_DOWN: case TK_MINUS: return BIN_SUB;
    case TK_YOURE_FIRED: case TK_STAR: return BIN_MUL;
    case TK_HE_HAD_TO_SPLIT: case TK_SLASH: return BIN_DIV;
    case TK_I_LET_HIM_GO: case TK_PERCENT: return BIN_MOD;
    case TK_YOU_ARE_NOT_YOU_YOU_ARE_ME: case TK_EQEQ: return BIN_EQ;
    case TK_LET_OFF_SOME_STEAM_BENNET: case TK_GT: return BIN_GT;
    case TK_KNOCK_KNOCK: case TK_ANDAND: return BIN_LAND;
    case TK_CONSIDER_THAT_A_DIVORCE: case TK_OROR: return BIN_LOR;
    case TK_NE: return BIN_NE;
    case TK_LT: return BIN_LT;
    case TK_LE: return BIN_LE;
    case TK_GE: return BIN_GE;
    case TK_AMP: return BIN_BITAND;
    case TK_PIPE: return BIN_BITOR;
    case TK_CARET: return BIN_BITXOR;
    case TK_SHL: return BIN_SHL;
    case TK_SHR: return BIN_SHR;
    default: return BIN_NONE;
    }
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
