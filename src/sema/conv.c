/* conv.c - the conversion matrix (one table) and operator typing (conv.h). */
#include "sema/conv.h"

#include "front/operators.h"

/* Row / column index of a concrete scalar type in conv_table, -1 otherwise. */
static int conv_index(const Type *t) {
    if (!t) return -1;
    switch (t->kind) {
    case TY_BOOL: return 0;
    case TY_I8: return 1;
    case TY_I16: return 2;
    case TY_I32: return 3;
    case TY_I64: return 4;
    case TY_ISIZE: return 5;
    case TY_U8: return 6;
    case TY_U16: return 7;
    case TY_U32: return 8;
    case TY_U64: return 9;
    case TY_USIZE: return 10;
    case TY_F32: return 11;
    case TY_F64: return 12;
    default: return -1;
    }
}

#define CONV_N CONV_TABLE_SIZE

/* THE conversion matrix (§4.2): row = from, column = to. Cell legend in
 * conv.h. Every cell is covered by tests (test_conv.c, tests/lang/m2/conv,
 * M3: tests/lang/m3/conv for the float rows and columns). Keep the layout:
 * tools/gen_conv_tests.py may parse these lines (format in conv.h). */
static const char conv_table[CONV_N][CONV_N + 1] = {
    /*            to: bool i8 i16 i32 i64 isize u8 u16 u32 u64 usize f32 f64 */
    /* bool  */ "=BBBBBBBBBB--",
    /* i8    */ "T=WWWWcccccII",
    /* i16   */ "Tc=WWWcccccII",
    /* i32   */ "Tcc=WWcccccII",
    /* i64   */ "Tccc=ccccccII",
    /* isize */ "TcccW=cccccII",
    /* u8    */ "TcWWWW=WWWWII",
    /* u16   */ "TccWWWc=WWWII",
    /* u32   */ "TcccWccc=WWII",
    /* u64   */ "Tcccccccc=cII",
    /* usize */ "TccccccccW=II",
    /* f32   */ "-SSSSSSSSSS=W",
    /* f64   */ "-SSSSSSSSSSR=",
};

ConvCell conv_cell(const Type *from, const Type *to) {
    int i = conv_index(from), j = conv_index(to);
    if (i < 0 || j < 0) return CONV_NONE;
    return (ConvCell)conv_table[i][j];
}

static bool is_untyped_num(const Type *t) {
    return t && (t->kind == TY_UNTYPED_INT || t->kind == TY_UNTYPED_BOOL);
}

/* M3: an untyped float constant. */
static bool is_untyped_float(const Type *t) { return t && t->kind == TY_UNTYPED_FLOAT; }
/* M3: a float or an untyped float constant. */
static bool is_floatish(const Type *t) { return type_is_float(t) || is_untyped_float(t); }

bool conv_implicit(const Type *from, const Type *to) {
    ConvCell c;
    if (!from || !to) return false;
    if (type_is_poison(from) || type_is_poison(to)) return true;
    if (from == to) return true;
    if (from->kind == TY_UNTYPED_INT) return type_is_integer(to) || type_is_float(to);
    if (from->kind == TY_UNTYPED_BOOL) return type_is_integer(to) || type_is_bool(to);
    if (from->kind == TY_UNTYPED_FLOAT) return type_is_float(to);
    c = conv_cell(from, to);
    return c == CONV_IDENTITY || c == CONV_WIDEN || c == CONV_BOOL_TO_INT;
}

bool conv_cast_ok(const Type *from, const Type *to) {
    if (!from || !to) return false;
    if (type_is_poison(from) || type_is_poison(to)) return true;
    if (from->kind == TY_UNTYPED_INT) return type_is_integer(to) || type_is_bool(to) || type_is_float(to);
    if (from->kind == TY_UNTYPED_BOOL) return type_is_integer(to) || type_is_bool(to);
    if (from->kind == TY_UNTYPED_FLOAT) return type_is_integer(to) || type_is_float(to);
    return conv_cell(from, to) != CONV_NONE;
}

bool conv_truth_ok(const Type *t) {
    return t && (type_is_poison(t) || type_is_bool(t) || type_is_integer(t) || is_untyped_num(t));
}

