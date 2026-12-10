/* flow.c - pass 3, legacy subset (§4.6): the implicit `return 1`.
 *
 * 1.x ended every value-returning method with ICONST_1 / IRETURN
 * (MethodNode.generate), so falling off the end returned 1. That is kept:
 * when the end of a GIVE THESE PEOPLE AIR method is reachable,
 * FuncDecl.implicit_return is set and W0502 is reported at HASTA LA VISTA,
 * BABY. Reachability is structural: a block's end is unreachable once one
 * of its statements is I'LL BE BACK or an if/else whose two branches both
 * end unreachable. A while loop never makes the end unreachable (not even
 * STICK AROUND @NO PROBLEMO), and main never gets the warning.
 * (Unreachable-code warnings and goto/defer/break legality join in M2+.)
 *
 * Pass 4 (--std=t1 only), below: the 1.x class-load verdict (W0506).
 */
#include <string.h>

#include "sema/sema_internal.h"
#include "util/vec.h"

/* The else-if arm that is the whole else block of `st`, or NULL. */
static const Stmt *else_if_arm(const Stmt *st) {
    const Block *b = &st->if_.else_block;
    if (!st->if_.has_else || vec_len(b->stmts) != 1) return NULL;
    return b->stmts[0]->kind == STMT_IF && b->stmts[0]->if_.is_else_if ? b->stmts[0] : NULL;
}

static bool stmt_terminates(const Stmt *st) {
    if (!st) return false;
    switch (st->kind) {
    case STMT_RETURN:
        return true;
    case STMT_IF:
        /* an else-if chain terminates when every arm and the final else do;
         * walked iteratively (the arms nest in the AST, not in the source) */
        for (;;) {
            const Stmt *next;
            if (!st->if_.has_else || !sema_block_terminates(&st->if_.then_block)) return false;
            next = else_if_arm(st);
            if (!next) return sema_block_terminates(&st->if_.else_block);
            st = next;
        }
    default:
        return false;
    }
}

bool sema_block_terminates(const Block *b) {
    size_t i;
    for (i = 0; i < vec_len(b->stmts); i++) {
        if (stmt_terminates(b->stmts[i])) return true;
    }
    return false;
}

void sema_flow_func(Sema *s, Decl *d) {
    FuncDecl *f = &d->func;
    Diagnostic *dg;
    Span at;
    f->implicit_return = false;
    if (d->kind != DECL_FUNC || !f->returns_value) return;
    if (sema_block_terminates(&f->body)) return;
    f->implicit_return = true;
    at = span_is_none(f->close_span) ? f->open_span : f->close_span;
    dg = diag_report(&s->c->diag, DIAG_W0502, at,
                     "method `%s` can reach `HASTA LA VISTA, BABY` without `I'LL BE BACK`: it returns 1 there "
                     "(ArnoldC 1.x behaviour)",
                     sema_func_name(d));
    diag_note(&s->c->diag, dg, f->returns_span, "`%s` returns a value (`GIVE THESE PEOPLE AIR`)", sema_func_name(d));
    diag_help(&s->c->diag, dg, "end the method with `I'LL BE BACK <value>`");
}

