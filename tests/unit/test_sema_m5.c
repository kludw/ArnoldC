/* test_sema_m5.c - unit tests for the M5 semantic analysis (src/sema,
 * sema.h "M5"): records, unions, enums, typedefs, opaque records,
 * composite literals, function types and values, layout attributes and
 * constants, driven through the real parser.
 *
 * Every case parses a program (which must parse cleanly), runs sema_check in
 * the default dialect and compares the reported diagnostics as a compact
 * "CODE:line" list (selected cases also check the message, notes and the
 * column). Programs that pass are walked by check_m5() for the M5
 * guarantees to lowering (sema.h S42-S58): member annotations, record
 * literal fields, indirect calls, function values, folded layout
 * constants, record layouts.
 *
 * Covered: E0214 E0215 E0216 E0217 E0218 E0219 E0220 E0302 E0303 E0304
 * E0305 E0306 E0307 E0308 E0310 E0313 E0314 E0316 E0317 E0318 E0320 E0321
 * E0322 E0323 E0324 E0325 E0326 E0327 E0330 E0331 E0332 E0334 E0335 E0336
 * E0337 E0340 E0342 E0343 E0344 E0345 E0346 E0206 E0207 E0208 E0213 E0301
 * E0415 E0417, layouts against the C rules (structs, unions, packed,
 * @align, anonymous members, nested arrays), order independence and the
 * iterative passes (10^4-long typedef, record and member chains).
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "compiler.h"
#include "diag/diag.h"
#include "front/ast.h"
#include "front/parse.h"
#include "sema/conv.h"
#include "sema/scope.h"
#include "sema/sema.h"
#include "sema/types.h"
#include "util/strbuf.h"
#include "util/vec.h"

typedef struct TestState {
    int checks;
    int failures;
} TestState;

#define CHECK(ts, cond)                                                              \
    do {                                                                             \
        (ts)->checks++;                                                              \
        if (!(cond)) {                                                               \
            (ts)->failures++;                                                        \
            fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
        }                                                                            \
    } while (0)

#define CHECK_STR(ts, got, want)                                                                 \
    do {                                                                                         \
        const char *g_ = (got), *w_ = (want);                                                    \
        (ts)->checks++;                                                                          \
        if (!g_ || strcmp(g_, w_) != 0) {                                                        \
            (ts)->failures++;                                                                    \
            fprintf(stderr, "%s:%d: CHECK_STR failed\n--- got ---\n%s\n--- want ---\n%s\n---\n", \
                    __FILE__, __LINE__, g_ ? g_ : "(null)", w_);                                 \
        }                                                                                        \
    } while (0)

/* ---- fixture -------------------------------------------------------------------- */

typedef struct Fixture {
    Compiler c;
    const SourceFile *src;
    AstModule *m;
    bool parsed_ok;
    bool sema_ok;
    size_t nparse;
} Fixture;

static const char *render_all(Fixture *fx) {
    StrBuf sb;
    size_t i;
    strbuf_init(&sb, &fx->c.arena);
    for (i = 0; i < vec_len(fx->c.diag.diags); i++) diag_render_human(&fx->c.diag, fx->c.diag.diags[i], &sb, false);
    return strbuf_cstr(&sb);
}

static void fx_run(TestState *ts, Fixture *fx, const char *text) {
    Options o;
    options_init(&o);
    o.plain = true;
    o.color = COLOR_NEVER;
    o.error_limit = 0;
    o.std = STD_T2;
    compiler_init(&fx->c, &o);
    fx->src = source_add(&fx->c.sources, "m5.arnoldc", text, strlen(text));
    fx->m = parse_module(&fx->c, fx->src);
    fx->nparse = vec_len(fx->c.diag.diags);
    fx->parsed_ok = !diag_has_errors(&fx->c.diag);
    if (!fx->parsed_ok) fprintf(stderr, "unexpected parse error in:\n%s\n%s\n", text, render_all(fx));
    CHECK(ts, fx->parsed_ok);
    fx->sema_ok = sema_check(&fx->c, fx->m);
}

/* "E0201:4 W0205:2": the sema diagnostics, in report order, with lines. */
static const char *codes(Fixture *fx) {
    StrBuf sb;
    size_t i;
    strbuf_init(&sb, &fx->c.arena);
    for (i = fx->nparse; i < vec_len(fx->c.diag.diags); i++) {
        const Diagnostic *d = fx->c.diag.diags[i];
        unsigned line = 0;
        if (d->span.file == fx->src->id) line = source_line_col(fx->src, d->span.lo).line;
        strbuf_printf(&sb, "%s%s:%u", i > fx->nparse ? " " : "", diag_info(d->code)->id, line);
    }
    return strbuf_cstr(&sb);
}

static const Diagnostic *first_diag(Fixture *fx, DiagCode code) {
    size_t i;
    for (i = fx->nparse; i < vec_len(fx->c.diag.diags); i++)
        if (fx->c.diag.diags[i]->code == code) return fx->c.diag.diags[i];
    return NULL;
}

static const char *msg_of(Fixture *fx, DiagCode code) {
    const Diagnostic *d = first_diag(fx, code);
    return d ? d->msg : NULL;
}

/* Does the first diagnostic with `code` carry a note / help starting with `text`? */
static bool has_note(Fixture *fx, DiagCode code, const char *text) {
    const Diagnostic *d = first_diag(fx, code);
    size_t j;
    if (!d) return false;
    for (j = 0; j < vec_len(d->notes); j++)
        if (strncmp(d->notes[j].msg, text, strlen(text)) == 0) return true;
    return false;
}

/* "line:col" of the first diagnostic with `code`. */
static const char *pos_of(Fixture *fx, DiagCode code) {
    const Diagnostic *d = first_diag(fx, code);
    LineCol lc;
    if (!d) return "(none)";
    lc = source_line_col(fx->src, d->span.lo);
    return arena_printf(&fx->c.arena, "%u:%u", lc.line, lc.col);
}

/* ---- M5 guarantees (sema.h S42-S58) ------------------------------------------------ */

typedef struct G5 {
    TestState *ts;
    Fixture *fx;
    bool ok;
} G5;

static void g5_fail(G5 *g, const char *what, const Expr *e) {
    g->ok = false;
    fprintf(stderr, "M5 guarantee violated: %s (expr kind %d)\n", what, e ? (int)e->kind : -1);
}

static bool g5_value_type(const Type *t) {
    if (!t || type_quals(t) != 0 || type_is_poison(t) || type_is_untyped(t)) return false;
    if (type_is_record(t)) return type_record_complete(t) && !type_is_opaque(t);
    return true;
}

static void g5_expr(G5 *g, const Expr *e);
static void g5_type_expr(G5 *g, const TypeExpr *te) {
    size_t i;
    while (te) {
        if (!te->type) g5_fail(g, "S42 TypeExpr.type", NULL);
        switch (te->kind) {
        case TYPEX_NAME: te = NULL; break;
        case TYPEX_PTR: te = te->ptr.pointee; break;
        case TYPEX_ARRAY: g5_expr(g, te->array.size); te = te->array.elem; break;
        case TYPEX_SLICE: te = te->slice.elem; break;
        case TYPEX_QUAL: te = te->qual.base; break;
        case TYPEX_FN:
            for (i = 0; i < vec_len(te->fn.params); i++) g5_type_expr(g, te->fn.params[i]);
            te = te->fn.result;
            break;
        }
    }
}

static void g5_expr(G5 *g, const Expr *e) {
    size_t i;
    if (!e) return;
    if (e->kind == EXPR_CHAIN) {
        g5_expr(g, e->chain.init);
        for (i = 0; i < vec_len(e->chain.steps); i++) g5_expr(g, e->chain.steps[i].operand);
        return;
    }
    if (e->kind == EXPR_STRING && e->type && e->type->kind == TY_UNTYPED_STR) return; /* print argument */
    if (e->kind == EXPR_CALL && type_is_void(e->type)) {
        /* a statement call */
    } else if (!g5_value_type(e->type)) {
        g5_fail(g, "S42 value type", e);
        return;
    }
    switch (e->kind) {
    case EXPR_NAME:
        if (e->sym && e->sym->kind == SYM_FUNC) { /* S47 */
            if (!e->sym->sig || e->type != e->sym->sig->fn_type || e->place != PL_NONE)
                g5_fail(g, "S47 function value", e);
        }
        break;
    case EXPR_MEMBER:
        if (e->member.which == MEMBER_ENUM) { /* S45 */
            if (!e->cv.known || !type_is_enum(e->type) || !e->member.base || e->member.base->kind != EXPR_NAME ||
                !e->member.base->sym || e->member.base->sym->kind != SYM_TYPE || e->member.base->type != e->type ||
                e->member.enum_index >= e->type->enm->nmembers ||
                e->type->enm->members[e->member.enum_index].bits != e->cv.bits)
                g5_fail(g, "S45 enum member", e);
            return; /* the base is never evaluated */
        }
        if (e->member.which == MEMBER_FIELD) { /* S44 */
            const Type *bt = e->member.base->type, *rt = e->member.auto_deref ? type_unqual(bt->elem) : bt;
            const FieldHit *hit = type_record_lookup(rt, e->member.name.name);
            if (!type_record_complete(rt) || !hit || hit->field != e->member.field || hit->offset != e->member.offset ||
                type_unqual(e->member.field->type) != e->type || (e->member.auto_deref && !type_is_ptr(bt)))
                g5_fail(g, "S44 field", e);
            if (e->member.auto_deref && !(e->place & PL_PLACE)) g5_fail(g, "S44 auto-deref place", e);
        }
        g5_expr(g, e->member.base);
        break;
    case EXPR_BRACE:
        if (e->brace.type) g5_type_expr(g, e->brace.type);
        if (type_is_record(e->type)) { /* S46 */
            if (vec_len(e->brace.fields) != vec_len(e->brace.elems)) g5_fail(g, "S46 fields parallel", e);
            for (i = 0; i < vec_len(e->brace.elems) && i < vec_len(e->brace.fields); i++)
                if (!e->brace.fields[i] || e->brace.elems[i]->type != type_unqual(e->brace.fields[i]->type))
                    g5_fail(g, "S46 element type", e->brace.elems[i]);
            if (type_is_union(e->type) && vec_len(e->brace.elems) > 1) g5_fail(g, "S46 union one element", e);
        }
        for (i = 0; i < vec_len(e->brace.elems); i++) g5_expr(g, e->brace.elems[i]);
        break;
    case EXPR_CALL: /* S48 */
        if (e->call.indirect) {
            const Type *F = e->call.callee->type;
            if (!type_is_fn(F) || vec_len(e->call.args) != F->nparams || e->type != F->elem)
                g5_fail(g, "S48 indirect call", e);
            for (i = 0; i < vec_len(e->call.args) && type_is_fn(F) && i < F->nparams; i++)
                if (e->call.args[i]->type != F->params[i]) g5_fail(g, "S48 argument type", e->call.args[i]);
            if (e->call.callee->kind == EXPR_NAME && e->call.callee->sym && e->call.callee->sym->kind == SYM_FUNC)
                g5_fail(g, "S48 direct call made indirect", e);
            g5_expr(g, e->call.callee);
        } else if (!e->call.callee->sym || e->call.callee->sym->kind != SYM_FUNC) {
            g5_fail(g, "S48 direct callee", e);
        }
        for (i = 0; i < vec_len(e->call.args); i++) g5_expr(g, e->call.args[i]);
        break;
    case EXPR_INTRINSIC:
        if ((e->intrinsic.which == INTR_ALIGN_OF || e->intrinsic.which == INTR_OFFSET_OF) &&
            (!e->cv.known || e->type->kind != TY_USIZE))
            g5_fail(g, "S52 layout constant", e);
        break;
    case EXPR_SIZEOF:
        if (!e->cv.known) g5_fail(g, "S31 sizeof", e);
        break;
    case EXPR_UNARY:
        if (e->unary.op == UN_ADDR && (e->unary.operand->place & PL_UNALIGNED)) g5_fail(g, "S53 & unaligned", e);
        g5_expr(g, e->unary.operand);
        break;
    case EXPR_BINARY:
        g5_expr(g, e->binary.lhs);
        g5_expr(g, e->binary.rhs);
        if ((type_is_enum(e->binary.lhs->type) || type_is_fn(e->binary.lhs->type)) &&
            e->binary.lhs->type != e->binary.rhs->type)
            g5_fail(g, "S50 operand types", e);
        break;
    case EXPR_TERNARY:
        g5_expr(g, e->ternary.cond);
        g5_expr(g, e->ternary.then_);
        g5_expr(g, e->ternary.else_);
        break;
    case EXPR_CAST:
        g5_type_expr(g, e->cast.to);
        g5_expr(g, e->cast.operand);
        break;
    case EXPR_CONV:
        if (e->conv.operand && (type_is_record(e->conv.operand->type) || type_is_enum(e->conv.operand->type) ||
                                type_is_record(e->type) || type_is_enum(e->type)))
            g5_fail(g, "S49 no record / enum EXPR_CONV", e);
        if (e->conv.operand && type_is_fn(e->conv.operand->type) && !type_is_bool(e->type))
            g5_fail(g, "S49 fn conversion only to bool", e);
        if (e->conv.operand && (e->conv.operand->place & PL_UNALIGNED) && type_is_slice(e->type))
            g5_fail(g, "S53 'A' of unaligned", e);
        g5_expr(g, e->conv.operand);
        break;
    case EXPR_INDEX:
        g5_expr(g, e->index.base);
        g5_expr(g, e->index.index);
        break;
    case EXPR_SLICE:
        if (e->slice.base->place & PL_UNALIGNED) g5_fail(g, "S53 slice of unaligned", e);
        g5_expr(g, e->slice.base);
        g5_expr(g, e->slice.lo);
        g5_expr(g, e->slice.hi);
        break;
    case EXPR_ALLOC:
        g5_type_expr(g, e->alloc.type);
        g5_expr(g, e->alloc.count);
        break;
    default:
        break;
    }
}