const Type *conv_default(const TypeTable *tt, const Type *t) {
    if (is_untyped_num(t)) return type_scalar(tt, TY_I32);
    if (is_untyped_float(t)) return type_scalar(tt, TY_F64);
    return t;
}

/* M3: common type when at least one operand is a float or an untyped float
 * (conv.h "M3 FLOATS IN OPERATORS"); neither is poison and a != b. */
static const Type *conv_common_float(const TypeTable *tt, const Type *a, const Type *b, DiagCode *err) {
    const Type *f = is_floatish(a) ? a : b, *o = is_floatish(a) ? b : a;
    if (is_floatish(o)) {
        if (is_untyped_float(f) && is_untyped_float(o)) return f;
        if (is_untyped_float(f)) return o; /* untyped float + float T -> T */
        if (is_untyped_float(o)) return f;
        return type_scalar(tt, TY_F64); /* f32 and f64 */
    }
    if (o->kind == TY_UNTYPED_INT) return f; /* untyped float stays untyped */
    if (err) *err = type_is_integer(o) ? DIAG_E0312 : DIAG_E0313;
    return NULL;
}

const Type *conv_common(const TypeTable *tt, const Type *a, const Type *b, DiagCode *err) {
    if (!a || !b) return NULL;
    if (type_is_poison(a)) return a;
    if (type_is_poison(b)) return b;
    if (a == b) return a;
    if (is_floatish(a) || is_floatish(b)) return conv_common_float(tt, a, b, err);
    if (is_untyped_num(a) && is_untyped_num(b)) {
        /* different untyped kinds: an untyped bool counts as the integer 1/0 */
        return type_scalar(tt, TY_UNTYPED_INT);
    }
    if (is_untyped_num(a) || is_untyped_num(b)) {
        const Type *u = is_untyped_num(a) ? a : b, *t = is_untyped_num(a) ? b : a;
        if (type_is_integer(t)) return t;
        if (type_is_bool(t)) {
            /* bool and an untyped bool stay bool; bool and an untyped integer:
             * the bool widens ('B') to the integer constant's default, int */
            return u->kind == TY_UNTYPED_BOOL ? t : type_scalar(tt, TY_I32);
        }
        if (err) *err = DIAG_E0313;
        return NULL;
    }
    /* bool and a concrete integer: the bool widens ('B') to the integer */
    if (type_is_bool(a) && type_is_integer(b)) return b;
    if (type_is_bool(b) && type_is_integer(a)) return a;
    if (conv_cell(a, b) == CONV_WIDEN) return b;
    if (conv_cell(b, a) == CONV_WIDEN) return a;
    /* E0315 only for two integers of different signedness; any other pair
     * without a common type is E0313. In M2 the callers reject strings and
     * other non-operands first (E0303), so E0313 is reached only from this
     * function's unit test; floats (M3) and pointers (M4) make it live. */
    if (err)
        *err = type_is_integer(a) && type_is_integer(b) && type_is_signed(a) != type_is_signed(b) ? DIAG_E0315
                                                                                                  : DIAG_E0313;
    return NULL;
}

/* May `t` be an operand of + - * / % < <= > >= next to `other`? A concrete
 * bool only next to an integer: a typed one, or an untyped constant (an
 * untyped bool counts as the integer 1 / 0 here). */
static bool arith_operand_ok(const Type *t, const Type *other) {
    if (type_is_integer(t) || is_untyped_num(t) || is_floatish(t)) return true;
    return type_is_bool(t) && (type_is_integer(other) || is_untyped_num(other));
}

static void set_typing(OpTyping *out, const Type *l, const Type *r, const Type *res) {
    if (!out) return;
    out->lhs = l;
    out->rhs = r;
    out->result = res;
}

