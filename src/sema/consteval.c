/* consteval.c - constant folding of typed expressions (§3.2 sema/consteval.c,
 * §4.2 "untyped constants", sema.h S2) and W0311.
 *
 * M2 scope: runtime expressions whose operands are all known (literals,
 * @min/@max, casts and conversions of known values). Const contexts
 * (IT CAN'T BE BARGAINED WITH, array sizes, case labels) join in M3/M4 and reuse the
 * exact arithmetic below. M4: pointer, array, slice and str values are
 * never folded (no ExprConst); PUMPING IRON and the .len of an array are
 * usize constants set by sema_expr (S31).
 *
 * Folding computes EXACTLY what the generated code computes (lir.h "width",
 * arnold_rt_api.h helpers): + - * wrap at the operand type; / and % truncate
 * toward zero, % takes the dividend's sign, MIN / -1 == MIN, MIN % -1 == 0;
 * a shift count is masked to the width (as uint64_t, so a negative count of
 * a signed type is masked after conversion modulo 2^64) and >> on signed
 * types is arithmetic; ~ is bitwise; comparisons and logical operators give
 * bool 0/1. Division or modulo by a constant zero is not folded (it panics
 * at run time, S2).
 *
 * W0311 ("constant expression wraps around at run time", §4.2 rule 3): an
 * operation on known operands whose exact mathematical result differs from
 * the folded value: + - * / (MIN / -1) and unary minus whose exact result
 * does not fit the type, a left shift whose result does not fit or whose
 * count is outside [0, width), a right shift whose count is outside
 * [0, width) (and whose masked result differs from the exact 0 / -1). ~,
 * comparisons, logical operators, casts and implicit (widening) conversions
 * never wrap. Reported at the innermost such operation, once per folded
 * root. A shift whose count is outside [0, width) gets its own wording
 * (the count is masked; the exact value is not what happens), and it is
 * reported whether or not the shifted operand is known: `s << 9` with
 * s: u8 shifts by 1 at run time, a constant fact about the program
 * (binary operators, compound `<<=` / `>>=` and chain steps alike;
 * sema_check_shift_count). Chains into
 * an `int` are folded only within their operands (legacy semantics, decision
 * (d): a wrapping 1.x chain compiles silently, exactly as on the JVM); a
 * chain into any other type is folded step by step and its first wrapping
 * step gets W0311 (fold_chain).
 *
 * M3:
 *   - floats fold with IEEE semantics at their type: f64 in double; f32 in
 *     double rounded once to float (type_float_round), which is exactly
 *     what f32 arithmetic gives for + - * / and fmod; / never panics,
 *     % is fmod (fold_fmod: exact, no libm); comparisons are IEEE (NaN is
 *     unequal to everything); float -> integer saturates (fold_f2i, the
 *     ar_f2i_* helpers' rule); integer -> float and f64 -> f32 round to
 *     nearest. Floats never get W0311 (overflow to inf is IEEE, not a wrap);
 *     in a const context an operation whose finite operands overflow its
 *     float type is E0310 (float_op_overflows; `1.0 / 0.0` and infinite
 *     operands are IEEE values, never errors).
 *   - const contexts (sema_fold_const): W0311 becomes E0310, and pending
 *     integer trees were already folded exactly in 128 bits (I128 below,
 *     used by check_expr.c's materialisation); so were, in every context,
 *     the integer-kind subtrees that meet a float type (the kind rule),
 *     converted once with i128_to_float.
 *   - a node whose cv is already known (a pending root folded when it was
 *     materialised, a constant's name) is not refolded.
 */
#include <float.h>
#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "front/operators.h"
#include "sema/comptime.h"
#include "sema/sema_internal.h"
#include "util/strbuf.h"
#include "util/vec.h"

/* ---- exact arithmetic -------------------------------------------------------- */

static Exact ex_make(uint64_t mag, bool neg) {
    Exact e;
    e.mag = mag;
    e.neg = neg && mag != 0;
    e.huge = false;
    return e;
}

static Exact ex_huge(bool neg) {
    Exact e;
    e.mag = 0;
    e.neg = neg;
    e.huge = true;
    return e;
}

Exact exact_of_bits(const Type *t, uint64_t bits) {
    if (type_is_signed(t) && (bits >> 63)) return ex_make((uint64_t)0 - bits, true);
    return ex_make(bits, false);
}

Exact exact_of_const(IntConst v) { return ex_make(v.mag, v.neg); }

Exact exact_add(Exact a, Exact b) {
    if (a.huge || b.huge) return ex_huge(a.huge ? a.neg : b.neg);
    if (a.neg == b.neg) {
        uint64_t m = a.mag + b.mag;
        if (m < a.mag) return ex_huge(a.neg);
        return ex_make(m, a.neg);
    }
    if (a.mag >= b.mag) return ex_make(a.mag - b.mag, a.neg);
    return ex_make(b.mag - a.mag, b.neg);
}

Exact exact_neg(Exact a) {
    a.neg = !a.neg;
    if (!a.huge && a.mag == 0) a.neg = false;
    return a;
}

Exact exact_sub(Exact a, Exact b) { return exact_add(a, exact_neg(b)); }

Exact exact_mul(Exact a, Exact b) {
    bool neg = a.neg != b.neg;
    if ((!a.huge && a.mag == 0) || (!b.huge && b.mag == 0)) return ex_make(0, false);
    if (a.huge || b.huge) return ex_huge(neg);
    if (b.mag > UINT64_MAX / a.mag) return ex_huge(neg);
    return ex_make(a.mag * b.mag, neg);
}

Exact exact_div(Exact a, Exact b) {
    if (a.huge || b.huge || b.mag == 0) return ex_huge(a.neg != b.neg);
    return ex_make(a.mag / b.mag, a.neg != b.neg);
}

Exact exact_mod(Exact a, Exact b) {
    if (a.huge || b.huge || b.mag == 0) return ex_huge(a.neg);
    return ex_make(a.mag % b.mag, a.neg);
}

Exact exact_shl(Exact a, uint64_t n) {
    if (!a.huge && a.mag == 0) return a;
    if (a.huge || n >= 64 || a.mag > (UINT64_MAX >> n)) return ex_huge(a.neg);
    return ex_make(a.mag << n, a.neg);
}

int exact_cmp(Exact a, Exact b) {
    if (a.neg != b.neg) return a.neg ? -1 : 1;
    if (a.huge || b.huge) {
        int sa = a.huge ? 1 : 0, sb = b.huge ? 1 : 0;
        int r = sa == sb ? 0 : (sa > sb ? 1 : -1);
        return a.neg ? -r : r;
    }
    if (a.mag == b.mag) return 0;
    if (a.neg) return a.mag > b.mag ? -1 : 1;
    return a.mag > b.mag ? 1 : -1;
}

bool exact_fits(Exact v, const Type *t) {
    if (v.huge) return false;
    return intconst_fits(intconst_make(v.mag, v.neg), t);
}

const char *exact_str(Arena *a, Exact v) {
    if (v.huge) return v.neg ? "a negative value beyond 64 bits" : "a value beyond 64 bits";
    return arena_printf(a, "%s%" PRIu64, v.neg ? "-" : "", v.mag);
}

const char *bits_str(Arena *a, const Type *t, uint64_t bits) { return exact_str(a, exact_of_bits(t, bits)); }

/* ---- one operation ------------------------------------------------------------- */

uint64_t fold_conv(const Type *from, uint64_t bits, const Type *to) {
    (void)from;
    if (type_is_bool(to)) return bits != 0;
    /* bits are already sign- or zero-extended per `from` (bool: 0/1), so
     * truncating and re-extending at `to` is C's conversion (modulo 2^N). */
    return type_wrap_bits(to, bits);
}

bool fold_unary(UnaryOp op, const Type *t, uint64_t a, uint64_t *out, bool *wraps, Exact *exact) {
    Exact ex = exact_of_bits(t, a);
    *wraps = false;
    switch (op) {
    case UN_NEG:
        *out = type_wrap_bits(t, (uint64_t)0 - a);
        *exact = exact_neg(ex);
        *wraps = !exact_fits(*exact, t);
        return true;
    case UN_BITNOT:
        *out = type_wrap_bits(t, ~a);
        *exact = exact_of_bits(t, *out);
        return true;
    case UN_NOT:
        *out = a == 0;
        *exact = ex_make(*out, false);
        return true;
    case UN_NONE:
    case UN_ADDR:
    case UN_DEREF:
    case UN_COUNT_:
        break;
    }
    return false;
}

/* Arithmetic right shift of the sign-extended bits by n < 64. */
static uint64_t sar64(uint64_t bits, unsigned n) {
    if (bits >> 63) return ~(~bits >> n);
    return bits >> n;
}