static void g5_block(G5 *g, const Block *b);
static void g5_stmt(G5 *g, const Stmt *st) {
    size_t i, j;
    switch (st->kind) {
    case STMT_DECL:
        if (st->decl.type) g5_type_expr(g, st->decl.type);
        if (st->decl.sym && (type_is_opaque(type_unqual(st->decl.sym->type)) ||
                             (type_is_record(type_unqual(st->decl.sym->type)) &&
                              !type_record_complete(type_unqual(st->decl.sym->type)))))
            g5_fail(g, "S55 object type", NULL);
        if (st->decl.attrs.align && st->decl.attrs.align_value < type_unqual(st->decl.sym->type)->align)
            g5_fail(g, "S55 align", NULL);
        g5_expr(g, st->decl.init);
        break;
    case STMT_ASSIGN:
        g5_expr(g, st->assign.target);
        g5_expr(g, st->assign.value);
        break;
    case STMT_PRINT:
        for (i = 0; i < vec_len(st->print.args); i++) {
            const Type *t = st->print.args[i]->type;
            if (type_is_record(t) || type_is_fn(t)) g5_fail(g, "S56 print", st->print.args[i]);
            g5_expr(g, st->print.args[i]);
        }
        break;
    case STMT_IF:
        g5_expr(g, st->if_.cond);
        g5_block(g, &st->if_.then_block);
        g5_block(g, &st->if_.else_block);
        break;
    case STMT_WHILE:
        g5_expr(g, st->while_.cond);
        if (st->while_.step) g5_stmt(g, st->while_.step);
        g5_block(g, &st->while_.body);
        break;
    case STMT_CALL:
        g5_expr(g, st->call.call);
        if (st->call.target) g5_expr(g, st->call.target);
        break;
    case STMT_RETURN:
        g5_expr(g, st->ret.value);
        break;
    case STMT_FOR:
        g5_expr(g, st->for_.from);
        g5_expr(g, st->for_.until);
        g5_expr(g, st->for_.by);
        g5_block(g, &st->for_.body);
        break;
    case STMT_DO_WHILE:
        g5_block(g, &st->do_.body);
        g5_expr(g, st->do_.cond);
        break;
    case STMT_SWITCH:
        g5_expr(g, st->switch_.value);
        for (i = 0; i < vec_len(st->switch_.cases); i++) {
            const SwitchCase *c = &st->switch_.cases[i];
            for (j = 0; j < vec_len(c->values); j++) {
                if (!c->values[j]->cv.known || c->values[j]->type != st->switch_.value->type)
                    g5_fail(g, "S51 case value", c->values[j]);
                g5_expr(g, c->values[j]);
            }
            g5_block(g, &c->body);
        }
        break;
    case STMT_EXIT:
        g5_expr(g, st->exit_.code);
        break;
    case STMT_FREE:
        g5_expr(g, st->free_.target);
        break;
    default:
        break;
    }
}

static void g5_block(G5 *g, const Block *b) {
    size_t i;
    for (i = 0; i < vec_len(b->stmts); i++) g5_stmt(g, b->stmts[i]);
}

/* S42 / S43: every record of the module is complete (or opaque) and its
 * fields are complete unqualified value types; every typedef / enum has its
 * type. */
static void g5_types(G5 *g) {
    const AstModule *m = g->fx->m;
    size_t i, k;
    for (i = 0; i < vec_len(m->types); i++) {
        const Decl *d = m->types[i];
        if (d->kind == DECL_RECORD) {
            const RecordDecl **stack = NULL;
            if (!d->record.sym || !d->record.type) g5_fail(g, "S42 record sym / type", NULL);
            if (d->record.opaque) continue;
            vec_push(&g->fx->c.arena, stack, &d->record);
            while (vec_len(stack)) {
                const RecordDecl *r = vec_pop(stack);
                if (!type_record_complete(r->type)) g5_fail(g, "S43 complete", NULL);
                for (k = 0; k < vec_len(r->fields); k++) {
                    const FieldDecl *fd = &r->fields[k];
                    if (!fd->field) g5_fail(g, "S42 FieldDecl.field", NULL);
                    else if (!g5_value_type(fd->field->type) || type_is_void(fd->field->type))
                        g5_fail(g, "S43 field type", NULL);
                    if (fd->anon) vec_push(&g->fx->c.arena, stack, fd->anon);
                    else {
                        g5_type_expr(g, fd->type);
                        if (fd->type && fd->field && fd->type->type != fd->field->type)
                            g5_fail(g, "S42 field TypeExpr is the full type", NULL);
                    }
                }
            }
        } else if (d->kind == DECL_ENUM) {
            if (!d->enum_.sym || !type_is_enum(d->enum_.type) || !d->enum_.type->enm->complete)
                g5_fail(g, "S42 enum", NULL);
        } else if (!d->typedef_.sym || !d->typedef_.type || d->typedef_.sym->type != d->typedef_.type) {
            g5_fail(g, "S42 typedef", NULL);
        }
    }
}

static void check_m5(TestState *ts, Fixture *fx) {
    G5 g;
    size_t i, j;
    g.ts = ts;
    g.fx = fx;
    g.ok = true;
    g5_types(&g);
    for (i = 0; i < vec_len(fx->m->globals); i++) {
        const VarDecl *v = &fx->m->globals[i]->var;
        if (v->type) g5_type_expr(&g, v->type);
        g5_expr(&g, v->init);
    }
    for (i = 0; i < vec_len(fx->m->decls); i++) {
        const FuncDecl *f = &fx->m->decls[i]->func;
        if (fx->m->decls[i]->kind == DECL_FUNC && (!f->sig || !type_is_fn(f->sig->fn_type)))
            g5_fail(&g, "fn_type of every function", NULL);
        for (j = 0; j < vec_len(f->params); j++)
            if (f->params[j].type) g5_type_expr(&g, f->params[j].type);
        g5_block(&g, &f->body);
    }
    CHECK(ts, g.ok);
}

/* ---- drivers -------------------------------------------------------------------------- */

static void expect(TestState *ts, const char *text, const char *want) {
    Fixture fx;
    const char *got;
    fx_run(ts, &fx, text);
    got = codes(&fx);
    if (strcmp(got, want) != 0) fprintf(stderr, "diagnostics differ for:\n%s--- got: %s\n--- want: %s\n%s\n", text, got, want, render_all(&fx));
    CHECK_STR(ts, got, want);
    if (fx.parsed_ok) CHECK(ts, fx.sema_ok == !diag_has_errors(&fx.c.diag));
    if (fx.parsed_ok && fx.sema_ok) check_m5(ts, &fx);
    compiler_free(&fx.c);
}

#define MAIN(body) "IT'S SHOWTIME\n" body "YOU HAVE BEEN TERMINATED\n"

/* Shared declarations (lines 1-21). */
#define DECLS                                                                 \
    "I'M A CYBERNETIC ORGANISM Point\n"           /* 1 */                    \
    "    HEY CHRISTMAS TREE x: i32\n"              /* 2 */                    \
    "    HEY CHRISTMAS TREE y: i32\n"              /* 3 */                    \
    "LIVING TISSUE OVER A METAL ENDOSKELETON\n"   /* 4 */                    \
    "WE'RE TWINS Bits\n"                          /* 5 */                    \
    "    HEY CHRISTMAS TREE f: f32\n"              /* 6 */                    \
    "    HEY CHRISTMAS TREE u: u32\n"              /* 7 */                    \
    "WE'RE BASICALLY THE SAME\n"                        /* 8 */                    \
    "CRUSH YOUR ENEMIES Mood: u8\n"               /* 9 */                    \
    "    CALM\n"                                  /* 10 */                   \
    "    ANGRY YOU SET US UP 10\n"                /* 11 */                   \
    "HEAR THE LAMENTATION OF THEIR WOMEN\n"       /* 12 */                   \
    "I'M A FRIEND OF SARAH CONNOR I'M A CYBERNETIC ORGANISM Handle\n" /* 13 */ \
    "IF I'M NOT ME THEN WHO THE HELL AM I Op: fn(i32, i32) i32\n" /* 14 */  \
    "LISTEN TO ME VERY CAREFULLY add(a: i32, b: i32) GIVE THESE PEOPLE AIR i32\n" /* 15 */ \
    "    I'LL BE BACK a + b\n"                    /* 16 */                   \
    "HASTA LA VISTA, BABY\n"                      /* 17 */                   \
    "LISTEN TO ME VERY CAREFULLY nop(a: i32)\n"   /* 18 */                   \
    "HASTA LA VISTA, BABY\n"                      /* 19 */                   \
    "I'M A CYBERNETIC ORGANISM Holder\n"          /* 20 */                   \
    "    HEY CHRISTMAS TREE h: *Handle\n"          /* 21 */                   \
    "LIVING TISSUE OVER A METAL ENDOSKELETON\n"   /* 22 */
/* main starts at line 23: its first statement is line 24 */
#define DMAIN(body) DECLS "IT'S SHOWTIME\n" body "YOU HAVE BEEN TERMINATED\n"

/* The record named `name` of a checked module. */
static const Type *rec_named(Fixture *fx, const char *name) {
    size_t i;
    for (i = 0; i < vec_len(fx->m->types); i++) {
        const Decl *d = fx->m->types[i];
        if (d->kind == DECL_RECORD && d->record.name.name && strcmp(d->record.name.name, name) == 0) return d->record.type;
        if (d->kind == DECL_ENUM && d->enum_.name.name && strcmp(d->enum_.name.name, name) == 0) return d->enum_.type;
        if (d->kind == DECL_TYPEDEF && d->typedef_.name.name && strcmp(d->typedef_.name.name, name) == 0)
            return d->typedef_.type;
    }
    return NULL;
}

static uint64_t off_of(const Type *r, const char *field) {
    uint32_t i;
    for (i = 0; r && r->rec && i < r->rec->nflat; i++)
        if (strcmp(r->rec->flat[i].field->name, field) == 0) return r->rec->flat[i].offset;
    return UINT64_MAX;
}

/* ---- tests ---------------------------------------------------------------------------------- */

static void test_layout(TestState *ts) {
    static const char P[] =
        "I'M A CYBERNETIC ORGANISM A\n"
        "    HEY CHRISTMAS TREE a: u8\n"
        "    HEY CHRISTMAS TREE b: u32\n"
        "    HEY CHRISTMAS TREE c: u16\n"
        "LIVING TISSUE OVER A METAL ENDOSKELETON\n"
        "WE'RE TWINS U\n"
        "    HEY CHRISTMAS TREE a: u8\n"
        "    HEY CHRISTMAS TREE b: [3]u16\n"
        "    HEY CHRISTMAS TREE c: f64\n"
        "WE'RE BASICALLY THE SAME\n"
        "@packed\n"
        "I'M A CYBERNETIC ORGANISM Pk\n"
        "    HEY CHRISTMAS TREE a: u8\n"
        "    HEY CHRISTMAS TREE b: u32\n"
        "    @align(4)\n"
        "    HEY CHRISTMAS TREE c: u8\n"
        "    HEY CHRISTMAS TREE d: A\n"
        "LIVING TISSUE OVER A METAL ENDOSKELETON\n"
        "@align(32)\n"
        "I'M A CYBERNETIC ORGANISM Al\n"
        "    HEY CHRISTMAS TREE a: u8\n"
        "    @align(16)\n"
        "    HEY CHRISTMAS TREE b: u8\n"
        "LIVING TISSUE OVER A METAL ENDOSKELETON\n"
        "I'M A CYBERNETIC ORGANISM An\n"
        "    HEY CHRISTMAS TREE k: bool\n"
        "    WE'RE TWINS\n"
        "        HEY CHRISTMAS TREE i: i64\n"
        "        I'M A CYBERNETIC ORGANISM\n"
        "            HEY CHRISTMAS TREE lo: u16\n"
        "            HEY CHRISTMAS TREE hi: u16\n"
        "        LIVING TISSUE OVER A METAL ENDOSKELETON\n"
        "    WE'RE BASICALLY THE SAME\n"
        "    HEY CHRISTMAS TREE s: str\n"
        "    HEY CHRISTMAS TREE sl: []i8\n"
        "    HEY CHRISTMAS TREE f: fn() void\n"
        "    HEY CHRISTMAS TREE e: Mood\n"
        "    HEY CHRISTMAS TREE m: [2][3]A\n"
        "LIVING TISSUE OVER A METAL ENDOSKELETON\n"
        "CRUSH YOUR ENEMIES Mood: u16\n"
        "    X\n"
        "HEAR THE LAMENTATION OF THEIR WOMEN\n"
        MAIN("TALK TO THE HAND PUMPING IRON(An), @align_of(Pk), @offset_of(An, hi), @offset_of(Pk, d.c)\n");
    Fixture fx;
    const Type *t;
    fx_run(ts, &fx, P);
    CHECK_STR(ts, codes(&fx), "");
    if (fx.sema_ok) {
        check_m5(ts, &fx);
        t = rec_named(&fx, "A");
        CHECK(ts, t && t->size == 12 && t->align == 4 && off_of(t, "b") == 4 && off_of(t, "c") == 8);
        t = rec_named(&fx, "U");
        CHECK(ts, t && t->size == 8 && t->align == 8 && off_of(t, "c") == 0 && type_is_union(t));
        t = rec_named(&fx, "Pk");
        CHECK(ts, t && t->size == 24 && t->align == 4 && off_of(t, "b") == 1 && off_of(t, "c") == 8 &&
                      off_of(t, "d") == 9);
        t = rec_named(&fx, "Al");
        CHECK(ts, t && t->size == 32 && t->align == 32 && off_of(t, "b") == 16);
        t = rec_named(&fx, "An");
        CHECK(ts, t && t->align == 8 && off_of(t, "i") == 8 && off_of(t, "lo") == 8 && off_of(t, "hi") == 10 &&
                      off_of(t, "s") == 16 && off_of(t, "sl") == 32 && off_of(t, "f") == 48 && off_of(t, "e") == 56 &&
                      off_of(t, "m") == 60 && t->size == 136);
        t = rec_named(&fx, "Mood");
        CHECK(ts, t && t->size == 2 && t->align == 2);
    }
    compiler_free(&fx.c);
}

