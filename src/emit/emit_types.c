/* emit_types.c - C spelling of sema types and the typedef section of the
 * generated translation unit (emit.h "emit_types.c"; M4).
 *
 * One named typedef per hash-consed array and slice type, emitted in
 * ascending Type.id, which is a dependency order (types.h: an element or
 * pointee is always created before its array / slice / pointer):
 *
 *     typedef struct t_A12 { int32_t a[3]; } t_A12;
 *     _Static_assert(sizeof(t_A12) == 12, "[3]i32");
 *     typedef struct t_S13 { int32_t *ptr; size_t len; } t_S13;
 *     _Static_assert(sizeof(t_S13) == 16, "[]i32");
 *
 * str is the runtime's ar_str and []str its ar_str_slice (arnold_rt_api.h),
 * never emitted here. Long pointer chains are cut by named pointer
 * typedefs (t_P<id>, every PTR_TYPEDEF_EVERY levels), emitted in the same
 * order. Every array typedef is followed by a static assertion
 * of the PUMPING IRON layout table (types.h), and so is every type whose
 * size a PUMPING IRON in the program folded (LProgram.sizeof_types), so the
 * C compiler checks the table on every build (decision (j)).
 *
 * Everything here is iterative: a pointer chain or a nest of arrays 10^4
 * deep costs one loop, never one C stack frame per level.
 */
#include "emit/emit.h"

#include <stdlib.h>
#include <string.h>

#include "compiler.h"
#include "sema/types.h"
#include "util/map.h"

/* " const", " volatile" (leading space each) for a TQ_* set. */
static void qual_suffix(StrBuf *sb, unsigned q) {
    if (q & TQ_CONST) strbuf_puts(sb, " const");
    if (q & TQ_VOLATILE) strbuf_puts(sb, " volatile");
}

/* "const ", "volatile " (trailing space each). */
static void qual_prefix(StrBuf *sb, unsigned q) {
    if (q & TQ_CONST) strbuf_puts(sb, "const ");
    if (q & TQ_VOLATILE) strbuf_puts(sb, "volatile ");
}

static bool is_str_slice(const Type *u) { return u->kind == TY_SLICE && u->elem && type_unqual(u->elem)->kind == TY_STR; }

/* The spelling of an unqualified type that is not a pointer. */
static void base_spelling(StrBuf *sb, const Type *u) {
    switch (u->kind) {
    case TY_VOID: strbuf_puts(sb, "void"); return;
    case TY_BOOL: strbuf_puts(sb, "bool"); return;
    case TY_I8: strbuf_puts(sb, "int8_t"); return;
    case TY_I16: strbuf_puts(sb, "int16_t"); return;
    case TY_I32: strbuf_puts(sb, "int32_t"); return;
    case TY_I64: strbuf_puts(sb, "int64_t"); return;
    case TY_ISIZE: strbuf_puts(sb, "ptrdiff_t"); return;
    case TY_U8: strbuf_puts(sb, "uint8_t"); return;
    case TY_U16: strbuf_puts(sb, "uint16_t"); return;
    case TY_U32: strbuf_puts(sb, "uint32_t"); return;
    case TY_U64: strbuf_puts(sb, "uint64_t"); return;
    case TY_USIZE: strbuf_puts(sb, "size_t"); return;
    case TY_F32: strbuf_puts(sb, "float"); return;
    case TY_F64: strbuf_puts(sb, "double"); return;
    case TY_STR: strbuf_puts(sb, "ar_str"); return;
    case TY_SLICE:
        if (is_str_slice(u)) strbuf_puts(sb, "ar_str_slice");
        else strbuf_printf(sb, "t_S%u", (unsigned)u->id);
        return;
    case TY_ARRAY: strbuf_printf(sb, "t_A%u", (unsigned)u->id); return;
    default:
        /* pseudo types never reach emission (sema S26); keep the TU
         * well-formed so the ICE elsewhere is the only symptom */
        strbuf_puts(sb, "int");
        return;
    }
}