bool fold_binary(BinOp op, const Type *lt, uint64_t a, const Type *rt, uint64_t b, const Type *res, uint64_t *out,
                 bool *wraps, Exact *exact) {
    Exact ea = exact_of_bits(lt, a), eb = exact_of_bits(rt, b), r;
    unsigned w = type_bits(lt);
    *wraps = false;
    switch (op) {
    case BIN_ADD:
    case BIN_SUB:
    case BIN_MUL:
        r = op == BIN_ADD ? exact_add(ea, eb) : op == BIN_SUB ? exact_sub(ea, eb) : exact_mul(ea, eb);
        *out = type_wrap_bits(res, op == BIN_ADD ? a + b : op == BIN_SUB ? a - b : a * b);
        *exact = r;
        *wraps = !exact_fits(r, res);
        return true;
    case BIN_DIV:
    case BIN_MOD:
        if (eb.mag == 0) return false; /* panics at run time */
        r = op == BIN_DIV ? exact_div(ea, eb) : exact_mod(ea, eb);
        *out = intconst_bits(intconst_make(r.mag, r.neg), res); /* MIN / -1 wraps to MIN */
        *exact = r;
        *wraps = !exact_fits(r, res);
        return true;
    case BIN_SHL:
    case BIN_SHR: {
        unsigned n = w ? (unsigned)(b & (uint64_t)(w - 1)) : 0; /* the count as uint64_t, masked */
        bool in_range = !eb.neg && !eb.huge && eb.mag < w;
        if (op == BIN_SHL) {
            *out = type_wrap_bits(res, a << n);
            r = in_range ? exact_shl(ea, eb.mag) : (ea.mag == 0 ? ea : ex_huge(ea.neg));
            *exact = r;
            *wraps = in_range ? !exact_fits(r, res) : ea.mag != 0;
        } else {
            *out = type_wrap_bits(res, type_is_signed(lt) ? sar64(a, n) : a >> n);
            if (in_range) {
                *exact = exact_of_bits(res, *out);
            } else {
                /* the mathematical a >> (large count) is 0 or -1 */
                *exact = ex_make(ea.neg ? 1 : 0, ea.neg);
                *wraps = exact_cmp(*exact, exact_of_bits(res, *out)) != 0;
            }
        }
        return true;
    }
    case BIN_BITAND:
    case BIN_BITOR:
    case BIN_BITXOR:
        *out = type_wrap_bits(res, op == BIN_BITAND ? (a & b) : op == BIN_BITOR ? (a | b) : (a ^ b));
        *exact = exact_of_bits(res, *out);
        return true;
    case BIN_EQ:
    case BIN_NE:
    case BIN_LT:
    case BIN_LE:
    case BIN_GT:
    case BIN_GE: {
        int c = exact_cmp(ea, eb);
        bool v = op == BIN_EQ ? c == 0 : op == BIN_NE ? c != 0 : op == BIN_LT ? c < 0
               : op == BIN_LE ? c <= 0 : op == BIN_GT ? c > 0 : c >= 0;
        *out = v;
        *exact = ex_make(*out, false);
        return true;
    }
    case BIN_LAND:
    case BIN_LOR:
        *out = op == BIN_LAND ? (a != 0 && b != 0) : (a != 0 || b != 0);
        *exact = ex_make(*out, false);
        return true;
    case BIN_NONE:
    case BIN_COUNT_:
        break;
    }
    return false;
}

/* ---- M3: exact 128-bit integers -------------------------------------------------- */

static bool i128_negative(I128 a) { return (a.hi >> 63) != 0; }

static I128 i128_make(uint64_t hi, uint64_t lo) {
    I128 r;
    r.hi = hi;
    r.lo = lo;
    return r;
}

static I128 i128_twos(I128 a) { /* -a modulo 2^128 */
    I128 r = i128_make(~a.hi, ~a.lo);
    r.lo += 1;
    if (r.lo == 0) r.hi += 1;
    return r;
}

I128 i128_of_const(IntConst v) {
    I128 r = i128_make(0, v.mag);
    return v.neg ? i128_twos(r) : r;
}

I128 i128_of_bits(const Type *t, uint64_t bits) {
    if (type_is_signed(t) && (bits >> 63)) return i128_make(UINT64_MAX, bits);
    return i128_make(0, bits);
}

I128 i128_not(I128 a) { return i128_make(~a.hi, ~a.lo); }

bool i128_neg(I128 a, I128 *out) {
    if (a.hi == (UINT64_C(1) << 63) && a.lo == 0) return false; /* -MIN */
    *out = i128_twos(a);
    return true;
}

static int i128_cmp(I128 a, I128 b) {
    bool na = i128_negative(a), nb = i128_negative(b);
    if (na != nb) return na ? -1 : 1;
    if (a.hi != b.hi) return a.hi < b.hi ? -1 : 1;
    if (a.lo != b.lo) return a.lo < b.lo ? -1 : 1;
    return 0;
}

/* Magnitude of a as an unsigned 128-bit value (MIN gives 2^127). */
static I128 u128_abs(I128 a) { return i128_negative(a) ? i128_twos(a) : a; }

/* 64 x 64 -> 128 unsigned. */
static I128 mul64(uint64_t a, uint64_t b) {
    uint64_t a0 = a & 0xFFFFFFFFu, a1 = a >> 32, b0 = b & 0xFFFFFFFFu, b1 = b >> 32;
    uint64_t p00 = a0 * b0, p01 = a0 * b1, p10 = a1 * b0, p11 = a1 * b1;
    uint64_t mid = (p00 >> 32) + (p01 & 0xFFFFFFFFu) + (p10 & 0xFFFFFFFFu);
    return i128_make(p11 + (p01 >> 32) + (p10 >> 32) + (mid >> 32), (mid << 32) | (p00 & 0xFFFFFFFFu));
}

/* Unsigned 128 multiply; false on overflow beyond 128 bits. */
static bool u128_mul(I128 a, I128 b, I128 *out) {
    I128 p;
    uint64_t cross;
    if (a.hi && b.hi) return false;
    if (a.hi) {
        I128 t = a;
        a = b;
        b = t;
    }
    /* a.hi == 0 */
    if (b.hi && a.lo > UINT64_MAX / b.hi) return false;
    cross = b.hi * a.lo;
    p = mul64(a.lo, b.lo);
    if (p.hi + cross < p.hi) return false;
    p.hi += cross;
    *out = p;
    return true;
}

/* Unsigned 128 division by a nonzero divisor (shift-subtract). */
static void u128_divmod(I128 n, I128 d, I128 *q, I128 *r) {
    I128 quo = i128_make(0, 0), rem = i128_make(0, 0);
    int i;
    for (i = 127; i >= 0; i--) {
        uint64_t bit = i >= 64 ? (n.hi >> (i - 64)) & 1u : (n.lo >> i) & 1u;
        rem.hi = (rem.hi << 1) | (rem.lo >> 63);
        rem.lo = (rem.lo << 1) | bit;
        if (rem.hi > d.hi || (rem.hi == d.hi && rem.lo >= d.lo)) {
            uint64_t borrow = rem.lo < d.lo;
            rem.lo -= d.lo;
            rem.hi -= d.hi + borrow;
            if (i >= 64) quo.hi |= UINT64_C(1) << (i - 64);
            else quo.lo |= UINT64_C(1) << i;
        }
    }
    *q = quo;
    *r = rem;
}

/* An unsigned magnitude with a sign back to I128; false when out of range. */
static bool i128_from_mag(I128 mag, bool neg, I128 *out) {
    if (mag.hi >> 63) {
        if (!(neg && mag.hi == (UINT64_C(1) << 63) && mag.lo == 0)) return false;
        *out = mag; /* MIN */
        return true;
    }
    *out = neg ? i128_twos(mag) : mag;
    return true;
}