static void test_collect(TestState *ts) {
    /* E0214: the second top-level declaration of a name, in source order */
    expect(ts,
           "I'M A CYBERNETIC ORGANISM P\n"           /* 1 */
           "    HEY CHRISTMAS TREE x: i32\n"
           "LIVING TISSUE OVER A METAL ENDOSKELETON\n"
           "CRUSH YOUR ENEMIES P\n"                  /* 4: type / type */
           "    A\n"
           "HEAR THE LAMENTATION OF THEIR WOMEN\n"
           "HEY CHRISTMAS TREE P: i32\n"             /* 7: global after the type */
           "IT CAN'T BE BARGAINED WITH K YOU SET US UP 1\n"      /* 8 */
           "IF I'M NOT ME THEN WHO THE HELL AM I K: i32\n" /* 9: type after the constant */
           "LISTEN TO ME VERY CAREFULLY m\n"         /* 10 */
           "HASTA LA VISTA, BABY\n"
           "IF I'M NOT ME THEN WHO THE HELL AM I m: i32\n" /* 12: type after the method */
           "IF I'M NOT ME THEN WHO THE HELL AM I n: i32\n" /* 13: type before the method */
           "LISTEN TO ME VERY CAREFULLY n\n"         /* 14 */
           "HASTA LA VISTA, BABY\n"
           MAIN(""),
           "E0214:4 E0214:12 E0214:14 E0214:7 E0214:9");
    {
        Fixture fx;
        fx_run(ts, &fx,
               "HEY CHRISTMAS TREE T: i32\n"
               "IF I'M NOT ME THEN WHO THE HELL AM I T: i64\n" MAIN(""));
        CHECK_STR(ts, codes(&fx), "E0214:2");
        CHECK_STR(ts, msg_of(&fx, DIAG_E0214), "DUPLICATE TYPE: `T` is already declared");
        CHECK(ts, has_note(&fx, DIAG_E0214, "`T` is first declared here (a global variable)"));
        compiler_free(&fx.c);
    }
    /* E0220: builtin type names and `fn` */
    expect(ts,
           "I'M A CYBERNETIC ORGANISM i32\n    HEY CHRISTMAS TREE x: i32\nLIVING TISSUE OVER A METAL ENDOSKELETON\n"
           "CRUSH YOUR ENEMIES str\n    A\nHEAR THE LAMENTATION OF THEIR WOMEN\n"
           "IF I'M NOT ME THEN WHO THE HELL AM I fn: i32\n"
           "IF I'M NOT ME THEN WHO THE HELL AM I int: i32\n" MAIN(""),
           "E0220:1 E0220:4 E0220:7 E0220:8");
    /* E0317: an enum's base is an integer type (through typedefs: `C: U`
     * with `U: u8` is a u8 enum, `G: F` with `F: f32` is E0317) */
    expect(ts,
           "CRUSH YOUR ENEMIES A: f64\n    X\nHEAR THE LAMENTATION OF THEIR WOMEN\n"
           "CRUSH YOUR ENEMIES B: bool\n    X\nHEAR THE LAMENTATION OF THEIR WOMEN\n"
           "IF I'M NOT ME THEN WHO THE HELL AM I U: u8\n"
           "CRUSH YOUR ENEMIES C: U\n    X\nHEAR THE LAMENTATION OF THEIR WOMEN\n"
           "CRUSH YOUR ENEMIES D: *u8\n    X\nHEAR THE LAMENTATION OF THEIR WOMEN\n"
           "CRUSH YOUR ENEMIES E: isize\n    X\nHEAR THE LAMENTATION OF THEIR WOMEN\n"
           "IF I'M NOT ME THEN WHO THE HELL AM I F: f32\n"
           "CRUSH YOUR ENEMIES G: F\n    X\nHEAR THE LAMENTATION OF THEIR WOMEN\n" MAIN(""),
           "E0317:1 E0317:4 E0317:11 E0317:18");
    {
        Fixture fx;
        fx_run(ts, &fx,
               "IF I'M NOT ME THEN WHO THE HELL AM I U: u8\n"
               "IF I'M NOT ME THEN WHO THE HELL AM I V: U\n"
               "CRUSH YOUR ENEMIES C: V\n    X\n    Y\nHEAR THE LAMENTATION OF THEIR WOMEN\n"
               MAIN("TALK TO THE HAND PUMPING IRON(C), I'M A COP YOU IDIOT(u8, C.Y)\n"));
        CHECK_STR(ts, codes(&fx), "");
        CHECK(ts, rec_named(&fx, "C") && rec_named(&fx, "C")->elem == type_scalar(types_get(&fx.c), TY_U8));
        compiler_free(&fx.c);
    }
    /* order independence: every top-level name is visible everywhere */
    expect(ts,
           MAIN("HEY CHRISTMAS TREE n: Node YOU SET US UP Node{v: K, next: @PLAIN ZERO}\n"
                "TALK TO THE HAND n.v, g.v, PUMPING IRON(Node)\n")
           "HEY CHRISTMAS TREE g: Node\n"
           "IT CAN'T BE BARGAINED WITH K: usize YOU SET US UP PUMPING IRON(Node)\n"
           "I'M A CYBERNETIC ORGANISM Node\n"
           "    HEY CHRISTMAS TREE v: usize\n"
           "    HEY CHRISTMAS TREE next: Link\n"
           "LIVING TISSUE OVER A METAL ENDOSKELETON\n"
           "IF I'M NOT ME THEN WHO THE HELL AM I Link: *Node\n",
           "");
}

static void test_records(TestState *ts) {
    /* E0215 (anonymous members' fields included), E0321 (empty record and
     * empty anonymous member) */
    expect(ts,
           "I'M A CYBERNETIC ORGANISM A\n"          /* 1 */
           "    HEY CHRISTMAS TREE x: i32\n"
           "    HEY CHRISTMAS TREE x: i64\n"        /* 3 */
           "LIVING TISSUE OVER A METAL ENDOSKELETON\n"
           "I'M A CYBERNETIC ORGANISM B\n"          /* 5 */
           "    HEY CHRISTMAS TREE y: i32\n"
           "    WE'RE TWINS\n"
           "        HEY CHRISTMAS TREE y: u8\n"     /* 8 */
           "    WE'RE BASICALLY THE SAME\n"
           "LIVING TISSUE OVER A METAL ENDOSKELETON\n"
           "I'M A CYBERNETIC ORGANISM E\n"          /* 11 */
           "LIVING TISSUE OVER A METAL ENDOSKELETON\n"
           "I'M A CYBERNETIC ORGANISM F\n"          /* 13 */
           "    HEY CHRISTMAS TREE y: i32\n"
           "    WE'RE TWINS\n"                      /* 15 */
           "    WE'RE BASICALLY THE SAME\n"
           "LIVING TISSUE OVER A METAL ENDOSKELETON\n"
           MAIN("HEY CHRISTMAS TREE a: A\nHEY CHRISTMAS TREE e: E\nTALK TO THE HAND PUMPING IRON(F)\n"),
           "E0215:3 E0215:8 E0321:11 E0321:15");
    {
        Fixture fx;
        fx_run(ts, &fx,
               "I'M A CYBERNETIC ORGANISM B\n    HEY CHRISTMAS TREE y: i32\n    WE'RE TWINS\n"
               "        HEY CHRISTMAS TREE y: u8\n    WE'RE BASICALLY THE SAME\nLIVING TISSUE OVER A METAL ENDOSKELETON\n"
               MAIN(""));
        CHECK_STR(ts, msg_of(&fx, DIAG_E0215), "duplicate field `y` in `B`");
        CHECK(ts, has_note(&fx, DIAG_E0215, "`y` first declared here"));
        CHECK(ts, has_note(&fx, DIAG_E0215, "the fields of anonymous members are named directly"));
        compiler_free(&fx.c);
    }
    /* field types: E0340 qualifier (help: qualify the variable), E0307 void,
     * E0305 unknown (with a user-type suggestion), E0322 opaque, E0330 */
    expect(ts,
           "I'M A FRIEND OF SARAH CONNOR WE'RE TWINS H\n"     /* 1 */
           "I'M A CYBERNETIC ORGANISM Point\n"                /* 2 */
           "    HEY CHRISTMAS TREE a: const i32\n"            /* 3 */
           "    HEY CHRISTMAS TREE b: void\n"                 /* 4 */
           "    HEY CHRISTMAS TREE c: Pont\n"                 /* 5 */
           "    HEY CHRISTMAS TREE d: H\n"                    /* 6 */
           "    HEY CHRISTMAS TREE e: [2]H\n"                 /* 7 */
           "    HEY CHRISTMAS TREE f: *Pont\n"                /* 8: in the full type */
           "    HEY CHRISTMAS TREE g: [2]const u8\n"          /* 9 */
           "    HEY CHRISTMAS TREE ok: *H\n"
           "LIVING TISSUE OVER A METAL ENDOSKELETON\n"
           "I'M A CYBERNETIC ORGANISM Big\n"                  /* 12 */
           "    HEY CHRISTMAS TREE a: [70368744177664]u8\n"
           "    HEY CHRISTMAS TREE b: [70368744177664]u8\n"
           "LIVING TISSUE OVER A METAL ENDOSKELETON\n" MAIN(""),
           "E0340:3 E0307:4 E0305:5 E0322:6 E0322:7 E0305:8 E0340:9 E0330:12");
    {
        Fixture fx;
        fx_run(ts, &fx,
               "I'M A CYBERNETIC ORGANISM Point\n    HEY CHRISTMAS TREE a: const i32\n"
               "    HEY CHRISTMAS TREE c: Pont\nLIVING TISSUE OVER A METAL ENDOSKELETON\n" MAIN(""));
        CHECK_STR(ts, msg_of(&fx, DIAG_E0340), "`const` is not allowed on a field");
        CHECK(ts, has_note(&fx, DIAG_E0340, "qualify the variable instead"));
        CHECK(ts, has_note(&fx, DIAG_E0305, "did you mean `Point`?"));
        compiler_free(&fx.c);
    }
    /* a record in error is poison: no second error from its uses */
    expect(ts,
           "I'M A CYBERNETIC ORGANISM A\n    HEY CHRISTMAS TREE x: Nope\nLIVING TISSUE OVER A METAL ENDOSKELETON\n"
           "I'M A CYBERNETIC ORGANISM B\n    HEY CHRISTMAS TREE a: A\n    HEY CHRISTMAS TREE b: [2]A\n"
           "LIVING TISSUE OVER A METAL ENDOSKELETON\n"
           MAIN("HEY CHRISTMAS TREE a: A YOU SET US UP A{1}\nTALK TO THE HAND a.x, PUMPING IRON(B), @offset_of(A, x)\n"
                "HEY CHRISTMAS TREE p: *A\nTALK TO THE HAND p.x\n"),
           "E0305:2");
}