/* Pointer chains are cut every PTR_TYPEDEF_EVERY levels by a named typedef
 * (t_P<id>), so no declarator nests deeper than that: clang's recursive
 * declarator parser overflows its stack on a few thousand `*`. A pointer
 * type is named iff its depth - the number of consecutive pointer levels
 * down to its first non-pointer - is a nonzero multiple of it. */
#define PTR_TYPEDEF_EVERY 16u

static size_t ptr_depth(const Type *t) {
    size_t d = 0;
    while (t && type_is_ptr(type_unqual(t))) {
        d++;
        t = type_unqual(t)->elem;
    }
    return d;
}

static bool named_ptr(size_t d) { return d >= PTR_TYPEDEF_EVERY && d % PTR_TYPEDEF_EVERY == 0; }

/* Append the C spelling of t, whose pointer depth is d (see emit.h). With
 * expand, a named pointer type t is spelled out (its typedef's body)
 * instead of by name. */
static void spell_d(StrBuf *sb, Arena *scratch, const Type *t, size_t d, bool expand) {
    const Type *x;
    uint8_t *quals = NULL; /* vec: quals[0] = t's own, ..., quals[n] = the base's */
    size_t n = 0, i;
    if (!t) {
        strbuf_puts(sb, "void");
        return;
    }
    if (d == 0) {
        qual_prefix(sb, type_quals(t));
        base_spelling(sb, type_unqual(t));
        return;
    }
    if (!expand && named_ptr(d)) {
        strbuf_printf(sb, "t_P%u", (unsigned)type_unqual(t)->id);
        qual_suffix(sb, type_quals(t));
        return;
    }
    x = t;
    for (;;) {
        uint8_t q = (uint8_t)type_quals(x);
        vec_push(scratch, quals, q);
        if (!type_is_ptr(type_unqual(x))) break;
        if (n > 0 && named_ptr(d - n)) break; /* a typedef'd level */
        x = type_unqual(x)->elem;
        n++;
    }
    if (type_is_ptr(type_unqual(x))) strbuf_printf(sb, "t_P%u", (unsigned)type_unqual(x)->id);
    else base_spelling(sb, type_unqual(x));
    qual_suffix(sb, quals[n]);
    for (i = n; i > 0; i--) {
        strbuf_puts(sb, " *");
        qual_suffix(sb, quals[i - 1]);
    }
}

static void spell(StrBuf *sb, Arena *scratch, const Type *t) { spell_d(sb, scratch, t, ptr_depth(t), false); }

const char *emit_c_type(Compiler *c, const Type *t) {
    StrBuf sb;
    strbuf_init(&sb, &c->arena);
    spell(&sb, &c->arena, t);
    return strbuf_cstr(&sb);
}

/* ---- the typedef section -------------------------------------------------------- */

typedef struct TCollect {
    Compiler *c;
    Map seen;            /* unqualified structural Type* already walked ->
                            1 + its pointer depth (1 for arrays and slices) */
    const Type **aggs;   /* vec: array, slice and named pointer types to declare */
    const LExpr **stack; /* vec: LExpr work list */
    const Type **run;    /* vec: scratch, a run of new pointer levels */
} TCollect;

/* Give the pointer levels collected in tc->run (outermost first) their
 * depths, the level below the run having depth `below`; queue the named
 * ones. */
static void close_run(TCollect *tc, size_t below) {
    size_t i, n = vec_len(tc->run);
    for (i = 0; i < n; i++) {
        size_t d = below + (n - i);
        map_put(&tc->seen, tc->run[i], (void *)(uintptr_t)(d + 1));
        if (named_ptr(d)) vec_push(&tc->c->arena, tc->aggs, tc->run[i]);
    }
    vec_truncate(tc->run, 0);
}

/* Record t and every type below it (pointees, elements), iteratively. A type
 * already seen has had its whole chain recorded. */