bool conv_binary(const TypeTable *tt, BinOp op, const Type *lhs, const Type *rhs, OpTyping *out, DiagCode *err,
                 bool *bad_rhs) {
    const Type *b = type_scalar(tt, TY_BOOL), *common;
    OpClass k = binop_class(op);
    if (bad_rhs) *bad_rhs = false;
    if (type_is_poison(lhs) || type_is_poison(rhs)) {
        const Type *p = type_scalar(tt, TY_POISON);
        set_typing(out, p, p, p);
        return true;
    }
    if (k == OPC_EQ && (is_floatish(lhs) || is_floatish(rhs))) { /* M3: IEEE == / != */
        bool lok = is_floatish(lhs) || conv_truth_ok(lhs), rok = is_floatish(rhs) || conv_truth_ok(rhs);
        if (!lok || !rok) {
            if (bad_rhs) *bad_rhs = lok;
            if (err) *err = DIAG_E0303;
            return false;
        }
        common = conv_common(tt, lhs, rhs, err);
        if (!common) return false;
        set_typing(out, common, common, b);
        return true;
    }
    switch (k) {
    case OPC_LOGICAL:
        if (!conv_truth_ok(lhs) || !conv_truth_ok(rhs)) {
            if (bad_rhs) *bad_rhs = conv_truth_ok(lhs);
            if (err) *err = DIAG_E0303;
            return false;
        }
        set_typing(out, b, b, b);
        return true;
    case OPC_SHIFT: {
        const Type *count;
        if (!(type_is_integer(lhs) || is_untyped_num(lhs)) || !(type_is_integer(rhs) || is_untyped_num(rhs))) {
            if (bad_rhs) *bad_rhs = type_is_integer(lhs) || is_untyped_num(lhs);
            if (err) *err = DIAG_E0303;
            return false;
        }
        count = is_untyped_num(rhs) ? type_scalar(tt, TY_I32) : rhs;
        lhs = lhs->kind == TY_UNTYPED_BOOL ? type_scalar(tt, TY_UNTYPED_INT) : lhs;
        set_typing(out, lhs, count, lhs);
        return true;
    }
    case OPC_ARITH:
    case OPC_REL:
        /* integers and untyped constants; a concrete bool only next to an
         * integer operand, which it widens to (bool -> integer is implicit,
         * §4.2), so `b + b` is still E0303 */
        if (!arith_operand_ok(lhs, rhs) || !arith_operand_ok(rhs, lhs)) {
            if (bad_rhs) *bad_rhs = arith_operand_ok(lhs, rhs);
            if (err) *err = DIAG_E0303;
            return false;
        }
        if ((type_is_bool(lhs) && is_untyped_num(rhs)) || (is_untyped_num(lhs) && type_is_bool(rhs)))
            common = type_scalar(tt, TY_I32); /* bool + constant: both int */
        else
            common = conv_common(tt, lhs, rhs, err);
        if (!common) return false;
        if (common->kind == TY_UNTYPED_BOOL) common = type_scalar(tt, TY_UNTYPED_INT);
        set_typing(out, common, common, k == OPC_REL ? b : common);
        return true;
    case OPC_EQ:
    case OPC_BITWISE:
        if (!conv_truth_ok(lhs) || !conv_truth_ok(rhs)) { /* scalar values only (floats: E0303 for & | ^) */
            if (bad_rhs) *bad_rhs = conv_truth_ok(lhs);
            if (err) *err = DIAG_E0303;
            return false;
        }
        common = conv_common(tt, lhs, rhs, err);
        if (!common) return false;
        set_typing(out, common, common, k == OPC_EQ ? b : common);
        return true;
    case OPC_NONE:
        break;
    }
    if (err) *err = DIAG_E0303;
    return false;
}

bool conv_unary(const TypeTable *tt, UnaryOp op, const Type *operand, OpTyping *out, DiagCode *err) {
    if (type_is_poison(operand)) {
        set_typing(out, operand, NULL, operand);
        return true;
    }
    switch (op) {
    case UN_NOT:
        if (!conv_truth_ok(operand)) break;
        set_typing(out, type_scalar(tt, TY_BOOL), NULL, type_scalar(tt, TY_BOOL));
        return true;
    case UN_NEG:
    case UN_BITNOT:
        if (op == UN_NEG && is_floatish(operand)) { /* M3 */
            set_typing(out, operand, NULL, operand);
            return true;
        }
        if (type_is_integer(operand)) {
            set_typing(out, operand, NULL, operand);
            return true;
        }
        if (is_untyped_num(operand)) {
            const Type *u = type_scalar(tt, TY_UNTYPED_INT);
            set_typing(out, u, NULL, u);
            return true;
        }
        break;
    case UN_ADDR:
    case UN_DEREF:
    case UN_NONE:
    case UN_COUNT_:
        break;
    }
    if (err) *err = DIAG_E0303;
    return false;
}