static void test_cycles(TestState *ts) {
    Fixture fx;
    /* E0320: by value, directly, through arrays, other records, unions and
     * typedefs; reported once at the first record, a note per step */
    expect(ts,
           "I'M A CYBERNETIC ORGANISM Self\n    HEY CHRISTMAS TREE s: Self\nLIVING TISSUE OVER A METAL ENDOSKELETON\n"
           MAIN(""),
           "E0320:1");
    fx_run(ts, &fx,
           "I'M A CYBERNETIC ORGANISM A\n"              /* 1 */
           "    HEY CHRISTMAS TREE b: B\n"              /* 2 */
           "LIVING TISSUE OVER A METAL ENDOSKELETON\n"
           "WE'RE TWINS B\n"                           /* 4 */
           "    HEY CHRISTMAS TREE c: [2]C\n"           /* 5 */
           "WE'RE BASICALLY THE SAME\n"
           "IF I'M NOT ME THEN WHO THE HELL AM I C: A\n" /* 7 */
           MAIN("HEY CHRISTMAS TREE a: A\nTALK TO THE HAND a.b, PUMPING IRON(B)\n"));
    CHECK_STR(ts, codes(&fx), "E0320:1");
    CHECK_STR(ts, msg_of(&fx, DIAG_E0320), "records contain each other by value: A -> B -> C -> A");
    CHECK(ts, has_note(&fx, DIAG_E0320, "`A` contains `B` by value (field `b`)"));
    CHECK(ts, has_note(&fx, DIAG_E0320, "`B` contains `C` by value (field `c`)"));
    CHECK(ts, has_note(&fx, DIAG_E0320, "hold one of them through a pointer"));
    compiler_free(&fx.c);
    /* a record whose array length needs its own size: no containment, a
     * size defined in terms of itself (E0213 with a size note, never
     * "contains R by value") */
    fx_run(ts, &fx,
           "I'M A CYBERNETIC ORGANISM R\n    HEY CHRISTMAS TREE b: [PUMPING IRON(R)]u8\n"
           "LIVING TISSUE OVER A METAL ENDOSKELETON\n" MAIN(""));
    CHECK_STR(ts, codes(&fx), "E0213:2");
    CHECK_STR(ts, msg_of(&fx, DIAG_E0213), "`R` is defined in terms of itself");
    CHECK(ts, has_note(&fx, DIAG_E0213, "field `b` of `R` needs the size of `R`"));
    compiler_free(&fx.c);
    /* ... but behind a pointer, a slice or a fn type the size is the
     * pointer's: no cycle, in one record or two (no internal error) */
    expect(ts,
           "I'M A CYBERNETIC ORGANISM T1\n    HEY CHRISTMAS TREE f0: *[PUMPING IRON(T1)]u8\n"
           "    HEY CHRISTMAS TREE g: [][@align_of(T1)]u8\n    HEY CHRISTMAS TREE h: fn() [@offset_of(T1, g)]u8\n"
           "LIVING TISSUE OVER A METAL ENDOSKELETON\n"
           "I'M A CYBERNETIC ORGANISM A\n    HEY CHRISTMAS TREE p: *[PUMPING IRON(B)]u8\n"
           "LIVING TISSUE OVER A METAL ENDOSKELETON\n"
           "I'M A CYBERNETIC ORGANISM B\n    HEY CHRISTMAS TREE q: *[PUMPING IRON(A)]u8\n"
           "LIVING TISSUE OVER A METAL ENDOSKELETON\n"
           MAIN("HEY CHRISTMAS TREE a: A\nTALK TO THE HAND PUMPING IRON(T1), PUMPING IRON(B), a.p == @PLAIN ZERO\n"),
           "");
    /* a record literal in such a length needs the record's field types:
     * E0213, never a silently poisoned record */
    expect(ts,
           "I'M A CYBERNETIC ORGANISM S\n    HEY CHRISTMAS TREE p: *[S{}.x]u8\n    HEY CHRISTMAS TREE x: i32\n"
           "LIVING TISSUE OVER A METAL ENDOSKELETON\n" MAIN("HEY CHRISTMAS TREE s: S\n"),
           "E0213:2");
    /* through pointers, slices and fn types it is fine, in any order and
     * through typedefs (Link: *Node; Kids: [2]Node behind a pointer) */
    expect(ts,
           "IF I'M NOT ME THEN WHO THE HELL AM I Link: *Node\n"
           "IF I'M NOT ME THEN WHO THE HELL AM I Kids: [2]Node\n"
           "IF I'M NOT ME THEN WHO THE HELL AM I Visit: fn(Node) Node\n"
           "I'M A CYBERNETIC ORGANISM Node\n"
           "    HEY CHRISTMAS TREE next: Link\n"
           "    HEY CHRISTMAS TREE kids: *Kids\n"
           "    HEY CHRISTMAS TREE all: []Node\n"
           "    HEY CHRISTMAS TREE visit: Visit\n"
           "    HEY CHRISTMAS TREE other: *Other\n"
           "LIVING TISSUE OVER A METAL ENDOSKELETON\n"
           "I'M A CYBERNETIC ORGANISM Other\n"
           "    HEY CHRISTMAS TREE n: Node\n"
           "    HEY CHRISTMAS TREE kids: Kids\n"
           "LIVING TISSUE OVER A METAL ENDOSKELETON\n"
           MAIN("HEY CHRISTMAS TREE o: Other\nTALK TO THE HAND PUMPING IRON(Other), o.kids[1].next YOU ARE NOT YOU YOU ARE ME "
                "@PLAIN ZERO\n"),
           "");
    /* E0314: alias cycles, whatever constructors lie between */
    fx_run(ts, &fx,
           "IF I'M NOT ME THEN WHO THE HELL AM I T: *U\n"  /* 1 */
           "IF I'M NOT ME THEN WHO THE HELL AM I U: [2]T\n" /* 2 */
           "IF I'M NOT ME THEN WHO THE HELL AM I S: fn(S) void\n" /* 3 */
           "IF I'M NOT ME THEN WHO THE HELL AM I Q: Q\n"   /* 4 */
           MAIN("HEY CHRISTMAS TREE x: T\nHEY CHRISTMAS TREE y: S\n"));
    CHECK_STR(ts, codes(&fx), "E0314:1 E0314:3 E0314:4");
    CHECK_STR(ts, msg_of(&fx, DIAG_E0314), "typedefs defined in terms of each other: T -> U -> T");
    CHECK(ts, has_note(&fx, DIAG_E0314, "the alias `T` names `U` here"));
    compiler_free(&fx.c);
    /* E0213: a cycle through a constant and a record */
    expect(ts,
           "IT CAN'T BE BARGAINED WITH N: usize YOU SET US UP PUMPING IRON(R)\n"
           "I'M A CYBERNETIC ORGANISM R\n    HEY CHRISTMAS TREE b: [N]u8\nLIVING TISSUE OVER A METAL ENDOSKELETON\n"
           MAIN(""),
           "E0213:3");
    /* an enum member and a record */
    expect(ts,
           "CRUSH YOUR ENEMIES E\n    A YOU SET US UP I'M A COP YOU IDIOT(i32, PUMPING IRON(R))\n"
           "HEAR THE LAMENTATION OF THEIR WOMEN\n"
           "I'M A CYBERNETIC ORGANISM R\n    HEY CHRISTMAS TREE b: [I'M A COP YOU IDIOT(usize, E.A)]u8\n"
           "LIVING TISSUE OVER A METAL ENDOSKELETON\n" MAIN(""),
           "E0213:5");
}

static void test_typedefs(TestState *ts) {
    Fixture fx;
    /* transparent: an alias and its target are one type */
    fx_run(ts, &fx,
           "IF I'M NOT ME THEN WHO THE HELL AM I Int: i32\n"
           "IF I'M NOT ME THEN WHO THE HELL AM I P2: Point\n"
           "IF I'M NOT ME THEN WHO THE HELL AM I Cb: fn(Int) Int\n"
           "IF I'M NOT ME THEN WHO THE HELL AM I File: *Handle\n"
           "IF I'M NOT ME THEN WHO THE HELL AM I Grid: [2][2]Int\n"
           "I'M A FRIEND OF SARAH CONNOR I'M A CYBERNETIC ORGANISM Handle\n"
           "I'M A CYBERNETIC ORGANISM Point\n    HEY CHRISTMAS TREE x: Int\nLIVING TISSUE OVER A METAL ENDOSKELETON\n"
           "LISTEN TO ME VERY CAREFULLY id(v: i32) GIVE THESE PEOPLE AIR i32\n    I'LL BE BACK v\nHASTA LA VISTA, BABY\n"
           MAIN("HEY CHRISTMAS TREE a: Int YOU SET US UP 1\nHEY CHRISTMAS TREE b: i32 YOU SET US UP a\n"
                "HEY CHRISTMAS TREE p: P2 YOU SET US UP Point{a}\nHEY CHRISTMAS TREE q: Point YOU SET US UP p\n"
                "HEY CHRISTMAS TREE f: Cb YOU SET US UP id\nHEY CHRISTMAS TREE h: File YOU SET US UP @PLAIN ZERO\n"
                "HEY CHRISTMAS TREE g: Grid YOU SET US UP Grid{{1, 2}, {3, 4}}\n"
                "TALK TO THE HAND f(q.x), g[1][0], P2{7}.x\n"));
    CHECK_STR(ts, codes(&fx), "");
    if (fx.sema_ok) {
        check_m5(ts, &fx);
        CHECK(ts, rec_named(&fx, "P2") == rec_named(&fx, "Point"));
        CHECK(ts, rec_named(&fx, "Int") == type_scalar(types_get(&fx.c), TY_I32));
        CHECK(ts, type_is_fn(rec_named(&fx, "Cb")) && rec_named(&fx, "Cb")->nparams == 1);
    }
    compiler_free(&fx.c);
    /* a qualifier on a typedef */
    expect(ts, "IF I'M NOT ME THEN WHO THE HELL AM I C: const i32\n" MAIN(""), "E0340:1");
    /* an unknown target, then no second error from its uses */
    expect(ts, "IF I'M NOT ME THEN WHO THE HELL AM I C: Nope\n" MAIN("HEY CHRISTMAS TREE x: C\nHEY CHRISTMAS TREE y: *C\n"),
           "E0305:1");
}

static void test_enums(TestState *ts) {
    Fixture fx;
    fx_run(ts, &fx,
           "CRUSH YOUR ENEMIES E: i8\n"             /* 1 */
           "    CHILL\n"                            /* 2: 0 */
           "    BULLSHIT YOU SET US UP CHILL GET UP 5\n" /* 3: 5 */
           "    GET\n"                              /* 4: 6 */
           "    NEG YOU SET US UP -128\n"           /* 5 */
           "    AFTER\n"                            /* 6: -127 */
           "    Q YOU SET US UP E.BULLSHIT\n"       /* 7: E0302 (an enum value, not the base) */
           "HEAR THE LAMENTATION OF THEIR WOMEN\n"
           MAIN("TALK TO THE HAND E.CHILL, E.BULLSHIT, E.GET, E.AFTER\n"));
    CHECK_STR(ts, codes(&fx), "E0302:7");
    {
        const Type *e = rec_named(&fx, "E");
        CHECK(ts, e && e->enm->nmembers == 6 && e->enm->members[1].bits == 5 && e->enm->members[2].bits == 6 &&
                      e->enm->members[4].bits == (uint64_t)-127);
    }
    compiler_free(&fx.c);
    /* E0310 (explicit and auto-increment), E0216, E0321, E0316 (a later
     * member), E0334 with a suggestion */
    fx_run(ts, &fx,
           "CRUSH YOUR ENEMIES U: u8\n"             /* 1 */
           "    A YOU SET US UP 255\n"
           "    B\n"                                /* 3: 256 */
           "    C YOU SET US UP 300\n"              /* 4 */
           "    A\n"                                /* 5: E0216 */
           "    D YOU SET US UP U.F\n"              /* 6: E0316 */
           "    F YOU SET US UP U.Z\n"              /* 7: E0334 */
           "HEAR THE LAMENTATION OF THEIR WOMEN\n"
           "CRUSH YOUR ENEMIES Empty\n"             /* 9 */
           "HEAR THE LAMENTATION OF THEIR WOMEN\n"
           MAIN("TALK TO THE HAND U.AA\n"));        /* 12 */
    CHECK_STR(ts, codes(&fx), "E0310:3 E0310:4 E0216:5 E0316:6 E0334:7 E0321:9 E0334:12");
    CHECK(ts, has_note(&fx, DIAG_E0216, "`A` first declared here"));
    compiler_free(&fx.c);
    fx_run(ts, &fx, DMAIN("TALK TO THE HAND Mood.ANGY\n"));
    CHECK(ts, has_note(&fx, DIAG_E0334, "did you mean `Mood.ANGRY`?"));
    compiler_free(&fx.c);
    /* M8: an unknown name before `.MEMBER` is E0202, with the closest enum */
    fx_run(ts, &fx, DMAIN("TALK TO THE HAND Mod.ANGRY\n"));
    CHECK(ts, has_note(&fx, DIAG_E0202, "did you mean the enum `Mood`?"));
    compiler_free(&fx.c);
    /* operators, conversions, conditions */
    expect(ts,
           DMAIN("HEY CHRISTMAS TREE m: Mood YOU SET US UP Mood.ANGRY\n"  /* 24 */
                 "TALK TO THE HAND m YOU HIT LIKE A VEGETARIAN Mood.CALM, m YOU ARE NOT YOU YOU ARE ME m\n" /* 25 */
                 "TALK TO THE HAND m GET UP 1\n"                         /* 26: E0303 */
                 "TALK TO THE HAND m YOU ARE NOT YOU YOU ARE ME 10\n"     /* 27: E0313 */
                 "HEY CHRISTMAS TREE i: u8 YOU SET US UP m\n"            /* 28: E0302 */
                 "HEY CHRISTMAS TREE j: Mood YOU SET US UP 10\n"         /* 29: E0302 */
                 "HEY CHRISTMAS TREE k: u64 YOU SET US UP I'M A COP YOU IDIOT(u64, m)\n" /* 30 */
                 "HEY CHRISTMAS TREE l: Mood YOU SET US UP I'M A COP YOU IDIOT(Mood, k)\n" /* 31 */
                 "HEY CHRISTMAS TREE n YOU SET US UP I'M A COP YOU IDIOT(Mood, 256)\n" /* 32: E0310 */
                 "BECAUSE I'M GOING TO SAY PLEASE m\n"                   /* 33: E0306 */
                 "YOU HAVE NO RESPECT FOR LOGIC\n"
                 "IT'S TURBO TIME m\n"                                   /* 35: E0303 */
                 "HEY CHRISTMAS TREE z: Mood YOU SET US UP @PLAIN ZERO\n"
                 "TALK TO THE HAND I'M A COP YOU IDIOT(Mood, @NO PROBLEMO)\n" /* 37: E0304 */
                 "TALK TO THE HAND z, l\n"),
           "E0303:26 E0313:27 E0302:28 E0302:29 E0310:32 E0306:33 E0303:35 E0304:37");
    /* constants: switch labels, array sizes, IT CAN'T BE BARGAINED WITH, globals */
    fx_run(ts, &fx,
           DECLS
           "IT CAN'T BE BARGAINED WITH K: Mood YOU SET US UP Mood.ANGRY\n"                      /* 23 */
           "HEY CHRISTMAS TREE g: [I'M A COP YOU IDIOT(usize, Mood.ANGRY)]i32\n"    /* 24 */
           "HEY CHRISTMAS TREE gm: Mood YOU SET US UP K\n"
           MAIN("WHO IS YOUR DADDY AND WHAT DOES HE DO gm\n"
                "MY DAD IS Mood.CALM, I'M A COP YOU IDIOT(Mood, 3)\n"
                "MY DAD IS K\n"
                "YOU LACK DISCIPLINE\n"
                "STOP WHINING\n"
                "TALK TO THE HAND g.len, K\n"));
    CHECK_STR(ts, codes(&fx), "");
    if (fx.sema_ok) check_m5(ts, &fx);
    compiler_free(&fx.c);
    expect(ts,
           DMAIN("WHO IS YOUR DADDY AND WHAT DOES HE DO Mood.CALM\n" /* 24 */
                 "MY DAD IS 0\n"                                  /* 25: E0302 */
                 "MY DAD IS Mood.CALM, @PLAIN ZERO\n"             /* 26: E0415 */
                 "STOP WHINING\n"),
           "E0302:25 E0415:26");
}

