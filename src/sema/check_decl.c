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
 *
 * M5: TYPEX_NAME also resolves user types (records and enums to their
 * nominal Type, typedefs to their target; E0305 with user types among the
 * suggestions); TYPEX_FN builds the hash-consed fn type (parameters
 * unqualified value types, never void or opaque; the result a value type
 * or void); an opaque record by value is E0322 everywhere. Below: SHAPES
 * (how a record is laid out before its pointers' targets are resolved),
 * records, typedefs, enums, @align and the S54 constant trees.
 */
#include <string.h>

#include "diag/suggest.h"
#include "sema/module.h"
#include "sema/sema_internal.h"
#include "util/vec.h"

static DiagEngine *E(Sema *s) { return &s->c->diag; }

static const char *qual_words(unsigned q) {
    return q == (TQ_CONST | TQ_VOLATILE) ? "const volatile" : q == TQ_CONST ? "const" : "volatile";
}

/* ---- M5: user type names ---------------------------------------------------------- */

Symbol *sema_lookup_type(const Sema *s, StrId name) { return name ? (Symbol *)map_get(s->types, name) : NULL; }

Symbol *sema_type_name_sym(const Sema *s, const AstModule *m, const TypeExpr *te) {
    if (!te || te->kind != TYPEX_NAME || !te->name.name) return NULL;
    if (te->qualifier.name) {
        const Decl *imp;
        bool priv = false;
        Symbol *sym;
        if (te->sym || s->qualified) return te->sym && te->sym->kind == SYM_TYPE ? te->sym : NULL; /* pass 1q */
        /* before pass 1q (enum bases through typedefs): a silent peek */
        imp = module_find_qualifier(m, te->qualifier.name);
        sym = imp ? module_lookup_qualified(m, imp->import_.target, te->name.name, true, &priv) : NULL;
        return sym && !priv ? sym : NULL;
    }
    if (type_lookup(s->tt, te->name.name)) return NULL;
    if (!m || !s->mods || m->index >= vec_len(s->p->modules) || s->p->modules[m->index] != m) return sema_lookup_type(s, te->name.name);
    return (Symbol *)map_get(&s->mods[m->index].types, te->name.name);
}

/* M6 E0621: `c_va_list` outside the direct type of an extern parameter. */
static void report_va_list(Sema *s, const TypeExpr *te) {
    Diagnostic *dg = diag_report(E(s), DIAG_E0621, te->span, "`c_va_list` cannot be used here");
    diag_primary_label(E(s), dg, "only the type of an extern function's parameter");
    diag_note(E(s), dg, span_none(), "a C `va_list` is an array on x86-64 and a pointer on Apple arm64: it cannot be "
                                     "copied, stored or returned portably");
    diag_help(E(s), dg, "declare the C function that takes it (`I'M A FRIEND OF SARAH CONNOR vprintf(fmt: *const "
                        "c_char, ap: c_va_list) GIVE THESE PEOPLE AIR c_int`) and pass `@va_rest()` to it");
}

/* The span of a user type's declared name (notes), from its Type. */
static Span user_type_span(const Type *t) {
    t = type_unqual(t);
    if (type_is_record(t) && t->rec) return t->rec->span;
    if (type_is_enum(t) && t->enm) return t->enm->span;
    return span_none();
}

void sema_report_opaque(Sema *s, Span at, const Type *t, const char *what) {
    Diagnostic *dg = diag_report(E(s), DIAG_E0322, at, "opaque record `%s` cannot be used by value (as %s)",
                                 type_name(type_unqual(t)), what);
    diag_primary_label(E(s), dg, "`%s` has no known size or fields", type_name(type_unqual(t)));
    if (!span_is_none(user_type_span(t)))
        diag_note(E(s), dg, user_type_span(t), "`%s` is declared opaque (`I'M A FRIEND OF SARAH CONNOR`) here",
                  type_name(type_unqual(t)));
    diag_help(E(s), dg, "use it behind a pointer: `*%s`", type_name(type_unqual(t)));
}

/* E0305 for an unknown type name (M5: user types are candidates too, and a
 * value of that name gets a note). */
static void report_unknown_type(Sema *s, const TypeExpr *te) {
    static const char *const names[] = {"i8",  "i16", "i32",   "i64", "isize", "u8",  "u16", "u32",
                                        "u64", "usize", "int", "bool", "f32",  "f64", "str", "void"};
    StrId *cands = NULL;
    size_t i;
    StrId sug;
    Symbol *val = s->module_scope ? scope_lookup_local(s->module_scope, te->name.name) : NULL;
    Diagnostic *dg;
    /* one cause, one error: `Mood.A` already reported the undeclared `Mood` */
    if (te->name.name && map_get(s->undeclared_bases, te->name.name)) return;
    dg = diag_report(E(s), DIAG_E0305, te->span, "unknown type `%s`", te->name.name);
    if (te->name.name) map_put(s->unknown_types, te->name.name, (void *)te);
    static const char *const c_names[] = {"c_char",  "c_schar",     "c_uchar",      "c_short", "c_ushort",
                                          "c_int",   "c_uint",      "c_long",       "c_ulong", "c_longlong",
                                          "c_ulonglong", "c_size",  "c_ssize",      "c_ptrdiff", "c_float",
                                          "c_double", "c_va_list"};
    for (i = 0; i < sizeof names / sizeof names[0]; i++) vec_push(&s->c->arena, cands, intern_cstr(&s->c->strs, names[i]));
    for (i = 0; !s->d.t1 && i < sizeof c_names / sizeof c_names[0]; i++) /* M6 */
        vec_push(&s->c->arena, cands, intern_cstr(&s->c->strs, c_names[i]));
    for (i = 0; i < vec_len(s->m->types); i++) { /* M6: this module's own types (unqualified names) */
        const Decl *d = s->m->types[i];
        StrId n = d->kind == DECL_RECORD ? d->record.name.name : d->kind == DECL_ENUM ? d->enum_.name.name
                                                                                       : d->typedef_.name.name;
        if (n) vec_push(&s->c->arena, cands, n);
    }
    sug = suggest_name(te->name.name, cands, vec_len(cands));
    diag_primary_label(E(s), dg, "not a type");
    if (val && val->kind != SYM_TYPE)
        diag_note(E(s), dg, val->decl_span, "`%s` is a %s, not a type", te->name.name,
                  val->kind == SYM_CONST ? "constant" : "variable");
    else if (sema_lookup_func(s, te->name.name))
        diag_note(E(s), dg, sema_lookup_func(s, te->name.name)->decl_span, "`%s` is a method, not a type",
                  te->name.name);
    if (sug) diag_help(E(s), dg, "did you mean `%s`?", sug);
    else if (s->d.t1)
        diag_help(E(s), dg, "the types are i8 i16 i32 i64 isize u8 u16 u32 u64 usize, int (= i32), bool, f32, f64, "
                            "str, the records, unions, enums and typedefs declared at the top level, and *T, [N]T, "
                            "[]T and fn(A) R built from them");
    else
        diag_help(E(s), dg, "the types are i8 i16 i32 i64 isize u8 u16 u32 u64 usize, int (= i32), bool, f32, f64, "
                            "str, the C types c_char c_schar c_uchar c_short c_ushort c_int c_uint c_long c_ulong "
                            "c_longlong c_ulonglong c_size c_ssize c_ptrdiff c_float c_double c_va_list, the "
                            "records, unions, enums and typedefs declared at the top level (another module's as "
                            "`q.T`), and *T, [N]T, []T and fn(A) R built from them");
}

/* A TYPEX_NAME: builtin names first (reserved), then the user types (M5;
 * typedefs to their target). NULL: unknown (reported unless `silent`) or
 * poisoned (silent: E0314, a cycle, an earlier error). */
static const Type *name_type(Sema *s, TypeExpr *n, bool silent) {
    const Type *t;
    Symbol *sym;
    if (!n->name.name) return NULL;
    if (n->qualifier.name) { /* M6: `q.T`, resolved (or reported) by pass 1q */
        sym = n->sym;
        if (!sym || sym->kind != SYM_TYPE) return NULL;
        t = sym->type;
        return !t || type_is_poison(t) ? NULL : t;
    }
    t = type_lookup(s->tt, n->name.name);
    if (t) return t;
    sym = sema_lookup_type(s, n->name.name);
    if (!sym) {
        if (!silent) report_unknown_type(s, n);
        return NULL;
    }
    n->sym = sym;
    t = sym->type;
    return !t || type_is_poison(t) ? NULL : t;
}

/* M4 array length, evaluated (and reported) once per TYPEX_ARRAY (M5: a
 * record's field types are looked at twice, as a shape and in full). */
static bool array_count_cached(Sema *s, TypeExpr *n, uint64_t *out) {
    ArrCount *c = (ArrCount *)map_get(&s->arr_counts, n);
    if (!c) {
        c = ARENA_NEW(&s->c->arena, ArrCount);
        c->ok = n->array.size && sema_array_count(s, &n->array.size, &c->count);
        map_put(&s->arr_counts, n, c);
    }
    *out = c->count;
    return c->ok;
}

/* Element checks of [N]T / []T: void E0307, an opaque record E0322, a record
 * in error (silent). false: bad. */
static bool elem_ok(Sema *s, const Type *t, const TypeExpr *at, const char *what, bool silent) {
    const Type *u = type_unqual(t);
    if (type_is_void(u)) {
        if (!silent) {
            Diagnostic *dg = diag_report(E(s), DIAG_E0307, at->span, "`void` is not a value type: %s cannot be `void`",
                                         what);
            diag_primary_label(E(s), dg, "only a function's return type or a pointee can be `void`");
        }
        return false;
    }
    if (type_is_opaque(u)) {
        if (!silent) sema_report_opaque(s, at->span, u, what);
        return false;
    }
    if (type_is_record(u) && !type_record_complete(u)) return false; /* REC_ERROR: reported already */
    return true;
}

/* Where a qualifier sits: the slot names for E0340. */
static void report_qual(Sema *s, const TypeExpr *q, const TypeExpr *parent, const char *what) {
    const char *w = qual_words(q->qual.quals);
    Diagnostic *dg;
    if (!parent) {
        dg = diag_report(E(s), DIAG_E0340, span_is_none(q->op_span) ? q->span : q->op_span,
                         "`%s` is not allowed on %s", w, what ? what : "this type");
        diag_primary_label(E(s), dg, "qualifier here");
    } else if (parent->kind == TYPEX_FN) { /* M5: a function type's result */
        dg = diag_report(E(s), DIAG_E0340, span_is_none(q->op_span) ? q->span : q->op_span,
                         "`%s` is not allowed on a function type's result", w);
        diag_primary_label(E(s), dg, "qualifier here");
    } else {
        dg = diag_report(E(s), DIAG_E0340, span_is_none(q->op_span) ? q->span : q->op_span,
                         "`%s` is not allowed on %s element type", w,
                         parent->kind == TYPEX_ARRAY ? "an array's" : "a slice's");
        diag_primary_label(E(s), dg, "qualifier here");
        diag_note(E(s), dg, span_none(), "an element's access follows the array or slice that holds it");
    }
    if (what && strcmp(what, "a field") == 0 && !parent)
        diag_help(E(s), dg, "qualify the variable instead: `HEY CHRISTMAS TREE x: %s T`", w);
    else
        diag_help(E(s), dg, "qualifiers go on a declared variable, global or parameter type (`x: const T`) or on a "
                            "pointer's pointee (`*const T`)");
}

/* M5: fn(A, B) R over the already built result `res` (TYPEX_FN; the
 * parameters nest boundedly, ast.h, so this recursion is bounded). */
static const Type *fn_type_of(Sema *s, TypeExpr *n, const Type *res) {
    size_t i, np = vec_len(n->fn.params);
    const Type **ps = np ? ARENA_NEW_ARRAY(&s->c->arena, const Type *, np) : NULL;
    bool bad = false;
    if (type_is_opaque(res)) {
        sema_report_opaque(s, n->fn.result->span, res, "a function type's result");
        bad = true;
    } else if (type_is_record(res) && !type_record_complete(res)) {
        bad = true;
    }
    for (i = 0; i < np; i++) {
        TypeExpr *p = n->fn.params[i];
        const Type *pt = sema_type_expr_in(s, p, "a function type's parameter");
        if (!pt) {
            bad = true;
            continue;
        }
        if (type_is_void(pt)) {
            Diagnostic *dg = diag_report(E(s), DIAG_E0307, p->span,
                                         "`void` is not a value type: a function type's parameter cannot be `void`");
            diag_primary_label(E(s), dg, "write `fn() R` for a function without parameters");
            bad = true;
        } else if (type_is_opaque(pt)) {
            sema_report_opaque(s, p->span, pt, "a function type's parameter");
            bad = true;
        } else if (type_is_record(pt) && !type_record_complete(pt)) {
            bad = true;
        }
        ps[i] = pt;
    }
    if (bad) return NULL;
    return type_fn_v(s->c, ps, (uint32_t)np, res, n->fn.variadic && np > 0); /* M6: `fn(A, ...) R` */
}

const Type *sema_type_expr_in(Sema *s, TypeExpr *te, const char *what_quals) {
    TypeExpr **chain = NULL;
    TypeExpr *n;
    const Type *t = NULL;
    size_t i, len;
    bool bad = false;
    bool va_ok = s->va_list_ok; /* M6: consumed here (the root only) */
    s->va_list_ok = false;
    if (!te) return NULL;
    for (n = te; n;) {
        vec_push(&s->c->arena, chain, n);
        switch (n->kind) {
        case TYPEX_NAME: n = NULL; break;
        case TYPEX_PTR: n = n->ptr.pointee; break;
        case TYPEX_ARRAY: n = n->array.elem; break;
        case TYPEX_SLICE: n = n->slice.elem; break;
        case TYPEX_QUAL: n = n->qual.base; break;
        case TYPEX_FN: n = n->fn.result; break; /* M5: the result is the chain */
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
            t = name_type(s, n, false); /* M5: user types */
            if (!t) bad = true;
            else if (type_is_c_va_list(t) && !(va_ok && len == 1)) { /* M6 */
                report_va_list(s, n);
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
        case TYPEX_FN: /* M5: t is the result */
            t = fn_type_of(s, n, t);
            if (!t) bad = true;
            break;
        case TYPEX_ARRAY:
        case TYPEX_SLICE: {
            const char *what = n->kind == TYPEX_ARRAY ? "an array element" : "a slice element";
            uint64_t count = 0;
            if (!elem_ok(s, t, chain[i + 1], what, false)) { /* M5: opaque / failed records too */
                bad = true;
                break;
            }
            if (n->kind == TYPEX_SLICE) {
                t = type_slice(s->c, t);
                break;
            }
            if (!array_count_cached(s, n, &count)) {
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
    if (type_is_opaque(type_unqual(t))) { /* M5 */
        sema_report_opaque(s, te->span, t, what);
        return s->t_poison;
    }
    if (type_is_record(type_unqual(t)) && !type_record_complete(type_unqual(t))) return s->t_poison; /* reported */
    return t;
}

const Type *sema_value_type(Sema *s, TypeExpr *te, const char *what) { return value_type(s, te, what, false); }
const Type *sema_object_type(Sema *s, TypeExpr *te, const char *what) { return value_type(s, te, what, true); }

/* ---- M5: shapes -------------------------------------------------------------------------
 *
 * A record is laid out in BY-VALUE dependency order (resolve.c), before the
 * types its pointers, slices and fn fields name are necessarily resolved:
 * `Node` with `next: Link` (`Link: *Node`) or `kids: *Kids` (`Kids: [4]Node`)
 * needs only the SIZE and ALIGNMENT of those fields. The shape of a type
 * expression is its type with every pointer / slice / fn subtree replaced by
 * a stand-in of the same layout (*void, []u8, fn() void: 8/8, 16/8, 8/8 on
 * LP64); arrays, qualifiers (ignored here, reported by the full resolution)
 * and names in by-value position are resolved for real. sema_finish_record
 * replaces each field's shape by its full type once everything it names
 * is resolved (lowering only ever sees full types). */

/* The shape of a TYPEX_NAME: builtin, record (must be complete unless
 * opaque), enum, or a typedef's shape (TC, resolve.c). */
static const Type *name_shape(Sema *s, TypeExpr *n, bool silent) {
    const Type *t = n->name.name && !n->qualifier.name ? type_lookup(s->tt, n->name.name) : NULL;
    const Decl *d;
    Symbol *sym;
    if (type_is_c_va_list(t)) { /* M6: never a field */
        if (!silent) report_va_list(s, n);
        return NULL;
    }
    if (t || !n->name.name) return t;
    if (n->qualifier.name) { /* M6: `q.T` (pass 1q) */
        sym = sema_type_name_sym(s, s->m, n);
        if (!sym) return NULL;
    } else {
        sym = sema_lookup_type(s, n->name.name);
    }
    if (!sym) {
        if (!silent) report_unknown_type(s, n);
        return NULL;
    }
    n->sym = sym;
    d = sema_type_decl(s, sym);
    t = d && d->kind == DECL_TYPEDEF ? (s->tshape ? s->tshape[sym->index] : NULL) : sym->type;
    if (!t || type_is_poison(t)) return NULL;
    if (type_is_record(t) && !type_is_opaque(t) && !type_record_complete(t)) return NULL; /* in error */
    return t;
}

const Type *sema_shape(Sema *s, TypeExpr *te, bool silent) {
    TypeExpr **chain = NULL;
    TypeExpr *n;
    const Type *t = NULL;
    size_t i, len;
    if (!te) return NULL;
    for (n = te; n;) {
        vec_push(&s->c->arena, chain, n);
        if (n->kind == TYPEX_ARRAY) n = n->array.elem;
        else if (n->kind == TYPEX_QUAL) n = n->qual.base;
        else break;
    }
    len = vec_len(chain);
    n = chain[len - 1];
    /* the stand-ins, built on first use (no new types for programs without
     * records) */
    if (!s->t_voidptr) s->t_voidptr = type_ptr(s->c, s->t_void);
    if (!s->t_u8slice) s->t_u8slice = type_slice(s->c, s->t_u8);
    if (!s->t_fnstub) s->t_fnstub = type_fn(s->c, NULL, 0, s->t_void);
    switch (n->kind) {
    case TYPEX_PTR: t = s->t_voidptr; break;
    case TYPEX_SLICE: t = s->t_u8slice; break;
    case TYPEX_FN: t = s->t_fnstub; break;
    case TYPEX_NAME: t = name_shape(s, n, silent); break;
    default: t = NULL; break;
    }
    if (!t) return NULL;
    for (i = len - 1; i-- > 0;) {
        TypeExpr *a = chain[i];
        uint64_t count = 0;
        const Type *arr;
        if (a->kind != TYPEX_ARRAY) continue; /* qualifiers: the full resolution reports them */
        if (!elem_ok(s, t, chain[i + 1], "an array element", silent)) return NULL;
        if (!array_count_cached(s, a, &count)) return NULL;
        arr = type_array(s->c, t, count);
        if (!arr) {
            if (!silent) {
                Diagnostic *dg = diag_report(E(s), DIAG_E0330, a->span,
                                             "array type too large: %llu elements of `%s` (%llu bytes each)",
                                             (unsigned long long)count, type_name(t), (unsigned long long)t->size);
                diag_primary_label(E(s), dg, "more than %llu bytes", (unsigned long long)TYPE_MAX_OBJECT_SIZE);
            }
            return NULL;
        }
        t = arr;
    }
    return t;
}

/* ---- M5: @align(n) ---------------------------------------------------------------------- */

bool sema_fold_align(Sema *s, LayoutAttrs *attrs, uint32_t natural, const char *what) {
    const Type *t;
    Exact v;
    Diagnostic *dg;
    attrs->align_value = 0;
    if (!attrs->align) return true;
    t = sema_const_expr(s, &attrs->align, NULL);
    if (type_is_poison(t)) return false;
    if (!type_is_integer(t) || !attrs->align->cv.known) {
        dg = diag_report(E(s), DIAG_E0342, attrs->align->span, "`@align` needs an integer, not %s", sema_tdesc(s, t));
        diag_primary_label(E(s), dg, "this is %s", sema_tdesc(s, t));
        return false;
    }
    v = exact_of_bits(t, attrs->align->cv.bits);
    if (v.neg || v.mag == 0 || v.mag > TYPE_MAX_ALIGN || (v.mag & (v.mag - 1u)) != 0) {
        dg = diag_report(E(s), DIAG_E0342, attrs->align->span, "invalid alignment %s: `@align(n)` needs a power of two "
                         "from 1 to %u", exact_str(&s->c->arena, v), (unsigned)TYPE_MAX_ALIGN);
        diag_primary_label(E(s), dg, "this is %s", exact_str(&s->c->arena, v));
        diag_help(E(s), dg, "use 1, 2, 4, 8, 16, ... %u", (unsigned)TYPE_MAX_ALIGN);
        return false;
    }
    if (natural && v.mag < natural) {
        dg = diag_report(E(s), DIAG_E0342, attrs->align->span,
                         "`@align(%llu)` is below the natural alignment %u of %s", (unsigned long long)v.mag,
                         (unsigned)natural, what);
        diag_primary_label(E(s), dg, "at least %u here", (unsigned)natural);
        diag_note(E(s), dg, span_none(), "`@align` can only raise an alignment (as C11 `_Alignas`); only the fields of "
                                         "an `@packed` record may be less aligned");
        diag_help(E(s), dg, "drop the attribute, or write `@align(%u)` or more", (unsigned)natural);
        return false;
    }
    attrs->align_value = (uint32_t)v.mag;
    return true;
}

/* ---- M5: records -------------------------------------------------------------------------- */

void sema_poison_record(Sema *s, Decl *d) {
    /* anonymous members nest at most MAX_ANON_DEPTH: an explicit stack anyway */
    RecordDecl **stack = NULL;
    vec_push(&s->c->arena, stack, &d->record);
    while (vec_len(stack)) {
        RecordDecl *r = vec_pop(stack);
        size_t i;
        if (r->type && type_is_record(r->type) && r->type->rec) ((Type *)r->type)->rec->state = REC_ERROR;
        for (i = 0; i < vec_len(r->fields); i++)
            if (r->fields[i].anon) vec_push(&s->c->arena, stack, r->fields[i].anon);
    }
}

/* The shape of a named field's type with the field rules (E0340 qualifier,
 * E0307 void, E0322 opaque). NULL after an error. */
static const Type *field_shape(Sema *s, FieldDecl *fd) {
    const Type *t;
    if (fd->type->kind == TYPEX_QUAL) {
        report_qual(s, fd->type, NULL, "a field");
        return NULL;
    }
    t = sema_shape(s, fd->type, false);
    if (!t) return NULL;
    if (type_is_void(t)) {
        Diagnostic *dg = diag_report(E(s), DIAG_E0307, fd->type->span, "`void` is not a value type: a field cannot be `void`");
        diag_primary_label(E(s), dg, "a field holds a value");
        diag_help(E(s), dg, "for an untyped address use `*void`");
        return NULL;
    }
    if (type_is_opaque(t)) {
        sema_report_opaque(s, fd->type->span, t, "a field");
        return NULL;
    }
    return t;
}

/* The Fields of one record body (anonymous members recursively: their depth
 * is bounded by MAX_ANON_DEPTH). false when a field failed (reported) or a
 * body is empty (E0321). */
static bool build_fields(Sema *s, RecordDecl *rd, Type *rt, bool packed) {
    size_t i, n = vec_len(rd->fields);
    Field *fs = n ? ARENA_NEW_ARRAY(&s->c->arena, Field, n) : NULL;
    bool ok = true;
    for (i = 0; i < n; i++) {
        FieldDecl *fd = &rd->fields[i];
        memset(&fs[i], 0, sizeof fs[i]);
        fs[i].name = fd->name.name;
        fs[i].span = fd->name.name ? fd->name.span : (fd->anon ? fd->anon->open_span : fd->span);
        if (fd->anon) {
            Type *at = type_record_new(s->c, fd->anon->is_union ? TY_UNION : TY_STRUCT, NULL, false, rt,
                                       fd->anon->open_span);
            at->rec->decl = fd->anon;
            fd->anon->type = at;
            if (!build_fields(s, fd->anon, at, false)) ok = false;
            fs[i].type = at;
        } else {
            const Type *ft = fd->type ? field_shape(s, fd) : NULL;
            if (!ft) ok = false;
            fs[i].type = ft ? ft : s->t_poison;
        }
        if (fd->attrs.align) {
            const Type *ft = fs[i].type;
            uint32_t natural = packed || type_is_poison(ft) ? 0u : (ft->align ? ft->align : 1u);
            /* an invalid @align is reported and ignored: the record is still
             * laid out (one cause, one error) */
            (void)sema_fold_align(s, &fd->attrs, natural,
                                  arena_printf(&s->c->arena, "`%s`", type_is_poison(ft) ? "?" : type_name(ft)));
            fs[i].align_attr = fd->attrs.align_value;
        }
    }
    for (i = 0; i < n; i++) rd->fields[i].field = &fs[i];
    type_record_set_fields(rt, fs, (uint32_t)n, packed, 0);
    if (n == 0) {
        Diagnostic *dg;
        if (rd->name.name)
            dg = diag_report(E(s), DIAG_E0321, rd->name.span, "%s `%s` has no members",
                             rd->is_union ? "union" : "record", rd->name.name);
        else
            dg = diag_report(E(s), DIAG_E0321, rd->open_span, "this anonymous %s has no members",
                             rd->is_union ? "union" : "struct");
        diag_primary_label(E(s), dg, "a record needs at least one member");
        diag_note(E(s), dg, span_none(), "an empty struct or union is not valid C");
        diag_help(E(s), dg, "add a member line: `HEY CHRISTMAS TREE x: i32`");
        ok = false;
    }
    return ok;
}

/* E0215 for EVERY field name declared twice in the record (anonymous
 * members' fields flattened, as C11 names them), from the names alone, so
 * an error in a field's type hides none of them. Source order; explicit
 * stack (anonymous members nest at most MAX_ANON_DEPTH). true: none. */
static bool check_dup_fields(Sema *s, RecordDecl *top) {
    typedef struct DupFrame {
        RecordDecl *r;
        size_t next;
    } DupFrame;
    typedef struct DupFirst {
        const FieldDecl *fd;
        size_t depth; /* anonymous members around it */
    } DupFirst;
    DupFrame *stack = NULL;
    Map first; /* StrId -> DupFirst* */
    bool ok = true;
    map_init(&first, &s->c->arena);
    {
        DupFrame f0;
        f0.r = top;
        f0.next = 0;
        vec_push(&s->c->arena, stack, f0);
    }
    while (vec_len(stack)) {
        DupFrame *fr = &stack[vec_len(stack) - 1];
        FieldDecl *fd;
        const DupFirst *prev;
        if (fr->next >= vec_len(fr->r->fields)) {
            (void)vec_pop(stack);
            continue;
        }
        fd = &fr->r->fields[fr->next++];
        if (fd->anon) {
            DupFrame f;
            f.r = fd->anon;
            f.next = 0;
            vec_push(&s->c->arena, stack, f);
            continue;
        }
        if (!fd->name.name) continue;
        prev = (const DupFirst *)map_get(&first, fd->name.name);
        if (!prev) {
            DupFirst *df = ARENA_NEW(&s->c->arena, DupFirst);
            df->fd = fd;
            df->depth = vec_len(stack) - 1;
            map_put(&first, fd->name.name, df);
            continue;
        }
        {
            Diagnostic *dg = diag_report(E(s), DIAG_E0215, fd->name.span, "duplicate field `%s` in `%s`",
                                         fd->name.name, top->name.name ? top->name.name : "?");
            diag_primary_label(E(s), dg, "second field named `%s`", fd->name.name);
            diag_note(E(s), dg, prev->fd->name.span, "`%s` first declared here", fd->name.name);
            if (vec_len(stack) > 1 || prev->depth > 0)
                diag_note(E(s), dg, span_none(), "the fields of anonymous members are named directly, so they share "
                                                 "one namespace with the record's own fields");
            diag_help(E(s), dg, "rename one of them");
            ok = false;
        }
    }
    return ok;
}

void sema_layout_record(Sema *s, Decl *d) {
    RecordDecl *r = &d->record;
    Type *t = (Type *)r->type;
    const Field *f1 = NULL, *f2 = NULL;
    bool ok, names_ok;
    LayoutResult lr;
    uint32_t natural = 1, i;
    Diagnostic *dg;
    if (!t || !t->rec || r->opaque || t->rec->state != REC_DECLARED) return;
    names_ok = check_dup_fields(s, r);
    ok = build_fields(s, r, t, r->attrs.packed) && names_ok;
    (void)sema_fold_align(s, &r->attrs, 0, "the record"); /* invalid: reported and ignored */
    t->rec->align_attr = r->attrs.align_value;
    if (!ok) {
        sema_poison_record(s, d);
        return;
    }
    lr = type_record_layout(s->c, t, &f1, &f2);
    switch (lr) {
    case LAYOUT_OK:
        break;
    case LAYOUT_DUP_FIELD:
        dg = diag_report(E(s), DIAG_E0215, f2 ? f2->span : r->name.span, "duplicate field `%s` in `%s`",
                         f2 && f2->name ? f2->name : "?", type_name(t));
        diag_primary_label(E(s), dg, "second field named `%s`", f2 && f2->name ? f2->name : "?");
        if (f1) diag_note(E(s), dg, f1->span, "`%s` first declared here", f1->name ? f1->name : "?");
        if (f1 && f2 && (type_unqual(f1->record)->rec->name == NULL || type_unqual(f2->record)->rec->name == NULL))
            diag_note(E(s), dg, span_none(), "the fields of anonymous members are named directly, so they share one "
                                             "namespace with the record's own fields");
        diag_help(E(s), dg, "rename one of them");
        sema_poison_record(s, d);
        return;
    case LAYOUT_TOO_LARGE:
        dg = diag_report(E(s), DIAG_E0330, r->name.span, "record `%s` is too large", type_name(t));
        diag_primary_label(E(s), dg, "more than %llu bytes", (unsigned long long)TYPE_MAX_OBJECT_SIZE);
        diag_help(E(s), dg, "keep large arrays on the heap (a slice field) instead of inside the record");
        sema_poison_record(s, d);
        return;
    case LAYOUT_EMPTY:
    case LAYOUT_INCOMPLETE:
    default:
        sema_poison_record(s, d); /* reported (E0321) or caused by another error */
        return;
    }
    /* @align on a record: at least the alignment it has without it */
    for (i = 0; i < t->rec->nfields; i++)
        if (t->rec->fields[i].align > natural) natural = t->rec->fields[i].align;
    if (r->attrs.align_value && r->attrs.align_value < natural && !r->attrs.packed) {
        dg = diag_report(E(s), DIAG_E0342, r->attrs.align->span,
                         "`@align(%u)` is below the natural alignment %u of `%s`", (unsigned)r->attrs.align_value,
                         (unsigned)natural, type_name(t));
        diag_primary_label(E(s), dg, "at least %u here", (unsigned)natural);
        diag_note(E(s), dg, span_none(), "`@align` can only raise an alignment (as C11 `_Alignas`); `@packed` lowers it");
        diag_help(E(s), dg, "drop the attribute, or write `@align(%u)` or more", (unsigned)natural);
    }
}

/* RF: the full type of every named field (shapes replaced). */
void sema_finish_record(Sema *s, Decl *d) {
    RecordDecl **stack = NULL;
    if (d->record.opaque) return;
    vec_push(&s->c->arena, stack, &d->record);
    while (vec_len(stack)) {
        RecordDecl *r = vec_pop(stack);
        size_t i;
        for (i = 0; i < vec_len(r->fields); i++) {
            FieldDecl *fd = &r->fields[i];
            Field *f = (Field *)fd->field;
            const Type *full;
            if (fd->anon) {
                vec_push(&s->c->arena, stack, fd->anon);
                continue;
            }
            if (!f || !fd->type || type_is_poison(f->type)) continue;
            full = sema_type_expr_in(s, fd->type, "a field");
            f->type = full ? full : s->t_poison;
        }
    }
}

/* ---- M5: typedefs --------------------------------------------------------------------------- */

void sema_resolve_typedef(Sema *s, Decl *d) {
    TypedefDecl *td = &d->typedef_;
    const Type *t = td->target ? sema_type_expr_in(s, td->target, "a typedef") : NULL;
    td->type = t;
    if (td->sym) td->sym->type = t ? t : s->t_poison;
}

void sema_shape_typedef(Sema *s, Decl *d, uint32_t index) {
    if (!s->tshape || !d->typedef_.target) return;
    s->tshape[index] = sema_shape(s, d->typedef_.target, true);
}

/* ---- M5: enums ------------------------------------------------------------------------------- */

void sema_fold_enum(Sema *s, Decl *d) {
    EnumDecl *ed = &d->enum_;
    Type *t = (Type *)ed->type;
    const Type *base;
    size_t i, n = vec_len(ed->members);
    EnumMemberInfo *ms;
    Scope *saved = s->scope, *body;
    const Type *saved_enum = s->cur_enum;
    const EnumMemberInfo *saved_partial = s->enum_partial;
    uint32_t saved_np = s->enum_npartial;
    uint64_t prev = 0;
    bool prev_ok = false;
    if (!t || !type_is_enum(t) || t->enm->complete) return;
    base = t->elem;
    ms = n ? ARENA_NEW_ARRAY(&s->c->arena, EnumMemberInfo, n) : NULL;
    /* earlier members are constants of the BASE type in later initialisers */
    body = scope_new(&s->c->arena, SCOPE_BLOCK, s->module_scope, s->next_scope_id++);
    s->scope = body;
    s->cur_enum = t;
    s->enum_partial = ms;
    for (i = 0; i < n; i++) {
        EnumMember *m = &ed->members[i];
        Symbol *first = m->name.name ? scope_lookup_local(body, m->name.name) : NULL;
        uint64_t bits = 0;
        bool ok = true;
        s->enum_npartial = (uint32_t)i;
        if (m->value) {
            Target tg;
            const Type *vt;
            memset(&tg, 0, sizeof tg);
            tg.kind = TGT_INIT;
            tg.type = base;
            tg.span = span_none();
            vt = sema_const_expr(s, &m->value, &tg);
            if (type_is_poison(vt) || !m->value->cv.known) ok = false;
            else bits = m->value->cv.bits;
        } else if (i == 0) {
            bits = 0;
        } else if (!prev_ok) {
            ok = false; /* the previous value failed: one error */
        } else if (prev == type_max_bits(base)) {
            Diagnostic *dg = diag_report(E(s), DIAG_E0310, m->name.span,
                                         "enum member `%s` would be %s + 1, which does not fit in `%s`",
                                         m->name.name ? m->name.name : "?", bits_str(&s->c->arena, base, prev),
                                         type_name(base));
            diag_primary_label(E(s), dg, "a member without a value is the previous one + 1");
            diag_note(E(s), dg, ed->members[i - 1].name.span, "the previous member is %s, the largest `%s`",
                      bits_str(&s->c->arena, base, prev), type_name(base));
            {
                /* the next wider base of the same signedness; none past 64 bits */
                TypeKind k = base->kind;
                TypeKind w = k == TY_I8 ? TY_I16 : k == TY_I16 ? TY_I32 : k == TY_I32 ? TY_I64
                           : k == TY_U8 ? TY_U16 : k == TY_U16 ? TY_U32 : k == TY_U32 ? TY_U64 : k;
                if (w != k)
                    diag_help(E(s), dg, "give it a value with `YOU SET US UP`, or use a wider base type: "
                                        "`CRUSH YOUR ENEMIES %s: %s`",
                              ed->name.name ? ed->name.name : "E", type_name(type_scalar(s->tt, w)));
                else
                    diag_help(E(s), dg, "give it a value with `YOU SET US UP` (no integer type is wider than `%s`)",
                              type_name(base));
            }
            ok = false;
        } else {
            bits = type_wrap_bits(base, prev + 1u);
        }
        ms[i].name = m->name.name;
        ms[i].bits = bits;
        ms[i].span = m->name.span;
        m->bits = bits;
        prev = bits;
        prev_ok = ok;
        if (first) {
            Diagnostic *dg = diag_report(E(s), DIAG_E0216, m->name.span, "duplicate member `%s` in enum `%s`",
                                         m->name.name, ed->name.name ? ed->name.name : "?");
            diag_primary_label(E(s), dg, "second member named `%s`", m->name.name);
            diag_note(E(s), dg, first->decl_span, "`%s` first declared here", m->name.name);
            diag_help(E(s), dg, "rename one of them (two members may have the same value)");
        } else if (m->name.name) {
            Symbol *sym = ARENA_NEW(&s->c->arena, Symbol);
            VarDecl *v = ARENA_NEW(&s->c->arena, VarDecl);
            Expr *val = ast_new_expr(&s->c->arena, EXPR_INT, m->name.span);
            val->type = ok ? base : s->t_poison;
            val->cv.known = ok;
            val->cv.bits = bits;
            v->name = m->name;
            v->init = val;
            v->is_const = true;
            sym->kind = SYM_CONST;
            sym->name = m->name.name;
            sym->decl_span = m->name.span;
            sym->index = UINT32_MAX;
            sym->scope_id = body->id;
            sym->type = ok ? base : s->t_poison;
            sym->var = v;
            scope_insert(body, sym);
        }
    }
    s->scope = saved;
    s->cur_enum = saved_enum;
    s->enum_partial = saved_partial;
    s->enum_npartial = saved_np;
    type_enum_set_members(t, ms, (uint32_t)n);
    if (n == 0) {
        Diagnostic *dg = diag_report(E(s), DIAG_E0321, ed->name.span, "enum `%s` has no members",
                                     ed->name.name ? ed->name.name : "?");
        diag_primary_label(E(s), dg, "an enum needs at least one member");
        diag_help(E(s), dg, "add a member line between the opener and `HEAR THE LAMENTATION OF THEIR WOMEN`");
    }
}

/* ---- constant trees (sema.h S36) ----------------------------------------------------- */

static bool non_const(Sema *s, const Expr *e, const char *why) {
    Diagnostic *dg = diag_report(E(s), DIAG_E0316, e->span, "`%s` is not a compile-time constant", sema_span_text(s, e->span));
    diag_primary_label(E(s), dg, "%s", why);
    diag_help(E(s), dg, "a global's initialiser may use literals, constants, `@PLAIN ZERO`, string literals, brace "
                        "and composite literals of those, function names, and the addresses of globals (`&g`, "
                        "`&g[2]`, `&g.x`)");
    return false;
}

/* The address of `e` is a link-time constant: a global, or an element of a
 * global array at a known index. M7: a STAY HERE static too (only those
 * declared before the initialiser being checked are visible, S68). */
static bool addr_const(Sema *s, const Expr *e) {
    for (;;) {
        if (e->kind == EXPR_NAME) {
            const Symbol *sym = e->sym;
            if (sym && sym->kind == SYM_GLOBAL) return true;
            if (sym && sym->kind == SYM_VAR && sym->is_static) return true;
            return non_const(s, e, sym && (sym->kind == SYM_VAR || sym->kind == SYM_PARAM)
                                       ? "the address of a local changes from call to call"
                                       : "not a global");
        }
        if (e->kind == EXPR_INDEX && type_is_array(e->index.base->type)) {
            if (!e->index.index->cv.known) return non_const(s, e->index.index, "the index is only known at run time");
            e = e->index.base;
            continue;
        }
        if (e->kind == EXPR_MEMBER && e->member.which == MEMBER_FIELD && !e->member.auto_deref) { /* M5 */
            e = e->member.base;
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
        if (type_is_fn(e->type) || type_is_fn(o->type)) /* M5 'F' / 'G' (S54) */
            return non_const(s, e, "C has no constant conversion between a function and an object pointer");
        break;
    }
    case EXPR_NAME:
        if (e->sym && e->sym->kind == SYM_FUNC) return true; /* M5: a function value (S54) */
        if (e->sym && e->sym->kind == SYM_GLOBAL)
            return non_const(s, e, "reading a global is not constant (only its address is)");
        break;
    default:
        break;
    }
    return non_const(s, e, "its value is only known at run time");
}
