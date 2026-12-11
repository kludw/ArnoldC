/* check_decl.c - declared types (§3.2 sema/check_decl.c "types"): type
 * expressions and, M4, the constant-tree rule of global initialisers.
 *
 * TYPE EXPRESSIONS (sema.h "M4 TYPING RULES"; ast.h: a TypeExpr chain is a
 * LIST, walked with a loop, so `[2][2]...[2]i32` or `**...*i32` 10^4 deep
 * costs no recursion). The chain is collected outermost first, then built
 * innermost first:
 *   TYPEX_NAME   the universe (E0305 with a suggestion)
 *   TYPEX_PTR    type_ptr(pointee): any pointee, void and qualified ones
 *                included
 *   TYPEX_ARRAY  the size is a constant expression of any integer type
 *                (sema_array_count: E0321 non-constant or < 1), the element a value
 *                type (E0307 for void); E0330 when N * size(T) exceeds
 *                TYPE_MAX_OBJECT_SIZE
 *   TYPEX_SLICE  type_slice(elem), elem a value type (E0307)
 *   TYPEX_QUAL   allowed directly under a pointer (`*const T`) and at the top
 *                of an object's type (sema_object_type); E0340 elsewhere
 *                (array / slice elements, return types, casts, PUMPING IRON,
 *                allocation types, constants, loop variables)
 * One error poisons the node and every node outside it (one error per
 * cause): TypeExpr.type stays NULL there.
 */
#include <string.h>

#include "diag/suggest.h"
#include "sema/sema_internal.h"
#include "util/vec.h"

static DiagEngine *E(Sema *s) { return &s->c->diag; }

static const char *qual_words(unsigned q) {
    return q == (TQ_CONST | TQ_VOLATILE) ? "const volatile" : q == TQ_CONST ? "const" : "volatile";
}

/* E0305 for an unknown type name. */
static void report_unknown_type(Sema *s, const TypeExpr *te) {
    static const char *const names[] = {"i8",  "i16", "i32",   "i64", "isize", "u8",  "u16", "u32",
                                        "u64", "usize", "int", "bool", "f32",  "f64", "str", "void"};
    StrId cands[sizeof names / sizeof names[0]];
    size_t i;
    StrId sug;
    Diagnostic *dg = diag_report(E(s), DIAG_E0305, te->span, "unknown type `%s`", te->name.name);
    for (i = 0; i < sizeof names / sizeof names[0]; i++) cands[i] = intern_cstr(&s->c->strs, names[i]);
    sug = suggest_name(te->name.name, cands, sizeof names / sizeof names[0]);
    diag_primary_label(E(s), dg, "not a type");
    if (sug) diag_help(E(s), dg, "did you mean `%s`?", sug);
    else
        diag_help(E(s), dg, "the types are i8 i16 i32 i64 isize u8 u16 u32 u64 usize, int (= i32), bool, f32, f64 "
                            "and str, and *T, [N]T and []T built from them");
}

/* Where a qualifier sits: the slot names for E0340. */
static void report_qual(Sema *s, const TypeExpr *q, const TypeExpr *parent, const char *what) {
    const char *w = qual_words(q->qual.quals);
    Diagnostic *dg;
    if (!parent) {
        dg = diag_report(E(s), DIAG_E0340, span_is_none(q->op_span) ? q->span : q->op_span,
                         "`%s` is not allowed on %s", w, what ? what : "this type");
        diag_primary_label(E(s), dg, "qualifier here");
    } else {
        dg = diag_report(E(s), DIAG_E0340, span_is_none(q->op_span) ? q->span : q->op_span,
                         "`%s` is not allowed on %s element type", w,
                         parent->kind == TYPEX_ARRAY ? "an array's" : "a slice's");
        diag_primary_label(E(s), dg, "qualifier here");
        diag_note(E(s), dg, span_none(), "an element's access follows the array or slice that holds it");
    }
    diag_help(E(s), dg, "qualifiers go on a declared variable, global or parameter type (`x: const T`) or on a "
                        "pointer's pointee (`*const T`)");
}