static void test_fields(TestState *ts) {
    Fixture fx;
    expect(ts,
           DMAIN("HEY CHRISTMAS TREE p: Point YOU SET US UP Point{1, 2}\n"
                 "HEY CHRISTMAS TREE pp: *Point YOU SET US UP SARAH CONNOR p\n"
                 "GET TO THE CHOPPER pp.x HERE IS MY INVITATION pp.y GET UP p.x\n"
                 "IT'S TURBO TIME p.y\n"
                 "GET TO THE CHOPPER p.x GET UP 3\n"
                 "HEY CHRISTMAS TREE q: *i32 YOU SET US UP SARAH CONNOR pp.x\n"
                 "HEY CHRISTMAS TREE ps: [2]Point\n"
                 "GET TO THE CHOPPER ps[1].y HERE IS MY INVITATION 4\n"
                 "HEY CHRISTMAS TREE heap: *Point YOU SET US UP REMEMBER IT FOR YOU WHOLESALE(Point)\n"
                 "HEY CHRISTMAS TREE hs: []Point YOU SET US UP REMEMBER IT FOR YOU WHOLESALE(Point, 3)\n"
                 "GET TO THE CHOPPER hs[2].x HERE IS MY INVITATION (heap GET UP 1).x\n"
                 "YOU'VE JUST BEEN ERASED heap\n"
                 "TALK TO THE HAND p.x, Point{5, 6}.y, (OPEN YOUR MIND pp).x\n"),
           "");
    /* E0334 (unknown field, suggestion), `pp.x` through two pointers (help),
     * fields of a value are not places (E0324), slicing a value's array
     * field (E0335), read-only through const (E0325) */
    fx_run(ts, &fx,
           "I'M A CYBERNETIC ORGANISM R\n"                           /* 1 */
           "    HEY CHRISTMAS TREE len: usize\n"
           "    HEY CHRISTMAS TREE ptr: *u8\n"
           "    HEY CHRISTMAS TREE arr: [4]i32\n"
           "LIVING TISSUE OVER A METAL ENDOSKELETON\n"
           "LISTEN TO ME VERY CAREFULLY mk() GIVE THESE PEOPLE AIR R\n" /* 6 */
           "    I'LL BE BACK {}\n"
           "HASTA LA VISTA, BABY\n"
           MAIN("HEY CHRISTMAS TREE r: R\n"                          /* 10 */
                "TALK TO THE HAND r.lne\n"                           /* 11: E0334 */
                "HEY CHRISTMAS TREE rp: **R YOU SET US UP @PLAIN ZERO\n"
                "TALK TO THE HAND rp.len\n"                          /* 13: E0334 */
                "GET TO THE CHOPPER mk().len HERE IS MY INVITATION 1\n" /* 14: E0324 */
                "HEY CHRISTMAS TREE s: []i32 YOU SET US UP mk().arr[0:1]\n" /* 15: E0335 */
                "HEY CHRISTMAS TREE c: const R YOU SET US UP r\n"
                "GET TO THE CHOPPER c.arr[1] HERE IS MY INVITATION 1\n" /* 17: E0325 */
                "TALK TO THE HAND r.len, r.ptr YOU ARE NOT YOU YOU ARE ME @PLAIN ZERO, mk().arr[2], c.arr[3]\n"
                "TALK TO THE HAND I'M A COP YOU IDIOT(i32, r)\n"));   /* 19: E0304 */
    CHECK_STR(ts, codes(&fx), "E0334:11 E0334:13 E0324:14 E0335:15 E0325:17 E0304:19");
    CHECK(ts, has_note(&fx, DIAG_E0334, "did you mean `len`?"));
    CHECK_STR(ts, pos_of(&fx, DIAG_E0334), "11:20");
    compiler_free(&fx.c);
    fx_run(ts, &fx, DMAIN("HEY CHRISTMAS TREE pp: **Point YOU SET US UP @PLAIN ZERO\nTALK TO THE HAND pp.x\n"));
    CHECK(ts, has_note(&fx, DIAG_E0334, "members auto-dereference one pointer only"));
    compiler_free(&fx.c);
    /* a const record and *const R: read-only fields, &x.f is *const F */
    expect(ts,
           DMAIN("HEY CHRISTMAS TREE c: const Point YOU SET US UP {1, 2}\n"   /* 24 */
                 "HEY CHRISTMAS TREE cp: *const Point YOU SET US UP SARAH CONNOR c\n"
                 "HEY CHRISTMAS TREE ok: *const i32 YOU SET US UP SARAH CONNOR cp.y\n"
                 "GET TO THE CHOPPER c.x HERE IS MY INVITATION 3\n"          /* 27: E0325 */
                 "IT'S TURBO TIME cp.y\n"                                    /* 28: E0325 */
                 "HEY CHRISTMAS TREE bad: *i32 YOU SET US UP SARAH CONNOR c.y\n"), /* 29: E0302 */
           "E0325:27 E0325:28 E0302:29");
}

static void test_literals(TestState *ts) {
    Fixture fx;
    expect(ts,
           "I'M A CYBERNETIC ORGANISM In\n    HEY CHRISTMAS TREE a: [2]i32\n    HEY CHRISTMAS TREE s: str\n"
           "LIVING TISSUE OVER A METAL ENDOSKELETON\n"
           "I'M A CYBERNETIC ORGANISM Out\n"
           "    HEY CHRISTMAS TREE k: i32\n"
           "    WE'RE TWINS\n"
           "        HEY CHRISTMAS TREE i: i64\n"
           "        HEY CHRISTMAS TREE in: In\n"
           "    WE'RE BASICALLY THE SAME\n"
           "    HEY CHRISTMAS TREE ins: [2]In\n"
           "    HEY CHRISTMAS TREE buf: [4]u8\n"
           "LIVING TISSUE OVER A METAL ENDOSKELETON\n"
           MAIN("HEY CHRISTMAS TREE a YOU SET US UP Out{1, {i: 2}, {{{1, 2}, \"x\"}, In{s: \"y\"}}, \"abc\"}\n"
                "HEY CHRISTMAS TREE b: Out YOU SET US UP {k: 3, in: {a: {5}}, buf: \"hi\"}\n"
                "HEY CHRISTMAS TREE c: Out YOU SET US UP Out{}\n"
                "HEY CHRISTMAS TREE d YOU SET US UP I'M A COP YOU IDIOT(Out, Out{k: 1})\n"
                "HEY CHRISTMAS TREE e YOU SET US UP I'M A COP YOU IDIOT(In, {s: \"z\"})\n"
                "HEY CHRISTMAS TREE f: [2]In YOU SET US UP {{}, In{}}\n"
                "GET TO THE CHOPPER b HERE IS MY INVITATION {k: a.k}\n"
                "TALK TO THE HAND a.i, b.in.a[0], c.k, d.k, e.s, f[1].s.len, Out{ins: {{}, {s: \"q\"}}}.ins[1].s\n"),
           "");
    fx_run(ts, &fx,
           DMAIN("HEY CHRISTMAS TREE a YOU SET US UP Point{1, 2, 3}\n"    /* 24: E0331 */
                 "HEY CHRISTMAS TREE b YOU SET US UP Point{x: 1, x: 2}\n" /* 25: E0345 */
                 "HEY CHRISTMAS TREE c YOU SET US UP Point{z: 1}\n"       /* 26: E0334 */
                 "HEY CHRISTMAS TREE d YOU SET US UP Bits{1.0, 2}\n"      /* 27: E0344 */
                 "HEY CHRISTMAS TREE e YOU SET US UP Bits{f: 1.0, u: 2}\n" /* 28: E0344 */
                 "HEY CHRISTMAS TREE f YOU SET US UP Poin{1}\n"            /* 29: E0218 */
                 "HEY CHRISTMAS TREE g YOU SET US UP Mood{1}\n"           /* 30: E0346 */
                 "HEY CHRISTMAS TREE h YOU SET US UP {1, 2}\n"            /* 31: E0332 */
                 "HEY CHRISTMAS TREE i: [2]i32 YOU SET US UP {x: 1}\n"    /* 32: E0346 */
                 "HEY CHRISTMAS TREE j: Point YOU SET US UP {x: \"s\"}\n" /* 33: E0302 */
                 "HEY CHRISTMAS TREE k YOU SET US UP SARAH CONNOR Point{}\n" /* 34: E0324 */
                 "HEY CHRISTMAS TREE l YOU SET US UP Handle{}\n"          /* 35: E0322 */
                 "HEY CHRISTMAS TREE m: Bits YOU SET US UP {u: 1}\n"
                 "TALK TO THE HAND m.f\n"));
    CHECK_STR(ts, codes(&fx),
              "E0331:24 E0345:25 E0334:26 E0344:27 E0344:28 E0218:29 E0346:30 E0332:31 E0346:32 E0302:33 E0324:34 "
              "E0322:35");
    CHECK(ts, has_note(&fx, DIAG_E0345, "first initialised here"));
    CHECK(ts, has_note(&fx, DIAG_E0218, "did you mean `Point`?"));
    CHECK_STR(ts, pos_of(&fx, DIAG_E0331), "24:48");
    compiler_free(&fx.c);
    /* two members of an anonymous union */
    expect(ts,
           "I'M A CYBERNETIC ORGANISM S\n    HEY CHRISTMAS TREE k: i32\n    WE'RE TWINS\n"
           "        HEY CHRISTMAS TREE a: i32\n        HEY CHRISTMAS TREE b: i64\n    WE'RE BASICALLY THE SAME\n"
           "LIVING TISSUE OVER A METAL ENDOSKELETON\n"
           MAIN("HEY CHRISTMAS TREE s YOU SET US UP S{k: 1, b: 2}\nHEY CHRISTMAS TREE t YOU SET US UP S{a: 1, b: 2}\n"),
           "E0344:10");
}

/* S57 / S13': heap records, a field as a free and MARS target, the
 * hitlist shapes (t.name auto-deref, **Target links, SARAH CONNOR t.next,
 * OPEN YOUR MIND link as an lvalue). */
static void test_heap(TestState *ts) {
    expect(ts,
           "I'M A CYBERNETIC ORGANISM Target\n"
           "    HEY CHRISTMAS TREE name: str\n"
           "    HEY CHRISTMAS TREE threat: i32\n"
           "    HEY CHRISTMAS TREE next: *Target\n"
           "LIVING TISSUE OVER A METAL ENDOSKELETON\n"
           "LISTEN TO ME VERY CAREFULLY three() GIVE THESE PEOPLE AIR i32\n"
           "    I'LL BE BACK 3\n"
           "HASTA LA VISTA, BABY\n"
           MAIN("HEY CHRISTMAS TREE t YOU SET US UP REMEMBER IT FOR YOU WHOLESALE(Target)\n"
                "GET TO THE CHOPPER t.next HERE IS MY INVITATION REMEMBER IT FOR YOU WHOLESALE(Target)\n"
                "GET YOUR ASS TO MARS t.next.threat\n"
                "DO IT NOW three()\n"
                "HEY CHRISTMAS TREE list: *Target YOU SET US UP t\n"
                "HEY CHRISTMAS TREE link: **Target YOU SET US UP SARAH CONNOR list\n"
                "STICK AROUND OPEN YOUR MIND link IT'S NOT A TUMOR @PLAIN ZERO\n"
                "    HEY CHRISTMAS TREE x YOU SET US UP OPEN YOUR MIND link\n"
                "    GET TO THE CHOPPER link HERE IS MY INVITATION SARAH CONNOR x.next\n"
                "    TALK TO THE HAND x.name, x.threat\n"
                "CHILL\n"
                "GET TO THE CHOPPER OPEN YOUR MIND (SARAH CONNOR list) HERE IS MY INVITATION t.next\n"
                "YOU'VE JUST BEEN ERASED t.next\n"
                "YOU'VE JUST BEEN ERASED t\n"
                "HEY CHRISTMAS TREE many YOU SET US UP REMEMBER IT FOR YOU WHOLESALE(Target, 4)\n"
                "GET TO THE CHOPPER many[3].threat HERE IS MY INVITATION 1\n"
                "HEY CHRISTMAS TREE p: *Target YOU SET US UP many.ptr GET UP 2\n"
                "TALK TO THE HAND p.threat, (p GET DOWN 1).threat\n"
                "YOU'VE JUST BEEN ERASED many\n"),
           "");
}

