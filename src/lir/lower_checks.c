/* lower_checks.c - the run-time access checks (§2 "Checks policy", §3.2,
 * lir.h "M4 LOWERING CONTRACT" checks). The ONLY place in lowering that
 * knows the check mode (Lowerer.checked = compiler_checks_enabled: on at
 * -O0, off at -O1 / -O2, --checked / --unchecked override).
 *
 * Under --checked each function appends one LS_CHECK, which emit_c turns
 * into an ar_chk_* call (arnold_rt_api.h) that panics with the operator's
 * position:
 *   index   0 <= i < n     "index out of bounds: index I, length N"
 *   slice   0 <= lo <= hi <= n  "slice bounds out of range [LO:HI] with length N"
 *   null    p != null      "null dereference"
 *   fn      f != null      "null function call" (M5: the callee of an
 *                          indirect call, after its arguments)
 * Under --unchecked nothing is appended: an out-of-range access is
 * undefined behaviour as in C, and a null dereference reaches the runtime's
 * SIGSEGV handler, which still reports "null dereference".
 *
 * A check that is statically true is dropped in every mode (a constant
 * index below a constant length, constant slice bounds in range, the
 * address of an object), so the LIR of such accesses is the same with and
 * without --checked. Integer division by zero is not here: ar_div_* /
 * ar_mod_* always check it.
 */
#include "lir/lower_internal.h"

static Arena *arena(Lowerer *L) { return &L->c->arena; }

/* The value of an integer constant at its own width in *v, with *neg set
 * for a negative signed one; false when e is not an integer constant. */
static bool const_val(const LExpr *e, uint64_t *v, bool *neg) {
    unsigned w;
    if (!e || e->kind != LE_INT || !ltype_is_int(e->type)) return false;
    w = ltype_bits(e->type);
    *v = e->imm;
    *neg = false;
    if (ltype_is_signed(e->type)) {
        uint64_t sign = UINT64_C(1) << (w - 1);
        if (w < 64) *v &= (UINT64_C(1) << w) - 1;
        if (*v & sign) {
            *neg = true;
            return true;
        }
    } else if (w < 64) {
        *v &= (UINT64_C(1) << w) - 1;
    }
    return true;
}

static LStmt *check(Lowerer *L, LCheckKind kind, Span at) {
    LStmt *s = lir_stmt(arena(L), L->fn, LS_CHECK, span_is_none(at) ? L->stmt_span : at);
    s->check.kind = kind;
    return s;
}

void lower_check_index(Lowerer *L, LExpr *index, LExpr *len, Span at) {
    uint64_t i, n;
    bool ineg, nneg;
    LStmt *s;
    if (const_val(index, &i, &ineg) && const_val(len, &n, &nneg) && !ineg && !nneg && i < n) return;
    if (!L->checked) return;
    s = check(L, LCHK_INDEX, at);
    s->check.a = index;
    s->check.c = len;
}

void lower_check_slice(Lowerer *L, LExpr *lo, LExpr *hi, LExpr *len, Span at) {
    uint64_t l, h, n;
    bool lneg, hneg, nneg;
    LStmt *s;
    if (const_val(lo, &l, &lneg) && const_val(hi, &h, &hneg) && const_val(len, &n, &nneg) && !lneg && !hneg &&
        !nneg && l <= h && h <= n)
        return;
    if (!L->checked) return;
    s = check(L, LCHK_SLICE, at);
    s->check.a = lo;
    s->check.b = hi;
    s->check.c = len;
}

void lower_check_null(Lowerer *L, LExpr *ptr, Span at) {
    LStmt *s;
    /* the address of an object, or of its elements, is never null */
    if (ptr && (ptr->kind == LE_ADDR || ptr->kind == LE_ARRAY_ELEMS || ptr->kind == LE_STRLIT)) return;
    if (!L->checked) return;
    s = check(L, LCHK_NULL, at);
    s->check.a = ptr;
}

void lower_check_fn(Lowerer *L, LExpr *fn, Span at) {
    LStmt *s;
    /* a function used as a value is never null */
    if (fn && fn->kind == LE_FUNC) return;
    if (!L->checked) return;
    s = check(L, LCHK_FN, at);
    s->check.a = fn;
}