static void add_type(TCollect *tc, const Type *t) {
    for (;;) {
        const Type *u = type_unqual(t);
        void *v;
        if (!u || (u->kind != TY_PTR && u->kind != TY_ARRAY && u->kind != TY_SLICE)) {
            close_run(tc, 0);
            return;
        }
        if (map_get_ex(&tc->seen, u, &v)) {
            close_run(tc, u->kind == TY_PTR ? (size_t)(uintptr_t)v - 1 : 0);
            return;
        }
        if (u->kind == TY_PTR) {
            vec_push(&tc->c->arena, tc->run, u);
        } else {
            close_run(tc, 0);
            map_put(&tc->seen, u, (void *)(uintptr_t)1);
            if (u->kind == TY_ARRAY || !is_str_slice(u)) vec_push(&tc->c->arena, tc->aggs, u);
        }
        t = u->elem;
    }
}

static void push_expr(TCollect *tc, const LExpr *e) {
    if (e) vec_push(&tc->c->arena, tc->stack, e);
}

/* Every sty in the tree e (explicit stack: global initialisers are not
 * depth-limited by lowering). */
static void add_expr(TCollect *tc, const LExpr *root) {
    size_t i;
    push_expr(tc, root);
    while (vec_len(tc->stack)) {
        const LExpr *e = tc->stack[vec_len(tc->stack) - 1];
        vec_truncate(tc->stack, vec_len(tc->stack) - 1);
        add_type(tc, e->sty);
        switch (e->kind) {
        case LE_UNARY: case LE_ARRAY_ELEMS: push_expr(tc, e->un.a); break;
        case LE_BINARY:
            push_expr(tc, e->bin.a);
            push_expr(tc, e->bin.b);
            break;
        case LE_CONV: push_expr(tc, e->conv.a); break;
        case LE_PTR_ADD:
            push_expr(tc, e->ptr_add.p);
            push_expr(tc, e->ptr_add.i);
            break;
        case LE_LOAD: push_expr(tc, e->load.p); break;
        case LE_FIELD: push_expr(tc, e->field.agg); break;
        case LE_MAKE_SLICE:
            push_expr(tc, e->make_slice.ptr);
            push_expr(tc, e->make_slice.len);
            break;
        case LE_ARRAY_LIT:
            for (i = 0; i < vec_len(e->array_lit.elems); i++) push_expr(tc, e->array_lit.elems[i]);
            break;
        case LE_INT: case LE_TEMP: case LE_LOCAL: case LE_FLOAT: case LE_GLOBAL: case LE_ADDR: case LE_ZERO:
        case LE_STRLIT:
            break;
        }
    }
}

static void add_stmt(TCollect *tc, const LStmt *s) {
    size_t i;
    switch (s->kind) {
    case LS_PRINT_INT: add_expr(tc, s->print_int.value); break;
    case LS_RETURN: add_expr(tc, s->ret.value); break;
    case LS_SET_TEMP: add_expr(tc, s->set_temp.value); break;
    case LS_SET_LOCAL: add_expr(tc, s->set_local.value); break;
    case LS_CALL:
        for (i = 0; i < vec_len(s->call.args); i++) add_expr(tc, s->call.args[i]);
        break;
    case LS_BRANCH: add_expr(tc, s->branch.cond); break;
    case LS_PRINT_FLOAT: add_expr(tc, s->print_float.value); break;
    case LS_SET_GLOBAL: add_expr(tc, s->set_global.value); break;
    case LS_SWITCH: add_expr(tc, s->sw.value); break;
    case LS_EXIT: add_expr(tc, s->exit_.code); break;
    case LS_STORE:
        add_expr(tc, s->store.ptr);
        add_expr(tc, s->store.value);
        break;
    case LS_CHECK:
        add_expr(tc, s->check.a);
        add_expr(tc, s->check.b);
        add_expr(tc, s->check.c);
        break;
    case LS_ALLOC:
        add_type(tc, s->alloc.elem);
        add_expr(tc, s->alloc.count);
        break;
    case LS_FREE: add_expr(tc, s->free_.ptr); break;
    case LS_PRINT_PTR: add_expr(tc, s->print_ptr.value); break;
    case LS_PRINT_BYTES: add_expr(tc, s->print_bytes.value); break;
    case LS_PRINT_STR: case LS_PRINT_NEWLINE: case LS_READ_INT: case LS_LABEL: case LS_JUMP: case LS_PANIC:
        break;
    }
}