static void test_values(TestState *ts) {
    expect(ts,
           "I'M A CYBERNETIC ORGANISM V\n    HEY CHRISTMAS TREE a: [3]i32\nLIVING TISSUE OVER A METAL ENDOSKELETON\n"
           "LISTEN TO ME VERY CAREFULLY twice(v: V) GIVE THESE PEOPLE AIR V\n"
           "    GET TO THE CHOPPER v.a[0] HERE IS MY INVITATION v.a[0] YOU'RE FIRED 2\n"
           "    I'LL BE BACK v\n"
           "HASTA LA VISTA, BABY\n"
           MAIN("HEY CHRISTMAS TREE v: V YOU SET US UP {{1, 2, 3}}\n"
                "HEY CHRISTMAS TREE w YOU SET US UP twice(v)\n"
                "GET TO THE CHOPPER v HERE IS MY INVITATION w\n"
                "HEY CHRISTMAS TREE t: V YOU SET US UP IF IT BLEEDS v.a[0] WE CAN KILL IT v BULLSHIT w\n"
                "TALK TO THE HAND twice(t).a[0]\n"),
           "");
    expect(ts,
           DMAIN("HEY CHRISTMAS TREE p: Point\n"                        /* 24 */
                 "HEY CHRISTMAS TREE b: Bits\n"
                 "TALK TO THE HAND p YOU ARE NOT YOU YOU ARE ME p\n"    /* 26: E0336 */
                 "TALK TO THE HAND b YOU HIT LIKE A VEGETARIAN b\n"     /* 27: E0336 */
                 "TALK TO THE HAND p\n"                                 /* 28: E0337 */
                 "BECAUSE I'M GOING TO SAY PLEASE p\n"                  /* 29: E0306 */
                 "YOU HAVE NO RESPECT FOR LOGIC\n"
                 "TALK TO THE HAND p GET UP p\n"                        /* 31: E0303 */
                 "HEY CHRISTMAS TREE q: Holder YOU SET US UP p\n"       /* 32: E0302 */
                 "YOU'VE JUST BEEN ERASED p\n"),                        /* 33: E0338 */
           "E0336:26 E0336:27 E0337:28 E0306:29 E0303:31 E0302:32 E0338:33");
}

static void test_functions(TestState *ts) {
    Fixture fx;
    expect(ts,
           DECLS
           "HEY CHRISTMAS TREE ops: [2]Op YOU SET US UP {add, add}\n"  /* 23: a dispatch table */
           "HEY CHRISTMAS TREE one: fn(i32) void YOU SET US UP nop\n"
           "I'M A CYBERNETIC ORGANISM Cb\n    HEY CHRISTMAS TREE f: Op\nLIVING TISSUE OVER A METAL ENDOSKELETON\n"
           "LISTEN TO ME VERY CAREFULLY pick(i: i32) GIVE THESE PEOPLE AIR Op\n"
           "    I'LL BE BACK ops[i]\n"
           "HASTA LA VISTA, BABY\n"
           MAIN("HEY CHRISTMAS TREE f: Op YOU SET US UP add\n"
                "HEY CHRISTMAS TREE s: Cb YOU SET US UP {add}\n"
                "HEY CHRISTMAS TREE z: Op\n"
                "TALK TO THE HAND f(1, 2), ops[0](3, 4), s.f(5, 6), pick(1)(7, 8), (pick(0))(9, 10)\n"
                "DO IT NOW one(1)\n"
                "DO IT NOW ops[1](1, 2)\n"
                "GET YOUR ASS TO MARS z\n"
                "DO IT NOW pick(0)\n"
                "HEY CHRISTMAS TREE r: i32\n"
                "GET YOUR ASS TO MARS r\n"
                "DO IT NOW f(1, 1)\n"
                "BECAUSE I'M GOING TO SAY PLEASE f YOU ARE NOT YOU YOU ARE ME add KNOCK KNOCK NOT TO BE (z "
                "IT'S NOT A TUMOR @PLAIN ZERO)\n"
                "YOU HAVE NO RESPECT FOR LOGIC\n"
                "BECAUSE I'M GOING TO SAY PLEASE z\n"
                "YOU HAVE NO RESPECT FOR LOGIC\n"
                "HEY CHRISTMAS TREE vp: *void YOU SET US UP I'M A COP YOU IDIOT(*void, f)\n"
                "HEY CHRISTMAS TREE back: Op YOU SET US UP I'M A COP YOU IDIOT(Op, vp)\n"
                "HEY CHRISTMAS TREE cvp: *const void YOU SET US UP I'M A COP YOU IDIOT(*const void, back)\n"),
           "");
    fx_run(ts, &fx,
           DMAIN("HEY CHRISTMAS TREE f YOU SET US UP add\n"                    /* 24 */
                 "TALK TO THE HAND f(1)\n"                                    /* 25: E0207 */
                 "TALK TO THE HAND f(1, @NO PROBLEMO GET UP 1.5)\n"           /* 26: E0313 */
                 "TALK TO THE HAND f(1, \"s\")\n"                             /* 27: E0318 */
                 "HEY CHRISTMAS TREE n YOU SET US UP nop\n"
                 "HEY CHRISTMAS TREE r YOU SET US UP n(1)\n"                  /* 29: E0308 */
                 "HEY CHRISTMAS TREE i YOU SET US UP 3\n"
                 "TALK TO THE HAND i(1)\n"                                    /* 31: E0208 */
                 "TALK TO THE HAND (i GET UP 1)(2)\n"                         /* 32: E0326 */
                 "HEY CHRISTMAS TREE a YOU SET US UP SARAH CONNOR add\n"      /* 33: E0324 */
                 "TALK TO THE HAND f YOU HIT LIKE A VEGETARIAN f\n"           /* 34: E0336 */
                 "TALK TO THE HAND f GET UP 1\n"                              /* 35: E0303 */
                 "TALK TO THE HAND f\n"                                       /* 36: E0337 */
                 "TALK TO THE HAND OPEN YOUR MIND f\n"                        /* 37: E0327 */
                 "TALK TO THE HAND f[0]\n"                                    /* 38: E0328 */
                 "TALK TO THE HAND I'M A COP YOU IDIOT(fn(i64, i32) i32, f)\n" /* 39: E0304 */
                 "TALK TO THE HAND I'M A COP YOU IDIOT(usize, f)\n"           /* 40: E0304 */
                 "TALK TO THE HAND f YOU ARE NOT YOU YOU ARE ME n\n"          /* 41: E0313 */
                 "DO IT NOW f 1 2\n"                                          /* 42: E0206 */
                 "GET YOUR ASS TO MARS i\n"
                 "DO IT NOW n(1)\n"                                           /* 44: E0301 at 43 */
                 "HEY CHRISTMAS TREE g: fn(i32, i32) i64 YOU SET US UP add\n" /* 45: E0302 */
                 "TALK TO THE HAND Point(1, 2)\n"));                          /* 46: E0219 */
    CHECK_STR(ts, codes(&fx),
              "E0207:25 E0313:26 E0318:27 E0308:29 E0208:31 E0326:32 E0324:33 E0336:34 E0303:35 E0337:36 E0327:37 "
              "E0328:38 E0304:39 E0304:40 E0313:41 E0206:42 E0301:43 E0302:45 E0219:46");
    CHECK_STR(ts, msg_of(&fx, DIAG_E0207), "INVALID NUMBER OF ARGUMENTS WHEN CALLING METHOD: f (EXPECTED: 2, GOT: 1)");
    CHECK(ts, has_note(&fx, DIAG_E0324, "a function name is already a value"));
    CHECK(ts, has_note(&fx, DIAG_E0304, "a function value converts to another function type only on purpose"));
    CHECK(ts, has_note(&fx, DIAG_E0206, "to call the function value `f`"));
    CHECK(ts, has_note(&fx, DIAG_E0337, "`f` is a method") == false);
    compiler_free(&fx.c);
    /* fn <-> *void casts are not constants in a global initialiser */
    expect(ts,
           DECLS "HEY CHRISTMAS TREE g: *void YOU SET US UP I'M A COP YOU IDIOT(*void, add)\n" MAIN(""),
           "E0316:23");
    /* a qualified, void or opaque parameter in a fn type */
    expect(ts,
           DECLS
           "HEY CHRISTMAS TREE a: fn(const i32) void\n"   /* 23 */
           "HEY CHRISTMAS TREE b: fn(void) void\n"        /* 24 */
           "HEY CHRISTMAS TREE c: fn(Handle) void\n"      /* 25 */
           "HEY CHRISTMAS TREE d: fn() Handle\n"          /* 26 */
           "HEY CHRISTMAS TREE e: fn() const i32\n"       /* 27 */
           MAIN(""),
           "E0340:23 E0307:24 E0322:25 E0322:26 E0340:27");
}

static void test_opaque(TestState *ts) {
    Fixture fx;
    fx_run(ts, &fx,
           DECLS
           "LISTEN TO ME VERY CAREFULLY f(h: Handle) GIVE THESE PEOPLE AIR Handle\n" /* 23 */
           "    I'LL BE BACK h\n"
           "HASTA LA VISTA, BABY\n"
           MAIN("HEY CHRISTMAS TREE g: *Handle\n"                             /* 27 */
                "HEY CHRISTMAS TREE v: Handle\n"                              /* 28 */
                "TALK TO THE HAND PUMPING IRON(Handle), @align_of(Handle)\n"  /* 29 x2 */
                "TALK TO THE HAND g.x\n"                                      /* 30 */
                "HEY CHRISTMAS TREE d YOU SET US UP OPEN YOUR MIND g\n"       /* 31 */
                "HEY CHRISTMAS TREE e YOU SET US UP g[1]\n"                   /* 32 */
                "HEY CHRISTMAS TREE f2 YOU SET US UP g GET UP 1\n"            /* 33 */
                "HEY CHRISTMAS TREE s YOU SET US UP g[0:1]\n"                 /* 34 */
                "HEY CHRISTMAS TREE a YOU SET US UP REMEMBER IT FOR YOU WHOLESALE(Handle)\n" /* 35 */
                "HEY CHRISTMAS TREE l YOU SET US UP Handle{}\n"               /* 36 */
                "IT'S TURBO TIME g\n"                                         /* 37 */
                "GET TO THE CHOPPER g GET DOWN 1\n"                           /* 38 */
                "TALK TO THE HAND @offset_of(Handle, x)\n"                    /* 39 */
                "HEY CHRISTMAS TREE ok: []*Handle\n"
                "HEY CHRISTMAS TREE ok2: **Handle YOU SET US UP SARAH CONNOR g\n"
                "TALK TO THE HAND g YOU ARE NOT YOU YOU ARE ME @PLAIN ZERO, I'M A COP YOU IDIOT(*void, g)\n"
                "YOU'VE JUST BEEN ERASED g\n"));
    CHECK_STR(ts, codes(&fx),
              "E0322:23 E0322:23 E0322:28 E0322:29 E0322:29 E0322:30 E0322:31 E0322:32 E0322:33 E0322:34 E0322:35 "
              "E0322:36 E0322:37 E0322:38 E0322:39");
    CHECK(ts, has_note(&fx, DIAG_E0322, "`Handle` is declared opaque"));
    CHECK_STR(ts, msg_of(&fx, DIAG_E0322), "opaque record `Handle` cannot be used by value (as a parameter)");
    compiler_free(&fx.c);
    /* the M5 exit golden's shape: an opaque record line then a global */
    expect(ts,
           "I'M A FRIEND OF SARAH CONNOR I'M A CYBERNETIC ORGANISM FILE\n"
           "HEY CHRISTMAS TREE g: *FILE\n"
           "I'M A FRIEND OF SARAH CONNOR WE'RE TWINS U\n"
           "HEY CHRISTMAS TREE u: *U YOU SET US UP @PLAIN ZERO\n"
           MAIN("TALK TO THE HAND g YOU ARE NOT YOU YOU ARE ME @PLAIN ZERO\n"),
           "");
}

#define PACKED_DECLS                                \
    "I'M A CYBERNETIC ORGANISM In\n"   /* 1 */      \
    "    HEY CHRISTMAS TREE x: i32\n"                \
    "LIVING TISSUE OVER A METAL ENDOSKELETON\n"      \
    "@packed\n"                        /* 4 */       \
    "I'M A CYBERNETIC ORGANISM P\n"                  \
    "    HEY CHRISTMAS TREE a: u8\n"                 \
    "    HEY CHRISTMAS TREE b: u32\n"                \
    "    HEY CHRISTMAS TREE arr: [4]u8\n"            \
    "    HEY CHRISTMAS TREE in: In\n"                \
    "    HEY CHRISTMAS TREE p: *In\n"  /* 10 */      \
    "LIVING TISSUE OVER A METAL ENDOSKELETON\n"      \
    "LISTEN TO ME VERY CAREFULLY take(s: []u8)\n"    \
    "HASTA LA VISTA, BABY\n"           /* 13 */