bool i128_binary(BinOp op, I128 a, I128 b, I128 *out) {
    I128 r;
    switch (op) {
    case BIN_ADD:
        r.lo = a.lo + b.lo;
        r.hi = a.hi + b.hi + (r.lo < a.lo);
        if (i128_negative(a) == i128_negative(b) && i128_negative(r) != i128_negative(a)) return false;
        *out = r;
        return true;
    case BIN_SUB:
        r.lo = a.lo - b.lo;
        r.hi = a.hi - b.hi - (a.lo < b.lo);
        if (i128_negative(a) != i128_negative(b) && i128_negative(r) != i128_negative(a)) return false;
        *out = r;
        return true;
    case BIN_MUL: {
        I128 m;
        if (!u128_mul(u128_abs(a), u128_abs(b), &m)) return false;
        return i128_from_mag(m, i128_negative(a) != i128_negative(b), out);
    }
    case BIN_DIV:
    case BIN_MOD: {
        I128 q, rm, mb = u128_abs(b);
        if (mb.hi == 0 && mb.lo == 0) return false;
        u128_divmod(u128_abs(a), mb, &q, &rm);
        if (op == BIN_DIV) return i128_from_mag(q, i128_negative(a) != i128_negative(b), out);
        return i128_from_mag(rm, i128_negative(a), out); /* sign of the dividend */
    }
    case BIN_BITAND:
        *out = i128_make(a.hi & b.hi, a.lo & b.lo);
        return true;
    case BIN_BITOR:
        *out = i128_make(a.hi | b.hi, a.lo | b.lo);
        return true;
    case BIN_BITXOR:
        *out = i128_make(a.hi ^ b.hi, a.lo ^ b.lo);
        return true;
    default:
        return false;
    }
}

bool i128_shift(BinOp op, I128 a, uint64_t count, bool count_neg, I128 *out) {
    bool neg = i128_negative(a);
    I128 r;
    if (count_neg) return false;
    if (op == BIN_SHR) {
        if (count >= 127) {
            *out = neg ? i128_make(UINT64_MAX, UINT64_MAX) : i128_make(0, 0);
            return true;
        }
        if (count == 0) {
            *out = a;
            return true;
        }
        if (count >= 64) {
            r.lo = neg ? ~(~a.hi >> (count - 64)) : a.hi >> (count - 64);
            r.hi = neg ? UINT64_MAX : 0;
        } else {
            r.lo = (a.lo >> count) | (a.hi << (64 - count));
            r.hi = neg ? ~(~a.hi >> count) : a.hi >> count;
        }
        *out = r;
        return true;
    }
    if (op != BIN_SHL) return false;
    if (a.hi == 0 && a.lo == 0) {
        *out = a;
        return true;
    }
    if (count >= 127) {
        /* 2^127 is out of range; only -1 << 127 == -2^127 is in it */
        if (count > 127 || a.hi != UINT64_MAX || a.lo != UINT64_MAX) return false;
        *out = i128_make(UINT64_C(1) << 63, 0);
        return true;
    }
    {
        /* a << count == a * 2^count, exact or overflow */
        I128 p = count >= 64 ? i128_make(UINT64_C(1) << (count - 64), 0) : i128_make(0, UINT64_C(1) << count);
        return i128_binary(BIN_MUL, a, p, out);
    }
}

bool i128_fits(I128 v, const Type *t) {
    I128 lo, hi;
    if (type_is_bool(t)) return v.hi == 0 && v.lo <= 1;
    if (!type_is_integer(t)) return false;
    /* M6 decision (f): c_char constants are 0 to 127 on every target */
    if (type_unqual(t)->kind == TY_C_CHAR) return v.hi == 0 && v.lo <= 127;
    lo = i128_of_bits(t, type_min_bits(t));
    hi = i128_of_bits(t, type_max_bits(t));
    if (type_is_unsigned(t)) hi = i128_make(0, type_max_bits(t));
    return i128_cmp(v, lo) >= 0 && i128_cmp(v, hi) <= 0;
}

uint64_t i128_bits(I128 v, const Type *t) {
    if (type_is_bool(t)) return (v.hi | v.lo) != 0;
    return type_wrap_bits(t, v.lo);
}

const char *i128_str(Arena *a, I128 v) {
    char buf[48];
    size_t n = sizeof buf;
    bool neg = i128_negative(v);
    I128 m = u128_abs(v), ten = i128_make(0, 10);
    buf[--n] = '\0';
    do {
        I128 q, r;
        u128_divmod(m, ten, &q, &r);
        buf[--n] = (char)('0' + (int)r.lo);
        m = q;
    } while (m.hi || m.lo);
    if (neg) buf[--n] = '-';
    return arena_printf(a, "%s", buf + n);
}

/* Number of significant bits of x (0 for 0). */
static int bit_len64(uint64_t x) {
    int n = 0;
    while (x) {
        n++;
        x >>= 1;
    }
    return n;
}

/* Bits [from, from + 64) of the unsigned 128-bit m (from < 128). */
static uint64_t u128_bits_from(I128 m, int from) {
    if (from >= 64) return m.hi >> (from - 64);
    if (from == 0) return m.lo;
    return (m.lo >> from) | (m.hi << (64 - from));
}

/* Is any of the bits [0, n) of the unsigned 128-bit m set (n <= 128)? */
static bool u128_low_bits_set(I128 m, int n) {
    if (n <= 0) return false;
    if (n >= 64) return m.lo != 0 || (n > 64 && (n >= 128 ? m.hi : m.hi & ((UINT64_C(1) << (n - 64)) - 1u)) != 0);
    return (m.lo & ((UINT64_C(1) << n) - 1u)) != 0;
}

double i128_to_float(I128 v, const Type *t) {
    int p = t && t->kind == TY_F32 ? 24 : 53, len, shift, i;
    bool neg = i128_negative(v);
    I128 m = u128_abs(v);
    uint64_t q;
    double r;
    len = m.hi ? 64 + bit_len64(m.hi) : bit_len64(m.lo);
    if (len == 0) return 0.0; /* an integer zero is +0.0 */
    shift = len > p ? len - p : 0;
    q = u128_bits_from(m, shift) & ((UINT64_C(1) << p) - 1u);
    if (shift > 0 && ((u128_bits_from(m, shift - 1) & 1u) != 0) && (u128_low_bits_set(m, shift - 1) || (q & 1u))) {
        q++; /* round to nearest, ties to even */
        if (q >> p) {
            q >>= 1;
            shift++;
        }
    }
    r = (double)q; /* q < 2^53: exact */
    for (i = 0; i < shift; i++) r *= 2.0; /* exact: |v| <= 2^127 */
    return neg ? -r : r;
}

/* ---- M3: float folding ----------------------------------------------------------------- */

uint64_t fold_f2i(double v, const Type *to) {
    unsigned w = type_bits(to);
    if (v != v || !type_is_integer(to)) return 0; /* NaN -> 0 */
    if (type_is_signed(to)) {
        /* bounds -2^(w-1) and 2^(w-1): powers of two, exact in a double */
        double hi = (double)(UINT64_C(1) << (w - 1)), lo = -hi;
        if (v <= lo) return type_min_bits(to);
        if (v >= hi) return type_max_bits(to);
        return type_wrap_bits(to, (uint64_t)(int64_t)v); /* |v| < 2^63: truncation is defined */
    }
    {
        double hi = w >= 64 ? 18446744073709551616.0 : (double)(UINT64_C(1) << w);
        if (!(v > -1.0)) return 0; /* (-1, 0) truncates to 0 as well */
        if (v >= hi) return type_max_bits(to);
        return type_wrap_bits(to, (uint64_t)v);
    }
}

double fold_i2f(const Type *from, uint64_t bits, const Type *to) {
    bool neg = type_is_signed(from) && (bits >> 63);
    if (to && to->kind == TY_F32) return neg ? (double)(float)(int64_t)bits : (double)(float)bits;
    return neg ? (double)(int64_t)bits : (double)bits;
}

double fold_fmod(double x, double y) {
    double ax, ay, t;
    if (x != x || y != y || x > DBL_MAX || x < -DBL_MAX || y == 0.0) return NAN;
    if (y > DBL_MAX || y < -DBL_MAX) return x; /* finite x: x itself */
    ax = x < 0 ? -x : x;
    ay = y < 0 ? -y : y;
    if (ax < ay) return x;
    /* ax - t is exact whenever t <= ax < 2t (Sterbenz), and t = ay * 2^k is
     * exact both ways */
    t = ay;
    while (t <= DBL_MAX / 2 && t + t <= ax) t += t;
    for (;;) {
        if (ax >= t) ax -= t;
        if (t == ay) break;
        t /= 2;
    }
    return x < 0 ? -ax : ax;
}

bool fold_float_binary(BinOp op, const Type *t, double a, double b, double *out) {
    double r;
    switch (op) {
    case BIN_ADD: r = a + b; break;
    case BIN_SUB: r = a - b; break;
    case BIN_MUL: r = a * b; break;
    case BIN_DIV: r = a / b; break;
    case BIN_MOD: r = fold_fmod(a, b); break;
    case BIN_EQ: *out = a == b; return true;
    case BIN_NE: *out = a != b; return true;
    case BIN_LT: *out = a < b; return true;
    case BIN_LE: *out = a <= b; return true;
    case BIN_GT: *out = a > b; return true;
    case BIN_GE: *out = a >= b; return true;
    default: return false;
    }
    *out = type_float_round(t, r);
    return true;
}