/* ==== --std=t1: the 1.x JVM's class-load verdict ================================
 *
 * 1.x (the Scala nodes in legacy-jvm/.../ast/) wrote Java 7 class files with
 * ClassWriter(0) and hand-made stack-map frames, and the JVM's type-checking
 * verifier checks the whole class when it is loaded, before main runs. Every
 * F_FULL frame lists ALL the variables the method's single symbol table holds
 * at that point of code generation as ints, so a variable declared in an if
 * branch or a loop body is listed by a frame that some path reaches with the
 * variable unassigned, and the class is rejected (VerifyError: no output,
 * exit status 1). §1.1 asks --std=t1 to reproduce that statically; this
 * pass replays 1.x's code generation for every method and runs the
 * verifier's rules over it:
 *
 *   code      DeclareIntNode: putVariable (next slot), value, ISTORE.
 *             AssignVariableNode: the chain, ISTORE. Chains fold left; per
 *             step (EqualTo / GreaterThan / And / Or) the exact jumps,
 *             labels and frames of those nodes. ConditionNode: cond, IFEQ F,
 *             then, GOTO C, F: F_FULL(size), else, GOTO C, C: F_SAME.
 *             WhileNode: S: F_FULL(size), cond, IFEQ E, body, GOTO S,
 *             E: F_SAME. CallMethodNode: args, INVOKESTATIC, ISTORE | POP.
 *             ReturnNode: value, (I)RETURN, F_SAME. Methods end with RETURN
 *             or ICONST_1/IRETURN; main with RETURN.
 *   frames    F_FULL n: slots 0..n-1 int, the rest unset. F_SAME(1): the
 *             locals of the previous frame (or of the method's initial
 *             frame: its int parameters; [String[]] for main(String[])).
 *   verifier  straight through the code: a jump must reach its label's frame
 *             with locals assignable to it (unset is only assignable to
 *             unset; an int slot to int or unset; the String[] argument of
 *             main only to unset), falling into a frame likewise, and after
 *             a jump or return the state is the next frame; ILOAD needs an
 *             int; slots and arguments stay under 1.x's visitMaxs(100, 100).
 *   ASM       a second frame at the same bytecode offset (STICK AROUND right
 *             after the end of a block or a return) is an
 *             IllegalStateException in ASM 3.3.1: the jar crashed.
 *   main      every method named `main` had the JVM signature main(String[])
 *             (V): calling it, or returning a value from it, is a VerifyError.
 * The first failure (methods in source order) becomes m->load_failure with
 * W0506; the generated executable then exits 1 before running anything.
 * Pending the frozen jar goldens (§8 M1), this is our reading of the 1.x
 * code generator, as is gen_legacy's jar-safety model.
 */
typedef enum JType { JT_TOP = 0, JT_INT, JT_REF } JType;

typedef enum JInsnKind {
    JI_OP,     /* any instruction without effect on locals or control */
    JI_LOAD,   /* ILOAD slot */
    JI_STORE,  /* ISTORE slot */
    JI_IF,     /* conditional jump to label */
    JI_GOTO,   /* GOTO label */
    JI_RETURN, /* RETURN / IRETURN */
    JI_FRAME   /* the stack-map frame `arg` at this offset (bound to a label) */
} JInsnKind;

typedef struct JInsn {
    JInsnKind kind;
    uint32_t arg;   /* slot, label or frame index */
    Span span;      /* source construct (messages) */
} JInsn;

#define JVM_MAX_LOCALS 100u /* MethodNode / MainMethodNode: visitMaxs(100, 100) */
#define JVM_MAX_STACK 100u

typedef struct JvmSim {
    Sema *s;
    const Decl *fn;
    JInsn *code;          /* vec */
    uint8_t **frames;     /* vec of vec<JType>: frame locals */
    uint32_t *label_frame;/* vec: frame index of each label (UINT32_MAX: unbound) */
    uint8_t *initial;     /* vec<JType>: the method's initial frame */
    Map slots;            /* StrId -> uint32_t * slot */
    StrId *slot_names;    /* vec, by slot */
    Span *slot_spans;     /* vec, by slot */
    uint32_t size;        /* symbol table size: declared names so far */
    Span *frame_spans;    /* vec, by frame: the construct that emitted it */
    bool bytes_since_frame;
    const char *fail;     /* first failure (code generation), or NULL */
    Span fail_span;
    bool fail_scoping;    /* the failure is a variable declared in a block */
} JvmSim;

static void jv_fail(JvmSim *v, Span span, const char *msg) {
    if (v->fail) return;
    v->fail = msg;
    v->fail_span = span;
}

static void jv_emit(JvmSim *v, JInsnKind kind, uint32_t arg, Span span) {
    JInsn in;
    in.kind = kind;
    in.arg = arg;
    in.span = span;
    vec_push(&v->s->c->arena, v->code, in);
    if (kind != JI_FRAME) v->bytes_since_frame = true;
}

static uint32_t jv_label(JvmSim *v) {
    vec_push(&v->s->c->arena, v->label_frame, UINT32_MAX);
    return (uint32_t)vec_len(v->label_frame) - 1;
}

