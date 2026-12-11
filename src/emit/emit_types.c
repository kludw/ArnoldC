/* emit_types.c - C spelling of sema types and the typedef section of the
 * generated translation unit (emit.h "emit_types.c"; M4, M5).
 *
 * M4: one named typedef per hash-consed array and slice type, emitted in
 * ascending Type.id, which is a dependency order among them (types.h: an
 * element or pointee is always created before its array / slice /
 * pointer):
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
 * M5 (emit.h "M5"): as soon as the program uses a record, an enum or a fn
 * type, the section is written in four phases instead, because records are
 * created BEFORE their field types (a record may point to itself) and fn
 * types may name records by value:
 *   1. forward typedefs of every record (opaque ones included: they get
 *      nothing else), array and slice wrapper used;
 *   2. enum typedefs (`typedef uint8_t t___4Mood;`), then the pointer-chain
 *      cuts and fn typedefs (`typedef int32_t (*t_F9)(t___5Point);`) in
 *      ascending Type.id (both are hash-consed after their components);
 *   3. the bodies of records, arrays and slices in by-value dependency
 *      order (iterative depth-first post-order from each node in ascending
 *      Type.id, so the output is deterministic); anonymous members are
 *      written inline as C11 anonymous structs / unions; @packed and
 *      @align go through AR_PACKED / AR_ALIGNED(n) (arnold_rt_api.h);
 *   4. the static assertions: sizeof of every array and slice, sizeof,
 *      _Alignof and the offsetof of every field reachable without a dot of
 *      every complete record, _Alignof of every @align_of / @offset_of type
 *      (LProgram.layout_types) and the M4 PUMPING IRON sizeofs.
 * A program without M5 types gets exactly the M4 section.
 *
 * Everything here is iterative: a pointer chain, a nest of arrays or a
 * chain of records nested by value 10^4 deep costs one loop, never one C
 * stack frame per level. The only recursion is into anonymous members,
 * whose nesting the parser bounds (MAX_ANON_DEPTH).
 */
#include "emit/emit.h"

#include <stdlib.h>
#include <string.h>

#include "compiler.h"
#include "emit/mangle.h"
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

/* M5: the C typedef name of a record or enum (mangle_user_type, e.g.
 * t___5Point; the module path is "" until modules exist, M6). An anonymous
 * member's record has no name and is only ever written inline (emit.h), so
 * it is never spelled here. */
static void user_type_name(StrBuf *sb, const Type *u) {
    StrId name = u->kind == TY_ENUM ? (u->enm ? u->enm->name : NULL) : (u->rec ? u->rec->name : NULL);
    if (!name) {
        strbuf_puts(sb, "int"); /* unreachable: see above */
        return;
    }
    strbuf_puts(sb, mangle_user_type(sb->arena, "", name));
}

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
    /* M5 */
    case TY_STRUCT: case TY_UNION: case TY_ENUM: user_type_name(sb, u); return;
    case TY_FN: strbuf_printf(sb, "t_F%u", (unsigned)u->id); return;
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
                            1 + its pointer depth (1 for arrays, slices and
                            the M5 user and fn types) */
    const Type **aggs;   /* vec: array, slice and named pointer types to declare */
    const Type **users;  /* M5 vec: named records (opaque included), enums and
                            fn types, in discovery order */
    const Type **todo;   /* M5 vec: types whose components are still to walk */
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

static bool is_user_kind(const Type *u) {
    return u && (u->kind == TY_STRUCT || u->kind == TY_UNION || u->kind == TY_ENUM || u->kind == TY_FN);
}

/* Record t and every type below it (pointees, elements), iteratively. A type
 * already seen has had its whole chain recorded. Returns the type the chain
 * ends at when it is an M5 user / fn type not seen before (marked seen
 * now), else NULL. */