bool float_op_overflows(BinOp op, double a, double b, double r) {
    bool fin_a = a <= DBL_MAX && a >= -DBL_MAX, fin_b = b <= DBL_MAX && b >= -DBL_MAX;
    if (!fin_a || !fin_b) return false;      /* an infinite (or NaN) operand: IEEE */
    if (!(r > DBL_MAX || r < -DBL_MAX)) return false;
    if (op == BIN_DIV && b == 0.0) return false; /* 1.0 / 0.0: the infinity written on purpose */
    return op == BIN_ADD || op == BIN_SUB || op == BIN_MUL || op == BIN_DIV;
}

/* ---- tree folding ------------------------------------------------------------- */

typedef struct Folder {
    Sema *s;
    bool reported; /* W0311 (const context: E0310) already reported for this root */
    bool konst;    /* const context: wraps are E0310 errors */
} Folder;

static bool concrete(const Type *t) { return type_is_bool(t) || type_is_integer(t); }
/* M5: an enum value IS its base integer (cv.bits at the base, S45): casts
 * 'K' / 'M', comparisons and ternaries of enums fold like integers. */
static bool intlike(const Type *t) { return concrete(t) || type_is_enum(t); }
static const Type *ibase(const Type *t) { return type_is_enum(t) ? t->elem : t; }

static void set_known(Expr *e, uint64_t bits) {
    e->cv.known = true;
    e->cv.bits = type_wrap_bits(ibase(e->type), bits);
}

/* The narrowest integer type strictly wider than `t` that holds `exact`
 * (same signedness preferred), or NULL when none exists (64-bit types, or
 * a value beyond 64 bits): the W0311 help suggests computing in it. */
static const Type *wider_holding(const Sema *s, const Type *t, Exact exact) {
    static const TypeKind order[] = {TY_I16, TY_U16, TY_I32, TY_U32, TY_I64, TY_U64};
    const Type *other = NULL;
    size_t i;
    for (i = 0; i < sizeof order / sizeof order[0]; i++) {
        const Type *c = type_scalar(s->tt, order[i]);
        if (type_bits(c) <= type_bits(t) || !exact_fits(exact, c)) continue;
        if (type_is_signed(c) == type_is_signed(t)) return c;
        if (!other) other = c;
    }
    return other;
}

/* What is reported: the operation's source text (`what`), its type, the
 * exact result and the run-time value; for a shift, the count. */
typedef struct WrapSite {
    Span span;
    const char *what;
    const Type *type;
    Exact exact;
    uint64_t runtime;
    bool runtime_known;     /* false: a masked count on an unknown operand */
    BinOp op;               /* BIN_SHL / BIN_SHR: the count fields are set */
    const Type *shifted;    /* the left operand's type */
    const Type *count_type;
    uint64_t count_bits;
} WrapSite;

/* A shift whose count lies outside [0, width) of its left operand: the
 * count is masked, so the result is not a wrapped value of the exact
 * a << n / a >> n (which may not even exist: a negative count). */
static bool masked_shift(const WrapSite *w, uint64_t *count, unsigned *width, bool *count_neg) {
    Exact n;
    unsigned bits;
    if (w->op != BIN_SHL && w->op != BIN_SHR) return false;
    bits = type_bits(w->shifted);
    n = exact_of_bits(w->count_type, w->count_bits);
    if (!n.neg && n.mag < bits) return false;
    *count = n.mag;
    *count_neg = n.neg;
    *width = bits;
    return true;
}

static void report_wrap_site(Folder *f, const WrapSite *w) {
    Sema *s = f->s;
    Arena *a = &s->c->arena;
    DiagEngine *de = &s->c->diag;
    Diagnostic *dg;
    const Type *wider;
    uint64_t count;
    unsigned width;
    bool count_neg;
    if (f->reported) return;
    f->reported = true;
    if (w->type && type_unqual(w->type)->kind == TY_C_CHAR && !masked_shift(w, &count, &width, &count_neg)) {
        /* M6 decision (f): a c_char constant must be in 0 to 127, the range
         * it holds whatever the target's char signedness; outside it the
         * run-time value would differ between targets (-1 on macOS, 255 on
         * Linux arm64), so constant arithmetic is held to it like a literal */
        dg = diag_report(de, DIAG_E0310, w->span,
                         "constant expression `%s` is %s, outside `c_char`'s portable range 0 to 127", w->what,
                         exact_str(a, w->exact));
        diag_primary_label(de, dg, "`c_char` cannot hold this on every target");
        diag_note(de, dg, span_none(), "`c_char` is C's `char`: signed on some targets (macOS, x86-64 Linux) and "
                                       "unsigned on others (Linux arm64), so only 0 to 127 means the same everywhere");
        diag_help(de, dg, "use `c_schar` or `c_uchar` for a byte with a known signedness (and cast the result: "
                          "`I'M A COP YOU IDIOT(c_char, ...)`)");
        return;
    }
    if (f->konst) {
        /* M3 const context: the constant must be the exact value */
        if (masked_shift(w, &count, &width, &count_neg)) {
            dg = diag_report(de, DIAG_E0310, w->span,
                             "constant shift count %s%" PRIu64 " is outside 0 to %u for `%s` in `%s`",
                             count_neg ? "-" : "", count, width - 1, type_name(w->shifted), w->what);
            diag_primary_label(de, dg, "a constant expression cannot mask its shift count");
            diag_help(de, dg, "write the count you mean (0 to %u)", width - 1);
            return;
        }
        dg = diag_report(de, DIAG_E0310, w->span, "constant expression `%s` is %s, which does not fit in `%s`",
                         w->what, exact_str(a, w->exact), type_name(w->type));
        diag_primary_label(de, dg, "computed in `%s`, this would wrap to %s", type_name(w->type),
                           bits_str(a, w->type, w->runtime));
        diag_note(de, dg, span_none(), "`%s` holds %s to %s; constant expressions never wrap", type_name(w->type),
                  bits_str(a, w->type, type_min_bits(w->type)), bits_str(a, w->type, type_max_bits(w->type)));
        wider = wider_holding(s, w->type, w->exact);
        if (wider)
            diag_help(de, dg, "compute in `%s` (`I'M A COP YOU IDIOT(%s, ...)` on an operand)", type_name(wider),
                      type_name(wider));
        return;
    }
    if (masked_shift(w, &count, &width, &count_neg)) {
        /* W0311 for a masked count: the exact value is not what happens, so
         * it is not named; the count and its masked value are */
        uint64_t masked = (count_neg ? (uint64_t)0 - count : count) & (uint64_t)(width - 1);
        dg = diag_report(de, DIAG_W0311, w->span,
                         "constant shift count %s%" PRIu64 " is outside 0 to %u for `%s`: `%s` shifts by %" PRIu64
                         " instead",
                         count_neg ? "-" : "", count, width - 1, type_name(w->shifted), w->what, masked);
        if (w->runtime_known)
            diag_primary_label(de, dg, "the count is masked to %" PRIu64 " (count & %u): this is %s at run time",
                               masked, width - 1, bits_str(a, w->type, w->runtime));
        else
            diag_primary_label(de, dg, "the count is masked to %" PRIu64 " (count & %u)", masked, width - 1);
        diag_note(de, dg, span_none(), "shift counts are masked to the width of the shifted type (§4.2)");
        diag_help(de, dg, "write the count you mean (0 to %u), or the resulting value directly; -Wno-constant-wrap "
                          "silences this",
                  width - 1);
        return;
    }
    dg = diag_report(de, DIAG_W0311, w->span, "constant expression wraps around: `%s` is %s, which `%s` cannot hold",
                     w->what, exact_str(a, w->exact), type_name(w->type));
    diag_primary_label(de, dg, "computed in `%s`, this is %s at run time", type_name(w->type),
                       bits_str(a, w->type, w->runtime));
    diag_note(de, dg, span_none(), "`%s` holds %s to %s", type_name(w->type),
              bits_str(a, w->type, type_min_bits(w->type)), bits_str(a, w->type, type_max_bits(w->type)));
    wider = wider_holding(s, w->type, w->exact);
    if (wider)
        diag_help(de, dg,
                  "to keep the exact value, compute in `%s` (`I'M A COP YOU IDIOT(%s, ...)` on an operand); otherwise "
                  "write the wrapped value directly; -Wno-constant-wrap silences this",
                  type_name(wider), type_name(wider));
    else
        diag_help(de, dg,
                  "no integer type holds the exact value: write the wrapped value directly; -Wno-constant-wrap "
                  "silences this");
}