static int by_id(const void *a, const void *b) {
    const Type *x = *(const Type *const *)a;
    const Type *y = *(const Type *const *)b;
    return x->id < y->id ? -1 : x->id > y->id;
}

/* The message of a static assertion: the type's name, C-escaped. */
static void assert_msg(StrBuf *out, const char *prefix, const Type *t) {
    const char *n = type_name(t);
    strbuf_puts(out, ", \"");
    strbuf_puts(out, prefix);
    strbuf_append_escaped(out, n, strlen(n), ESC_C);
    strbuf_puts(out, "\");\n");
}

void emit_types_section(Compiler *c, const LProgram *p, StrBuf *out) {
    TCollect tc;
    size_t i, j, k;
    memset(&tc, 0, sizeof tc);
    tc.c = c;
    map_init(&tc.seen, &c->arena);
    for (i = 0; i < vec_len(p->globals); i++) {
        add_type(&tc, p->globals[i].sty);
        add_expr(&tc, p->globals[i].init);
    }
    for (i = 0; i < vec_len(p->sizeof_types); i++) add_type(&tc, p->sizeof_types[i]);
    for (i = 0; i < vec_len(p->funcs); i++) {
        const LFunc *f = p->funcs[i];
        add_type(&tc, f->ret_sty);
        for (j = 0; j < vec_len(f->locals); j++) add_type(&tc, f->locals[j].sty);
        for (j = 0; j < vec_len(f->temp_stys); j++) add_type(&tc, f->temp_stys[j]);
        for (k = 0; k < vec_len(f->body); k++) add_stmt(&tc, f->body[k]);
    }
    if (vec_len(tc.aggs) == 0 && vec_len(p->sizeof_types) == 0) return;
    if (vec_len(tc.aggs) > 1) qsort((void *)tc.aggs, vec_len(tc.aggs), sizeof tc.aggs[0], by_id);
    strbuf_puts(out, "/* ---- types ---- */\n\n");
    for (i = 0; i < vec_len(tc.aggs); i++) {
        const Type *u = tc.aggs[i];
        if (u->kind == TY_PTR) {
            /* a cut in a long pointer chain (see PTR_TYPEDEF_EVERY) */
            strbuf_puts(out, "typedef ");
            spell_d(out, &c->arena, u, ptr_depth(u), true);
            strbuf_printf(out, " t_P%u;\n", (unsigned)u->id);
        } else if (u->kind == TY_ARRAY) {
            strbuf_printf(out, "typedef struct t_A%u { ", (unsigned)u->id);
            spell(out, &c->arena, u->elem);
            strbuf_printf(out, " a[%llu]; } t_A%u;\n", (unsigned long long)u->count, (unsigned)u->id);
            strbuf_printf(out, "_Static_assert(sizeof(t_A%u) == %lluu", (unsigned)u->id, (unsigned long long)u->size);
            assert_msg(out, "", u);
        } else {
            strbuf_printf(out, "typedef struct t_S%u { ", (unsigned)u->id);
            spell(out, &c->arena, u->elem);
            strbuf_printf(out, " *ptr; size_t len; } t_S%u;\n", (unsigned)u->id);
            strbuf_printf(out, "_Static_assert(sizeof(t_S%u) == %lluu", (unsigned)u->id, (unsigned long long)u->size);
            assert_msg(out, "", u);
        }
    }
    /* PUMPING IRON(T) was folded to Type.size: the C compiler confirms it */
    for (i = 0; i < vec_len(p->sizeof_types); i++) {
        const Type *t = p->sizeof_types[i]; /* distinct (lowering dedupes them) */
        if (type_unqual(t)->kind == TY_ARRAY || (type_unqual(t)->kind == TY_SLICE && !is_str_slice(t)))
            continue; /* already asserted above */
        strbuf_puts(out, "_Static_assert(sizeof(");
        spell(out, &c->arena, t);
        strbuf_printf(out, ") == %lluu", (unsigned long long)t->size);
        assert_msg(out, "PUMPING IRON ", t);
    }
    strbuf_push(out, '\n');
}