static const Type *walk_chain(TCollect *tc, const Type *t) {
    for (;;) {
        const Type *u = type_unqual(t);
        void *v;
        if (!u || (u->kind != TY_PTR && u->kind != TY_ARRAY && u->kind != TY_SLICE)) {
            close_run(tc, 0);
            if (!is_user_kind(u) || map_has(&tc->seen, u)) return NULL;
            map_put(&tc->seen, u, (void *)(uintptr_t)1);
            return u;
        }
        if (map_get_ex(&tc->seen, u, &v)) {
            close_run(tc, u->kind == TY_PTR ? (size_t)(uintptr_t)v - 1 : 0);
            return NULL;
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

/* M5: queue the components of a record (its field types; an anonymous
 * member's record is walked like a field type but never declared on its
 * own), an enum (nothing) or a fn type (parameters and result). */
static void queue_parts(TCollect *tc, const Type *u) {
    Arena *a = &tc->c->arena;
    uint32_t i;
    if (u->kind == TY_FN) {
        vec_push(a, tc->users, u);
        for (i = 0; i < u->nparams; i++) vec_push(a, tc->todo, u->params[i]);
        if (u->elem) vec_push(a, tc->todo, u->elem);
        return;
    }
    if ((u->kind == TY_STRUCT || u->kind == TY_UNION) && u->rec) {
        if (u->rec->name) vec_push(a, tc->users, u);
        for (i = 0; i < u->rec->nfields; i++) vec_push(a, tc->todo, u->rec->fields[i].type);
        return;
    }
    if (u->kind == TY_ENUM) vec_push(a, tc->users, u);
}

static void add_type(TCollect *tc, const Type *t) {
    const Type *u;
    if (!t) return;
    u = walk_chain(tc, t);
    if (!u) return;
    queue_parts(tc, u);
    while (vec_len(tc->todo)) {
        const Type *x = tc->todo[vec_len(tc->todo) - 1];
        vec_truncate(tc->todo, vec_len(tc->todo) - 1);
        u = walk_chain(tc, x);
        if (u) queue_parts(tc, u);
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
        case LE_FIELD_ADDR: push_expr(tc, e->field_addr.p); break; /* M5 */
        case LE_RECORD_LIT:                                        /* M5 */
            for (i = 0; i < vec_len(e->record_lit.inits); i++) push_expr(tc, e->record_lit.inits[i].value);
            break;
        case LE_INT: case LE_TEMP: case LE_LOCAL: case LE_FLOAT: case LE_GLOBAL: case LE_ADDR: case LE_ZERO:
        case LE_STRLIT: case LE_FUNC:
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
        add_expr(tc, s->call.callee_value); /* M5: indirect calls */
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

static void sort_by_id(const Type **v) {
    if (vec_len(v) > 1) qsort((void *)v, vec_len(v), sizeof v[0], by_id);
}

/* Text inside a static assertion's message, C-escaped and cut to
 * ASSERT_TEXT_MAX bytes (plus "..."; never inside a UTF-8 sequence): a
 * user name may be any length, and -Wpedantic rejects string literals
 * beyond 4095 characters (-Woverlength-strings). */
#define ASSERT_TEXT_MAX 200u
static void assert_text(StrBuf *out, const char *s) {
    size_t n = strlen(s);
    bool cut = n > ASSERT_TEXT_MAX;
    if (cut) {
        n = ASSERT_TEXT_MAX;
        while (n > 0 && ((unsigned char)s[n] & 0xC0u) == 0x80u) n--;
    }
    strbuf_append_escaped(out, s, n, ESC_C);
    if (cut) strbuf_puts(out, "...");
}

/* The message of a static assertion: the type's name, C-escaped. */
static void assert_msg(StrBuf *out, const char *prefix, const Type *t) {
    strbuf_puts(out, ", \"");
    strbuf_puts(out, prefix);
    assert_text(out, type_name(t));
    strbuf_puts(out, "\");\n");
}

/* A cut in a long pointer chain (see PTR_TYPEDEF_EVERY). */
static void emit_ptr_cut(Compiler *c, StrBuf *out, const Type *u) {
    strbuf_puts(out, "typedef ");
    spell_d(out, &c->arena, u, ptr_depth(u), true);
    strbuf_printf(out, " t_P%u;\n", (unsigned)u->id);
}

static void emit_array_body(Compiler *c, StrBuf *out, const Type *u) {
    strbuf_printf(out, "typedef struct t_A%u { ", (unsigned)u->id);
    spell(out, &c->arena, u->elem);
    strbuf_printf(out, " a[%llu]; } t_A%u;\n", (unsigned long long)u->count, (unsigned)u->id);
}

static void emit_slice_body(Compiler *c, StrBuf *out, const Type *u) {
    strbuf_printf(out, "typedef struct t_S%u { ", (unsigned)u->id);
    spell(out, &c->arena, u->elem);
    strbuf_printf(out, " *ptr; size_t len; } t_S%u;\n", (unsigned)u->id);
}

static void emit_size_assert(StrBuf *out, const char *cname, const Type *u) {
    strbuf_printf(out, "_Static_assert(sizeof(%s) == %lluu", cname, (unsigned long long)u->size);
    assert_msg(out, "", u);
}

/* The M4 section: arrays, slices and pointer cuts in ascending id. */
static void emit_m4_section(Compiler *c, TCollect *tc, StrBuf *out) {
    size_t i;
    for (i = 0; i < vec_len(tc->aggs); i++) {
        const Type *u = tc->aggs[i];
        if (u->kind == TY_PTR) {
            emit_ptr_cut(c, out, u);
        } else if (u->kind == TY_ARRAY) {
            emit_array_body(c, out, u);
            emit_size_assert(out, arena_printf(&c->arena, "t_A%u", (unsigned)u->id), u);
        } else {
            emit_slice_body(c, out, u);
            emit_size_assert(out, arena_printf(&c->arena, "t_S%u", (unsigned)u->id), u);
        }
    }
}

/* ---- M5: records, enums, fn types ------------------------------------------------ */

/* The record or wrapper a value of type t needs COMPLETE (by value): a named
 * record, an array or a (non-[]str) slice wrapper; NULL for anything else
 * (scalars, pointers, fn types, enums, str, []str). */
static const Type *by_value_dep(const Type *t) {
    const Type *u = type_unqual(t);
    if (!u) return NULL;
    if ((u->kind == TY_STRUCT || u->kind == TY_UNION) && u->rec && u->rec->name) return u;
    if (u->kind == TY_ARRAY) return u;
    if (u->kind == TY_SLICE && !is_str_slice(u)) return u;
    return NULL;
}

/* The by-value dependencies of a body (a record: its fields, anonymous
 * members' fields included - the nesting is bounded by MAX_ANON_DEPTH -;
 * an array: its element; a slice: none). */
static void body_deps(Arena *a, const Type *u, const Type ***deps) {
    uint32_t i;
    if (u->kind == TY_ARRAY) {
        const Type *d = by_value_dep(u->elem);
        if (d) vec_push(a, *deps, d);
        return;
    }
    if ((u->kind != TY_STRUCT && u->kind != TY_UNION) || !u->rec) return;
    for (i = 0; i < u->rec->nfields; i++) {
        const Field *f = &u->rec->fields[i];
        const Type *ft = type_unqual(f->type);
        if (!f->name && type_is_record(ft) && ft->rec && !ft->rec->name) {
            body_deps(a, ft, deps);
        } else {
            const Type *d = by_value_dep(ft);
            if (d) vec_push(a, *deps, d);
        }
    }
}

/* `AR_ALIGNED(n) ` for an attribute alignment n (none for 0). */
static void aligned_attr(StrBuf *out, uint32_t n) {
    if (n) strbuf_printf(out, "AR_ALIGNED(%u) ", (unsigned)n);
}

/* The member lines of a record body (anonymous members inline, bounded). */
static void emit_members(Compiler *c, StrBuf *out, const Type *u, unsigned indent) {
    uint32_t i;
    for (i = 0; i < u->rec->nfields; i++) {
        const Field *f = &u->rec->fields[i];
        const Type *ft = type_unqual(f->type);
        strbuf_repeat(out, ' ', indent);
        aligned_attr(out, f->align_attr);
        if (!f->name && type_is_record(ft) && ft->rec && !ft->rec->name) {
            /* C11 anonymous member: its fields are named directly */
            strbuf_puts(out, ft->kind == TY_UNION ? "union {\n" : "struct {\n");
            emit_members(c, out, ft, indent + 4);
            strbuf_repeat(out, ' ', indent);
            strbuf_puts(out, "};\n");
            continue;
        }
        spell(out, &c->arena, f->type);
        strbuf_printf(out, " %s;\n", mangle_field(&c->arena, f->name ? f->name : ""));
    }
}

static void emit_record_body(Compiler *c, StrBuf *out, const Type *u) {
    StrBuf name;
    strbuf_init(&name, &c->arena);
    user_type_name(&name, u);
    /* gcc's -Wpacked-not-aligned on the layout @packed asks for
     * (arnold_rt_api.h AR_PACKED_BEGIN) */
    if (u->rec->packed) strbuf_puts(out, "AR_PACKED_BEGIN\n");
    strbuf_puts(out, u->kind == TY_UNION ? "union " : "struct ");
    if (u->rec->packed) strbuf_puts(out, "AR_PACKED ");
    aligned_attr(out, u->rec->align_attr);
    strbuf_printf(out, "%s {\n", strbuf_cstr(&name));
    emit_members(c, out, u, 4);
    strbuf_puts(out, "};\n");
    if (u->rec->packed) strbuf_puts(out, "AR_PACKED_END\n");
}

/* Phase 3: every body after the bodies it contains by value, iteratively
 * (depth-first post-order with an explicit stack; sema guarantees there is
 * no by-value cycle, E0320, and a cycle here would only stop the walk). */
static void emit_bodies(Compiler *c, StrBuf *out, const Type **nodes) {
    typedef struct Frame {
        const Type *t;
        const Type **deps;
        size_t next;
    } Frame;
    Arena *a = &c->arena;
    Map state; /* Type* -> 1 (on the stack) / 2 (emitted) */
    Frame *stack = NULL;
    size_t i;
    map_init(&state, a);
    for (i = 0; i < vec_len(nodes); i++) {
        Frame fr;
        if (map_has(&state, nodes[i])) continue;
        fr.t = nodes[i];
        fr.deps = NULL;
        fr.next = 0;
        body_deps(a, fr.t, &fr.deps);
        map_put(&state, fr.t, (void *)(uintptr_t)1);
        vec_push(a, stack, fr);
        while (vec_len(stack)) {
            Frame *top = &stack[vec_len(stack) - 1];
            if (top->next < vec_len(top->deps)) {
                const Type *d = top->deps[top->next++];
                Frame nf;
                if (map_has(&state, d)) continue;
                nf.t = d;
                nf.deps = NULL;
                nf.next = 0;
                body_deps(a, d, &nf.deps);
                map_put(&state, d, (void *)(uintptr_t)1);
                vec_push(a, stack, nf);
                continue;
            }
            {
                const Type *t = top->t;
                vec_truncate(stack, vec_len(stack) - 1);
                map_put(&state, t, (void *)(uintptr_t)2);
                if (t->kind == TY_ARRAY) emit_array_body(c, out, t);
                else if (t->kind == TY_SLICE) emit_slice_body(c, out, t);
                else emit_record_body(c, out, t);
            }
        }
    }
}

/* Phase 4 for one complete record: sizeof, _Alignof and every offsetof. */
static void emit_record_asserts(Compiler *c, StrBuf *out, const Type *u) {
    StrBuf nb;
    const char *n;
    uint32_t i;
    strbuf_init(&nb, &c->arena);
    user_type_name(&nb, u);
    n = strbuf_cstr(&nb);
    emit_size_assert(out, n, u);
    strbuf_printf(out, "_Static_assert(_Alignof(%s) == %uu", n, (unsigned)u->align);
    assert_msg(out, "", u);
    for (i = 0; i < u->rec->nflat; i++) {
        const FieldHit *h = &u->rec->flat[i];
        const char *fname = h->field->name ? h->field->name : "";
        strbuf_printf(out, "_Static_assert(offsetof(%s, %s) == %lluu, \"", n, mangle_field(&c->arena, fname),
                      (unsigned long long)h->offset);
        assert_text(out, type_name(u));
        strbuf_push(out, '.');
        assert_text(out, fname);
        strbuf_puts(out, "\");\n");
    }
}

static void emit_m5_section(Compiler *c, TCollect *tc, StrBuf *out) {
    Arena *a = &c->arena;
    const Type **fwd = NULL, **phase2 = NULL, **bodies = NULL;
    size_t i;
    /* every structural or user type once, ascending id */
    for (i = 0; i < vec_len(tc->aggs); i++) vec_push(a, fwd, tc->aggs[i]);
    for (i = 0; i < vec_len(tc->users); i++) vec_push(a, fwd, tc->users[i]);
    sort_by_id(fwd);
    /* 1. forward typedefs */
    for (i = 0; i < vec_len(fwd); i++) {
        const Type *u = fwd[i];
        if (u->kind == TY_STRUCT || u->kind == TY_UNION) {
            StrBuf nb;
            const char *kw = u->kind == TY_UNION ? "union" : "struct";
            strbuf_init(&nb, a);
            user_type_name(&nb, u);
            strbuf_printf(out, "typedef %s %s %s;\n", kw, strbuf_cstr(&nb), strbuf_cstr(&nb));
            if (!u->rec->opaque) vec_push(a, bodies, u);
        } else if (u->kind == TY_ARRAY) {
            strbuf_printf(out, "typedef struct t_A%u t_A%u;\n", (unsigned)u->id, (unsigned)u->id);
            vec_push(a, bodies, u);
        } else if (u->kind == TY_SLICE) {
            strbuf_printf(out, "typedef struct t_S%u t_S%u;\n", (unsigned)u->id, (unsigned)u->id);
            vec_push(a, bodies, u);
        } else {
            vec_push(a, phase2, u);
        }
    }
    /* 2. enums, then pointer cuts and fn types in id order */
    for (i = 0; i < vec_len(phase2); i++) {
        const Type *u = phase2[i];
        if (u->kind == TY_ENUM) {
            StrBuf nb;
            strbuf_init(&nb, a);
            user_type_name(&nb, u);
            strbuf_puts(out, "typedef ");
            spell(out, a, u->elem);
            strbuf_printf(out, " %s;\n", strbuf_cstr(&nb));
        }
    }
    for (i = 0; i < vec_len(phase2); i++) {
        const Type *u = phase2[i];
        if (u->kind == TY_PTR) {
            emit_ptr_cut(c, out, u);
        } else if (u->kind == TY_FN) {
            uint32_t k;
            strbuf_puts(out, "typedef ");
            spell(out, a, u->elem);
            strbuf_printf(out, " (*t_F%u)(", (unsigned)u->id);
            if (u->nparams == 0) strbuf_puts(out, "void");
            for (k = 0; k < u->nparams; k++) {
                if (k) strbuf_puts(out, ", ");
                spell(out, a, u->params[k]);
            }
            strbuf_puts(out, ");\n");
        }
    }
    /* 3. bodies in by-value dependency order */
    emit_bodies(c, out, bodies);
    /* 4. static assertions */
    for (i = 0; i < vec_len(bodies); i++) {
        const Type *u = bodies[i];
        if (u->kind == TY_ARRAY) emit_size_assert(out, arena_printf(a, "t_A%u", (unsigned)u->id), u);
        else if (u->kind == TY_SLICE) emit_size_assert(out, arena_printf(a, "t_S%u", (unsigned)u->id), u);
        else if (type_record_complete(u)) emit_record_asserts(c, out, u);
    }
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
    for (i = 0; i < vec_len(p->layout_types); i++) add_type(&tc, p->layout_types[i]);
    for (i = 0; i < vec_len(p->funcs); i++) {
        const LFunc *f = p->funcs[i];
        add_type(&tc, f->ret_sty);
        for (j = 0; j < vec_len(f->locals); j++) add_type(&tc, f->locals[j].sty);
        for (j = 0; j < vec_len(f->temp_stys); j++) add_type(&tc, f->temp_stys[j]);
        for (k = 0; k < vec_len(f->body); k++) add_stmt(&tc, f->body[k]);
    }
    if (vec_len(tc.aggs) == 0 && vec_len(tc.users) == 0 && vec_len(p->sizeof_types) == 0 &&
        vec_len(p->layout_types) == 0)
        return;
    sort_by_id(tc.aggs);
    strbuf_puts(out, "/* ---- types ---- */\n\n");
    if (vec_len(tc.users) == 0) emit_m4_section(c, &tc, out);
    else emit_m5_section(c, &tc, out);
    /* PUMPING IRON(T) was folded to Type.size: the C compiler confirms it */
    for (i = 0; i < vec_len(p->sizeof_types); i++) {
        const Type *t = p->sizeof_types[i]; /* distinct (lowering dedupes them) */
        const Type *u = type_unqual(t);
        if (u->kind == TY_ARRAY || (u->kind == TY_SLICE && !is_str_slice(u)) ||
            (type_record_complete(u) && u->rec->name))
            continue; /* already asserted above */
        strbuf_puts(out, "_Static_assert(sizeof(");
        spell(out, &c->arena, t);
        strbuf_printf(out, ") == %lluu", (unsigned long long)t->size);
        assert_msg(out, "PUMPING IRON ", t);
    }
    /* M5: @align_of / @offset_of folded to Type.align / a field offset
     * (records: every offset asserted above) */
    for (i = 0; i < vec_len(p->layout_types); i++) {
        const Type *t = p->layout_types[i];
        if (!t || type_is_record(type_unqual(t))) continue;
        strbuf_puts(out, "_Static_assert(_Alignof(");
        spell(out, &c->arena, t);
        strbuf_printf(out, ") == %uu", (unsigned)t->align);
        assert_msg(out, "@align_of ", t);
    }
    strbuf_push(out, '\n');
}