static void report_wrap(Folder *f, const Expr *e, Exact exact, uint64_t bits) {
    WrapSite w;
    w.span = e->span;
    w.what = sema_span_text(f->s, e->span);
    w.type = e->type;
    w.exact = exact;
    w.runtime = e->cv.known ? e->cv.bits : bits;
    w.runtime_known = true;
    w.op = BIN_NONE;
    w.shifted = NULL;
    w.count_type = NULL;
    w.count_bits = 0;
    if (e->kind == EXPR_BINARY && (e->binary.op == BIN_SHL || e->binary.op == BIN_SHR) && e->binary.lhs &&
        e->binary.rhs && e->binary.rhs->cv.known) {
        w.op = e->binary.op;
        w.shifted = e->binary.lhs->type;
        w.count_type = e->binary.rhs->type;
        w.count_bits = e->binary.rhs->cv.bits;
    }
    report_wrap_site(f, &w);
}

/* A shift of a value that is not known by a known count outside [0, width)
 * of `shifted`: the count is masked all the same (W0311, masked-count
 * wording; the result is unknown, so it is not named). */
static void masked_count(Folder *f, Span span, const char *what, BinOp op, const Type *shifted, const Expr *count) {
    WrapSite w;
    uint64_t c;
    unsigned width;
    bool neg;
    if (f->reported || (op != BIN_SHL && op != BIN_SHR) || !concrete(shifted) || type_is_bool(shifted) || !count ||
        !count->cv.known || !concrete(count->type))
        return;
    w.span = span;
    w.what = what;
    w.type = shifted;
    w.exact = ex_make(0, false);
    w.runtime = 0;
    w.runtime_known = false;
    w.op = op;
    w.shifted = shifted;
    w.count_type = count->type;
    w.count_bits = count->cv.bits;
    if (masked_shift(&w, &c, &width, &neg)) report_wrap_site(f, &w);
}

void sema_check_shift_count(Sema *s, Span span, const char *what, BinOp op, const Type *shifted, const Expr *count) {
    Folder f;
    f.s = s;
    f.reported = false;
    f.konst = false;
    masked_count(&f, span, what, op, shifted, count);
}

/* A chain into a target of type T other than `int` (an ArnoldC 2 target:
 * the 1.x chains, all `int`, keep wrapping silently as on the JVM, decision
 * (d)) whose operands are all known: fold the steps top to bottom exactly
 * as lower_chain computes them and report the first step that wraps
 * (§4.2 rule 3 names chain steps among the runtime expressions). */
static size_t fold_chain(Folder *f, const Expr *e) {
    Sema *s = f->s;
    const Type *T = e->type;
    const Expr *init = e->chain.init;
    uint64_t acc;
    size_t i;
    if (!type_is_integer(T) || T->kind == TY_I32 || !init || !init->cv.known || !concrete(init->type)) return 0;
    acc = fold_conv(init->type, init->cv.bits, T);
    for (i = 0; i < vec_len(e->chain.steps); i++) {
        const ChainStep *st = &e->chain.steps[i];
        const Expr *o = st->operand;
        OpClass k = binop_class(st->op);
        uint64_t v, b;
        bool wraps = false;
        Exact ex;
        if (!o || !o->cv.known || !concrete(o->type)) return i;
        if (k == OPC_LOGICAL) {
            acc = st->op == BIN_LAND ? (acc != 0 && o->cv.bits != 0) : (acc != 0 || o->cv.bits != 0);
            continue;
        }
        if (k == OPC_SHIFT) {
            if (!fold_binary(st->op, T, acc, o->type, o->cv.bits, T, &v, &wraps, &ex)) return i;
        } else {
            b = fold_conv(o->type, o->cv.bits, T);
            if (!fold_binary(st->op, T, acc, T, b, (k == OPC_REL || k == OPC_EQ) ? s->t_bool : T, &v, &wraps, &ex))
                return i; /* a zero divisor: panics at run time */
        }
        if (wraps) {
            WrapSite w;
            w.span = span_is_none(st->span) ? st->op_span : st->span;
            w.what = arena_printf(&s->c->arena, "%s %s %s", bits_str(&s->c->arena, T, acc),
                                  sema_span_text(s, st->op_span), sema_span_text(s, o->span));
            w.type = T;
            w.exact = ex;
            w.runtime = v;
            w.runtime_known = true;
            w.op = k == OPC_SHIFT ? st->op : BIN_NONE;
            w.shifted = T;
            w.count_type = o->type;
            w.count_bits = o->cv.bits;
            report_wrap_site(f, &w);
            return vec_len(e->chain.steps);
        }
        acc = type_wrap_bits(T, v);
    }
    return vec_len(e->chain.steps);
}

/* ---- M3: float nodes ------------------------------------------------------------ */

static void fold(Folder *f, Expr *e);

static void set_known_f(Expr *e, double v) {
    e->cv.known = true;
    e->cv.bits = 0;
    e->cv.f = type_float_round(e->type, v);
}

/* The value of a known operand as a double at its float type. */
static double cv_f(const Expr *e) { return e->cv.f; }

/* A conversion (EXPR_CONV / EXPR_CAST) of the known operand `o` to e->type
 * where either side is a float (S19). */
static void fold_conv_float(Expr *e, const Expr *o) {
    if (type_is_float(e->type)) {
        if (type_is_float(o->type)) set_known_f(e, cv_f(o));
        else if (concrete(o->type)) set_known_f(e, fold_i2f(o->type, o->cv.bits, e->type));
        return;
    }
    if (type_is_integer(e->type) && type_is_float(o->type)) set_known(e, fold_f2i(cv_f(o), e->type));
    /* bool <-> float never occurs (sema rejects it) */
}

/* Fold a node with float operands or a float result; returns false when the
 * node is not a float node (the integer folder handles it). */
static bool fold_float_node(Folder *f, Expr *e) {
    switch (e->kind) {
    case EXPR_FLOAT:
        if (!e->cv.known && type_is_float(e->type))
            set_known_f(e, e->type->kind == TY_F32 ? (double)e->float_lit.value_f32 : e->float_lit.value);
        return true;
    case EXPR_INT:
    case EXPR_BOOL:
        if (!type_is_float(e->type)) return false;
        if (!e->cv.known) {
            /* an untyped literal materialised at a float type */
            double v = e->kind == EXPR_BOOL ? (e->bool_lit.value ? 1.0 : 0.0)
                                            : (e->type->kind == TY_F32 ? (double)(float)e->int_lit.magnitude
                                                                        : (double)e->int_lit.magnitude);
            set_known_f(e, e->kind == EXPR_INT && e->int_lit.negative ? -v : v);
        }
        return true;
    case EXPR_INTRINSIC:
        if (!type_is_float(e->type)) return false;
        if (e->intrinsic.which == INTR_MIN) set_known_f(e, -type_float_max(e->type));
        else if (e->intrinsic.which == INTR_MAX) set_known_f(e, type_float_max(e->type));
        return true;
    case EXPR_CONV:
    case EXPR_CAST: {
        Expr *o = e->kind == EXPR_CONV ? e->conv.operand : e->cast.operand;
        if (!o || !(type_is_float(e->type) || type_is_float(o->type))) return false;
        fold(f, o);
        if (o->cv.known) fold_conv_float(e, o);
        return true;
    }
    case EXPR_UNARY: {
        Expr *o = e->unary.operand;
        if (!type_is_float(e->type)) return false;
        fold(f, o);
        if (o && o->cv.known && e->unary.op == UN_NEG) set_known_f(e, -cv_f(o));
        return true;
    }
    case EXPR_BINARY: {
        Expr *l = e->binary.lhs, *r = e->binary.rhs;
        double v;
        if (!l || !r || !(type_is_float(l->type) || type_is_float(e->type))) return false;
        fold(f, l);
        fold(f, r);
        if (!l->cv.known || !r->cv.known || !type_is_float(l->type) || l->type != r->type) return true;
        if (!fold_float_binary(e->binary.op, l->type, cv_f(l), cv_f(r), &v)) return true;
        if (f->konst && !f->reported && float_op_overflows(e->binary.op, cv_f(l), cv_f(r), v)) {
            /* M3 const context: a constant overflowing its float type */
            Diagnostic *dg;
            f->reported = true;
            dg = diag_report(&f->s->c->diag, DIAG_E0310, e->span,
                             "constant expression `%s` overflows `%s`: computed in `%s`, it would be infinite",
                             sema_span_text(f->s, e->span), type_name(l->type), type_name(l->type));
            diag_primary_label(&f->s->c->diag, dg, "`%s` holds finite values up to %.9g", type_name(l->type),
                               type_float_max(l->type));
            diag_help(&f->s->c->diag, dg, "write the infinity you mean as `1.0 HE HAD TO SPLIT 0.0`");
        }
        if (type_is_float(e->type)) set_known_f(e, v);
        else if (type_is_bool(e->type)) set_known(e, v != 0.0);
        return true;
    }
    case EXPR_TERNARY: {
        Expr *c = e->ternary.cond, *t = e->ternary.then_, *el = e->ternary.else_;
        if (!type_is_float(e->type)) return false;
        fold(f, c);
        fold(f, t);
        fold(f, el);
        if (!c || !c->cv.known) return true;
        if (c->cv.bits ? (t && t->cv.known) : (el && el->cv.known)) set_known_f(e, cv_f(c->cv.bits ? t : el));
        return true;
    }
    default:
        return false;
    }
}