const Type *sema_type_expr_in(Sema *s, TypeExpr *te, const char *what_quals) {
    TypeExpr **chain = NULL;
    TypeExpr *n;
    const Type *t = NULL;
    size_t i, len;
    bool bad = false;
    if (!te) return NULL;
    for (n = te; n;) {
        vec_push(&s->c->arena, chain, n);
        switch (n->kind) {
        case TYPEX_NAME: n = NULL; break;
        case TYPEX_PTR: n = n->ptr.pointee; break;
        case TYPEX_ARRAY: n = n->array.elem; break;
        case TYPEX_SLICE: n = n->slice.elem; break;
        case TYPEX_QUAL: n = n->qual.base; break;
        }
    }
    len = vec_len(chain);
    for (i = len; i-- > 0;) {
        TypeExpr *parent = i > 0 ? chain[i - 1] : NULL;
        n = chain[i];
        n->type = NULL;
        if (bad) continue;
        switch (n->kind) {
        case TYPEX_NAME:
            t = n->name.name ? type_lookup(s->tt, n->name.name) : NULL;
            if (!t) {
                if (n->name.name) report_unknown_type(s, n);
                bad = true;
            }
            break;
        case TYPEX_QUAL:
            if (parent ? parent->kind != TYPEX_PTR : what_quals != NULL) {
                report_qual(s, n, parent, what_quals);
                bad = true;
                break;
            }
            t = type_qualified(s->c, t, n->qual.quals);
            break;
        case TYPEX_PTR:
            t = type_ptr(s->c, t);
            break;
        case TYPEX_ARRAY:
        case TYPEX_SLICE: {
            const char *what = n->kind == TYPEX_ARRAY ? "an array element" : "a slice element";
            uint64_t count = 0;
            if (type_is_void(t)) {
                Diagnostic *dg = diag_report(E(s), DIAG_E0307, chain[i + 1]->span,
                                             "`void` is not a value type: %s cannot be `void`", what);
                diag_primary_label(E(s), dg, "only a function's return type or a pointee can be `void`");
                bad = true;
                break;
            }
            if (n->kind == TYPEX_SLICE) {
                t = type_slice(s->c, t);
                break;
            }
            if (!n->array.size || !sema_array_count(s, &n->array.size, &count)) {
                bad = true;
                break;
            }
            {
                const Type *a = type_array(s->c, t, count);
                if (!a) {
                    Diagnostic *dg = diag_report(E(s), DIAG_E0330, n->span,
                                                 "array type too large: %llu elements of `%s` (%llu bytes each)",
                                                 (unsigned long long)count, type_name(t),
                                                 (unsigned long long)t->size);
                    diag_primary_label(E(s), dg, "more than %llu bytes",
                                       (unsigned long long)TYPE_MAX_OBJECT_SIZE);
                    diag_help(E(s), dg, "allocate it on the heap as a slice: `REMEMBER IT FOR YOU WHOLESALE(%s, n)`",
                              type_name(t));
                    bad = true;
                    break;
                }
                t = a;
            }
            break;
        }
        }
        if (!bad) n->type = t;
    }
    return bad ? NULL : t;
}

const Type *sema_type_expr(Sema *s, TypeExpr *te) { return sema_type_expr_in(s, te, "this type"); }

static const Type *value_type(Sema *s, TypeExpr *te, const char *what, bool quals) {
    const Type *t;
    if (!te) return NULL;
    t = sema_type_expr_in(s, te, quals ? NULL : what);
    if (!t) return s->t_poison;
    if (type_is_void(type_unqual(t))) {
        Diagnostic *dg = diag_report(E(s), DIAG_E0307, te->span, "`void` is not a value type: %s cannot be `void`", what);
        diag_primary_label(E(s), dg, "only a function's return type can be `void`");
        diag_help(E(s), dg, "for an untyped address use `*void`");
        return s->t_poison;
    }
    return t;
}

const Type *sema_value_type(Sema *s, TypeExpr *te, const char *what) { return value_type(s, te, what, false); }
const Type *sema_object_type(Sema *s, TypeExpr *te, const char *what) { return value_type(s, te, what, true); }

/* ---- constant trees (sema.h S36) ----------------------------------------------------- */

static bool non_const(Sema *s, const Expr *e, const char *why) {
    Diagnostic *dg = diag_report(E(s), DIAG_E0316, e->span, "`%s` is not a compile-time constant", sema_span_text(s, e->span));
    diag_primary_label(E(s), dg, "%s", why);
    diag_help(E(s), dg, "a global's initialiser may use literals, constants, `@PLAIN ZERO`, string literals, brace "
                        "literals of those, and the addresses of globals (`&g`, `&g[2]`)");
    return false;
}

/* The address of `e` is a link-time constant: a global, or an element of a
 * global array at a known index. */
static bool addr_const(Sema *s, const Expr *e) {
    for (;;) {
        if (e->kind == EXPR_NAME) {
            const Symbol *sym = e->sym;
            if (sym && sym->kind == SYM_GLOBAL) return true;
            return non_const(s, e, sym && (sym->kind == SYM_VAR || sym->kind == SYM_PARAM)
                                       ? "the address of a local changes from call to call"
                                       : "not a global");
        }
        if (e->kind == EXPR_INDEX && type_is_array(e->index.base->type)) {
            if (!e->index.index->cv.known) return non_const(s, e->index.index, "the index is only known at run time");
            e = e->index.base;
            continue;
        }
        return non_const(s, e, "its address is only known at run time");
    }
}

bool sema_const_tree(Sema *s, Expr *e) {
    size_t i;
    if (!e || type_is_poison(e->type)) return true;
    if (e->cv.known) return true;
    switch (e->kind) {
    case EXPR_ZERO:
    case EXPR_STRING:
    case EXPR_SIZEOF:
        return true;
    case EXPR_BRACE:
        for (i = 0; i < vec_len(e->brace.elems); i++)
            if (!sema_const_tree(s, e->brace.elems[i])) return false;
        return true;
    case EXPR_UNARY:
        if (e->unary.op == UN_ADDR) return addr_const(s, e->unary.operand);
        break;
    case EXPR_CONV: {
        const Expr *o = e->conv.operand;
        if (type_is_ptr(e->type) && type_is_ptr(o->type)) return sema_const_tree(s, e->conv.operand);
        if (type_is_slice(e->type) && type_is_array(o->type)) return addr_const(s, o); /* 'A' */
        break;
    }
    case EXPR_CAST: {
        const Expr *o = e->cast.operand;
        if (type_is_ptr(e->type) && type_is_ptr(o->type)) return sema_const_tree(s, e->cast.operand);
        if (e->type == o->type) return sema_const_tree(s, e->cast.operand);
        break;
    }
    case EXPR_NAME:
        if (e->sym && e->sym->kind == SYM_GLOBAL)
            return non_const(s, e, "reading a global is not constant (only its address is)");
        break;
    default:
        break;
    }
    return non_const(s, e, "its value is only known at run time");
}