/* visitLabel(label); visitFrame(full ? F_FULL size : F_SAME/F_SAME1). */
static void jv_bind(JvmSim *v, uint32_t label, bool full, Span span) {
    Arena *a = &v->s->c->arena;
    uint8_t *locals = NULL;
    size_t i;
    if (vec_len(v->frames) > 0 && !v->bytes_since_frame) {
        jv_fail(v, span,
                "ASM 3.3.1 could not write the class: two stack-map frames at the same bytecode offset "
                "(`STICK AROUND` right after the end of a block or a return)");
    }
    if (full) {
        for (i = 0; i < v->size; i++) vec_push(a, locals, (uint8_t)JT_INT);
    } else {
        const uint8_t *prev = vec_len(v->frames) ? vec_last(v->frames) : v->initial;
        for (i = 0; i < vec_len(prev); i++) vec_push(a, locals, prev[i]);
    }
    vec_push(a, v->frames, locals);
    vec_push(a, v->frame_spans, span);
    v->label_frame[label] = (uint32_t)vec_len(v->frames) - 1;
    jv_emit(v, JI_FRAME, (uint32_t)vec_len(v->frames) - 1, span);
    v->bytes_since_frame = false;
}

static uint32_t jv_put(JvmSim *v, StrId name, Span span) {
    uint32_t *slot = ARENA_NEW(&v->s->c->arena, uint32_t);
    *slot = v->size++;
    map_put(&v->slots, name, slot);
    vec_push(&v->s->c->arena, v->slot_names, name);
    vec_push(&v->s->c->arena, v->slot_spans, span);
    return *slot;
}

/* Sema wraps operands in EXPR_CONV (e.g. a condition converted to bool);
 * the JVM code is that of the operand itself. */
static const Expr *jv_unconv(const Expr *e) {
    while (e && e->kind == EXPR_CONV) e = e->conv.operand;
    return e;
}

static uint32_t jv_slot(JvmSim *v, const Expr *name) {
    uint32_t *slot = name && name->kind == EXPR_NAME ? (uint32_t *)map_get(&v->slots, name->name.name) : NULL;
    return slot ? *slot : UINT32_MAX; /* sema resolved every name; UINT32_MAX never happens */
}

static void jv_operand(JvmSim *v, const Expr *e) {
    e = jv_unconv(e);
    if (e && e->kind == EXPR_NAME) jv_emit(v, JI_LOAD, jv_slot(v, e), e->span);
    else jv_emit(v, JI_OP, 0, e ? e->span : span_none()); /* SIPUSH */
}

/* One chain step after the accumulated value (EqualToNode, GreaterThanNode,
 * AndNode, OrNode, the arithmetic nodes). */
static void jv_step(JvmSim *v, const ChainStep *st) {
    uint32_t l1, lc;
    switch (st->op) {
    case BIN_EQ: /* op2, IF_ICMPNE ne, 1, GOTO c, ne: FULL, 0, c: SAME1 */
        jv_operand(v, st->operand);
        l1 = jv_label(v);
        lc = jv_label(v);
        jv_emit(v, JI_IF, l1, st->span);
        jv_emit(v, JI_OP, 0, st->span);
        jv_emit(v, JI_GOTO, lc, st->span);
        jv_bind(v, l1, true, st->span);
        jv_emit(v, JI_OP, 0, st->span);
        jv_bind(v, lc, false, st->span);
        return;
    case BIN_GT: /* op2, IF_ICMPGT gt, 0, GOTO c, gt: FULL, 1, GOTO c, c: SAME1 */
        jv_operand(v, st->operand);
        l1 = jv_label(v);
        lc = jv_label(v);
        jv_emit(v, JI_IF, l1, st->span);
        jv_emit(v, JI_OP, 0, st->span);
        jv_emit(v, JI_GOTO, lc, st->span);
        jv_bind(v, l1, true, st->span);
        jv_emit(v, JI_OP, 0, st->span);
        jv_emit(v, JI_GOTO, lc, st->span);
        jv_bind(v, lc, false, st->span);
        return;
    case BIN_LAND: /* IFEQ f, op2, IFEQ f, 1, GOTO c, f: FULL, 0, GOTO c, c: SAME1 */
    case BIN_LOR:  /* IFNE t, op2, IFNE t, 0, GOTO c, t: FULL, 1, GOTO c, c: SAME1 */
        l1 = jv_label(v);
        lc = jv_label(v);
        jv_emit(v, JI_IF, l1, st->span);
        jv_operand(v, st->operand);
        jv_emit(v, JI_IF, l1, st->span);
        jv_emit(v, JI_OP, 0, st->span);
        jv_emit(v, JI_GOTO, lc, st->span);
        jv_bind(v, l1, true, st->span);
        jv_emit(v, JI_OP, 0, st->span);
        jv_emit(v, JI_GOTO, lc, st->span);
        jv_bind(v, lc, false, st->span);
        return;
    default: /* IADD ISUB IMUL IDIV IREM */
        jv_operand(v, st->operand);
        jv_emit(v, JI_OP, 0, st->span);
        return;
    }
}