static void fold(Folder *f, Expr *e) {
    size_t i;
    uint64_t v;
    bool wraps;
    Exact ex;
    if (!e) return;
    /* M3: keep a value already known (a pending root folded exactly when it
     * was materialised); literals are re-checked below as before */
    if (e->cv.known && e->kind != EXPR_INT && e->kind != EXPR_BOOL && e->kind != EXPR_FLOAT) return;
    if (fold_float_node(f, e)) return;
    switch (e->kind) {
    case EXPR_FLOAT:
        return; /* untyped (after an error) */
    case EXPR_INT:
    case EXPR_BOOL:
        /* literals carry their value since materialisation (check_expr.c) */
        if (!e->cv.known && concrete(e->type)) {
            if (e->kind == EXPR_BOOL) set_known(e, e->bool_lit.value ? 1u : 0u);
        }
        return;
    case EXPR_INTRINSIC:
        if (!concrete(e->type)) return;
        if (e->intrinsic.which == INTR_MIN) set_known(e, type_min_bits(e->type));
        else if (e->intrinsic.which == INTR_MAX) set_known(e, type_max_bits(e->type));
        return;
    case EXPR_CONV:
        fold(f, e->conv.operand);
        if (intlike(e->type) && e->conv.operand && e->conv.operand->cv.known && intlike(e->conv.operand->type))
            set_known(e, fold_conv(ibase(e->conv.operand->type), e->conv.operand->cv.bits, ibase(e->type)));
        return;
    case EXPR_CAST:
        fold(f, e->cast.operand);
        if (intlike(e->type) && e->cast.operand && e->cast.operand->cv.known && intlike(e->cast.operand->type))
            set_known(e, fold_conv(ibase(e->cast.operand->type), e->cast.operand->cv.bits, ibase(e->type)));
        return;
    case EXPR_UNARY: {
        Expr *o = e->unary.operand;
        fold(f, o);
        if (!concrete(e->type) || !o || !o->cv.known || !concrete(o->type)) return;
        if (fold_unary(e->unary.op, o->type, o->cv.bits, &v, &wraps, &ex)) {
            set_known(e, v);
            if (wraps) report_wrap(f, e, ex, v);
        }
        return;
    }
    case EXPR_BINARY: {
        Expr *l = e->binary.lhs, *r = e->binary.rhs;
        fold(f, l);
        fold(f, r);
        if (!concrete(e->type) || !l || !r || !l->cv.known || !r->cv.known || !intlike(l->type) ||
            !intlike(r->type)) {
            if (l && !l->cv.known && concrete(l->type))
                masked_count(f, e->span, sema_span_text(f->s, e->span), e->binary.op, l->type, r);
            return;
        }
        if (fold_binary(e->binary.op, ibase(l->type), l->cv.bits, ibase(r->type), r->cv.bits, e->type, &v, &wraps,
                        &ex)) {
            set_known(e, v);
            if (wraps) report_wrap(f, e, ex, v);
        }
        return;
    }
    case EXPR_TERNARY: {
        Expr *c = e->ternary.cond, *t = e->ternary.then_, *el = e->ternary.else_;
        fold(f, c);
        fold(f, t);
        fold(f, el);
        if (!intlike(e->type) || !c || !c->cv.known) return;
        if (c->cv.bits) {
            if (t && t->cv.known) set_known(e, t->cv.bits);
        } else if (el && el->cv.known) {
            set_known(e, el->cv.bits);
        }
        return;
    }
    case EXPR_CHAIN:
        fold(f, e->chain.init);
        for (i = 0; i < vec_len(e->chain.steps); i++) fold(f, e->chain.steps[i].operand);
        /* steps past the folded prefix shift a value that is not known */
        for (i = fold_chain(f, e); i < vec_len(e->chain.steps); i++) {
            const ChainStep *st = &e->chain.steps[i];
            if (binop_class(st->op) == OPC_SHIFT && st->operand && type_is_integer(e->type))
                masked_count(f, span_is_none(st->span) ? st->op_span : st->span,
                             arena_printf(&f->s->c->arena, "%s %s", sema_span_text(f->s, st->op_span),
                                          sema_span_text(f->s, st->operand->span)),
                             st->op, e->type, st->operand);
        }
        return;
    case EXPR_CALL:
        for (i = 0; i < vec_len(e->call.args); i++) fold(f, e->call.args[i]);
        return;
    case EXPR_ERROR:
    case EXPR_STRING:
    case EXPR_NAME:
    case EXPR_READ_INT:
        return;
    /* M4: PUMPING IRON, an array's .len and scalar @PLAIN ZEROs are known
     * since sema_expr (S31 / S35, kept by the early return above); fold the
     * operands of everything else (never the base of a known .len) */
    case EXPR_INDEX:
        fold(f, e->index.base);
        fold(f, e->index.index);
        return;
    case EXPR_SLICE:
        fold(f, e->slice.base);
        fold(f, e->slice.lo);
        fold(f, e->slice.hi);
        return;
    case EXPR_MEMBER:
        fold(f, e->member.base);
        return;
    case EXPR_BRACE:
        for (i = 0; i < vec_len(e->brace.elems); i++) fold(f, e->brace.elems[i]);
        return;
    case EXPR_ALLOC:
        fold(f, e->alloc.count);
        return;
    case EXPR_ZERO:
    case EXPR_SIZEOF:
    case EXPR_FORIN_ELEM: /* M7: never constant */
        return;
    }
}

void sema_fold(Sema *s, Expr *e) {
    Folder f;
    f.s = s;
    f.reported = false;
    f.konst = false;
    fold(&f, e);
}

void sema_fold_const(Sema *s, Expr *e) {
    Folder f;
    f.s = s;
    f.reported = false;
    f.konst = true;
    fold(&f, e);
}

/* ==== M7 pass 1x: static assertions (sema.h "M7 PASSES") =========================
 *
 * A top-level TRUST ME cond [, "msg"] (DECL_STATIC_ASSERT) is checked after
 * layout and before the bodies, in AstProgram.static_asserts order, in the
 * scope of its module (no function, no locals):
 *   1. the build constants (@os @arch @debug @flag @has_flag) are rewritten
 *      into the literals they stand for, and an explicit-stack walk finds
 *      the first operand that cannot be constant (a call, a variable or
 *      global, an index, a dereference or address, an allocation, a brace
 *      or composite literal, @PLAIN ZERO, @va_*): E0419 there;
 *   2. string comparisons `"a" == "b"` / `!=` (only after step 1: `@os ==
 *      "macos"`) are folded into bool literals in place (the one place,
 *      besides a compile-time if, where strings compare);
 *   3. the condition is a constant expression (sema_const_expr: constants,
 *      qualified ones too, PUMPING IRON, @offset_of, @align_of, @min / @max,
 *      casts, operators); it must be bool or an integer (E0306);
 *   4. zero: E0418 "static assertion failed: <cond_text>[: <msg>]", with a
 *      note per non-literal operand of each comparison that makes the
 *      condition fail: "`<operand>` is <value>" (", expected <op> <literal>"
 *      when the other operand is a literal; under an odd number of NOT TO
 *      BE the relation is negated: `NOT TO BE (K == 3)` expects `!= 3`; the
 *      operator is saved before step 2 rewrites string comparisons). The
 *      comparisons are found through NOT TO BE, KNOCK KNOCK and CONSIDER
 *      THAT A DIVORCE (note_false_condition: the false conjuncts of an AND,
 *      every disjunct of an OR), at most STATIC_ASSERT_MAX_NOTED of them.
 * The message must be a string literal (E0419). AssertInfo.evaluated /
 * holds record the outcome. */

static bool is_build_intrinsic(const Expr *e) {
    if (e->kind != EXPR_INTRINSIC) return false;
    switch (e->intrinsic.which) {
    case INTR_OS:
    case INTR_ARCH:
    case INTR_DEBUG:
    case INTR_FLAG:
    case INTR_HAS_FLAG:
        return true;
    default:
        return false;
    }
}

static bool is_literal(const Expr *e) {
    return e->kind == EXPR_INT || e->kind == EXPR_BOOL || e->kind == EXPR_FLOAT || e->kind == EXPR_STRING;
}