static void test_packed(TestState *ts) {
    Fixture fx;
    /* reading, writing, compound assignment, ++, a pointer field's pointee */
    expect(ts,
           PACKED_DECLS
           MAIN("HEY CHRISTMAS TREE v: P\n"
                "GET TO THE CHOPPER v.b HERE IS MY INVITATION 7\n"
                "GET TO THE CHOPPER v.arr[1] GET UP 2\n"
                "IT'S TURBO TIME v.in.x\n"
                "HEY CHRISTMAS TREE i: In\n"
                "GET TO THE CHOPPER v.p HERE IS MY INVITATION SARAH CONNOR i\n"
                "HEY CHRISTMAS TREE ok: *i32 YOU SET US UP SARAH CONNOR v.p.x\n"
                "HEY CHRISTMAS TREE copy YOU SET US UP v.arr\n"
                "DO IT NOW take(copy)\n"
                "TALK TO THE HAND v.b, v.arr[1], v.in.x\n"),
           "");
    fx_run(ts, &fx,
           PACKED_DECLS
           MAIN("HEY CHRISTMAS TREE v: P\n"                                    /* 15 */
                "HEY CHRISTMAS TREE a YOU SET US UP SARAH CONNOR v.b\n"        /* 16 */
                "HEY CHRISTMAS TREE b YOU SET US UP &v.arr[2]\n"               /* 17 */
                "HEY CHRISTMAS TREE c YOU SET US UP &v.in.x\n"                 /* 18 */
                "DO IT NOW take(v.arr)\n"                                      /* 19 */
                "HEY CHRISTMAS TREE d YOU SET US UP v.arr[0:2]\n"              /* 20 */
                "HEY CHRISTMAS TREE pv: *P YOU SET US UP SARAH CONNOR v\n"
                "HEY CHRISTMAS TREE e YOU SET US UP &pv.b\n"                   /* 22 */
                "HEY CHRISTMAS TREE f: []u8 YOU SET US UP I'M A COP YOU IDIOT([]u8, v.arr)\n")); /* 23 */
    CHECK_STR(ts, codes(&fx), "E0323:16 E0323:17 E0323:18 E0323:19 E0323:20 E0323:22 E0323:23");
    CHECK_STR(ts, msg_of(&fx, DIAG_E0323), "cannot take the address of `v.b`: it lies in the `@packed` record `P`");
    CHECK(ts, has_note(&fx, DIAG_E0323, "`P` is `@packed` here"));
    CHECK(ts, has_note(&fx, DIAG_E0323, "copy the field into a local first"));
    CHECK_STR(ts, pos_of(&fx, DIAG_E0323), "16:36");
    compiler_free(&fx.c);
    /* @align: a constant power of two 1..4096, at least the natural
     * alignment (fields of @packed records excepted) */
    expect(ts,
           "I'M A CYBERNETIC ORGANISM Q\n"           /* 1 */
           "    @align(2)\n"                         /* 2 */
           "    HEY CHRISTMAS TREE d: i64\n"
           "    @align(3)\n"                         /* 4 */
           "    HEY CHRISTMAS TREE e: i64\n"
           "    @align(8192)\n"                      /* 6 */
           "    HEY CHRISTMAS TREE f: i64\n"
           "    @align(@NO PROBLEMO)\n"              /* 8 */
           "    HEY CHRISTMAS TREE g: i64\n"
           "LIVING TISSUE OVER A METAL ENDOSKELETON\n"
           "@align(2)\n"                             /* 11 */
           "I'M A CYBERNETIC ORGANISM R\n"
           "    HEY CHRISTMAS TREE d: i64\n"
           "LIVING TISSUE OVER A METAL ENDOSKELETON\n"
           "@packed\n"
           "@align(2)\n"                             /* 16: fine (packed) */
           "I'M A CYBERNETIC ORGANISM S\n"
           "    @align(2)\n"                         /* 18: fine (packed) */
           "    HEY CHRISTMAS TREE d: i64\n"
           "LIVING TISSUE OVER A METAL ENDOSKELETON\n"
           "@align(2)\n"                             /* 21 */
           "HEY CHRISTMAS TREE g: i32\n"
           "HEY CHRISTMAS TREE n: i32 YOU SET US UP 8\n"
           MAIN("@align(n)\n"                        /* 25: not constant */
                "HEY CHRISTMAS TREE l: i32\n"
                "@align(64)\n"
                "HEY CHRISTMAS TREE ok: [3]u8\n"),
           "E0342:2 E0342:4 E0342:6 E0342:8 E0342:11 E0342:21 E0316:25");
    fx_run(ts, &fx,
           "@align(64)\nI'M A CYBERNETIC ORGANISM A\n    HEY CHRISTMAS TREE a: u8\nLIVING TISSUE OVER A METAL ENDOSKELETON\n"
           "@align(16)\nHEY CHRISTMAS TREE g: i32\n"
           MAIN("@align(128)\nHEY CHRISTMAS TREE l: A\n"));
    CHECK_STR(ts, codes(&fx), "");
    if (fx.sema_ok) {
        const Type *a = rec_named(&fx, "A");
        CHECK(ts, a && a->align == 64 && a->size == 64);
        CHECK(ts, fx.m->globals[0]->var.attrs.align_value == 16);
        CHECK(ts, fx.m->decls[0]->func.body.stmts[0]->decl.attrs.align_value == 128);
        check_m5(ts, &fx);
    }
    compiler_free(&fx.c);
}

static void test_layout_constants(TestState *ts) {
    Fixture fx;
    /* PUMPING IRON / @align_of / @offset_of are usize constants in every
     * const context */
    fx_run(ts, &fx,
           "I'M A CYBERNETIC ORGANISM In\n    HEY CHRISTMAS TREE a: u8\n    HEY CHRISTMAS TREE b: f64\n"
           "LIVING TISSUE OVER A METAL ENDOSKELETON\n"
           "I'M A CYBERNETIC ORGANISM Out\n    HEY CHRISTMAS TREE k: u16\n    HEY CHRISTMAS TREE in: In\n"
           "    WE'RE TWINS\n        HEY CHRISTMAS TREE u: u8\n        HEY CHRISTMAS TREE v: u32\n    WE'RE BASICALLY THE SAME\n"
           "LIVING TISSUE OVER A METAL ENDOSKELETON\n"
           "IT CAN'T BE BARGAINED WITH OFF: usize YOU SET US UP @offset_of(Out, in.b)\n"
           "HEY CHRISTMAS TREE buf: [@align_of(Out) GET UP PUMPING IRON(In)]u8\n"
           MAIN("TALK TO THE HAND OFF, buf.len, @offset_of(Out, v), PUMPING IRON(Out), @align_of(fn() void)\n"
                "WHO IS YOUR DADDY AND WHAT DOES HE DO PUMPING IRON(In)\n"
                "MY DAD IS @offset_of(Out, in)\n"
                "MY DAD IS 8\n"
                "STOP WHINING\n"));
    CHECK_STR(ts, codes(&fx), "E0415:19");
    compiler_free(&fx.c);
    fx_run(ts, &fx,
           "I'M A CYBERNETIC ORGANISM In\n    HEY CHRISTMAS TREE a: u8\n    HEY CHRISTMAS TREE b: f64\n"
           "LIVING TISSUE OVER A METAL ENDOSKELETON\n"
           "I'M A CYBERNETIC ORGANISM Out\n    HEY CHRISTMAS TREE k: u16\n    HEY CHRISTMAS TREE in: In\n"
           "    WE'RE TWINS\n        HEY CHRISTMAS TREE u: u8\n        HEY CHRISTMAS TREE v: u32\n    WE'RE BASICALLY THE SAME\n"
           "LIVING TISSUE OVER A METAL ENDOSKELETON\n"
           "IT CAN'T BE BARGAINED WITH OFF: usize YOU SET US UP @offset_of(Out, in.b)\n"
           "HEY CHRISTMAS TREE buf: [@align_of(Out) GET UP PUMPING IRON(In)]u8\n"
           MAIN("TALK TO THE HAND OFF, buf.len, @offset_of(Out, v), PUMPING IRON(Out), @align_of(fn() void)\n"));
    CHECK_STR(ts, codes(&fx), "");
    if (fx.sema_ok) {
        const VarDecl *off = &fx.m->globals[0]->var, *buf = &fx.m->globals[1]->var;
        CHECK(ts, off->init->cv.known && off->init->cv.bits == 16);
        CHECK(ts, type_is_array(type_unqual(buf->sym->type)) && type_unqual(buf->sym->type)->count == 24);
        check_m5(ts, &fx);
    }
    compiler_free(&fx.c);
    expect(ts,
           DMAIN("TALK TO THE HAND @offset_of(i32, x)\n"           /* 24 */
                 "TALK TO THE HAND @offset_of(Point, z)\n"         /* 25 */
                 "TALK TO THE HAND @offset_of(Point, x.y)\n"       /* 26 */
                 "TALK TO THE HAND @offset_of(Holder, h.x)\n"      /* 27 */
                 "TALK TO THE HAND @align_of(void)\n"),            /* 28 */
           "E0343:24 E0343:25 E0343:26 E0343:27 E0307:28");
}

static void test_names(TestState *ts) {
    Fixture fx;
    fx_run(ts, &fx,
           DECLS
           "LISTEN TO ME VERY CAREFULLY f(Point: i32)\n"            /* 23 */
           "HASTA LA VISTA, BABY\n"
           MAIN("HEY CHRISTMAS TREE Mood: i32\n"                     /* 26 */
                "TWO WEEKS Bits FROM 0 UNTIL 2\n"                   /* 27 */
                "CHILL\n"
                "TALK TO THE HAND Mood\n"                           /* 29: the poisoned local */
                "TALK TO THE HAND Point GET UP 1\n"                 /* 30: E0219 */
                "GET TO THE CHOPPER Op HERE IS MY INVITATION 1\n"   /* 31: E0219 */
                "TALK TO THE HAND Point.x, Mood, Mood GET UP 1\n"));  /* 32: E0219 (Point only) */
    /* one cause, one error: the E0217 locals are declared poisoned, so
     * their uses report nothing more */
    CHECK_STR(ts, codes(&fx), "E0217:23 E0217:26 E0217:27 E0219:30 E0219:31 E0219:32");
    CHECK(ts, has_note(&fx, DIAG_E0217, "type `Point` declared here"));
    compiler_free(&fx.c);
    fx_run(ts, &fx, DMAIN("TALK TO THE HAND Mood\n"));
    CHECK_STR(ts, codes(&fx), "E0219:24");
    CHECK(ts, has_note(&fx, DIAG_E0219, "name one of its members: `Mood.CALM`"));
    compiler_free(&fx.c);
    /* a type name is never a value in the value namespace, but a local
     * shadows nothing: E0219 for a typedef too */
    expect(ts, DMAIN("HEY CHRISTMAS TREE x YOU SET US UP Op\n"), "E0219:24");
}

static void test_globals(TestState *ts) {
    expect(ts,
           DECLS
           "HEY CHRISTMAS TREE n: i32 YOU SET US UP 4\n"                                  /* 23 */
           "HEY CHRISTMAS TREE p: Point YOU SET US UP {1, 2}\n"
           "HEY CHRISTMAS TREE q YOU SET US UP Point{y: K}\n"
           "IT CAN'T BE BARGAINED WITH K: i32 YOU SET US UP 9\n"
           "HEY CHRISTMAS TREE pn: *i32 YOU SET US UP SARAH CONNOR p.y\n"
           "HEY CHRISTMAS TREE arr: [2]Point YOU SET US UP {{1}, Point{2, 3}}\n"
           "HEY CHRISTMAS TREE pa: *i32 YOU SET US UP &arr[1].y\n"
           "HEY CHRISTMAS TREE fv YOU SET US UP add\n"
           "HEY CHRISTMAS TREE m: Mood YOU SET US UP I'M A COP YOU IDIOT(Mood, 3)\n"
           "HEY CHRISTMAS TREE b: Bits YOU SET US UP {u: 7}\n"
           "HEY CHRISTMAS TREE z: Point YOU SET US UP @PLAIN ZERO\n"
           MAIN("TALK TO THE HAND p.x, q.y, OPEN YOUR MIND pn, OPEN YOUR MIND pa, fv(1, 2), m, b.u, z.x\n"),
           "");
    expect(ts,
           DECLS
           "HEY CHRISTMAS TREE n: i32 YOU SET US UP 4\n"                 /* 23 */
           "HEY CHRISTMAS TREE p: Point YOU SET US UP {n GET UP 1}\n"    /* 24: E0316 */
           "HEY CHRISTMAS TREE q YOU SET US UP o\n"                      /* 25: E0316 */
           "HEY CHRISTMAS TREE r: i32 YOU SET US UP o.x\n"               /* 26: E0316 */
           "HEY CHRISTMAS TREE s: Op YOU SET US UP I'M A COP YOU IDIOT(Op, I'M A COP YOU IDIOT(*void, 0))\n" /* 27 */
           "IT CAN'T BE BARGAINED WITH K: Point YOU SET US UP {1, 2}\n"              /* 28: E0199 */
           "IT CAN'T BE BARGAINED WITH F YOU SET US UP add\n"                        /* 29: E0199 */
           "HEY CHRISTMAS TREE o: Point\n"
           MAIN(""),
           "E0316:24 E0316:25 E0316:26 E0316:27 E0199:28 E0199:29");
}

/* Long chains must not recurse: 10^4 typedefs, records holding each other by
 * value, a member chain, and a 10^4-long typedef cycle. */
static void test_deep(TestState *ts) {
    enum { N = 10000 };
    StrBuf sb;
    Arena a;
    Fixture fx;
    int i;
    arena_init(&a, 0);
    strbuf_init(&sb, &a);
    for (i = 0; i < N; i++) strbuf_printf(&sb, "IF I'M NOT ME THEN WHO THE HELL AM I T%d: T%d\n", i, i + 1);
    strbuf_printf(&sb, "IF I'M NOT ME THEN WHO THE HELL AM I T%d: *R0\n", N);
    for (i = 0; i < N; i++)
        strbuf_printf(&sb, "I'M A CYBERNETIC ORGANISM R%d\n    HEY CHRISTMAS TREE v: R%d\n    HEY CHRISTMAS TREE p: T0\n"
                           "LIVING TISSUE OVER A METAL ENDOSKELETON\n",
                      i, i + 1);
    strbuf_printf(&sb, "I'M A CYBERNETIC ORGANISM R%d\n    HEY CHRISTMAS TREE v: i8\nLIVING TISSUE OVER A METAL "
                       "ENDOSKELETON\n",
                  N);
    strbuf_puts(&sb, "IT'S SHOWTIME\nHEY CHRISTMAS TREE r: R0\nTALK TO THE HAND r");
    for (i = 0; i < 900; i++) strbuf_puts(&sb, ".v");
    strbuf_puts(&sb, ".p YOU ARE NOT YOU YOU ARE ME @PLAIN ZERO, PUMPING IRON(R0)\nYOU HAVE BEEN TERMINATED\n");
    fx_run(ts, &fx, strbuf_cstr(&sb));
    CHECK_STR(ts, codes(&fx), "");
    if (fx.sema_ok) {
        const Type *r0 = rec_named(&fx, "R0");
        CHECK(ts, r0 && r0->size == (uint64_t)N * 8u + 8u && r0->align == 8);
        CHECK(ts, type_is_ptr(rec_named(&fx, "T0")) && type_unqual(rec_named(&fx, "T0")->elem) == r0);
    }
    compiler_free(&fx.c);
    /* a 10^4-long alias cycle: one E0314 */
    strbuf_init(&sb, &a);
    for (i = 0; i < N; i++) strbuf_printf(&sb, "IF I'M NOT ME THEN WHO THE HELL AM I C%d: *C%d\n", i, (i + 1) % N);
    strbuf_puts(&sb, MAIN("HEY CHRISTMAS TREE x: C5\n"));
    fx_run(ts, &fx, strbuf_cstr(&sb));
    CHECK_STR(ts, codes(&fx), "E0314:1");
    compiler_free(&fx.c);
    arena_free(&a);
}