static void jv_block(JvmSim *v, const Block *b);

static void jv_stmt(JvmSim *v, const Stmt *st) {
    size_t i;
    uint32_t l1, l2;
    switch (st->kind) {
    case STMT_DECL: {
        uint32_t slot = jv_put(v, st->decl.name.name, st->decl.name.span);
        jv_operand(v, st->decl.init);
        jv_emit(v, JI_STORE, slot, st->span);
        return;
    }
    case STMT_ASSIGN:
        if (st->assign.value && st->assign.value->kind == EXPR_CHAIN) {
            const Expr *ch = st->assign.value;
            jv_operand(v, ch->chain.init);
            for (i = 0; i < vec_len(ch->chain.steps); i++) jv_step(v, &ch->chain.steps[i]);
        }
        jv_emit(v, JI_STORE, jv_slot(v, st->assign.target), st->span);
        return;
    case STMT_PRINT:
        jv_emit(v, JI_OP, 0, st->span); /* GETSTATIC System.out */
        for (i = 0; i < vec_len(st->print.args); i++)
            if (st->print.args[i]->kind != EXPR_STRING) jv_operand(v, st->print.args[i]);
        jv_emit(v, JI_OP, 0, st->span); /* println */
        return;
    case STMT_IF:
        jv_operand(v, st->if_.cond);
        l1 = jv_label(v);
        l2 = jv_label(v);
        jv_emit(v, JI_IF, l1, st->span);
        jv_block(v, &st->if_.then_block);
        jv_emit(v, JI_GOTO, l2, st->span);
        jv_bind(v, l1, true,
                st->if_.has_else && !span_is_none(st->if_.else_span) ? st->if_.else_span
                : span_is_none(st->if_.end_span)                     ? st->span
                                                                     : st->if_.end_span);
        if (st->if_.has_else) jv_block(v, &st->if_.else_block);
        jv_emit(v, JI_GOTO, l2, st->span);
        jv_bind(v, l2, false, span_is_none(st->if_.end_span) ? st->span : st->if_.end_span);
        return;
    case STMT_WHILE:
        l1 = jv_label(v);
        l2 = jv_label(v);
        jv_bind(v, l1, true, st->span);
        jv_operand(v, st->while_.cond);
        jv_emit(v, JI_IF, l2, st->span);
        jv_block(v, &st->while_.body);
        jv_emit(v, JI_GOTO, l1, st->span);
        jv_bind(v, l2, false, span_is_none(st->while_.end_span) ? st->span : st->while_.end_span);
        return;
    case STMT_CALL:
        if (st->call.call && st->call.call->kind == EXPR_CALL) {
            const Expr *call = st->call.call;
            const Symbol *fn = call->call.callee ? call->call.callee->sym : NULL;
            for (i = 0; i < vec_len(call->call.args); i++) jv_operand(v, call->call.args[i]);
            if (vec_len(call->call.args) > JVM_MAX_STACK)
                jv_fail(v, call->span, "VerifyError: a call passes more than 100 arguments (1.x's visitMaxs(100, 100))");
            if (fn && fn->name && strcmp(fn->name, "main") == 0)
                jv_fail(v, call->span,
                        "VerifyError: `DO IT NOW main` calls the JVM method main(String[]) without a String[]");
            jv_emit(v, JI_OP, 0, st->span); /* INVOKESTATIC */
            if (st->call.target) jv_emit(v, JI_STORE, jv_slot(v, st->call.target), st->span);
            else if (fn && symbol_returns_value(fn)) jv_emit(v, JI_OP, 0, st->span); /* POP */
        } else {
            jv_emit(v, JI_OP, 0, st->span); /* new Scanner(System.in).nextInt() */
            if (st->call.target) jv_emit(v, JI_STORE, jv_slot(v, st->call.target), st->span);
        }
        return;
    case STMT_RETURN:
        if (st->ret.value) jv_operand(v, st->ret.value);
        jv_emit(v, JI_RETURN, 0, st->span);
        jv_bind(v, jv_label(v), false, st->span);
        return;
    case STMT_ERROR:
        return;
    }
}