static bool is_comparison(BinOp op) {
    return op == BIN_EQ || op == BIN_NE || op == BIN_LT || op == BIN_LE || op == BIN_GT || op == BIN_GE;
}

static const char *cmp_symbol(BinOp op) {
    switch (op) {
    case BIN_EQ: return "==";
    case BIN_NE: return "!=";
    case BIN_LT: return "<";
    case BIN_LE: return "<=";
    case BIN_GT: return ">";
    default: return ">=";
    }
}

static void report_e0419(Sema *s, const Expr *e, const char *what) {
    Diagnostic *dg = diag_report(&s->c->diag, DIAG_E0419, e->span,
                                 "a top-level `TRUST ME` needs a constant condition: `%s` is %s",
                                 sema_span_text(s, e->span), what);
    diag_primary_label(&s->c->diag, dg, "not a compile-time constant");
    diag_help(&s->c->diag, dg, "only literals, constants (`IT CAN'T BE BARGAINED WITH`), PUMPING IRON, @offset_of, @align_of, "
                               "@min / @max and the build intrinsics (@os, @arch, @debug, @flag, @has_flag) can be "
                               "checked at compile time; inside a function `TRUST ME` checks at run time");
}

/* Steps 1 and 2 above. false after an error (reported). */
static bool static_assert_prepare(Sema *s, Expr *cond) {
    Arena *a = &s->c->arena;
    Expr **stack = NULL, **order = NULL;
    size_t i;
    vec_push(a, stack, cond);
    while (vec_len(stack)) {
        Expr *e = vec_pop(stack);
        const char *bad = NULL;
        if (!e) continue;
        if (is_build_intrinsic(e)) {
            if (!comptime_rewrite_intrinsic(s->c, e, s->build)) return false; /* E0625 */
            continue;
        }
        switch (e->kind) {
        case EXPR_ERROR:
            return false;
        case EXPR_INT:
        case EXPR_BOOL:
        case EXPR_FLOAT:
        case EXPR_STRING:
        case EXPR_SIZEOF:
            break;
        case EXPR_NAME: {
            const Symbol *sym = e->qualifier.name ? e->sym : scope_lookup_local(s->module_scope, e->name.name);
            if (!sym && !e->qualifier.name && e->name.name && sema_lookup_func(s, e->name.name)) bad = "a function";
            else if (sym && sym->kind == SYM_FUNC) bad = "a function";
            else if (sym && sym->kind == SYM_GLOBAL)
                bad = sym->owner && sym->owner->kind == DECL_EXTERN_VAR ? "an extern variable" : "a global variable";
            break; /* constants, types (E0219 from sema) and unknown names (E0202) */
        }
        case EXPR_UNARY:
            if (e->unary.op == UN_ADDR) bad = "an address";
            else if (e->unary.op == UN_DEREF) bad = "a dereference";
            else vec_push(a, stack, e->unary.operand);
            break;
        case EXPR_BINARY:
            vec_push(a, order, e);
            vec_push(a, stack, e->binary.rhs);
            vec_push(a, stack, e->binary.lhs);
            break;
        case EXPR_TERNARY:
            vec_push(a, stack, e->ternary.else_);
            vec_push(a, stack, e->ternary.then_);
            vec_push(a, stack, e->ternary.cond);
            break;
        case EXPR_CAST:
            vec_push(a, stack, e->cast.operand);
            break;
        case EXPR_INTRINSIC:
            if (e->intrinsic.which == INTR_VA_ARG || e->intrinsic.which == INTR_VA_REST) bad = "a variadic argument";
            break; /* @min @max @align_of @offset_of (args checked by sema) */
        case EXPR_MEMBER:
            /* an enum member `T.X` / `q.T.X`, or `.len` of an array (a
             * constant: sema decides); a field is read at run time */
            if (e->member.name.name && strcmp(e->member.name.name, "len") == 0) break;
            if (e->member.base && e->member.base->kind == EXPR_NAME) {
                const Expr *b = e->member.base;
                const Symbol *sym = b->qualifier.name ? b->sym : scope_lookup_local(s->module_scope, b->name.name);
                if (!sym || sym->kind == SYM_TYPE) break;
                if (sym->kind == SYM_CONST) bad = "a member of a constant";
                else bad = "a field of a variable";
            } else if (e->member.base && e->member.base->kind == EXPR_MEMBER) {
                vec_push(a, stack, e->member.base);
            } else {
                bad = "a field access";
            }
            break;
        case EXPR_CALL:
            bad = "a call";
            break;
        case EXPR_INDEX:
        case EXPR_SLICE:
            bad = e->kind == EXPR_INDEX ? "an indexed element" : "a slice";
            break;
        case EXPR_BRACE:
            bad = "a composite literal";
            break;
        case EXPR_ZERO:
            bad = "`@PLAIN ZERO`";
            break;
        case EXPR_ALLOC:
            bad = "an allocation";
            break;
        case EXPR_CHAIN:
        case EXPR_READ_INT:
        case EXPR_CONV:
        case EXPR_FORIN_ELEM:
            bad = "not an expression of a constant";
            break;
        }
        if (bad) {
            report_e0419(s, e, bad);
            return false;
        }
    }
    /* step 2: post-order is not needed (strings are leaves); outermost
     * first is fine */
    for (i = 0; i < vec_len(order); i++) {
        Expr *e = order[i];
        const Expr *l = e->binary.lhs, *r = e->binary.rhs;
        bool eq;
        if ((e->binary.op != BIN_EQ && e->binary.op != BIN_NE) || !l || !r || l->kind != EXPR_STRING ||
            r->kind != EXPR_STRING)
            continue;
        eq = l->str_lit.len == r->str_lit.len && memcmp(l->str_lit.bytes, r->str_lit.bytes, l->str_lit.len) == 0;
        if (e->binary.op == BIN_NE) eq = !eq;
        e->kind = EXPR_BOOL;
        e->bool_lit.value = eq;
    }
    return true;
}

/* A constant's value for E0418's notes. */
static const char *static_value_text(Sema *s, const Expr *e) {
    const Type *t = e->type;
    if (!t || !e->cv.known) return NULL;
    if (type_is_bool(t)) return e->cv.bits ? "@NO PROBLEMO" : "@I LIED";
    if (type_is_enum(t)) return bits_str(&s->c->arena, t->elem, e->cv.bits);
    if (type_is_integer(t)) return bits_str(&s->c->arena, t, e->cv.bits);
    if (type_is_float(t) || t->kind == TY_UNTYPED_FLOAT) return arena_printf(&s->c->arena, "%.17g", e->cv.f);
    return NULL;
}

/* A string literal's bytes, quoted, for E0418's notes (escapes for the
 * unprintable ones). */
static const char *quoted_text(Sema *s, const Expr *e) {
    StrBuf sb;
    strbuf_init(&sb, &s->c->arena);
    strbuf_push(&sb, '"');
    strbuf_append_escaped(&sb, e->str_lit.bytes, e->str_lit.len, ESC_SHOW);
    strbuf_push(&sb, '"');
    return strbuf_cstr(&sb);
}

/* A comparison of a static assertion's condition whose operands E0418's
 * notes can show: recorded before static_assert_prepare rewrites string
 * comparisons in place (the operator and which operands are literals). */
typedef struct CmpSite {
    BinOp op;
    Expr *ops[2];
    bool lit[2];
    const char *strval[2];
} CmpSite;

/* At most this many comparisons get notes; the rest are counted in one. */
#define STATIC_ASSERT_MAX_NOTED 16

/* The comparisons reachable from cond through NOT TO BE, KNOCK KNOCK and
 * CONSIDER THAT A DIVORCE (explicit stack: the chains are unbounded),
 * keyed by their node. */
static void collect_cmp_sites(Sema *s, Expr *cond, Map *sites) {
    Arena *a = &s->c->arena;
    Expr **stack = NULL;
    vec_push(a, stack, cond);
    while (vec_len(stack)) {
        Expr *c = vec_pop(stack);
        if (!c) continue;
        if (c->kind == EXPR_UNARY && c->unary.op == UN_NOT) {
            vec_push(a, stack, c->unary.operand);
        } else if (c->kind == EXPR_BINARY && (c->binary.op == BIN_LAND || c->binary.op == BIN_LOR)) {
            vec_push(a, stack, c->binary.rhs);
            vec_push(a, stack, c->binary.lhs);
        } else if (c->kind == EXPR_BINARY && is_comparison(c->binary.op) && c->binary.lhs && c->binary.rhs) {
            CmpSite *cs = arena_alloc(a, sizeof *cs);
            memset(cs, 0, sizeof *cs);
            cs->op = c->binary.op;
            cs->ops[0] = c->binary.lhs;
            cs->ops[1] = c->binary.rhs;
            cs->lit[0] = is_literal(cs->ops[0]);
            cs->lit[1] = is_literal(cs->ops[1]);
            map_put(sites, c, cs);
        }
    }
}