/* The notes and helps of diagnostics found in review: each must point at
 * code that would actually compile. */
static void test_review_helps(TestState *ts) {
    Fixture fx;
    /* an untyped constant cast to an enum: named for the enum, the help
     * wraps through the base type */
    fx_run(ts, &fx,
           "CRUSH YOUR ENEMIES Small: i8\n    A\nHEAR THE LAMENTATION OF THEIR WOMEN\n"
           MAIN("HEY CHRISTMAS TREE s: Small YOU SET US UP I'M A COP YOU IDIOT(Small, 300)\n"));
    CHECK_STR(ts, codes(&fx), "E0310:5");
    CHECK_STR(ts, msg_of(&fx, DIAG_E0310), "integer constant `300` does not fit in `i8`, the base type of enum `Small`");
    CHECK(ts, has_note(&fx, DIAG_E0310, "to wrap it on purpose, convert through the base type: "
                                        "`I'M A COP YOU IDIOT(Small, I'M A COP YOU IDIOT(i8, 300))`"));
    compiler_free(&fx.c);
    /* the auto-increment overflow suggests the next wider base of the same
     * signedness, nothing past 64 bits */
    fx_run(ts, &fx,
           "CRUSH YOUR ENEMIES U: u8\n    A YOU SET US UP 255\n    B\nHEAR THE LAMENTATION OF THEIR WOMEN\n"
           "CRUSH YOUR ENEMIES G: u64\n    A YOU SET US UP 18446744073709551615\n    B\n"
           "HEAR THE LAMENTATION OF THEIR WOMEN\n" MAIN(""));
    CHECK_STR(ts, codes(&fx), "E0310:3 E0310:7");
    CHECK(ts, has_note(&fx, DIAG_E0310, "give it a value with `YOU SET US UP`, or use a wider base type: "
                                        "`CRUSH YOUR ENEMIES U: u16`"));
    compiler_free(&fx.c);
    fx_run(ts, &fx,
           "CRUSH YOUR ENEMIES F: i64\n    A YOU SET US UP 9223372036854775807\n    B\n"
           "HEAR THE LAMENTATION OF THEIR WOMEN\n" MAIN(""));
    CHECK_STR(ts, codes(&fx), "E0310:3");
    CHECK(ts, has_note(&fx, DIAG_E0310, "give it a value with `YOU SET US UP` (no integer type is wider than `i64`)"));
    compiler_free(&fx.c);
    /* a member access on an enum value: the type-qualified help only for a
     * real member */
    fx_run(ts, &fx, DMAIN("HEY CHRISTMAS TREE m: Mood\nTALK TO THE HAND m.len\nTALK TO THE HAND m.ANGRY\n"));
    CHECK_STR(ts, codes(&fx), "E0334:25 E0334:26");
    CHECK(ts, has_note(&fx, DIAG_E0334, "an enum value has no members; `Mood` has no member `len` either"));
    CHECK(ts, !has_note(&fx, DIAG_E0334, "enum members are named through the type: `Mood.len`"));
    compiler_free(&fx.c);
    fx_run(ts, &fx, DMAIN("HEY CHRISTMAS TREE m: Mood\nTALK TO THE HAND m.ANGRY\n"));
    CHECK(ts, has_note(&fx, DIAG_E0334, "enum members are named through the type: `Mood.ANGRY`"));
    compiler_free(&fx.c);
    /* a function value of the wrong fn type: where the types differ, never
     * "call it" (its value is what was meant) */
    fx_run(ts, &fx,
           "LISTEN TO ME VERY CAREFULLY id(x: i32) GIVE THESE PEOPLE AIR i32\n    I'LL BE BACK x\n"
           "HASTA LA VISTA, BABY\n"
           "LISTEN TO ME VERY CAREFULLY two(x: i32, y: i32) GIVE THESE PEOPLE AIR i32\n    I'LL BE BACK x\n"
           "HASTA LA VISTA, BABY\n"
           MAIN("HEY CHRISTMAS TREE g: fn(i64) i32 YOU SET US UP id\n"));
    CHECK_STR(ts, codes(&fx), "E0302:8");
    CHECK(ts, has_note(&fx, DIAG_E0302, "parameter 1 of `id` is `i32`, `fn(i64) i32` wants `i64`"));
    CHECK(ts, !has_note(&fx, DIAG_E0302, "`id` is a method; its name alone"));
    compiler_free(&fx.c);
    fx_run(ts, &fx,
           "LISTEN TO ME VERY CAREFULLY two(x: i32, y: i32) GIVE THESE PEOPLE AIR i32\n    I'LL BE BACK x\n"
           "HASTA LA VISTA, BABY\n"
           MAIN("HEY CHRISTMAS TREE g: fn(i32) i32 YOU SET US UP two\n"
                "HEY CHRISTMAS TREE h: fn(i32, i32) i64 YOU SET US UP two\n"
                "HEY CHRISTMAS TREE i: i32 YOU SET US UP two\n"));
    CHECK_STR(ts, codes(&fx), "E0302:5 E0302:6 E0302:7");
    CHECK(ts, has_note(&fx, DIAG_E0302, "`two` takes 2 parameters, `fn(i32) i32` takes 1"));
    compiler_free(&fx.c);
    fx_run(ts, &fx,
           "LISTEN TO ME VERY CAREFULLY two(x: i32, y: i32) GIVE THESE PEOPLE AIR i32\n    I'LL BE BACK x\n"
           "HASTA LA VISTA, BABY\n"
           MAIN("HEY CHRISTMAS TREE i: i32 YOU SET US UP two\n"));
    CHECK(ts, has_note(&fx, DIAG_E0302, "`two` is a method; its name alone is a function value (call it: `two(...)`)"));
    compiler_free(&fx.c);
    /* printing a void function value: no "print what it returns" */
    fx_run(ts, &fx, "LISTEN TO ME VERY CAREFULLY f()\nHASTA LA VISTA, BABY\n" MAIN("TALK TO THE HAND f\n"));
    CHECK_STR(ts, codes(&fx), "E0337:4");
    CHECK(ts, !has_note(&fx, DIAG_E0337, "to print what it returns"));
    compiler_free(&fx.c);
    /* E0305 lists the type universe (M6: with the C types and `q.T`) */
    fx_run(ts, &fx, MAIN("HEY CHRISTMAS TREE r: Qqqqqqqq\n"));
    CHECK(ts, has_note(&fx, DIAG_E0305, "the types are i8 i16 i32 i64 isize u8 u16 u32 u64 usize, int (= i32), bool, "
                                        "f32, f64, str, the C types c_char c_schar c_uchar c_short c_ushort c_int "
                                        "c_uint c_long c_ulong c_longlong c_ulonglong c_size c_ssize c_ptrdiff "
                                        "c_float c_double c_va_list, the records, unions, enums and typedefs "
                                        "declared at the top level (another module's as `q.T`), and *T, [N]T, []T "
                                        "and fn(A) R built from them"));
    compiler_free(&fx.c);
    /* one cause, one error: an undeclared enum named in a type and as
     * `Mood.A` is reported once, whichever comes first (exit audit) */
    fx_run(ts, &fx, MAIN("HEY CHRISTMAS TREE e: Mood\nTALK TO THE HAND Mood.A\n"
                         "HEY CHRISTMAS TREE f: i32 YOU SET US UP I'M A COP YOU IDIOT(i32, Mood.B)\n"));
    CHECK_STR(ts, codes(&fx), "E0305:2");
    compiler_free(&fx.c);
    fx_run(ts, &fx, MAIN("TALK TO THE HAND Mood.A\nHEY CHRISTMAS TREE e: Mood\nTALK TO THE HAND Mood.B\n"));
    CHECK_STR(ts, codes(&fx), "E0202:2 E0202:4");
    compiler_free(&fx.c);
    fx_run(ts, &fx,
           "HEY CHRISTMAS TREE g: Mood\n"
           "LISTEN TO ME VERY CAREFULLY f(m: Mood)\n    TALK TO THE HAND Mood.A\nHASTA LA VISTA, BABY\n" MAIN(""));
    CHECK_STR(ts, codes(&fx), "E0305:1 E0305:2");
    compiler_free(&fx.c);
    /* ...but a VALUE named like the unknown type still gets its members
     * checked (and the unknown type its own E0305) */
    fx_run(ts, &fx, MAIN("HEY CHRISTMAS TREE e: Mood\nHEY CHRISTMAS TREE Mood: i32\nTALK TO THE HAND Mood.A\n"));
    CHECK_STR(ts, codes(&fx), "E0305:2 E0334:4");
    compiler_free(&fx.c);
    fx_run(ts, &fx, "HEY CHRISTMAS TREE Mood: i32\n"
                    MAIN("HEY CHRISTMAS TREE e: Moood\nTALK TO THE HAND Mood.A\n"));
    CHECK_STR(ts, codes(&fx), "E0305:3 E0334:4");
    compiler_free(&fx.c);
    /* W0205's help says which call form reaches which name (exit audit) */
    fx_run(ts, &fx,
           "LISTEN TO ME VERY CAREFULLY twice\nI NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE x\n"
           "GIVE THESE PEOPLE AIR\n    I'LL BE BACK x + x\nHASTA LA VISTA, BABY\n"
           "LISTEN TO ME VERY CAREFULLY thrice(x: i32) GIVE THESE PEOPLE AIR i32\n    I'LL BE BACK x * 3\n"
           "HASTA LA VISTA, BABY\n"
           MAIN("HEY CHRISTMAS TREE twice: fn(i32) i32 YOU SET US UP thrice\n"));
    CHECK(ts, has_note(&fx, DIAG_W0205, "methods and variables live in separate namespaces: the legacy call "
                                        "`DO IT NOW twice a b` still calls the method, but the parenthesised call "
                                        "`twice(...)` uses normal scoping and refers to this declaration"));
    compiler_free(&fx.c);    /* M8 review: an enum member as a condition is not told to compare
     * itself with a member (a constant comparison); a variable still is */
    fx_run(ts, &fx, DMAIN("HEY CHRISTMAS TREE m: Mood\nTRUST ME Mood.ANGRY\n"));
    CHECK_STR(ts, codes(&fx), "E0306:25");
    CHECK(ts, has_note(&fx, DIAG_E0306, "`Mood.ANGRY` is a constant of `Mood`, not a truth value; compare a value "
                                        "of type `Mood` with it: `x YOU ARE NOT YOU YOU ARE ME Mood.ANGRY`"));
    CHECK(ts, !has_note(&fx, DIAG_E0306, "compare it with a member"));
    compiler_free(&fx.c);
    fx_run(ts, &fx, DMAIN("HEY CHRISTMAS TREE m: Mood\nTRUST ME m\n"));
    CHECK(ts, has_note(&fx, DIAG_E0306, "compare it with a member: `m IT'S NOT A TUMOR Mood.CALM`"));
    compiler_free(&fx.c);
    /* M8 review: E0203 for an extern and a function of one name is at the
     * later of the two, the note at the earlier, in either order */
    {
        const char *srcs[2] = {"I'M A FRIEND OF SARAH CONNOR g()\nLISTEN TO ME VERY CAREFULLY g()\n"
                               "HASTA LA VISTA, BABY\n" MAIN(""),
                               "LISTEN TO ME VERY CAREFULLY g()\nHASTA LA VISTA, BABY\n"
                               "I'M A FRIEND OF SARAH CONNOR g()\n" MAIN("")};
        const char *want[2] = {"2:29", "3:30"};
        uint32_t note_lo[2] = {29, 28}; /* `g` of the earlier declaration (0-based) */
        int k;
        for (k = 0; k < 2; k++) {
            const Diagnostic *d;
            fx_run(ts, &fx, srcs[k]);
            CHECK_STR(ts, pos_of(&fx, DIAG_E0203), want[k]);
            d = first_diag(&fx, DIAG_E0203);
            CHECK(ts, d && vec_len(d->notes) >= 1 && d->notes[0].span.lo == note_lo[k] &&
                          strncmp(d->notes[0].msg, "`g` first declared here", 23) == 0);
            compiler_free(&fx.c);
        }
    }
}

int main(void) {
    TestState ts = {0, 0};
    test_layout(&ts);
    test_collect(&ts);
    test_records(&ts);
    test_cycles(&ts);
    test_typedefs(&ts);
    test_enums(&ts);
    test_fields(&ts);
    test_literals(&ts);
    test_heap(&ts);
    test_values(&ts);
    test_functions(&ts);
    test_opaque(&ts);
    test_packed(&ts);
    test_layout_constants(&ts);
    test_names(&ts);
    test_globals(&ts);
    test_deep(&ts);
    test_review_helps(&ts);
    printf("test_sema_m5: %d checks, %d failures\n", ts.checks, ts.failures);
    return ts.failures ? 1 : 0;
}