static void jv_block(JvmSim *v, const Block *b) {
    size_t i;
    for (i = 0; i < vec_len(b->stmts); i++) jv_stmt(v, b->stmts[i]);
}

static const char *jv_type_name(uint8_t t) {
    return t == JT_REF ? "holds main's String[] argument" : "is unassigned";
}

/* The name of slot i for messages. */
static const char *jv_slot_desc(JvmSim *v, uint32_t slot) {
    if (slot < vec_len(v->slot_names) && v->slot_names[slot])
        return arena_printf(&v->s->c->arena, "`%s`", v->slot_names[slot]);
    return arena_printf(&v->s->c->arena, "local slot %u", (unsigned)slot);
}

/* Is the current state assignable to frame `fi`? `jump`: the state is at a
 * jump to it (else: falling into it). Records the first bad slot. */
static bool jv_assignable(JvmSim *v, const uint8_t *state, uint32_t fi, Span span, bool jump) {
    const uint8_t *f = v->frames[fi];
    size_t i, n = vec_len(state) > vec_len(f) ? vec_len(state) : vec_len(f);
    LineCol lc = v->s->m->src ? source_line_col(v->s->m->src, v->frame_spans[fi].lo) : (LineCol){0, 0};
    for (i = 0; i < n; i++) {
        uint8_t have = i < vec_len(state) ? state[i] : (uint8_t)JT_TOP;
        uint8_t want = i < vec_len(f) ? f[i] : (uint8_t)JT_TOP;
        const char *name;
        if (want == JT_TOP || have == want) continue;
        name = jv_slot_desc(v, (uint32_t)i);
        jv_fail(v, span,
                arena_printf(&v->s->c->arena,
                             "VerifyError: %s the stack-map frame of line %u, which lists %s as an int, but %s %s %s",
                             jump ? "this jump reaches" : "the code falls into", (unsigned)lc.line, name, name,
                             jv_type_name(have), jump ? "here" : "on that path"));
        v->fail_scoping = true;
        return false;
    }
    return true;
}

static void jv_verify(JvmSim *v) {
    Arena *a = &v->s->c->arena;
    uint8_t *state = NULL;
    bool reachable = true;
    size_t i, k;
    for (k = 0; k < vec_len(v->initial); k++) vec_push(a, state, v->initial[k]);
    for (i = 0; i < vec_len(v->code) && !v->fail; i++) {
        const JInsn *in = &v->code[i];
        const uint8_t *f;
        if (in->kind == JI_FRAME) {
            f = v->frames[in->arg];
            if (reachable && !jv_assignable(v, state, in->arg, in->span, false)) return;
            vec_clear(state);
            for (k = 0; k < vec_len(f); k++) vec_push(a, state, f[k]);
            reachable = true;
            continue;
        }
        if (!reachable) {
            jv_fail(v, in->span, "VerifyError: code after a jump or return without a stack-map frame");
            return;
        }
        switch (in->kind) {
        case JI_LOAD:
            if (in->arg >= JVM_MAX_LOCALS) {
                jv_fail(v, in->span, "VerifyError: more than 100 local variables (1.x's visitMaxs(100, 100))");
                return;
            }
            if (in->arg >= vec_len(state) || state[in->arg] != JT_INT) {
                uint8_t have = in->arg < vec_len(state) ? state[in->arg] : (uint8_t)JT_TOP;
                jv_fail(v, in->span,
                        arena_printf(a, "VerifyError: %s is read here on a path where it %s",
                                     jv_slot_desc(v, in->arg), jv_type_name(have)));
                v->fail_scoping = true;
                return;
            }
            break;
        case JI_STORE:
            if (in->arg >= JVM_MAX_LOCALS) {
                jv_fail(v, in->span, "VerifyError: more than 100 local variables (1.x's visitMaxs(100, 100))");
                return;
            }
            while (vec_len(state) <= in->arg) vec_push(a, state, (uint8_t)JT_TOP);
            state[in->arg] = JT_INT;
            break;
        case JI_IF:
        case JI_GOTO:
            if (!jv_assignable(v, state, v->label_frame[in->arg], in->span, true)) return;
            if (in->kind == JI_GOTO) reachable = false;
            break;
        case JI_RETURN:
            reachable = false;
            break;
        default:
            break;
        }
    }
}