static BinOp negate_cmp(BinOp op) {
    return op == BIN_EQ ? BIN_NE : op == BIN_NE ? BIN_EQ : op == BIN_LT ? BIN_GE
         : op == BIN_GE ? BIN_LT : op == BIN_GT ? BIN_LE : BIN_GT;
}

/* The notes of one false comparison: "`<operand>` is <value>[, expected
 * [<op> ]<literal>]" per operand that is not a literal; negated: the
 * comparison sits under an odd number of NOT TO BE (it is true, and the
 * assertion needs it false). */
static void note_cmp_site(Sema *s, Diagnostic *dg, const CmpSite *cs, bool negated) {
    BinOp cmp_op = negated ? negate_cmp(cs->op) : cs->op;
    size_t k;
    for (k = 0; k < 2; k++) {
        const Expr *o = cs->ops[k], *other = cs->ops[1 - k];
        const char *v;
        if (cs->lit[k]) continue;
        while (o->kind == EXPR_CONV && o->conv.operand) o = o->conv.operand;
        v = cs->strval[k] ? cs->strval[k] : static_value_text(s, o);
        if (!v) continue;
        if (cs->lit[1 - k]) {
            const char *ov = cs->strval[1 - k];
            const Expr *oo = other;
            BinOp op = cmp_op;
            while (!ov && oo->kind == EXPR_CONV && oo->conv.operand) oo = oo->conv.operand;
            if (!ov) ov = static_value_text(s, oo);
            if (!ov) ov = sema_span_text(s, other->span);
            /* `a OP lit` expects a OP lit; `lit OP a` the mirrored relation */
            if (k == 1) op = op == BIN_LT ? BIN_GT : op == BIN_GT ? BIN_LT : op == BIN_LE ? BIN_GE : op == BIN_GE ? BIN_LE : op;
            diag_note(&s->c->diag, dg, cs->ops[k]->span, "`%s` is %s, expected %s%s", sema_span_text(s, cs->ops[k]->span),
                      v, op == BIN_EQ ? "" : arena_printf(&s->c->arena, "%s ", cmp_symbol(op)), ov);
        } else {
            diag_note(&s->c->diag, dg, cs->ops[k]->span, "`%s` is %s", sema_span_text(s, cs->ops[k]->span), v);
        }
    }
}

/* The notes of a false condition: walk it from the top, through NOT TO BE
 * (flipping `neg`) and through KNOCK KNOCK / CONSIDER THAT A DIVORCE into
 * exactly the operands that make it fail (a value equal to `neg`: the
 * false conjuncts of a false AND, every disjunct of a false OR, the true
 * ones under an odd NOT TO BE); every comparison reached gets its notes
 * (STATIC_ASSERT_MAX_NOTED at most, the rest counted in one more note). */
static void note_false_condition(Sema *s, Diagnostic *dg, Expr *cond, const Map *sites) {
    typedef struct Item { Expr *e; bool neg; } Item;
    Arena *a = &s->c->arena;
    Item *stack = NULL, it;
    size_t noted = 0, more = 0;
    it.e = cond;
    it.neg = false;
    vec_push(a, stack, it);
    while (vec_len(stack)) {
        Expr *e;
        const CmpSite *cs;
        it = vec_pop(stack);
        e = it.e;
        for (;;) { /* a comparison converted in place keeps its node */
            cs = e ? map_get(sites, e) : NULL;
            if (cs || !e || e->kind != EXPR_CONV || !e->conv.operand) break;
            e = e->conv.operand;
        }
        if (!e) continue;
        if (cs) {
            if (noted < STATIC_ASSERT_MAX_NOTED) note_cmp_site(s, dg, cs, it.neg);
            else more++;
            noted++;
        } else if (e->kind == EXPR_UNARY && e->unary.op == UN_NOT && e->unary.operand) {
            Item n;
            n.e = e->unary.operand;
            n.neg = !it.neg;
            vec_push(a, stack, n);
        } else if (e->kind == EXPR_BINARY && (e->binary.op == BIN_LAND || e->binary.op == BIN_LOR)) {
            Expr *kids[2];
            int k;
            kids[0] = e->binary.lhs;
            kids[1] = e->binary.rhs;
            for (k = 1; k >= 0; k--) { /* lhs on top: notes in source order */
                const Expr *c = kids[k];
                Item n;
                while (c && c->kind == EXPR_CONV && c->conv.operand && !c->cv.known) c = c->conv.operand;
                if (!c || !c->cv.known || (c->cv.bits != 0) != it.neg) continue;
                n.e = kids[k];
                n.neg = it.neg;
                vec_push(a, stack, n);
            }
        }
    }
    if (more)
        diag_note(&s->c->diag, dg, cond->span, "%zu more comparison%s in this condition %s false", more,
                  more == 1 ? "" : "s", more == 1 ? "is" : "are");
}

static void check_static_assert(Sema *s, AssertInfo *a) {
    Map sites;
    const char *msg = NULL, *text;
    const Type *t;
    Diagnostic *dg;
    uint32_t errs = s->c->diag.error_count;
    bool bool_lit;
    size_t it = 0;
    uint64_t key;
    void *val;
    a->evaluated = false;
    a->holds = false;
    if (a->msg) {
        if (a->msg->kind == EXPR_STRING) {
            a->msg->type = s->t_ustr;
            msg = arena_strndup(&s->c->arena, a->msg->str_lit.bytes, a->msg->str_lit.len);
        } else {
            dg = diag_report(&s->c->diag, DIAG_E0419, a->msg->span,
                             "the message of a top-level `TRUST ME` must be a string literal");
            diag_primary_label(&s->c->diag, dg, "not a string literal");
            diag_help(&s->c->diag, dg, "a static assertion is reported by the compiler: write the text as \"...\"");
            a->msg->type = s->t_poison;
        }
    }
    if (!a->cond) return;
    /* the comparisons whose operands the notes show (before rewriting) */
    map_init(&sites, &s->c->arena);
    collect_cmp_sites(s, a->cond, &sites);
    bool_lit = a->cond->kind == EXPR_BOOL;
    if (!static_assert_prepare(s, a->cond)) return;
    while (map_next(&sites, &it, &key, &val)) { /* string operands are leaves: not rewritten */
        CmpSite *cs = val;
        size_t k;
        for (k = 0; k < 2; k++)
            if (cs->ops[k]->kind == EXPR_STRING) cs->strval[k] = quoted_text(s, cs->ops[k]);
    }
    t = sema_const_expr(s, &a->cond, NULL);
    if (s->c->diag.error_count != errs || type_is_poison(t)) return;
    if (!type_is_bool(t) && !type_is_integer(t) && !type_is_enum(t)) {
        dg = diag_report(&s->c->diag, DIAG_E0306, a->cond->span,
                         "the condition of a top-level `TRUST ME` must be a bool or an integer, not %s", sema_tdesc(s, t));
        diag_primary_label(&s->c->diag, dg, "this is %s", sema_tdesc(s, t));
        return;
    }
    if (!a->cond->cv.known) return; /* E0316 (sema_const_expr) */
    a->evaluated = true;
    a->holds = a->cond->cv.bits != 0;
    if (a->holds) return;
    text = a->cond_text ? a->cond_text : sema_span_text(s, a->cond_span);
    dg = diag_report(&s->c->diag, DIAG_E0418, span_join(a->kw_span, a->cond_span), "static assertion failed: %s%s%s",
                     text, msg ? ": " : "", msg ? msg : "");
    diag_primary_label(&s->c->diag, dg, "this condition is false");
    note_false_condition(s, dg, a->cond, &sites);
    if (bool_lit) diag_help(&s->c->diag, dg, "`@I LIED` always fails: remove the assertion or fix the condition");
}

void sema_check_static_asserts(Sema *s) {
    AstProgram *p = s->p;
    size_t i;
    Decl *saved_fn = s->fn;
    Scope *saved_scope = s->scope;
    s->fn = NULL;
    s->scope = NULL; /* module scope lookups (sema_resolve_value) */
    for (i = 0; p && i < vec_len(p->static_asserts) && !sema_stop(s); i++) {
        Decl *d = p->static_asserts[i];
        if (d->kind != DECL_STATIC_ASSERT) continue;
        sema_set_module(s, sema_decl_module(s, d));
        check_static_assert(s, &d->assert_);
    }
    s->fn = saved_fn;
    s->scope = saved_scope;
    if (p) sema_set_module(s, p->root);
}