/* Replay one function; returns its failure (or NULL). */
static const char *jv_function(Sema *s, const Decl *d, Span *span, bool *scoping) {
    JvmSim v;
    const FuncDecl *f = &d->func;
    bool jvm_main = d->kind == DECL_MAIN || (f->name.name && strcmp(f->name.name, "main") == 0);
    size_t i;
    memset(&v, 0, sizeof v);
    v.s = s;
    v.fn = d;
    map_init(&v.slots, &s->c->arena);
    if (jvm_main) {
        vec_push(&s->c->arena, v.initial, (uint8_t)JT_REF); /* main(String[]) */
    } else {
        for (i = 0; i < vec_len(f->params); i++) vec_push(&s->c->arena, v.initial, (uint8_t)JT_INT);
    }
    if (vec_len(f->params) > JVM_MAX_LOCALS)
        jv_fail(&v, f->open_span, "VerifyError: more than 100 parameters (1.x's visitMaxs(100, 100))");
    if (d->kind == DECL_FUNC && jvm_main && f->returns_value)
        jv_fail(&v, f->returns_span,
                "VerifyError: method `main` returns a value, but 1.x declared every `main` as `void main(String[])`");
    for (i = 0; i < vec_len(f->params); i++) jv_put(&v, f->params[i].name.name, f->params[i].name.span);
    jv_block(&v, &f->body);
    /* MethodNode / MainMethodNode end: RETURN, or ICONST_1 IRETURN */
    if (d->kind == DECL_FUNC && f->returns_value) jv_emit(&v, JI_OP, 0, f->close_span);
    jv_emit(&v, JI_RETURN, 0, f->close_span);
    if (!v.fail) jv_verify(&v);
    *span = v.fail_span;
    *scoping = v.fail_scoping;
    return v.fail;
}

void sema_legacy_verify(Sema *s) {
    AstModule *m = s->m;
    size_t i;
    Diagnostic *dg;
    bool scoping = false;
    if (!s->d.t1 || m->load_failure) return;
    for (i = 0; i < vec_len(m->decls); i++) {
        Span span = span_none();
        const char *why = jv_function(s, m->decls[i], &span, &scoping);
        if (!why) continue;
        m->load_failure = why;
        m->load_failure_span = span_is_none(span) ? m->decls[i]->func.open_span : span;
        break;
    }
    if (!m->load_failure) return;
    dg = diag_report(&s->c->diag, DIAG_W0506, m->load_failure_span,
                     "under --std=t1 this program exits with status 1 before running: ArnoldC 1.x could not run it");
    diag_primary_label(&s->c->diag, dg, "here");
    diag_note(&s->c->diag, dg, span_none(), "%s", m->load_failure);
    if (scoping)
        diag_help(&s->c->diag, dg,
                  "the default dialect runs this program; for --std=t1 (and the 1.x jar), declare every variable at "
                  "the top of its method, before its first `BECAUSE I'M GOING TO SAY PLEASE` or `STICK AROUND`");
    else
        diag_help(&s->c->diag, dg, "the default dialect runs this program");
}
