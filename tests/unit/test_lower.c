/* test_lower.c - unit tests for lowering (src/lir/lower.c, lower_expr.c),
 * the LIR dump, C emission and the runtime (runtime/arnold_rt.c).
 *
 * The programs are built as HAND-ANNOTATED ASTs (exactly what sema_check
 * promises lowering, sema.h G1-G8 and S1-S12), so lowering is tested
 * independently of the parser and sema. Every program also has its ArnoldC
 * source text: the builder takes its spans from that text, and
 * test_pipeline() runs the legacy texts through parse_module + sema_check and
 * requires the identical LIR (test_m2_pipeline runs M2 texts end to end).
 *
 * M2: typed expressions (EXPR): i8 arithmetic without promotion (narrow
 * temps), shifts with counts of their own type, && with a checked division
 * on the right (branches), ternary, compound assignment (load, rhs, store),
 * IT'S TURBO TIME, casts and @min, multi-argument prints (all arguments
 * evaluated first), WHISPER TO THE HAND, stderr prints, else-if, and the
 * division panic with its column. The operator matrix (LIR built directly)
 * compiles every operator at every width with boundary values under UBSan
 * and compares with 128-bit reference arithmetic.
 *
 *   - LIR dumps: the chain fold (one temp per step, each with its line),
 *     comparisons / KNOCK KNOCK / CONSIDER THAT A DIVORCE as (conv i32 bool),
 *     if/else and while labels, calls with and without MARS targets,
 *     read-int with and without a target, the implicit `return 1`,
 *     same-named locals of sibling blocks ($x#1, a_l<id>_x in C);
 *   - end to end: the emitted C is compiled with
 *     `cc -std=c11 -Wall -Wextra -Wpedantic -Werror -O2` and, when available,
 *     -fsanitize=undefined (no -fwrapv: wrapping must not rely on it),
 *     linked with the real embedded runtime and run: wrapping arithmetic,
 *     JVM division and remainder signs, 0/1 comparisons and logic, int
 *     truthiness, methods and recursion, division-by-zero panics (stdout
 *     flushed, message with the step's line, exit 1), and the read-int
 *     grammar of §4.11 on good and bad input.
 * M3 (sections 11-13 and the M3 pipeline): a hand-annotated control-flow
 * program (typed functions, a global read before a call that writes it,
 * counting loop with a switch holding continue and a labelled break,
 * do-while and while-step continue targets, main's exit status), float
 * programs built directly in LIR (printing goldens, IEEE arithmetic, fmod,
 * comparisons, conversions, float globals with non-finite initialisers, a
 * bool switch, I WON'T BE BACK, the C shape of all of it), the saturating
 * float -> integer matrix against a 128-bit reference, and M3 sources run
 * end to end (calls with side effects, counting-loop edges, switch inside
 * every loop kind, floats). The runtime is linked with -lm (fmod).
 * M4 and M5: see the sections below (M5: records, enums, fn values and
 * layout, part of it on hand-built LIR, the rest through the front end).
 * M7: statics and run-time str panics on hand-built LIR, defers, gotos,
 * for-in and the expansion bounds through the front end (section "M7").
 * The compile-and-run parts are skipped with a note when no cc works.
 */
#if !defined(_POSIX_C_SOURCE) || _POSIX_C_SOURCE < 200809L
#undef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE /* mkdtemp */
#endif

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "compiler.h"
#include "diag/diag.h"
#include "driver/rtcache.h"
#include "emit/emit.h"
#include "front/ast.h"
#include "front/parse.h"
#include "lir/lir.h"
#include "sema/comptime.h"
#include "sema/scope.h"
#include "sema/sema.h"
#include "sema/types.h"
#include "util/strbuf.h"
#include "util/vec.h"

#include "../../runtime/arnold_rt_api.h" /* AR_PANIC_* (LIR_PANIC_* must match) */

typedef struct TestState {
    int checks;
    int failures;
    int skipped;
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

/* ==== AST builder ===========================================================
 * Spans come from the program's source text: ln(line) is the whole line,
 * tok(line) its last word (where the parser puts atoms and declared names). */

#define MAX_DEPTH 16

typedef struct B {
    Compiler c;
    const SourceFile *src;
    AstModule *m;
    Decl *d;                  /* current function */
    Block *stack[MAX_DEPTH];  /* open blocks; top = where statements go */
    int depth;
} B;

static void b_init(B *b, const char *path, const char *text) {
    Options o;
    options_init(&o);
    o.plain = true;
    o.color = COLOR_NEVER;
    o.error_limit = 0;
    memset(b, 0, sizeof *b);
    compiler_init(&b->c, &o);
    b->src = source_add(&b->c.sources, path, text, strlen(text));
    b->m = ARENA_NEW(&b->c.arena, AstModule);
    b->m->src = b->src;
}

static Span ln(B *b, unsigned line) {
    uint32_t lo, hi;
    if (line == 0 || line > b->src->line_count) {
        fprintf(stderr, "test_lower: bad line %u\n", line);
        abort();
    }
    lo = b->src->line_starts[line - 1];
    hi = lo;
    while (hi < b->src->len && b->src->text[hi] != '\n') hi++;
    return span_make(b->src->id, lo, hi);
}

static Span tok(B *b, unsigned line) {
    Span s = ln(b, line);
    uint32_t hi = s.hi, lo;
    while (hi > s.lo && (b->src->text[hi - 1] == ' ' || b->src->text[hi - 1] == '\t')) hi--;
    lo = hi;
    while (lo > s.lo && b->src->text[lo - 1] != ' ' && b->src->text[lo - 1] != '\t') lo--;
    return span_make(s.file, lo, hi);
}

static StrId nm(B *b, const char *s) { return compiler_intern(&b->c, s, strlen(s)); }

static Block *cur(B *b) { return b->stack[b->depth - 1]; }

static void push_block(B *b, Block *blk, unsigned line) {
    if (b->depth >= MAX_DEPTH) abort();
    blk->span = ln(b, line);
    blk->scope_id = (uint32_t)b->depth + 1;
    b->stack[b->depth++] = blk;
}

static Stmt *add_stmt(B *b, StmtKind k, unsigned line) {
    Stmt *s = ast_new_stmt(&b->c.arena, k, ln(b, line));
    vec_push(&b->c.arena, cur(b)->stmts, s);
    return s;
}

/* ---- declarations ---- */

static Decl *b_main(B *b, unsigned open) {
    Decl *d = ast_new_decl(&b->c.arena, DECL_MAIN, ln(b, open));
    d->func.name.span = ln(b, open);
    d->func.open_span = ln(b, open);
    vec_push(&b->c.arena, b->m->decls, d);
    if (!b->m->main) b->m->main = d;
    b->d = d;
    b->depth = 0;
    push_block(b, &d->func.body, open);
    return d;
}

static Decl *b_method(B *b, const char *name, bool returns_value, unsigned open) {
    Decl *d = ast_new_decl(&b->c.arena, DECL_FUNC, ln(b, open));
    Symbol *fs = ARENA_NEW(&b->c.arena, Symbol);
    d->func.name.name = nm(b, name);
    d->func.name.span = tok(b, open);
    d->func.returns_value = returns_value;
    d->func.legacy_header = true;
    d->func.open_span = ln(b, open);
    fs->kind = SYM_FUNC;
    fs->name = d->func.name.name;
    fs->decl_span = d->func.name.span;
    fs->index = (uint32_t)vec_len(b->m->decls);
    fs->owner = d;
    d->func.sym = fs;
    vec_push(&b->c.arena, b->m->decls, d);
    b->d = d;
    b->depth = 0;
    push_block(b, &d->func.body, open);
    return d;
}

static void b_end_func(B *b, unsigned close) {
    b->d->func.close_span = ln(b, close);
    b->d->func.body.span = span_join(b->d->func.open_span, ln(b, close));
    b->depth = 0;
}

static Symbol *new_local(B *b, SymbolKind k, const char *name, unsigned line) {
    Symbol *s = ARENA_NEW(&b->c.arena, Symbol);
    s->kind = k;
    s->name = nm(b, name);
    s->decl_span = tok(b, line);
    s->index = (uint32_t)vec_len(b->d->func.locals);
    s->scope_id = cur(b)->scope_id;
    s->owner = b->d;
    vec_push(&b->c.arena, b->d->func.locals, s);
    return s;
}

static Symbol *b_param(B *b, const char *name, unsigned line) {
    Param p;
    memset(&p, 0, sizeof p);
    p.name.name = nm(b, name);
    p.name.span = tok(b, line);
    p.span = ln(b, line);
    p.sym = new_local(b, SYM_PARAM, name, line);
    vec_push(&b->c.arena, b->d->func.params, p);
    return p.sym;
}

static void b_returns(B *b, unsigned line) { b->d->func.returns_span = ln(b, line); }

/* ---- expressions ---- */

static Expr *e_int(B *b, unsigned line, int64_t v) {
    Expr *e = ast_new_expr(&b->c.arena, EXPR_INT, tok(b, line));
    e->int_lit.negative = v < 0;
    e->int_lit.magnitude = v < 0 ? (uint64_t)0 - (uint64_t)v : (uint64_t)v;
    e->int_lit.value = v;
    return e;
}

static Expr *e_bool(B *b, unsigned line, bool v) {
    Expr *e = ast_new_expr(&b->c.arena, EXPR_BOOL, ln(b, line));
    e->bool_lit.value = v;
    return e;
}

static Expr *e_var(B *b, unsigned line, Symbol *sym) {
    Expr *e = ast_new_expr(&b->c.arena, EXPR_NAME, tok(b, line));
    e->name.name = sym->name;
    e->name.span = e->span;
    e->sym = sym;
    return e;
}

static Expr *e_str(B *b, unsigned line, const char *s) {
    Expr *e = ast_new_expr(&b->c.arena, EXPR_STRING, ln(b, line));
    e->str_lit.bytes = nm(b, s);
    e->str_lit.len = strlen(s);
    return e;
}

/* ---- statements ---- */

/* HEY CHRISTMAS TREE name (line) / YOU SET US UP init (init line); init may be NULL */
static Symbol *s_decl(B *b, unsigned line, const char *name, Expr *init) {
    Stmt *s = add_stmt(b, STMT_DECL, line);
    s->decl.name.name = nm(b, name);
    s->decl.name.span = tok(b, line);
    s->decl.init = init;
    s->decl.init_next_line = true;
    s->decl.sym = new_local(b, SYM_VAR, name, line);
    s->decl.sym->decl_stmt = s;
    return s->decl.sym;
}

/* GET TO THE CHOPPER target (line) / HERE IS MY INVITATION init; steps added with s_step */
static Stmt *s_chain(B *b, unsigned line, Symbol *target, Expr *init) {
    Stmt *s = add_stmt(b, STMT_ASSIGN, line);
    Expr *ch = ast_new_expr(&b->c.arena, EXPR_CHAIN, ln(b, line));
    s->assign.form = ASSIGN_CHAIN;
    s->assign.target = e_var(b, line, target);
    ch->chain.init = init;
    s->assign.value = ch;
    return s;
}

static void s_step(B *b, Stmt *chain, BinOp op, unsigned line, Expr *operand) {
    ChainStep st;
    st.op = op;
    st.op_span = ln(b, line);
    st.operand = operand;
    st.span = ln(b, line);
    vec_push(&b->c.arena, chain->assign.value->chain.steps, st);
}

static void s_chain_end(B *b, Stmt *chain, unsigned line) {
    chain->assign.end_span = ln(b, line);
    chain->assign.value->span = span_join(chain->span, ln(b, line));
}

static void s_print(B *b, unsigned line, Expr *arg) {
    Stmt *s = add_stmt(b, STMT_PRINT, line);
    s->print.kind = PRINT_LINE;
    vec_push(&b->c.arena, s->print.args, arg);
}

static Stmt *s_if(B *b, unsigned line, Expr *cond) {
    Stmt *s = add_stmt(b, STMT_IF, line);
    s->if_.cond = cond;
    push_block(b, &s->if_.then_block, line);
    return s;
}

static void s_else(B *b, Stmt *s, unsigned line) {
    b->depth--;
    s->if_.has_else = true;
    s->if_.else_span = ln(b, line);
    push_block(b, &s->if_.else_block, line);
}

static void s_endif(B *b, Stmt *s, unsigned line) {
    b->depth--;
    s->if_.end_span = ln(b, line);
}

static Stmt *s_while(B *b, unsigned line, Expr *cond) {
    Stmt *s = add_stmt(b, STMT_WHILE, line);
    s->while_.cond = cond;
    push_block(b, &s->while_.body, line);
    return s;
}

static void s_endwhile(B *b, Stmt *s, unsigned line) {
    b->depth--;
    s->while_.end_span = ln(b, line);
}

/* [GET YOUR ASS TO MARS target (line)] DO IT NOW callee args... (call_line) */
static void s_call(B *b, unsigned line, Symbol *target, unsigned call_line, Decl *callee, int nargs, ...) {
    Stmt *s = add_stmt(b, STMT_CALL, line);
    Expr *call = ast_new_expr(&b->c.arena, EXPR_CALL, ln(b, call_line));
    Expr *cn = ast_new_expr(&b->c.arena, EXPR_NAME, ln(b, call_line));
    va_list ap;
    int i;
    cn->name.name = callee->func.name.name;
    cn->name.span = cn->span;
    cn->sym = callee->func.sym;
    call->call.form = CALL_LEGACY;
    call->call.callee = cn;
    va_start(ap, nargs);
    for (i = 0; i < nargs; i++) vec_push(&b->c.arena, call->call.args, va_arg(ap, Expr *));
    va_end(ap);
    if (target) {
        s->call.target = e_var(b, line, target);
        s->call.mars_span = ln(b, line);
    }
    s->call.call = call;
}

/* [GET YOUR ASS TO MARS target (line) / DO IT NOW] / I WANT TO ASK YOU ... (read_line) */
static void s_read(B *b, unsigned line, Symbol *target, unsigned read_line) {
    Stmt *s = add_stmt(b, STMT_CALL, line);
    if (target) {
        s->call.target = e_var(b, line, target);
        s->call.mars_span = ln(b, line);
    }
    s->call.call = ast_new_expr(&b->c.arena, EXPR_READ_INT, ln(b, read_line));
}

static void s_ret(B *b, unsigned line, Expr *v) {
    Stmt *s = add_stmt(b, STMT_RETURN, line);
    s->ret.value = v;
}

/* ==== expected LIR text ===================================================== */

typedef struct Want {
    StrBuf sb;
} Want;

static void w_init(Want *w, Arena *a) { strbuf_init(&w->sb, a); }

/* One instruction line: text padded to column 40, then "; line:col". */
static void w(Want *wt, unsigned line, unsigned col, const char *fmt, ...) {
    size_t start = wt->sb.len, used;
    va_list ap;
    va_start(ap, fmt);
    strbuf_vprintf(&wt->sb, fmt, ap);
    va_end(ap);
    used = wt->sb.len - start;
    if (line) {
        if (used < 40) strbuf_repeat(&wt->sb, ' ', 40 - used);
        else strbuf_push(&wt->sb, ' ');
        strbuf_printf(&wt->sb, "; %u:%u", line, col);
    }
    strbuf_push(&wt->sb, '\n');
}

static const char *lir_text(Compiler *c, const LProgram *p) {
    StrBuf sb;
    strbuf_init(&sb, &c->arena);
    lir_dump(p, &sb);
    return strbuf_cstr(&sb);
}

static const char *all_diags(Compiler *c) {
    StrBuf sb;
    size_t i;
    strbuf_init(&sb, &c->arena);
    for (i = 0; i < vec_len(c->diag.diags); i++) diag_render_human(&c->diag, c->diag.diags[i], &sb, false);
    return strbuf_cstr(&sb);
}

/* ==== compile-and-run environment ========================================== */

typedef struct Env {
    char dir[512];
    const char *cc;
    const char *san;     /* sanitizer flags for programs ("" if none) */
    bool have_cc;
    Arena a;
} Env;

static bool write_file(const char *path, const char *data, size_t len) {
    FILE *f = fopen(path, "wb");
    bool ok;
    if (!f) return false;
    ok = fwrite(data, 1, len, f) == len;
    return fclose(f) == 0 && ok;
}

static char *read_file(Arena *a, const char *path) {
    FILE *f = fopen(path, "rb");
    StrBuf sb;
    char buf[4096];
    size_t n;
    if (!f) return NULL;
    strbuf_init(&sb, a);
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) strbuf_append(&sb, buf, n);
    fclose(f);
    return (char *)strbuf_cstr(&sb);
}

static int run_cmd(const char *cmd) {
    int st = system(cmd);
    if (st == -1 || !WIFEXITED(st)) return -1;
    return WEXITSTATUS(st);
}

static bool build_runtime(Env *env, const char *san, const char *defs) {
    const char *cmd = arena_printf(&env->a,
                                   "cd '%s' && %s -std=c11 -Wall -Wextra -Wpedantic -Werror -O1 %s %s -c "
                                   "-o arnold_rt.o arnold_rt.c 2>rt.err && "
                                   "printf 'int main(void){return 0;}\\n' > probe.c && "
                                   "%s %s -o probe probe.c arnold_rt.o -lm 2>>rt.err && ./probe",
                                   env->dir, env->cc, san, defs, env->cc, san);
    return run_cmd(cmd) == 0;
}

static void env_init(Env *env) {
    const char *tmp = getenv("TMPDIR");
    const EmbeddedFile *api = embedded_find("runtime/arnold_rt_api.h");
    const EmbeddedFile *rt = embedded_find("runtime/arnold_rt.c");
    arena_init(&env->a, 0);
    env->cc = getenv("CC");
    if (!env->cc || !*env->cc) env->cc = "cc";
    env->san = "";
    env->have_cc = false;
    snprintf(env->dir, sizeof env->dir, "%s/test_lower.XXXXXX", tmp && *tmp ? tmp : "/tmp");
    if (!mkdtemp(env->dir)) {
        env->dir[0] = '\0';
        return;
    }
    if (!api || !rt) return;
    if (!write_file(arena_printf(&env->a, "%s/arnold_rt_api.h", env->dir), api->data, api->len)) return;
    if (!write_file(arena_printf(&env->a, "%s/arnold_rt.c", env->dir), rt->data, rt->len)) return;
    if (!getenv("TEST_LOWER_NO_UBSAN") &&
        build_runtime(env, "-fsanitize=undefined -fno-sanitize-recover=undefined", "-DAR_RT_SANITIZED")) {
        env->san = "-fsanitize=undefined -fno-sanitize-recover=undefined";
        env->have_cc = true;
    } else {
        env->have_cc = build_runtime(env, "", "");
    }
}

static void env_free(Env *env, bool keep) {
    if (env->dir[0] && !keep) {
        const char *cmd = arena_printf(&env->a, "rm -rf '%s'", env->dir);
        if (run_cmd(cmd) != 0) fprintf(stderr, "warning: could not remove %s\n", env->dir);
    }
    arena_free(&env->a);
}

typedef struct Exe {
    const char *path; /* NULL: not built */
} Exe;

/* Emit C for p, write <name>.c, compile it strictly (+ sanitizer) against the
 * runtime. Returns the C text (arena of c). */
static const char *build_opt(TestState *ts, Env *env, Compiler *c, const LProgram *p, const char *name, Exe *exe,
                             const char *opt);

static const char *build(TestState *ts, Env *env, Compiler *c, const LProgram *p, const char *name, Exe *exe) {
    return build_opt(ts, env, c, p, name, exe, "-O2");
}

/* M7: the same at another -O level (opt). */
static const char *build_opt(TestState *ts, Env *env, Compiler *c, const LProgram *p, const char *name, Exe *exe,
                             const char *opt) {
    StrBuf out;
    const char *c_path, *cmd;
    size_t ndiags = vec_len(c->diag.diags); /* earlier warnings are the caller's business */
    int rc;
    exe->path = NULL;
    strbuf_init(&out, &c->arena);
    CHECK(ts, emit_c_program(c, p, &out));
    if (vec_len(c->diag.diags) != ndiags) fprintf(stderr, "%s: unexpected diagnostics:\n%s\n", name, all_diags(c));
    CHECK(ts, vec_len(c->diag.diags) == ndiags);
    if (!env->have_cc) return strbuf_cstr(&out);
    c_path = arena_printf(&env->a, "%s/%s.c", env->dir, name);
    CHECK(ts, write_file(c_path, out.data, out.len));
    cmd = arena_printf(&env->a, "cd '%s' && %s -std=c11 -Wall -Wextra -Wpedantic -Werror %s %s -o '%s.exe' '%s.c' arnold_rt.o -lm",
                       env->dir, env->cc, opt, env->san, name, name);
    rc = run_cmd(cmd);
    if (rc != 0) fprintf(stderr, "%s: cc failed (C kept at %s)\n", name, c_path);
    CHECK(ts, rc == 0);
    if (rc == 0) exe->path = arena_printf(&env->a, "%s/%s.exe", env->dir, name);
    return strbuf_cstr(&out);
}

/* Run exe with `input` on stdin; compare stdout, the exit status and stderr
 * (want_err: exact text; NULL: must be empty). */
static void run_expect(TestState *ts, Env *env, const Exe *exe, const char *label, const char *input,
                       const char *want_out, int want_status, const char *want_err) {
    const char *in = arena_printf(&env->a, "%s/stdin.txt", env->dir);
    const char *out = arena_printf(&env->a, "%s/stdout.txt", env->dir);
    const char *err = arena_printf(&env->a, "%s/stderr.txt", env->dir);
    const char *got_out, *got_err;
    int st;
    if (!exe->path) return;
    CHECK(ts, write_file(in, input, strlen(input)));
    st = run_cmd(arena_printf(&env->a, "'%s' < '%s' > '%s' 2> '%s'", exe->path, in, out, err));
    got_out = read_file(&env->a, out);
    got_err = read_file(&env->a, err);
    if (st != want_status || !got_out || strcmp(got_out, want_out) != 0 || !got_err ||
        strcmp(got_err, want_err ? want_err : "") != 0) {
        fprintf(stderr, "run %s [%s]: status %d (want %d)\n--- stdout ---\n%s--- want ---\n%s--- stderr ---\n%s--- want ---\n%s---\n",
                label, input, st, want_status, got_out ? got_out : "(none)", want_out, got_err ? got_err : "(none)",
                want_err ? want_err : "");
    }
    CHECK(ts, st == want_status);
    CHECK(ts, got_out && strcmp(got_out, want_out) == 0);
    CHECK(ts, got_err && strcmp(got_err, want_err ? want_err : "") == 0);
}

/* ==== programs ================================================================
 * Each program is a source text plus a builder for its annotated AST. The
 * pipeline test parses the same text. */

typedef void (*BuildFn)(B *b);

typedef struct Program {
    const char *name;
    const char *text;
    BuildFn build;
} Program;

/* ---- 1. chain fold ------------------------------------------------------------ */

static const char CHAIN_SRC[] =
    "IT'S SHOWTIME\n"                  /* 1 */
    "HEY CHRISTMAS TREE x\n"           /* 2 */
    "YOU SET US UP 10\n"               /* 3 */
    "GET TO THE CHOPPER x\n"           /* 4 */
    "HERE IS MY INVITATION x\n"        /* 5 */
    "GET UP 5\n"                       /* 6 */
    "YOU'RE FIRED x\n"                 /* 7 */
    "HE HAD TO SPLIT -3\n"             /* 8 */
    "I LET HIM GO 4\n"                 /* 9 */
    "GET DOWN -7\n"                    /* 10 */
    "ENOUGH TALK\n"                    /* 11 */
    "TALK TO THE HAND x\n"             /* 12 */
    "YOU HAVE BEEN TERMINATED\n";      /* 13 */

static void chain_build(B *b) {
    Symbol *x;
    Stmt *ch;
    b_main(b, 1);
    x = s_decl(b, 2, "x", e_int(b, 3, 10));
    ch = s_chain(b, 4, x, e_var(b, 5, x));
    s_step(b, ch, BIN_ADD, 6, e_int(b, 6, 5));
    s_step(b, ch, BIN_MUL, 7, e_var(b, 7, x));
    s_step(b, ch, BIN_DIV, 8, e_int(b, 8, -3));
    s_step(b, ch, BIN_MOD, 9, e_int(b, 9, 4));
    s_step(b, ch, BIN_SUB, 10, e_int(b, 10, -7));
    s_chain_end(b, ch, 11);
    s_print(b, 12, e_var(b, 12, x));
    b_end_func(b, 13);
}

static const Program CHAIN = {"chain", CHAIN_SRC, chain_build};

static void chain_want(Want *wt) {
    w(wt, 1, 1, "func main() void");
    w(wt, 2, 20, "  local i32 $x");
    w(wt, 0, 0, "  temp %%t1 i32");
    w(wt, 0, 0, "  temp %%t2 i32");
    w(wt, 0, 0, "  temp %%t3 i32");
    w(wt, 0, 0, "  temp %%t4 i32");
    w(wt, 0, 0, "  temp %%t5 i32");
    w(wt, 0, 0, "  temp %%t6 i32");
    w(wt, 2, 1, "  set $x = (i32 10)");
    w(wt, 5, 23, "  set %%t1 = $x");
    w(wt, 6, 1, "  set %%t2 = (add i32 %%t1 (i32 5))");
    w(wt, 7, 1, "  set %%t3 = (mul i32 %%t2 $x)");
    w(wt, 8, 1, "  set %%t4 = (div i32 %%t3 (i32 -3))");
    w(wt, 9, 1, "  set %%t5 = (mod i32 %%t4 (i32 4))");
    w(wt, 10, 1, "  set %%t6 = (sub i32 %%t5 (i32 -7))");
    w(wt, 4, 1, "  set $x = %%t6");
    w(wt, 12, 1, "  print_int $x");
    w(wt, 12, 1, "  print_newline");
    w(wt, 13, 1, "  return");
}

/* ---- 2. comparisons and logic ---------------------------------------------- */

static const char LOGIC_SRC[] =
    "IT'S SHOWTIME\n"                      /* 1 */
    "HEY CHRISTMAS TREE a\n"               /* 2 */
    "YOU SET US UP 3\n"                    /* 3 */
    "HEY CHRISTMAS TREE b\n"               /* 4 */
    "YOU SET US UP @NO PROBLEMO\n"         /* 5 */
    "GET TO THE CHOPPER a\n"               /* 6 */
    "HERE IS MY INVITATION a\n"            /* 7 */
    "YOU ARE NOT YOU YOU ARE ME 3\n"       /* 8 */
    "KNOCK KNOCK b\n"                      /* 9 */
    "CONSIDER THAT A DIVORCE @I LIED\n"    /* 10 */
    "LET OFF SOME STEAM BENNET 0\n"        /* 11 */
    "ENOUGH TALK\n"                        /* 12 */
    "TALK TO THE HAND a\n"                 /* 13 */
    "TALK TO THE HAND @I LIED\n"           /* 14 */
    "YOU HAVE BEEN TERMINATED\n";          /* 15 */

static void logic_build(B *b) {
    Symbol *a, *bb;
    Stmt *ch;
    b_main(b, 1);
    a = s_decl(b, 2, "a", e_int(b, 3, 3));
    bb = s_decl(b, 4, "b", e_bool(b, 5, true));
    /* the bool atom's span: "@NO PROBLEMO" */
    ch = s_chain(b, 6, a, e_var(b, 7, a));
    s_step(b, ch, BIN_EQ, 8, e_int(b, 8, 3));
    s_step(b, ch, BIN_LAND, 9, e_var(b, 9, bb));
    s_step(b, ch, BIN_LOR, 10, e_bool(b, 10, false));
    s_step(b, ch, BIN_GT, 11, e_int(b, 11, 0));
    s_chain_end(b, ch, 12);
    s_print(b, 13, e_var(b, 13, a));
    s_print(b, 14, e_bool(b, 14, false));
    b_end_func(b, 15);
}

static const Program LOGIC = {"logic", LOGIC_SRC, logic_build};

static void logic_want(Want *wt) {
    w(wt, 1, 1, "func main() void");
    w(wt, 2, 20, "  local i32 $a");
    w(wt, 4, 20, "  local i32 $b");
    w(wt, 0, 0, "  temp %%t1 i32");
    w(wt, 0, 0, "  temp %%t2 i32");
    w(wt, 0, 0, "  temp %%t3 i32");
    w(wt, 0, 0, "  temp %%t4 i32");
    w(wt, 0, 0, "  temp %%t5 i32");
    w(wt, 2, 1, "  set $a = (i32 3)");
    w(wt, 4, 1, "  set $b = (i32 1)");
    w(wt, 7, 23, "  set %%t1 = $a");
    w(wt, 8, 1, "  set %%t2 = (conv i32 (eq bool %%t1 (i32 3)))");
    w(wt, 9, 1, "  set %%t3 = (conv i32 (land bool %%t2 $b))");
    w(wt, 10, 1, "  set %%t4 = (conv i32 (lor bool %%t3 (i32 0)))");
    w(wt, 11, 1, "  set %%t5 = (conv i32 (gt bool %%t4 (i32 0)))");
    w(wt, 6, 1, "  set $a = %%t5");
    w(wt, 13, 1, "  print_int $a");
    w(wt, 13, 1, "  print_newline");
    w(wt, 14, 1, "  print_int (i32 0)");
    w(wt, 14, 1, "  print_newline");
    w(wt, 15, 1, "  return");
}

/* ---- 3. control flow --------------------------------------------------------- */

static const char FLOW_SRC[] =
    "IT'S SHOWTIME\n"                            /* 1 */
    "HEY CHRISTMAS TREE n\n"                     /* 2 */
    "YOU SET US UP 3\n"                          /* 3 */
    "STICK AROUND n\n"                           /* 4 */
    "TALK TO THE HAND n\n"                       /* 5 */
    "GET TO THE CHOPPER n\n"                     /* 6 */
    "HERE IS MY INVITATION n\n"                  /* 7 */
    "GET DOWN 1\n"                               /* 8 */
    "ENOUGH TALK\n"                              /* 9 */
    "CHILL\n"                                    /* 10 */
    "BECAUSE I'M GOING TO SAY PLEASE n\n"        /* 11 */
    "TALK TO THE HAND \"zero is true?\"\n"       /* 12 */
    "YOU HAVE NO RESPECT FOR LOGIC\n"            /* 13 */
    "BECAUSE I'M GOING TO SAY PLEASE -1\n"       /* 14 */
    "TALK TO THE HAND \"-1 is true\"\n"          /* 15 */
    "BULLSHIT\n"                                 /* 16 */
    "TALK TO THE HAND \"-1 is false?\"\n"        /* 17 */
    "YOU HAVE NO RESPECT FOR LOGIC\n"            /* 18 */
    "YOU HAVE BEEN TERMINATED\n";                /* 19 */

static void flow_build(B *b) {
    Symbol *n;
    Stmt *wh, *i1, *i2, *ch;
    b_main(b, 1);
    n = s_decl(b, 2, "n", e_int(b, 3, 3));
    wh = s_while(b, 4, e_var(b, 4, n));
    s_print(b, 5, e_var(b, 5, n));
    ch = s_chain(b, 6, n, e_var(b, 7, n));
    s_step(b, ch, BIN_SUB, 8, e_int(b, 8, 1));
    s_chain_end(b, ch, 9);
    s_endwhile(b, wh, 10);
    i1 = s_if(b, 11, e_var(b, 11, n));
    s_print(b, 12, e_str(b, 12, "zero is true?"));
    s_endif(b, i1, 13);
    i2 = s_if(b, 14, e_int(b, 14, -1));
    s_print(b, 15, e_str(b, 15, "-1 is true"));
    s_else(b, i2, 16);
    s_print(b, 17, e_str(b, 17, "-1 is false?"));
    s_endif(b, i2, 18);
    b_end_func(b, 19);
}

static const Program FLOW = {"flow", FLOW_SRC, flow_build};

static void flow_want(Want *wt) {
    w(wt, 1, 1, "func main() void");
    w(wt, 2, 20, "  local i32 $n");
    w(wt, 0, 0, "  temp %%t1 i32");
    w(wt, 0, 0, "  temp %%t2 i32");
    w(wt, 2, 1, "  set $n = (i32 3)");
    w(wt, 4, 1, "  L1:");
    w(wt, 4, 1, "  branch $n L2 L3");
    w(wt, 4, 1, "  L2:");
    w(wt, 5, 1, "  print_int $n");
    w(wt, 5, 1, "  print_newline");
    w(wt, 7, 23, "  set %%t1 = $n");
    w(wt, 8, 1, "  set %%t2 = (sub i32 %%t1 (i32 1))");
    w(wt, 6, 1, "  set $n = %%t2");
    w(wt, 10, 1, "  jump L1");
    w(wt, 10, 1, "  L3:");
    w(wt, 11, 1, "  branch $n L4 L5");
    w(wt, 11, 1, "  L4:");
    w(wt, 12, 1, "  print_str \"zero is true?\"");
    w(wt, 12, 1, "  print_newline");
    w(wt, 13, 1, "  L5:");
    w(wt, 14, 1, "  branch (i32 -1) L6 L7");
    w(wt, 14, 1, "  L6:");
    w(wt, 15, 1, "  print_str \"-1 is true\"");
    w(wt, 15, 1, "  print_newline");
    w(wt, 16, 1, "  jump L8");
    w(wt, 16, 1, "  L7:");
    w(wt, 17, 1, "  print_str \"-1 is false?\"");
    w(wt, 17, 1, "  print_newline");
    w(wt, 18, 1, "  L8:");
    w(wt, 19, 1, "  return");
}

/* ---- 4. methods ------------------------------------------------------------------ */

static const char METHODS_SRC[] =
    "LISTEN TO ME VERY CAREFULLY shout\n"                          /* 1 */
    "I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE v\n"       /* 2 */
    "TALK TO THE HAND v\n"                                         /* 3 */
    "I'LL BE BACK\n"                                               /* 4 */
    "TALK TO THE HAND \"unreachable\"\n"                           /* 5 */
    "HASTA LA VISTA, BABY\n"                                       /* 6 */
    "IT'S SHOWTIME\n"                                              /* 7 */
    "HEY CHRISTMAS TREE r\n"                                       /* 8 */
    "YOU SET US UP 0\n"                                            /* 9 */
    "GET YOUR ASS TO MARS r\n"                                     /* 10 */
    "DO IT NOW fact 10\n"                                          /* 11 */
    "TALK TO THE HAND r\n"                                         /* 12 */
    "GET YOUR ASS TO MARS r\n"                                     /* 13 */
    "DO IT NOW one\n"                                              /* 14 */
    "TALK TO THE HAND r\n"                                         /* 15 */
    "DO IT NOW shout r\n"                                          /* 16 */
    "DO IT NOW fact 3\n"                                           /* 17 */
    "GET YOUR ASS TO MARS r\n"                                     /* 18 */
    "DO IT NOW sub r 5\n"                                          /* 19 */
    "TALK TO THE HAND r\n"                                         /* 20 */
    "YOU HAVE BEEN TERMINATED\n"                                   /* 21 */
    "LISTEN TO ME VERY CAREFULLY fact\n"                           /* 22 */
    "I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE n\n"       /* 23 */
    "GIVE THESE PEOPLE AIR\n"                                      /* 24 */
    "HEY CHRISTMAS TREE c\n"                                       /* 25 */
    "YOU SET US UP 0\n"                                            /* 26 */
    "GET TO THE CHOPPER c\n"                                       /* 27 */
    "HERE IS MY INVITATION 2\n"                                    /* 28 */
    "LET OFF SOME STEAM BENNET n\n"                                /* 29 */
    "ENOUGH TALK\n"                                                /* 30 */
    "BECAUSE I'M GOING TO SAY PLEASE c\n"                          /* 31 */
    "I'LL BE BACK 1\n"                                             /* 32 */
    "BULLSHIT\n"                                                   /* 33 */
    "HEY CHRISTMAS TREE m\n"                                       /* 34 */
    "YOU SET US UP 0\n"                                            /* 35 */
    "GET TO THE CHOPPER m\n"                                       /* 36 */
    "HERE IS MY INVITATION n\n"                                    /* 37 */
    "GET DOWN 1\n"                                                 /* 38 */
    "ENOUGH TALK\n"                                                /* 39 */
    "GET YOUR ASS TO MARS m\n"                                     /* 40 */
    "DO IT NOW fact m\n"                                           /* 41 */
    "GET TO THE CHOPPER m\n"                                       /* 42 */
    "HERE IS MY INVITATION m\n"                                    /* 43 */
    "YOU'RE FIRED n\n"                                             /* 44 */
    "ENOUGH TALK\n"                                                /* 45 */
    "I'LL BE BACK m\n"                                             /* 46 */
    "YOU HAVE NO RESPECT FOR LOGIC\n"                              /* 47 */
    "HASTA LA VISTA, BABY\n"                                       /* 48 */
    "LISTEN TO ME VERY CAREFULLY one\n"                            /* 49 */
    "GIVE THESE PEOPLE AIR\n"                                      /* 50 */
    "TALK TO THE HAND \"in one\"\n"                                /* 51 */
    "HASTA LA VISTA, BABY\n"                                       /* 52 */
    "LISTEN TO ME VERY CAREFULLY sub\n"                            /* 53 */
    "I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE a\n"       /* 54 */
    "I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE b\n"       /* 55 */
    "GIVE THESE PEOPLE AIR\n"                                      /* 56 */
    "GET TO THE CHOPPER a\n"                                       /* 57 */
    "HERE IS MY INVITATION a\n"                                    /* 58 */
    "GET DOWN b\n"                                                 /* 59 */
    "ENOUGH TALK\n"                                                /* 60 */
    "I'LL BE BACK a\n"                                             /* 61 */
    "HASTA LA VISTA, BABY\n";                                      /* 62 */

static void methods_build(B *b) {
    Decl *shout, *fact, *one, *sub;
    Symbol *v, *r, *n, *c, *m, *pa, *pb;
    Stmt *ch, *iff;
    /* All methods are declared before any body references them: build the
     * Decls in source order, then fill the bodies. */
    shout = b_method(b, "shout", false, 1);
    v = b_param(b, "v", 2);
    s_print(b, 3, e_var(b, 3, v));
    s_ret(b, 4, NULL);
    s_print(b, 5, e_str(b, 5, "unreachable"));
    b_end_func(b, 6);

    b_main(b, 7);
    {
        Decl *main_decl = b->d;
        /* forward-declare fact, one, sub (Decl order: shout, main, fact, one, sub) */
        fact = b_method(b, "fact", true, 22);
        one = b_method(b, "one", true, 49);
        sub = b_method(b, "sub", true, 53);
        b->d = main_decl;
        b->depth = 0;
        b->stack[b->depth++] = &main_decl->func.body;
    }
    r = s_decl(b, 8, "r", e_int(b, 9, 0));
    s_call(b, 10, r, 11, fact, 1, e_int(b, 11, 10));
    s_print(b, 12, e_var(b, 12, r));
    s_call(b, 13, r, 14, one, 0);
    s_print(b, 15, e_var(b, 15, r));
    s_call(b, 16, NULL, 16, shout, 1, e_var(b, 16, r));
    s_call(b, 17, NULL, 17, fact, 1, e_int(b, 17, 3));
    s_call(b, 18, r, 19, sub, 2, e_var(b, 19, r) /* span fixed below */, e_int(b, 19, 5));
    s_print(b, 20, e_var(b, 20, r));
    b_end_func(b, 21);

    /* fact */
    b->d = fact;
    b->depth = 0;
    b->stack[b->depth++] = &fact->func.body;
    n = b_param(b, "n", 23);
    b_returns(b, 24);
    c = s_decl(b, 25, "c", e_int(b, 26, 0));
    ch = s_chain(b, 27, c, e_int(b, 28, 2));
    s_step(b, ch, BIN_GT, 29, e_var(b, 29, n));
    s_chain_end(b, ch, 30);
    iff = s_if(b, 31, e_var(b, 31, c));
    s_ret(b, 32, e_int(b, 32, 1));
    s_else(b, iff, 33);
    m = s_decl(b, 34, "m", e_int(b, 35, 0));
    ch = s_chain(b, 36, m, e_var(b, 37, n));
    s_step(b, ch, BIN_SUB, 38, e_int(b, 38, 1));
    s_chain_end(b, ch, 39);
    s_call(b, 40, m, 41, fact, 1, e_var(b, 41, m));
    ch = s_chain(b, 42, m, e_var(b, 43, m));
    s_step(b, ch, BIN_MUL, 44, e_var(b, 44, n));
    s_chain_end(b, ch, 45);
    s_ret(b, 46, e_var(b, 46, m));
    s_endif(b, iff, 47);
    b_end_func(b, 48);

    /* one: falls through to the implicit `return 1` */
    b->d = one;
    b->depth = 0;
    b->stack[b->depth++] = &one->func.body;
    b_returns(b, 50);
    s_print(b, 51, e_str(b, 51, "in one"));
    one->func.implicit_return = true;
    b_end_func(b, 52);

    /* sub */
    b->d = sub;
    b->depth = 0;
    b->stack[b->depth++] = &sub->func.body;
    pa = b_param(b, "a", 54);
    pb = b_param(b, "b", 55);
    b_returns(b, 56);
    ch = s_chain(b, 57, pa, e_var(b, 58, pa));
    s_step(b, ch, BIN_SUB, 59, e_var(b, 59, pb));
    s_chain_end(b, ch, 60);
    s_ret(b, 61, e_var(b, 61, pa));
    b_end_func(b, 62);
}

static const Program METHODS = {"methods", METHODS_SRC, methods_build};

static void methods_want(Want *wt) {
    w(wt, 1, 1, "func shout(i32 $v) void");
    w(wt, 3, 1, "  print_int $v");
    w(wt, 3, 1, "  print_newline");
    w(wt, 4, 1, "  return");
    w(wt, 5, 1, "  print_str \"unreachable\"");
    w(wt, 5, 1, "  print_newline");
    w(wt, 6, 1, "  return");
    w(wt, 0, 0, "");
    w(wt, 7, 1, "func main() void");
    w(wt, 8, 20, "  local i32 $r");
    w(wt, 0, 0, "  temp %%t1 i32");
    w(wt, 0, 0, "  temp %%t2 i32");
    w(wt, 0, 0, "  temp %%t3 i32");
    w(wt, 8, 1, "  set $r = (i32 0)");
    w(wt, 10, 1, "  call %%t1 = fact((i32 10))");
    w(wt, 10, 1, "  set $r = %%t1");
    w(wt, 12, 1, "  print_int $r");
    w(wt, 12, 1, "  print_newline");
    w(wt, 13, 1, "  call %%t2 = one()");
    w(wt, 13, 1, "  set $r = %%t2");
    w(wt, 15, 1, "  print_int $r");
    w(wt, 15, 1, "  print_newline");
    w(wt, 16, 1, "  call shout($r)");
    w(wt, 17, 1, "  call fact((i32 3))");
    w(wt, 18, 1, "  call %%t3 = sub($r, (i32 5))");
    w(wt, 18, 1, "  set $r = %%t3");
    w(wt, 20, 1, "  print_int $r");
    w(wt, 20, 1, "  print_newline");
    w(wt, 21, 1, "  return");
    w(wt, 0, 0, "");
    w(wt, 22, 1, "func fact(i32 $n) i32");
    w(wt, 25, 20, "  local i32 $c");
    w(wt, 34, 20, "  local i32 $m");
    w(wt, 0, 0, "  temp %%t1 i32");
    w(wt, 0, 0, "  temp %%t2 i32");
    w(wt, 0, 0, "  temp %%t3 i32");
    w(wt, 0, 0, "  temp %%t4 i32");
    w(wt, 0, 0, "  temp %%t5 i32");
    w(wt, 0, 0, "  temp %%t6 i32");
    w(wt, 0, 0, "  temp %%t7 i32");
    w(wt, 25, 1, "  set $c = (i32 0)");
    w(wt, 28, 23, "  set %%t1 = (i32 2)");
    w(wt, 29, 1, "  set %%t2 = (conv i32 (gt bool %%t1 $n))");
    w(wt, 27, 1, "  set $c = %%t2");
    w(wt, 31, 1, "  branch $c L1 L2");
    w(wt, 31, 1, "  L1:");
    w(wt, 32, 1, "  return (i32 1)");
    w(wt, 33, 1, "  jump L3");
    w(wt, 33, 1, "  L2:");
    w(wt, 34, 1, "  set $m = (i32 0)");
    w(wt, 37, 23, "  set %%t3 = $n");
    w(wt, 38, 1, "  set %%t4 = (sub i32 %%t3 (i32 1))");
    w(wt, 36, 1, "  set $m = %%t4");
    w(wt, 40, 1, "  call %%t5 = fact($m)");
    w(wt, 40, 1, "  set $m = %%t5");
    w(wt, 43, 23, "  set %%t6 = $m");
    w(wt, 44, 1, "  set %%t7 = (mul i32 %%t6 $n)");
    w(wt, 42, 1, "  set $m = %%t7");
    w(wt, 46, 1, "  return $m");
    w(wt, 47, 1, "  L3:");
    w(wt, 48, 1, "  return (i32 1)");
    w(wt, 0, 0, "");
    w(wt, 49, 1, "func one() i32");
    w(wt, 51, 1, "  print_str \"in one\"");
    w(wt, 51, 1, "  print_newline");
    w(wt, 52, 1, "  return (i32 1)");
    w(wt, 0, 0, "");
    w(wt, 53, 1, "func sub(i32 $a, i32 $b) i32");
    w(wt, 0, 0, "  temp %%t1 i32");
    w(wt, 0, 0, "  temp %%t2 i32");
    w(wt, 58, 23, "  set %%t1 = $a");
    w(wt, 59, 1, "  set %%t2 = (sub i32 %%t1 $b)");
    w(wt, 57, 1, "  set $a = %%t2");
    w(wt, 61, 1, "  return $a");
    w(wt, 62, 1, "  return (i32 1)");
}

/* ---- 5. block-scoped same-name locals; declarations in a loop ------------- */

static const char SCOPES_SRC[] =
    "IT'S SHOWTIME\n"                            /* 1 */
    "BECAUSE I'M GOING TO SAY PLEASE @NO PROBLEMO\n" /* 2 */
    "HEY CHRISTMAS TREE x\n"                     /* 3 */
    "YOU SET US UP 1\n"                          /* 4 */
    "TALK TO THE HAND x\n"                       /* 5 */
    "BULLSHIT\n"                                 /* 6 */
    "HEY CHRISTMAS TREE x\n"                     /* 7 */
    "YOU SET US UP 2\n"                          /* 8 */
    "TALK TO THE HAND x\n"                       /* 9 */
    "YOU HAVE NO RESPECT FOR LOGIC\n"            /* 10 */
    "HEY CHRISTMAS TREE i\n"                     /* 11 */
    "YOU SET US UP 3\n"                          /* 12 */
    "STICK AROUND i\n"                           /* 13 */
    "HEY CHRISTMAS TREE y\n"                     /* 14 */
    "GET TO THE CHOPPER y\n"                     /* 15 */
    "HERE IS MY INVITATION y\n"                  /* 16 */
    "GET UP i\n"                                 /* 17 */
    "ENOUGH TALK\n"                              /* 18 */
    "TALK TO THE HAND y\n"                       /* 19 */
    "GET TO THE CHOPPER i\n"                     /* 20 */
    "HERE IS MY INVITATION i\n"                  /* 21 */
    "GET DOWN 1\n"                               /* 22 */
    "ENOUGH TALK\n"                              /* 23 */
    "CHILL\n"                                    /* 24 */
    "YOU HAVE BEEN TERMINATED\n";                /* 25 */

static void scopes_build(B *b) {
    Symbol *x1, *x2, *i, *y;
    Stmt *iff, *wh, *ch;
    Expr *cond;
    b_main(b, 1);
    /* M2 sema types @NO PROBLEMO as a bool condition (folded) */
    cond = e_bool(b, 2, true);
    cond->type = type_scalar(types_get(&b->c), TY_BOOL);
    cond->cv.known = true;
    cond->cv.bits = 1;
    iff = s_if(b, 2, cond);
    x1 = s_decl(b, 3, "x", e_int(b, 4, 1));
    s_print(b, 5, e_var(b, 5, x1));
    s_else(b, iff, 6);
    x2 = s_decl(b, 7, "x", e_int(b, 8, 2));
    s_print(b, 9, e_var(b, 9, x2));
    s_endif(b, iff, 10);
    i = s_decl(b, 11, "i", e_int(b, 12, 3));
    wh = s_while(b, 13, e_var(b, 13, i));
    y = s_decl(b, 14, "y", NULL); /* default dialect: no initialiser = 0 */
    ch = s_chain(b, 15, y, e_var(b, 16, y));
    s_step(b, ch, BIN_ADD, 17, e_var(b, 17, i));
    s_chain_end(b, ch, 18);
    s_print(b, 19, e_var(b, 19, y));
    ch = s_chain(b, 20, i, e_var(b, 21, i));
    s_step(b, ch, BIN_SUB, 22, e_int(b, 22, 1));
    s_chain_end(b, ch, 23);
    s_endwhile(b, wh, 24);
    b_end_func(b, 25);
}

static const Program SCOPES = {"scopes", SCOPES_SRC, scopes_build};

static void scopes_want(Want *wt) {
    w(wt, 1, 1, "func main() void");
    w(wt, 3, 20, "  local i32 $x");
    w(wt, 7, 20, "  local i32 $x#1");
    w(wt, 11, 20, "  local i32 $i");
    w(wt, 14, 20, "  local i32 $y");
    w(wt, 0, 0, "  temp %%t1 i32");
    w(wt, 0, 0, "  temp %%t2 i32");
    w(wt, 0, 0, "  temp %%t3 i32");
    w(wt, 0, 0, "  temp %%t4 i32");
    w(wt, 2, 1, "  branch (bool true) L1 L2");
    w(wt, 2, 1, "  L1:");
    w(wt, 3, 1, "  set $x = (i32 1)");
    w(wt, 5, 1, "  print_int $x");
    w(wt, 5, 1, "  print_newline");
    w(wt, 6, 1, "  jump L3");
    w(wt, 6, 1, "  L2:");
    w(wt, 7, 1, "  set $x#1 = (i32 2)");
    w(wt, 9, 1, "  print_int $x#1");
    w(wt, 9, 1, "  print_newline");
    w(wt, 10, 1, "  L3:");
    w(wt, 11, 1, "  set $i = (i32 3)");
    w(wt, 13, 1, "  L4:");
    w(wt, 13, 1, "  branch $i L5 L6");
    w(wt, 13, 1, "  L5:");
    w(wt, 14, 1, "  set $y = (i32 0)");
    w(wt, 16, 23, "  set %%t1 = $y");
    w(wt, 17, 1, "  set %%t2 = (add i32 %%t1 $i)");
    w(wt, 15, 1, "  set $y = %%t2");
    w(wt, 19, 1, "  print_int $y");
    w(wt, 19, 1, "  print_newline");
    w(wt, 21, 23, "  set %%t3 = $i");
    w(wt, 22, 1, "  set %%t4 = (sub i32 %%t3 (i32 1))");
    w(wt, 20, 1, "  set $i = %%t4");
    w(wt, 24, 1, "  jump L4");
    w(wt, 24, 1, "  L6:");
    w(wt, 25, 1, "  return");
}

/* ---- 6. read-int ------------------------------------------------------------------ */

static const char READ_SRC[] =
    "IT'S SHOWTIME\n"                                                                      /* 1 */
    "HEY CHRISTMAS TREE a\n"                                                               /* 2 */
    "YOU SET US UP 0\n"                                                                    /* 3 */
    "GET YOUR ASS TO MARS a\n"                                                             /* 4 */
    "DO IT NOW\n"                                                                          /* 5 */
    "I WANT TO ASK YOU A BUNCH OF QUESTIONS AND I WANT TO HAVE THEM ANSWERED IMMEDIATELY\n" /* 6 */
    "TALK TO THE HAND a\n"                                                                 /* 7 */
    "YOU HAVE BEEN TERMINATED\n";                                                          /* 8 */

static void read_build(B *b) {
    Symbol *a;
    b_main(b, 1);
    a = s_decl(b, 2, "a", e_int(b, 3, 0));
    s_read(b, 4, a, 6);
    s_print(b, 7, e_var(b, 7, a));
    b_end_func(b, 8);
}

static const Program READ1 = {"read1", READ_SRC, read_build};

static void read_want(Want *wt) {
    w(wt, 1, 1, "func main() void");
    w(wt, 2, 20, "  local i32 $a");
    w(wt, 0, 0, "  temp %%t1 i32");
    w(wt, 2, 1, "  set $a = (i32 0)");
    w(wt, 6, 1, "  read_int %%t1");
    w(wt, 4, 1, "  set $a = %%t1");
    w(wt, 7, 1, "  print_int $a");
    w(wt, 7, 1, "  print_newline");
    w(wt, 8, 1, "  return");
}

static const char READ2_SRC[] =
    "IT'S SHOWTIME\n"                                                                      /* 1 */
    "HEY CHRISTMAS TREE a\n"                                                               /* 2 */
    "YOU SET US UP 0\n"                                                                    /* 3 */
    "GET YOUR ASS TO MARS a\n"                                                             /* 4 */
    "DO IT NOW\n"                                                                          /* 5 */
    "I WANT TO ASK YOU A BUNCH OF QUESTIONS AND I WANT TO HAVE THEM ANSWERED IMMEDIATELY\n" /* 6 */
    "TALK TO THE HAND a\n"                                                                 /* 7 */
    "GET YOUR ASS TO MARS a\n"                                                             /* 8 */
    "DO IT NOW\n"                                                                          /* 9 */
    "I WANT TO ASK YOU A BUNCH OF QUESTIONS AND I WANT TO HAVE THEM ANSWERED IMMEDIATELY\n" /* 10 */
    "TALK TO THE HAND a\n"                                                                 /* 11 */
    "YOU HAVE BEEN TERMINATED\n";                                                          /* 12 */

static void read2_build(B *b) {
    Symbol *a;
    b_main(b, 1);
    a = s_decl(b, 2, "a", e_int(b, 3, 0));
    s_read(b, 4, a, 6);
    s_print(b, 7, e_var(b, 7, a));
    s_read(b, 8, a, 10);
    s_print(b, 11, e_var(b, 11, a));
    b_end_func(b, 12);
}

static const Program READ2 = {"read2", READ2_SRC, read2_build};

/* read and discard (no MARS target), then read into a */
static const char READ_DISCARD_SRC[] =
    "IT'S SHOWTIME\n"                                                                      /* 1 */
    "HEY CHRISTMAS TREE a\n"                                                               /* 2 */
    "YOU SET US UP 0\n"                                                                    /* 3 */
    "DO IT NOW\n"                                                                          /* 4 */
    "I WANT TO ASK YOU A BUNCH OF QUESTIONS AND I WANT TO HAVE THEM ANSWERED IMMEDIATELY\n" /* 5 */
    "GET YOUR ASS TO MARS a\n"                                                             /* 6 */
    "DO IT NOW\n"                                                                          /* 7 */
    "I WANT TO ASK YOU A BUNCH OF QUESTIONS AND I WANT TO HAVE THEM ANSWERED IMMEDIATELY\n" /* 8 */
    "TALK TO THE HAND a\n"                                                                 /* 9 */
    "YOU HAVE BEEN TERMINATED\n";                                                          /* 10 */

static void read_discard_build(B *b) {
    Symbol *a;
    b_main(b, 1);
    a = s_decl(b, 2, "a", e_int(b, 3, 0));
    s_read(b, 4, NULL, 5);
    s_read(b, 6, a, 8);
    s_print(b, 9, e_var(b, 9, a));
    b_end_func(b, 10);
}

static const Program READ_DISCARD = {"read_discard", READ_DISCARD_SRC, read_discard_build};

/* ---- 7. division by zero --------------------------------------------------------- */

static const char DIVZ_SRC[] =
    "IT'S SHOWTIME\n"                  /* 1 */
    "HEY CHRISTMAS TREE z\n"           /* 2 */
    "YOU SET US UP 0\n"                /* 3 */
    "TALK TO THE HAND \"before\"\n"    /* 4 */
    "GET TO THE CHOPPER z\n"           /* 5 */
    "HERE IS MY INVITATION 10\n"       /* 6 */
    "GET UP 1\n"                       /* 7 */
    "HE HAD TO SPLIT z\n"              /* 8 */
    "ENOUGH TALK\n"                    /* 9 */
    "TALK TO THE HAND \"after\"\n"     /* 10 */
    "YOU HAVE BEEN TERMINATED\n";      /* 11 */

static void divz_build_op(B *b, BinOp op) {
    Symbol *z;
    Stmt *ch;
    b_main(b, 1);
    z = s_decl(b, 2, "z", e_int(b, 3, 0));
    s_print(b, 4, e_str(b, 4, "before"));
    ch = s_chain(b, 5, z, e_int(b, 6, 10));
    s_step(b, ch, BIN_ADD, 7, e_int(b, 7, 1));
    s_step(b, ch, op, 8, e_var(b, 8, z));
    s_chain_end(b, ch, 9);
    s_print(b, 10, e_str(b, 10, "after"));
    b_end_func(b, 11);
}

static void divz_build(B *b) { divz_build_op(b, BIN_DIV); }

static const Program DIVZ = {"divz", DIVZ_SRC, divz_build};

static const char MODZ_SRC[] =
    "IT'S SHOWTIME\n"                  /* 1 */
    "HEY CHRISTMAS TREE z\n"           /* 2 */
    "YOU SET US UP 0\n"                /* 3 */
    "TALK TO THE HAND \"before\"\n"    /* 4 */
    "GET TO THE CHOPPER z\n"           /* 5 */
    "HERE IS MY INVITATION 10\n"       /* 6 */
    "GET UP 1\n"                       /* 7 */
    "I LET HIM GO z\n"                 /* 8 */
    "ENOUGH TALK\n"                    /* 9 */
    "TALK TO THE HAND \"after\"\n"     /* 10 */
    "YOU HAVE BEEN TERMINATED\n";      /* 11 */

static void modz_build(B *b) { divz_build_op(b, BIN_MOD); }

static const Program MODZ = {"modz", MODZ_SRC, modz_build};

/* ---- 8. arithmetic table (generated text) -------------------------------------
 * One program with, per case, both an all-literal chain and a chain over
 * variables:
 *     HEY CHRISTMAS TREE a<k> / YOU SET US UP <lhs>
 *     HEY CHRISTMAS TREE b<k> / YOU SET US UP <rhs>
 *     GET TO THE CHOPPER r / HERE IS MY INVITATION <lhs> / <OP> <rhs> / ENOUGH TALK
 *     TALK TO THE HAND r
 *     GET TO THE CHOPPER r / HERE IS MY INVITATION a<k> / <OP> b<k> / ENOUGH TALK
 *     TALK TO THE HAND r
 * The expected values are the JVM's (two's complement, IDIV/IREM). */

typedef struct ArithCase {
    BinOp op;
    int64_t lhs, rhs;   /* in the i32 range */
    int32_t want;
} ArithCase;

#define I32MIN (-2147483647 - 1)
#define I32MAX 2147483647

static const ArithCase ARITH[] = {
    {BIN_ADD, I32MAX, 1, I32MIN},
    {BIN_ADD, I32MIN, -1, I32MAX},
    {BIN_ADD, -5, 3, -2},
    {BIN_SUB, I32MIN, 1, I32MAX},
    {BIN_SUB, 0, I32MIN, I32MIN},
    {BIN_SUB, 3, 10, -7},
    {BIN_MUL, 65536, 65536, 0},
    {BIN_MUL, 30000, 30000, 900000000},
    {BIN_MUL, 900000000, 30000, 1835577344}, /* 27000000000000 mod 2^32 */
    {BIN_MUL, I32MIN, -1, I32MIN},
    {BIN_MUL, -7, 6, -42},
    {BIN_DIV, -7, 2, -3},
    {BIN_DIV, 7, -2, -3},
    {BIN_DIV, -7, -2, 3},
    {BIN_DIV, 7, 2, 3},
    {BIN_DIV, I32MIN, -1, I32MIN},
    {BIN_DIV, I32MIN, 1, I32MIN},
    {BIN_DIV, 0, -5, 0},
    {BIN_MOD, -7, 2, -1},
    {BIN_MOD, 7, -2, 1},
    {BIN_MOD, -7, -2, -1},
    {BIN_MOD, 7, 2, 1},
    {BIN_MOD, I32MIN, -1, 0},
    {BIN_MOD, I32MIN, 3, -2},
    {BIN_MOD, I32MAX, I32MIN, I32MAX},
    {BIN_EQ, 3, 3, 1},
    {BIN_EQ, 3, 4, 0},
    {BIN_EQ, -1, -1, 1},
    {BIN_EQ, I32MIN, I32MAX, 0},
    {BIN_GT, 5, 3, 1},
    {BIN_GT, 3, 5, 0},
    {BIN_GT, 3, 3, 0},
    {BIN_GT, -1, -2, 1},
    {BIN_GT, I32MIN, I32MAX, 0},
    {BIN_GT, I32MAX, I32MIN, 1},
    {BIN_LAND, 5, 7, 1},
    {BIN_LAND, 5, 0, 0},
    {BIN_LAND, 0, 5, 0},
    {BIN_LAND, 0, 0, 0},
    {BIN_LAND, -3, 2, 1},
    {BIN_LOR, 0, 0, 0},
    {BIN_LOR, 0, -3, 1},
    {BIN_LOR, 2, 0, 1},
    {BIN_LOR, I32MIN, I32MIN, 1},
};

static const char *op_phrase(BinOp op) {
    switch (op) {
    case BIN_ADD: return "GET UP";
    case BIN_SUB: return "GET DOWN";
    case BIN_MUL: return "YOU'RE FIRED";
    case BIN_DIV: return "HE HAD TO SPLIT";
    case BIN_MOD: return "I LET HIM GO";
    case BIN_EQ: return "YOU ARE NOT YOU YOU ARE ME";
    case BIN_GT: return "LET OFF SOME STEAM BENNET";
    case BIN_LAND: return "KNOCK KNOCK";
    case BIN_LOR: return "CONSIDER THAT A DIVORCE";
    default: return "?";
    }
}

static const char *arith_text(Arena *a, const char **want_out) {
    StrBuf sb, out;
    size_t i, n = sizeof ARITH / sizeof ARITH[0];
    strbuf_init(&sb, a);
    strbuf_init(&out, a);
    strbuf_puts(&sb, "IT'S SHOWTIME\nHEY CHRISTMAS TREE r\nYOU SET US UP 0\n");
    for (i = 0; i < n; i++) {
        const ArithCase *k = &ARITH[i];
        strbuf_printf(&sb, "HEY CHRISTMAS TREE a%zu\nYOU SET US UP %lld\n", i, (long long)k->lhs);
        strbuf_printf(&sb, "HEY CHRISTMAS TREE b%zu\nYOU SET US UP %lld\n", i, (long long)k->rhs);
        strbuf_printf(&sb, "GET TO THE CHOPPER r\nHERE IS MY INVITATION %lld\n%s %lld\nENOUGH TALK\nTALK TO THE HAND r\n",
                      (long long)k->lhs, op_phrase(k->op), (long long)k->rhs);
        strbuf_printf(&sb, "GET TO THE CHOPPER r\nHERE IS MY INVITATION a%zu\n%s b%zu\nENOUGH TALK\nTALK TO THE HAND r\n",
                      i, op_phrase(k->op), i);
        strbuf_printf(&out, "%ld\n%ld\n", (long)k->want, (long)k->want);
    }
    strbuf_puts(&sb, "YOU HAVE BEEN TERMINATED\n");
    *want_out = strbuf_cstr(&out);
    return strbuf_cstr(&sb);
}

static void arith_build(B *b) {
    size_t i, n = sizeof ARITH / sizeof ARITH[0];
    unsigned line = 1;
    Symbol *r;
    b_main(b, line++);
    r = s_decl(b, line, "r", e_int(b, line + 1, 0));
    line += 2;
    for (i = 0; i < n; i++) {
        const ArithCase *k = &ARITH[i];
        char an[32], bn[32];
        Symbol *sa, *sb;
        Stmt *ch;
        snprintf(an, sizeof an, "a%zu", i);
        snprintf(bn, sizeof bn, "b%zu", i);
        sa = s_decl(b, line, an, e_int(b, line + 1, k->lhs));
        line += 2;
        sb = s_decl(b, line, bn, e_int(b, line + 1, k->rhs));
        line += 2;
        ch = s_chain(b, line, r, e_int(b, line + 1, k->lhs));
        s_step(b, ch, k->op, line + 2, e_int(b, line + 2, k->rhs));
        s_chain_end(b, ch, line + 3);
        s_print(b, line + 4, e_var(b, line + 4, r));
        line += 5;
        ch = s_chain(b, line, r, e_var(b, line + 1, sa));
        s_step(b, ch, k->op, line + 2, e_var(b, line + 2, sb));
        s_chain_end(b, ch, line + 3);
        s_print(b, line + 4, e_var(b, line + 4, r));
        line += 5;
    }
    b_end_func(b, line);
}

/* ==== M2: typed expressions ===================================================
 * Hand-annotated typed ASTs, exactly as sema.h S1-S12 promise them: every
 * Expr has its type, literals and @min/@max are folded (cv.known), implicit
 * conversions are explicit, conditions are bool. */

static const Type *ty(B *b, TypeKind k) { return type_scalar(types_get(&b->c), k); }

/* Span of the n-th (1-based) occurrence of `what` on `line`. */
static Span at_n(B *b, unsigned line, const char *what, int n) {
    Span s = ln(b, line);
    const char *p = b->src->text + s.lo, *end = b->src->text + s.hi;
    size_t len = strlen(what);
    for (; p + len <= end; p++) {
        if (memcmp(p, what, len) == 0 && --n == 0)
            return span_make(s.file, (uint32_t)(p - b->src->text), (uint32_t)(p - b->src->text + len));
    }
    fprintf(stderr, "test_lower: `%s` not found on line %u\n", what, line);
    abort();
}

static Span at(B *b, unsigned line, const char *what) { return at_n(b, line, what, 1); }

static Expr *t_expr(B *b, ExprKind k, Span sp, TypeKind t) {
    Expr *e = ast_new_expr(&b->c.arena, k, sp);
    e->type = ty(b, t);
    return e;
}

static Expr *t_lit(B *b, Span sp, TypeKind t, int64_t v) {
    Expr *e = t_expr(b, EXPR_INT, sp, t);
    e->int_lit.negative = v < 0;
    e->int_lit.magnitude = v < 0 ? (uint64_t)0 - (uint64_t)v : (uint64_t)v;
    e->cv.known = true;
    e->cv.bits = type_wrap_bits(e->type, (uint64_t)v);
    return e;
}

static Expr *t_bool(B *b, Span sp, bool v) {
    Expr *e = t_expr(b, EXPR_BOOL, sp, TY_BOOL);
    e->bool_lit.value = v;
    e->cv.known = true;
    e->cv.bits = v;
    return e;
}

static Expr *t_var(B *b, Span sp, Symbol *sym) {
    Expr *e = ast_new_expr(&b->c.arena, EXPR_NAME, sp);
    e->name.name = sym->name;
    e->name.span = sp;
    e->sym = sym;
    e->type = sym->type;
    return e;
}

static Expr *t_str(B *b, Span sp, const char *s) {
    Expr *e = ast_new_expr(&b->c.arena, EXPR_STRING, sp);
    e->str_lit.bytes = nm(b, s);
    e->str_lit.len = strlen(s);
    e->type = ty(b, TY_UNTYPED_STR);
    return e;
}

static Expr *t_bin(B *b, BinOp op, TypeKind t, Expr *l, Expr *r, Span op_span) {
    Expr *e = t_expr(b, EXPR_BINARY, span_join(l->span, r->span), t);
    e->binary.op = op;
    e->binary.op_span = op_span;
    e->binary.lhs = l;
    e->binary.rhs = r;
    return e;
}

static Expr *t_un(B *b, UnaryOp op, TypeKind t, Expr *x, Span op_span) {
    Expr *e = t_expr(b, EXPR_UNARY, span_join(op_span, x->span), t);
    e->unary.op = op;
    e->unary.op_span = op_span;
    e->unary.operand = x;
    return e;
}

static Expr *t_tern(B *b, TypeKind t, Expr *c, Expr *x, Expr *y, Span if_span) {
    Expr *e = t_expr(b, EXPR_TERNARY, span_join(if_span, y->span), t);
    e->ternary.cond = c;
    e->ternary.then_ = x;
    e->ternary.else_ = y;
    e->ternary.if_span = if_span;
    return e;
}

static TypeExpr *t_typex(B *b, Span sp, TypeKind t) {
    TypeExpr *tx = ARENA_NEW(&b->c.arena, TypeExpr);
    tx->kind = TYPEX_NAME;
    tx->span = sp;
    tx->name.name = nm(b, type_name(ty(b, t)));
    tx->name.span = sp;
    tx->type = ty(b, t);
    return tx;
}

static Expr *t_cast(B *b, TypeKind t, Expr *x, Span kw) {
    Expr *e = t_expr(b, EXPR_CAST, span_join(kw, x->span), t);
    e->cast.to = t_typex(b, kw, t);
    e->cast.operand = x;
    e->cast.kw_span = kw;
    return e;
}

static Expr *t_conv(B *b, TypeKind t, Expr *x) {
    Expr *e = t_expr(b, EXPR_CONV, x->span, t);
    e->conv.operand = x;
    return e;
}

static Expr *t_intr(B *b, IntrinsicKind which, TypeKind t, Span sp) {
    Expr *e = t_expr(b, EXPR_INTRINSIC, sp, t);
    e->intrinsic.which = which;
    e->intrinsic.name = nm(b, which == INTR_MIN ? "min" : "max");
    e->intrinsic.name_span = sp;
    e->intrinsic.type_arg = t_typex(b, sp, t);
    e->cv.known = true;
    e->cv.bits = which == INTR_MIN ? type_min_bits(e->type) : type_max_bits(e->type);
    return e;
}

/* HEY CHRISTMAS TREE name: T [YOU SET US UP init] (one line) */
static Symbol *s_tdecl(B *b, unsigned line, const char *name, TypeKind t, Expr *init) {
    Stmt *s = add_stmt(b, STMT_DECL, line);
    Span nsp = at(b, line, name);
    s->decl.name.name = nm(b, name);
    s->decl.name.span = nsp;
    s->decl.type = t_typex(b, nsp, t);
    s->decl.init = init;
    s->decl.sym = new_local(b, SYM_VAR, name, line);
    s->decl.sym->decl_span = nsp;
    s->decl.sym->decl_stmt = s;
    s->decl.sym->type = ty(b, t);
    return s->decl.sym;
}

static Stmt *s_tassign(B *b, unsigned line, AssignForm form, Symbol *target, BinOp op, Expr *value, Span op_span) {
    Stmt *s = add_stmt(b, STMT_ASSIGN, line);
    s->assign.form = form;
    s->assign.target = t_var(b, at(b, line, target->name), target);
    s->assign.op = op;
    s->assign.op_span = op_span;
    s->assign.value = value;
    return s;
}

static void s_tprint(B *b, unsigned line, PrintKind k, int n, ...) {
    Stmt *s = add_stmt(b, STMT_PRINT, line);
    va_list ap;
    int i;
    s->print.kind = k;
    va_start(ap, n);
    for (i = 0; i < n; i++) vec_push(&b->c.arena, s->print.args, va_arg(ap, Expr *));
    va_end(ap);
}

/* BULLSHIT BECAUSE I'M GOING TO SAY PLEASE cond: closes outer's then-block,
 * opens its else-block holding the returned else-if arm. Close both with
 * s_endif(inner) then s_endif(outer) on the same line. */
static Stmt *s_elseif(B *b, Stmt *outer, unsigned line, Expr *cond) {
    Stmt *in;
    b->depth--;
    outer->if_.has_else = true;
    outer->if_.else_span = ln(b, line);
    push_block(b, &outer->if_.else_block, line);
    in = s_if(b, line, cond);
    in->if_.is_else_if = true;
    return in;
}

/* ---- 9. typed expressions ------------------------------------------------------- */

static const char EXPR_SRC[] =
    "IT'S SHOWTIME\n"                                                          /* 1 */
    "HEY CHRISTMAS TREE z: i32 YOU SET US UP 0\n"                              /* 2 */
    "HEY CHRISTMAS TREE a: i8 YOU SET US UP 100\n"                             /* 3 */
    "HEY CHRISTMAS TREE b: i8 YOU SET US UP a + a\n"                           /* 4 */
    "TALK TO THE HAND b, \" \", a * a\n"                                       /* 5 */
    "HEY CHRISTMAS TREE u: u16 YOU SET US UP 65535\n"                          /* 6 */
    "TALK TO THE HAND u << 15, \" \", u >> 20, \" \", z - 1 << 3\n"            /* 7 */
    "HEY CHRISTMAS TREE ok: bool YOU SET US UP z != 0 && 10 / z > 1\n"         /* 8 */
    "TALK TO THE HAND ok, \" \", IF IT BLEEDS ok WE CAN KILL IT 1 BULLSHIT 2\n" /* 9 */
    "GET TO THE CHOPPER a GET UP 100\n"                                        /* 10 */
    "IT'S TURBO TIME u\n"                                                      /* 11 */
    "TALK TO THE HAND a, \" \", u, \" \", I'M A COP YOU IDIOT(u64, @min(i32))\n" /* 12 */
    "WHISPER TO THE HAND \"no newline \"\n"                                    /* 13 */
    "DILLON! YOU SON OF A BITCH \"to stderr \", z\n"                           /* 14 */
    "BECAUSE I'M GOING TO SAY PLEASE z > 0\n"                                  /* 15 */
    "TALK TO THE HAND \"pos\"\n"                                               /* 16 */
    "BULLSHIT BECAUSE I'M GOING TO SAY PLEASE z == 0\n"                        /* 17 */
    "TALK TO THE HAND \"zero\"\n"                                              /* 18 */
    "BULLSHIT\n"                                                               /* 19 */
    "TALK TO THE HAND \"neg\"\n"                                               /* 20 */
    "YOU HAVE NO RESPECT FOR LOGIC\n"                                          /* 21 */
    "TALK TO THE HAND 7 / z\n"                                                 /* 22 */
    "YOU HAVE BEEN TERMINATED\n";                                              /* 23 */

static void expr_build(B *b) {
    Symbol *z, *a, *bb, *u, *ok;
    Stmt *st, *in;
    b_main(b, 1);
    z = s_tdecl(b, 2, "z", TY_I32, t_lit(b, at(b, 2, "0"), TY_I32, 0));
    a = s_tdecl(b, 3, "a", TY_I8, t_lit(b, at(b, 3, "100"), TY_I8, 100));
    bb = s_tdecl(b, 4, "b", TY_I8,
                 t_bin(b, BIN_ADD, TY_I8, t_var(b, at_n(b, 4, "a", 1), a), t_var(b, at_n(b, 4, "a", 2), a),
                       at(b, 4, "+")));
    s_tprint(b, 5, PRINT_LINE, 3, t_var(b, at(b, 5, "b"), bb), t_str(b, at(b, 5, "\" \""), " "),
             t_bin(b, BIN_MUL, TY_I8, t_var(b, at_n(b, 5, "a", 1), a), t_var(b, at_n(b, 5, "a", 2), a),
                   at(b, 5, "*")));
    u = s_tdecl(b, 6, "u", TY_U16, t_lit(b, at(b, 6, "65535"), TY_U16, 65535));
    s_tprint(b, 7, PRINT_LINE, 5,
             t_bin(b, BIN_SHL, TY_U16, t_var(b, at(b, 7, "u <<"), u), t_lit(b, at(b, 7, "15"), TY_I32, 15),
                   at(b, 7, "<<")),
             t_str(b, at(b, 7, "\" \""), " "),
             t_bin(b, BIN_SHR, TY_U16, t_var(b, at(b, 7, "u >>"), u), t_lit(b, at(b, 7, "20"), TY_I32, 20),
                   at(b, 7, ">>")),
             t_str(b, at_n(b, 7, "\" \"", 2), " "),
             t_bin(b, BIN_SHL, TY_I32,
                   t_bin(b, BIN_SUB, TY_I32, t_var(b, at(b, 7, "z"), z), t_lit(b, at(b, 7, "1 "), TY_I32, 1),
                         at(b, 7, "-")),
                   t_lit(b, at(b, 7, "3"), TY_I32, 3), at_n(b, 7, "<<", 2)));
    ok = s_tdecl(b, 8, "ok", TY_BOOL,
                 t_bin(b, BIN_LAND, TY_BOOL,
                       t_bin(b, BIN_NE, TY_BOOL, t_var(b, at(b, 8, "z"), z), t_lit(b, at(b, 8, "0"), TY_I32, 0),
                             at(b, 8, "!=")),
                       t_bin(b, BIN_GT, TY_BOOL,
                             t_bin(b, BIN_DIV, TY_I32, t_lit(b, at(b, 8, "10"), TY_I32, 10),
                                   t_var(b, at_n(b, 8, "z", 2), z), at(b, 8, "/")),
                             t_lit(b, at(b, 8, "1"), TY_I32, 1), at(b, 8, ">")),
                       at(b, 8, "&&")));
    s_tprint(b, 9, PRINT_LINE, 3, t_var(b, at(b, 9, "ok"), ok), t_str(b, at(b, 9, "\" \""), " "),
             t_tern(b, TY_I32, t_var(b, at_n(b, 9, "ok", 2), ok), t_lit(b, at(b, 9, "1"), TY_I32, 1),
                    t_lit(b, at(b, 9, "2"), TY_I32, 2), at(b, 9, "IF IT BLEEDS")));
    s_tassign(b, 10, ASSIGN_COMPOUND, a, BIN_ADD, t_lit(b, at(b, 10, "100"), TY_I8, 100), at(b, 10, "GET UP"));
    s_tassign(b, 11, ASSIGN_INC, u, BIN_ADD, NULL, at(b, 11, "IT'S TURBO TIME"));
    s_tprint(b, 12, PRINT_LINE, 5, t_var(b, at(b, 12, "a"), a), t_str(b, at(b, 12, "\" \""), " "),
             t_var(b, at(b, 12, "u"), u), t_str(b, at_n(b, 12, "\" \"", 2), " "),
             t_cast(b, TY_U64, t_intr(b, INTR_MIN, TY_I32, at(b, 12, "@min(i32)")), at(b, 12, "I'M A COP YOU IDIOT")));
    s_tprint(b, 13, PRINT_NO_NEWLINE, 1, t_str(b, at(b, 13, "\"no"), "no newline "));
    s_tprint(b, 14, PRINT_STDERR, 2, t_str(b, at(b, 14, "\"to"), "to stderr "), t_var(b, at(b, 14, "z"), z));
    st = s_if(b, 15, t_bin(b, BIN_GT, TY_BOOL, t_var(b, at(b, 15, "z"), z), t_lit(b, at(b, 15, "0"), TY_I32, 0),
                           at(b, 15, ">")));
    s_tprint(b, 16, PRINT_LINE, 1, t_str(b, at(b, 16, "\"pos\""), "pos"));
    in = s_elseif(b, st, 17,
                  t_bin(b, BIN_EQ, TY_BOOL, t_var(b, at(b, 17, "z"), z), t_lit(b, at(b, 17, "0"), TY_I32, 0),
                        at(b, 17, "==")));
    s_tprint(b, 18, PRINT_LINE, 1, t_str(b, at(b, 18, "\"zero\""), "zero"));
    s_else(b, in, 19);
    s_tprint(b, 20, PRINT_LINE, 1, t_str(b, at(b, 20, "\"neg\""), "neg"));
    s_endif(b, in, 21);
    s_endif(b, st, 21);
    s_tprint(b, 22, PRINT_LINE, 1,
             t_bin(b, BIN_DIV, TY_I32, t_lit(b, at(b, 22, "7"), TY_I32, 7), t_var(b, at(b, 22, "z"), z),
                   at(b, 22, "/")));
    b_end_func(b, 23);
}

static const Program EXPR = {"expr", EXPR_SRC, expr_build};

static void expr_want(Want *wt) {
    w(wt, 1, 1, "func main() void");
    w(wt, 2, 20, "  local i32 $z");
    w(wt, 3, 20, "  local i8 $a");
    w(wt, 4, 20, "  local i8 $b");
    w(wt, 6, 20, "  local u16 $u");
    w(wt, 8, 20, "  local bool $ok");
    w(wt, 0, 0, "  temp %%t1 i8");
    w(wt, 0, 0, "  temp %%t2 i8");
    w(wt, 0, 0, "  temp %%t3 u16");
    w(wt, 0, 0, "  temp %%t4 u16");
    w(wt, 0, 0, "  temp %%t5 bool");
    w(wt, 0, 0, "  temp %%t6 i32");
    w(wt, 0, 0, "  temp %%t7 bool");
    w(wt, 0, 0, "  temp %%t8 i32");
    w(wt, 0, 0, "  temp %%t9 i8");
    w(wt, 0, 0, "  temp %%t10 u16");
    w(wt, 0, 0, "  temp %%t11 i32");
    w(wt, 2, 1, "  set $z = (i32 0)");
    w(wt, 3, 1, "  set $a = (i8 100)");
    /* no promotion to int: the i8 sum is an i8 temp */
    w(wt, 4, 1, "  set %%t1 = (add i8 $a $a)");
    w(wt, 4, 1, "  set $b = %%t1");
    w(wt, 5, 1, "  set %%t2 = (mul i8 $a $a)");
    /* every argument is evaluated before the first print */
    w(wt, 5, 1, "  print_int $b");
    w(wt, 5, 1, "  print_str \" \"");
    w(wt, 5, 1, "  print_int %%t2");
    w(wt, 5, 1, "  print_newline");
    w(wt, 6, 1, "  set $u = (u16 65535)");
    /* the count keeps its own type (i32) */
    w(wt, 7, 1, "  set %%t3 = (shl u16 $u (i32 15))");
    w(wt, 7, 1, "  set %%t4 = (shr u16 $u (i32 20))");
    w(wt, 7, 1, "  print_int %%t3");
    w(wt, 7, 1, "  print_str \" \"");
    w(wt, 7, 1, "  print_int %%t4");
    w(wt, 7, 1, "  print_str \" \"");
    w(wt, 7, 1, "  print_int (shl i32 (sub i32 $z (i32 1)) (i32 3))");
    w(wt, 7, 1, "  print_newline");
    /* && with a checked division on the right: branches into a bool temp */
    w(wt, 8, 1, "  set %%t5 = (ne bool $z (i32 0))");
    w(wt, 8, 1, "  branch %%t5 L1 L2");
    w(wt, 8, 1, "  L1:");
    w(wt, 8, 1, "  set %%t6 = (div i32 (i32 10) $z)");
    w(wt, 8, 1, "  set %%t5 = (gt bool %%t6 (i32 1))");
    w(wt, 8, 1, "  L2:");
    w(wt, 8, 1, "  set $ok = %%t5");
    /* an argument before one that needs statements is saved first */
    w(wt, 9, 1, "  set %%t7 = $ok");
    w(wt, 9, 1, "  branch $ok L3 L4");
    w(wt, 9, 1, "  L3:");
    w(wt, 9, 1, "  set %%t8 = (i32 1)");
    w(wt, 9, 1, "  jump L5");
    w(wt, 9, 1, "  L4:");
    w(wt, 9, 1, "  set %%t8 = (i32 2)");
    w(wt, 9, 1, "  L5:");
    w(wt, 9, 1, "  print_int %%t7");
    w(wt, 9, 1, "  print_str \" \"");
    w(wt, 9, 1, "  print_int %%t8");
    w(wt, 9, 1, "  print_newline");
    /* compound: load, right-hand side, store */
    w(wt, 10, 1, "  set %%t9 = $a");
    w(wt, 10, 1, "  set $a = (add i8 %%t9 (i8 100))");
    w(wt, 11, 1, "  set %%t10 = $u");
    w(wt, 11, 1, "  set $u = (add u16 %%t10 (u16 1))");
    w(wt, 12, 1, "  print_int $a");
    w(wt, 12, 1, "  print_str \" \"");
    w(wt, 12, 1, "  print_int $u");
    w(wt, 12, 1, "  print_str \" \"");
    w(wt, 12, 1, "  print_int (u64 18446744071562067968)");
    w(wt, 12, 1, "  print_newline");
    w(wt, 13, 1, "  print_str \"no newline \"");
    w(wt, 14, 1, "  print_str stderr \"to stderr \"");
    w(wt, 14, 1, "  print_int stderr $z");
    w(wt, 14, 1, "  print_newline stderr");
    w(wt, 15, 1, "  branch (gt bool $z (i32 0)) L6 L7");
    w(wt, 15, 1, "  L6:");
    w(wt, 16, 1, "  print_str \"pos\"");
    w(wt, 16, 1, "  print_newline");
    w(wt, 17, 1, "  jump L8");
    w(wt, 17, 1, "  L7:");
    w(wt, 17, 1, "  branch (eq bool $z (i32 0)) L9 L10");
    w(wt, 17, 1, "  L9:");
    w(wt, 18, 1, "  print_str \"zero\"");
    w(wt, 18, 1, "  print_newline");
    w(wt, 19, 1, "  jump L11");
    w(wt, 19, 1, "  L10:");
    w(wt, 20, 1, "  print_str \"neg\"");
    w(wt, 20, 1, "  print_newline");
    w(wt, 21, 1, "  L11:");
    w(wt, 21, 1, "  L8:");
    w(wt, 22, 1, "  set %%t11 = (div i32 (i32 7) $z)");
    w(wt, 22, 1, "  print_int %%t11");
    w(wt, 22, 1, "  print_newline");
    w(wt, 23, 1, "  return");
}

#define EXPR_STDOUT "-56 16\n32768 4095 -8\n0 2\n-56 0 18446744071562067968\nno newline zero\n"
/* the panic names the `/` of line 22 (§7: file:line:col) */
#define EXPR_STDERR "to stderr 0\nWHAT THE FUCK DID I DO WRONG: HE HAD TO SPLIT BY ZERO (prog.arnoldc:22:20)\n"

/* ---- 11. typed chain, unary operators, conditions, compound / and -- ------------ */

static const char CONV_SRC[] =
    "IT'S SHOWTIME\n"                                                                         /* 1 */
    "HEY CHRISTMAS TREE n: u8 YOU SET US UP 250\n"                                            /* 2 */
    "HEY CHRISTMAS TREE k\n"                                                                  /* 3 */
    "YOU SET US UP 3\n"                                                                       /* 4 */
    "GET TO THE CHOPPER n\n"                                                                  /* 5 */
    "HERE IS MY INVITATION n\n"                                                               /* 6 */
    "GET UP 10\n"                                                                             /* 7 */
    "KNOCK KNOCK k\n"                                                                         /* 8 */
    "ENOUGH TALK\n"                                                                           /* 9 */
    "TALK TO THE HAND n, \" \", -k, \" \", ~k, \" \", !k, \" \", @NO PROBLEMO\n"              /* 10 */
    "STICK AROUND k\n"                                                                        /* 11 */
    "HEY CHRISTMAS TREE q: i16 YOU SET US UP -32768\n"                                        /* 12 */
    "HE'LL LIVE q\n"                                                                          /* 13 */
    "GET TO THE CHOPPER q HE HAD TO SPLIT k\n"                                                /* 14 */
    "TALK TO THE HAND q\n"                                                                    /* 15 */
    "GET TO THE CHOPPER k GET DOWN 1\n"                                                       /* 16 */
    "CHILL\n"                                                                                 /* 17 */
    "HEY CHRISTMAS TREE t: i64 YOU SET US UP IF IT BLEEDS k WE CAN KILL IT 1 BULLSHIT k + 1\n" /* 18 */
    "TALK TO THE HAND t\n"                                                                    /* 19 */
    "YOU HAVE BEEN TERMINATED\n";                                                             /* 20 */

static void conv_build(B *b) {
    Symbol *n, *k, *q, *t;
    Stmt *ch, *wh;
    b_main(b, 1);
    n = s_tdecl(b, 2, "n", TY_U8, t_lit(b, at(b, 2, "250"), TY_U8, 250));
    k = s_decl(b, 3, "k", e_int(b, 4, 3)); /* legacy: i32, legacy literal */
    k->type = ty(b, TY_I32);
    /* chain into a u8: acc is u8; the && operand is converted to bool (S7) */
    ch = s_chain(b, 5, n, t_var(b, tok(b, 6), n));
    s_step(b, ch, BIN_ADD, 7, t_lit(b, tok(b, 7), TY_U8, 10));
    s_step(b, ch, BIN_LAND, 8, t_conv(b, TY_BOOL, t_var(b, tok(b, 8), k)));
    s_chain_end(b, ch, 9);
    s_tprint(b, 10, PRINT_LINE, 9, t_var(b, at(b, 10, "n"), n), t_str(b, at(b, 10, "\" \""), " "),
             t_un(b, UN_NEG, TY_I32, t_var(b, at_n(b, 10, "k", 1), k), at(b, 10, "-")),
             t_str(b, at_n(b, 10, "\" \"", 2), " "),
             t_un(b, UN_BITNOT, TY_I32, t_var(b, at_n(b, 10, "k", 2), k), at(b, 10, "~")),
             t_str(b, at_n(b, 10, "\" \"", 3), " "),
             t_un(b, UN_NOT, TY_BOOL, t_conv(b, TY_BOOL, t_var(b, at_n(b, 10, "k", 3), k)), at(b, 10, "!")),
             t_str(b, at_n(b, 10, "\" \"", 4), " "), t_bool(b, at(b, 10, "@NO PROBLEMO"), true));
    /* a legacy int condition: sema converts it to bool, lowering branches on the int */
    wh = s_while(b, 11, t_conv(b, TY_BOOL, t_var(b, tok(b, 11), k)));
    q = s_tdecl(b, 12, "q", TY_I16, t_lit(b, at(b, 12, "-32768"), TY_I16, -32768));
    s_tassign(b, 13, ASSIGN_DEC, q, BIN_SUB, NULL, at(b, 13, "HE'LL LIVE"));
    s_tassign(b, 14, ASSIGN_COMPOUND, q, BIN_DIV, t_conv(b, TY_I16, t_var(b, at(b, 14, "k"), k)),
              at(b, 14, "HE HAD TO SPLIT"));
    s_tprint(b, 15, PRINT_LINE, 1, t_var(b, tok(b, 15), q));
    s_tassign(b, 16, ASSIGN_COMPOUND, k, BIN_SUB, t_lit(b, tok(b, 16), TY_I32, 1), at(b, 16, "GET DOWN"));
    s_endwhile(b, wh, 17);
    t = s_tdecl(b, 18, "t", TY_I64,
                t_tern(b, TY_I64, t_conv(b, TY_BOOL, t_var(b, at(b, 18, "k"), k)), t_lit(b, at(b, 18, "1"), TY_I64, 1),
                       t_conv(b, TY_I64,
                              t_bin(b, BIN_ADD, TY_I32, t_var(b, at_n(b, 18, "k", 2), k),
                                    t_lit(b, at_n(b, 18, "1", 2), TY_I32, 1), at(b, 18, "+"))),
                       at(b, 18, "IF IT BLEEDS")));
    s_tprint(b, 19, PRINT_LINE, 1, t_var(b, tok(b, 19), t));
    b_end_func(b, 20);
}

static const Program CONV = {"conv", CONV_SRC, conv_build};

static void conv_want(Want *wt) {
    w(wt, 1, 1, "func main() void");
    w(wt, 2, 20, "  local u8 $n");
    w(wt, 3, 20, "  local i32 $k");
    w(wt, 12, 20, "  local i16 $q");
    w(wt, 18, 20, "  local i64 $t");
    w(wt, 0, 0, "  temp %%t1 u8");
    w(wt, 0, 0, "  temp %%t2 u8");
    w(wt, 0, 0, "  temp %%t3 u8");
    w(wt, 0, 0, "  temp %%t4 i16");
    w(wt, 0, 0, "  temp %%t5 i16");
    w(wt, 0, 0, "  temp %%t6 i16");
    w(wt, 0, 0, "  temp %%t7 i32");
    w(wt, 0, 0, "  temp %%t8 i64");
    w(wt, 2, 1, "  set $n = (u8 250)");
    w(wt, 3, 1, "  set $k = (i32 3)");
    w(wt, 6, 23, "  set %%t1 = $n");
    w(wt, 7, 1, "  set %%t2 = (add u8 %%t1 (u8 10))");
    /* chain step KNOCK KNOCK: the conversion of k to bool is dropped */
    w(wt, 8, 1, "  set %%t3 = (conv u8 (land bool %%t2 $k))");
    w(wt, 5, 1, "  set $n = %%t3");
    w(wt, 10, 1, "  print_int $n");
    w(wt, 10, 1, "  print_str \" \"");
    w(wt, 10, 1, "  print_int (neg i32 $k)");
    w(wt, 10, 1, "  print_str \" \"");
    w(wt, 10, 1, "  print_int (bitnot i32 $k)");
    w(wt, 10, 1, "  print_str \" \"");
    w(wt, 10, 1, "  print_int (not bool (conv bool $k))");
    w(wt, 10, 1, "  print_str \" \"");
    w(wt, 10, 1, "  print_int (bool true)");
    w(wt, 10, 1, "  print_newline");
    w(wt, 11, 1, "  L1:");
    /* a converted int condition branches on the int itself */
    w(wt, 11, 1, "  branch $k L2 L3");
    w(wt, 11, 1, "  L2:");
    w(wt, 12, 1, "  set $q = (i16 -32768)");
    /* HE'LL LIVE: load, then store the wrapped decrement */
    w(wt, 13, 1, "  set %%t4 = $q");
    w(wt, 13, 1, "  set $q = (sub i16 %%t4 (i16 1))");
    w(wt, 14, 1, "  set %%t5 = $q");
    w(wt, 14, 1, "  set %%t6 = (div i16 %%t5 (conv i16 $k))");
    w(wt, 14, 1, "  set $q = %%t6");
    w(wt, 15, 1, "  print_int $q");
    w(wt, 15, 1, "  print_newline");
    w(wt, 16, 1, "  set %%t7 = $k");
    w(wt, 16, 1, "  set $k = (sub i32 %%t7 (i32 1))");
    w(wt, 17, 1, "  jump L1");
    w(wt, 17, 1, "  L3:");
    w(wt, 18, 1, "  branch $k L4 L5");
    w(wt, 18, 1, "  L4:");
    w(wt, 18, 1, "  set %%t8 = (i64 1)");
    w(wt, 18, 1, "  jump L6");
    w(wt, 18, 1, "  L5:");
    w(wt, 18, 1, "  set %%t8 = (conv i64 (add i32 $k (i32 1)))");
    w(wt, 18, 1, "  L6:");
    w(wt, 18, 1, "  set $t = %%t8");
    w(wt, 19, 1, "  print_int $t");
    w(wt, 19, 1, "  print_newline");
    w(wt, 20, 1, "  return");
}

#define CONV_STDOUT "1 -3 -4 0 1\n10922\n16383\n32767\n1\n"

/* ---- 10. operator matrix (LIR built directly) ----------------------------------
 * For every integer type, every pair of boundary values and every operator:
 * one print of (op T $x $y), plus unary operators, every conversion and
 * comparisons against the type's own limits. The expected output is computed
 * here with 128-bit reference arithmetic. This checks emit_c's C for every
 * width and operator under -Wall -Wextra -Wpedantic -Werror and
 * -fsanitize=undefined (shifts of negative values, counts >= the width and
 * negative counts are masked; MIN / -1 and MIN % -1; no promotion to int). */

#if defined(__SIZEOF_INT128__)
#define HAVE_REF128 1
__extension__ typedef __int128 ref_i128;
__extension__ typedef unsigned __int128 ref_u128;

static const LType MX_TYPES[] = {LT_I8, LT_I16, LT_I32, LT_I64, LT_ISIZE, LT_U8, LT_U16, LT_U32, LT_U64, LT_USIZE};
#define MX_NTYPES (sizeof MX_TYPES / sizeof MX_TYPES[0])
#define MX_NVALS 6

static ref_i128 mx_wrap(ref_i128 v, LType t) {
    unsigned bits = ltype_bits(t);
    ref_u128 m = ((ref_u128)1 << bits) - 1, u = (ref_u128)v & m;
    if (ltype_is_signed(t) && ((u >> (bits - 1)) & 1)) return (ref_i128)(u | ~m);
    return (ref_i128)u;
}

static ref_i128 mx_min(LType t) { return ltype_is_signed(t) ? -((ref_i128)1 << (ltype_bits(t) - 1)) : 0; }
static ref_i128 mx_max(LType t) {
    return ltype_is_signed(t) ? ((ref_i128)1 << (ltype_bits(t) - 1)) - 1 : ((ref_i128)1 << ltype_bits(t)) - 1;
}

static ref_i128 mx_val(LType t, int i) {
    if (ltype_is_signed(t)) {
        ref_i128 v[MX_NVALS];
        v[0] = 0; v[1] = -1; v[2] = 7; v[3] = mx_min(t); v[4] = mx_min(t) + 1; v[5] = mx_max(t);
        return v[i];
    } else {
        ref_i128 v[MX_NVALS];
        v[0] = 0; v[1] = 1; v[2] = 7; v[3] = mx_max(t); v[4] = mx_max(t) - 1; v[5] = mx_max(t) / 2 + 1;
        return v[i];
    }
}

static void mx_dec(StrBuf *sb, ref_i128 v) {
    char tmp[64];
    int n = 0;
    ref_u128 u = v < 0 ? (ref_u128)0 - (ref_u128)v : (ref_u128)v;
    if (v < 0) strbuf_push(sb, '-');
    do {
        tmp[n++] = (char)('0' + (int)(u % 10));
        u /= 10;
    } while (u);
    while (n) strbuf_push(sb, tmp[--n]);
}

typedef struct MxBuilder {
    Arena *a;
    LFunc *f;
    StrBuf *want;
    StrId space;
} MxBuilder;

static void mx_print(MxBuilder *m, LExpr *e, ref_i128 want) {
    LStmt *s = lir_stmt(m->a, m->f, LS_PRINT_INT, span_none());
    s->print_int.value = e;
    s = lir_stmt(m->a, m->f, LS_PRINT_STR, span_none());
    s->print_str.bytes = m->space;
    s->print_str.len = 1;
    mx_dec(m->want, want);
    strbuf_push(m->want, ' ');
}

static LExpr *mx_imm(MxBuilder *m, LType t, ref_i128 v) { return lir_int(m->a, t, (uint64_t)(ref_u128)v); }

static ref_i128 mx_shift(BinOp op, LType t, ref_i128 x, ref_i128 count) {
    unsigned c = (unsigned)((uint64_t)(ref_u128)count & (ltype_bits(t) - 1));
    ref_i128 p = (ref_i128)1 << c;
    if (op == BIN_SHL) return mx_wrap((ref_i128)((ref_u128)mx_wrap(x, LT_U64) << c), t);
    if (x >= 0) return x / p;
    return -((-x + p - 1) / p);
}

static LProgram *matrix_program(Compiler *c, const SourceFile *src, StrBuf *want) {
    Arena *a = &c->arena;
    LProgram *p = ARENA_NEW(a, LProgram);
    LFunc *f = ARENA_NEW(a, LFunc);
    MxBuilder m;
    size_t ti, tj;
    int i, j;
    static const BinOp bin_ops[] = {BIN_ADD, BIN_SUB, BIN_MUL, BIN_BITAND, BIN_BITOR, BIN_BITXOR,
                                    BIN_SHL, BIN_SHR, BIN_DIV, BIN_MOD, BIN_EQ, BIN_NE,
                                    BIN_LT, BIN_LE, BIN_GT, BIN_GE, BIN_LAND, BIN_LOR};
    p->src = src;
    p->module_path = "";
    f->is_main = true;
    f->ret = LT_VOID;
    f->span = span_none();
    vec_push(a, p->funcs, f);
    p->main = f;
    m.a = a;
    m.f = f;
    m.want = want;
    m.space = compiler_intern(c, " ", 1);
    for (ti = 0; ti < MX_NTYPES; ti++) {
        LType t = MX_TYPES[ti];
        char xn[16], yn[16];
        LLocalId x, y;
        snprintf(xn, sizeof xn, "x_%s", ltype_name(t));
        snprintf(yn, sizeof yn, "y_%s", ltype_name(t));
        x = lir_add_local(a, f, compiler_intern(c, xn, strlen(xn)), t, span_none(), false);
        y = lir_add_local(a, f, compiler_intern(c, yn, strlen(yn)), t, span_none(), false);
        for (i = 0; i < MX_NVALS; i++) {
            ref_i128 xv = mx_val(t, i);
            LStmt *s = lir_stmt(a, f, LS_SET_LOCAL, span_none());
            s->set_local.dst = x;
            s->set_local.value = mx_imm(&m, t, xv);
            /* unary operators and conversions of x */
            mx_print(&m, lir_unary(a, UN_NEG, t, lir_local(a, f, x)), mx_wrap(-xv, t));
            mx_print(&m, lir_unary(a, UN_BITNOT, t, lir_local(a, f, x)), mx_wrap(~xv, t));
            mx_print(&m, lir_unary(a, UN_NOT, LT_BOOL, lir_local(a, f, x)), xv == 0);
            for (tj = 0; tj < MX_NTYPES; tj++)
                mx_print(&m, lir_conv(a, MX_TYPES[tj], lir_local(a, f, x)), mx_wrap(xv, MX_TYPES[tj]));
            mx_print(&m, lir_conv(a, LT_BOOL, lir_local(a, f, x)), xv != 0);
            mx_print(&m, lir_conv(a, t, lir_conv(a, LT_BOOL, lir_local(a, f, x))), xv != 0);
            /* comparisons that are constant for the type (-Wtype-limits) */
            mx_print(&m, lir_binary(a, BIN_LT, LT_BOOL, lir_local(a, f, x), mx_imm(&m, t, 0)), xv < 0);
            mx_print(&m, lir_binary(a, BIN_LE, LT_BOOL, lir_local(a, f, x), mx_imm(&m, t, mx_max(t))), 1);
            mx_print(&m, lir_binary(a, BIN_GE, LT_BOOL, lir_local(a, f, x), mx_imm(&m, t, mx_min(t))), 1);
            mx_print(&m, lir_binary(a, BIN_GT, LT_BOOL, lir_local(a, f, x), mx_imm(&m, t, mx_max(t))), 0);
            for (j = 0; j < MX_NVALS; j++) {
                ref_i128 yv = mx_val(t, j);
                size_t k;
                s = lir_stmt(a, f, LS_SET_LOCAL, span_none());
                s->set_local.dst = y;
                s->set_local.value = mx_imm(&m, t, yv);
                for (k = 0; k < sizeof bin_ops / sizeof bin_ops[0]; k++) {
                    BinOp op = bin_ops[k];
                    LType rt = (op == BIN_EQ || op == BIN_NE || op == BIN_LT || op == BIN_LE || op == BIN_GT ||
                                op == BIN_GE)
                                   ? LT_BOOL
                                   : t;
                    ref_i128 r;
                    LExpr *e;
                    switch (op) {
                    case BIN_ADD: r = mx_wrap(xv + yv, t); break;
                    case BIN_SUB: r = mx_wrap(xv - yv, t); break;
                    case BIN_MUL: r = mx_wrap((ref_i128)((ref_u128)xv * (ref_u128)yv), t); break;
                    case BIN_BITAND: r = mx_wrap(mx_wrap(xv, LT_U64) & mx_wrap(yv, LT_U64), t); break;
                    case BIN_BITOR: r = mx_wrap(mx_wrap(xv, LT_U64) | mx_wrap(yv, LT_U64), t); break;
                    case BIN_BITXOR: r = mx_wrap(mx_wrap(xv, LT_U64) ^ mx_wrap(yv, LT_U64), t); break;
                    case BIN_SHL: case BIN_SHR: r = mx_shift(op, t, xv, yv); break;
                    case BIN_DIV: if (yv == 0) continue; r = mx_wrap(xv / yv, t); break;
                    case BIN_MOD: if (yv == 0) continue; r = mx_wrap(xv % yv, t); break;
                    case BIN_EQ: r = xv == yv; break;
                    case BIN_NE: r = xv != yv; break;
                    case BIN_LT: r = xv < yv; break;
                    case BIN_LE: r = xv <= yv; break;
                    case BIN_GT: r = xv > yv; break;
                    case BIN_GE: r = xv >= yv; break;
                    case BIN_LAND: r = xv != 0 && yv != 0; break;
                    case BIN_LOR: r = xv != 0 || yv != 0; break;
                    default: continue;
                    }
                    if (op == BIN_LAND || op == BIN_LOR)
                        e = lir_binary(a, op, LT_BOOL, lir_conv(a, LT_BOOL, lir_local(a, f, x)),
                                       lir_conv(a, LT_BOOL, lir_local(a, f, y)));
                    else
                        e = lir_binary(a, op, rt, lir_local(a, f, x), lir_local(a, f, y));
                    if (op == BIN_DIV || op == BIN_MOD) {
                        /* lir.h: alone in its own LS_SET_TEMP */
                        LTempId tmp = lir_new_temp(a, f, t);
                        s = lir_stmt(a, f, LS_SET_TEMP, span_none());
                        s->set_temp.dst = tmp;
                        s->set_temp.value = e;
                        e = lir_temp(a, f, tmp);
                    }
                    mx_print(&m, e, r);
                }
                /* a shift count of another type (the count keeps its own type) */
                mx_print(&m, lir_binary(a, BIN_SHL, t, lir_local(a, f, x), lir_int(a, LT_I8, (uint64_t)(int64_t)-1)),
                         mx_shift(BIN_SHL, t, xv, -1));
                lir_stmt(a, f, LS_PRINT_NEWLINE, span_none());
                strbuf_push(want, '\n');
            }
        }
    }
    /* bool operands: & | ^ (clang's -Wbitwise-instead-of-logical), == !=,
     * conversions to integers; and a self-assignment (-Wself-assign) */
    {
        LLocalId x = lir_add_local(a, f, compiler_intern(c, "x_bool", 6), LT_BOOL, span_none(), false);
        LLocalId y = lir_add_local(a, f, compiler_intern(c, "y_bool", 6), LT_BOOL, span_none(), false);
        static const BinOp bool_ops[] = {BIN_BITAND, BIN_BITOR, BIN_BITXOR, BIN_EQ, BIN_NE};
        for (i = 0; i < 2; i++) {
            LStmt *s = lir_stmt(a, f, LS_SET_LOCAL, span_none());
            s->set_local.dst = x;
            s->set_local.value = lir_int(a, LT_BOOL, (uint64_t)i);
            s = lir_stmt(a, f, LS_SET_LOCAL, span_none());
            s->set_local.dst = x;
            s->set_local.value = lir_local(a, f, x);
            for (j = 0; j < 2; j++) {
                size_t k;
                s = lir_stmt(a, f, LS_SET_LOCAL, span_none());
                s->set_local.dst = y;
                s->set_local.value = lir_int(a, LT_BOOL, (uint64_t)j);
                for (k = 0; k < sizeof bool_ops / sizeof bool_ops[0]; k++) {
                    BinOp op = bool_ops[k];
                    int r = op == BIN_BITAND ? (i & j) : op == BIN_BITOR ? (i | j) : op == BIN_BITXOR ? (i ^ j)
                          : op == BIN_EQ ? (i == j) : (i != j);
                    mx_print(&m, lir_binary(a, op, LT_BOOL, lir_local(a, f, x), lir_local(a, f, y)), r);
                }
                mx_print(&m, lir_unary(a, UN_NOT, LT_BOOL, lir_local(a, f, y)), !j);
                for (ti = 0; ti < MX_NTYPES; ti++) mx_print(&m, lir_conv(a, MX_TYPES[ti], lir_local(a, f, y)), j);
                lir_stmt(a, f, LS_PRINT_NEWLINE, span_none());
                strbuf_push(want, '\n');
            }
        }
    }
    lir_stmt(a, f, LS_RETURN, span_none());
    return p;
}

static void test_matrix(TestState *ts, Env *env) {
    Compiler *c = calloc(1, sizeof *c);
    Options o;
    StrBuf want;
    LProgram *p;
    Exe exe;
    const SourceFile *src;
    options_init(&o);
    o.plain = true;
    o.color = COLOR_NEVER;
    compiler_init(c, &o);
    src = source_add(&c->sources, "matrix.arnoldc", "", 0);
    strbuf_init(&want, &c->arena);
    p = matrix_program(c, src, &want);
    (void)build(ts, env, c, p, "matrix", &exe);
    run_expect(ts, env, &exe, "matrix", "", strbuf_cstr(&want), 0, NULL);
    compiler_free(c);
    free(c);
}
#else
static void test_matrix(TestState *ts, Env *env) {
    (void)env;
    printf("test_lower: note: no 128-bit integers; skipping the operator matrix\n");
    ts->skipped++;
}
#endif

/* ==== M3: functions, globals, control flow, floats ===================================
 * 11. CTL: a hand-annotated AST (what sema promises, S13-S25): a global, typed
 *     functions with a call in an expression whose earlier operand is a
 *     global the callee writes, a labelled counting loop holding a switch
 *     with continue and a labelled break, a do-while with continue (to the
 *     condition), a while-step loop with continue (to the step), and main
 *     returning its exit status. LIR dump + compile + run.
 * 12. FLOATS (LIR built directly): float constants (§8 printing goldens,
 *     NaN / inf / -0 through ar_f*_from_bits, exact hex literals), f32 and
 *     f64 arithmetic, fmod, IEEE comparisons, conversions (f64 -> f32
 *     overflow, int -> float rounding), float globals with non-finite
 *     constant initialisers, a bool switch, I WON'T BE BACK.
 * 13. F2I matrix (LIR built directly): every integer type x {f32, f64} x
 *     NaN, +-inf, +-0 and every power of two around each type's bounds +-1
 *     ulp, against an independent 128-bit reference; run under UBSan
 *     (clang's -fsanitize=undefined includes float-cast-overflow). */

/* ---- M3 builder helpers ------------------------------------------------------ */

static FuncSig *t_sig(B *b, TypeKind ret, int n, ...) {
    FuncSig *sig = ARENA_NEW(&b->c.arena, FuncSig);
    const Type **ps = n ? ARENA_NEW_ARRAY(&b->c.arena, const Type *, (size_t)n) : NULL;
    va_list ap;
    int i;
    va_start(ap, n);
    for (i = 0; i < n; i++) ps[i] = ty(b, (TypeKind)va_arg(ap, int));
    va_end(ap);
    sig->ret = ty(b, ret);
    sig->params = (const Type *const *)ps;
    sig->nparams = (uint32_t)n;
    sig->legacy = false;
    return sig;
}

/* LISTEN TO ME VERY CAREFULLY name(...) GIVE THESE PEOPLE AIR T (compact) */
static Decl *b_tfunc(B *b, const char *name, unsigned open, FuncSig *sig) {
    Decl *d = b_method(b, name, sig->ret->kind != TY_VOID, open);
    d->func.name.span = at(b, open, name);
    d->func.legacy_header = false;
    d->func.header = FUNC_HEADER_COMPACT;
    d->func.sig = sig;
    d->func.sym->sig = sig;
    d->func.sym->decl_span = d->func.name.span;
    return d;
}

static Symbol *t_param(B *b, const char *name, unsigned line, TypeKind t) {
    Param p;
    memset(&p, 0, sizeof p);
    p.name.name = nm(b, name);
    p.name.span = at(b, line, name);
    p.type = t_typex(b, p.name.span, t);
    p.span = ln(b, line);
    p.sym = new_local(b, SYM_PARAM, name, line);
    p.sym->decl_span = p.name.span;
    p.sym->type = ty(b, t);
    vec_push(&b->c.arena, b->d->func.params, p);
    return p.sym;
}

/* top-level HEY CHRISTMAS TREE name: T [YOU SET US UP init] */
static Symbol *b_global(B *b, unsigned line, const char *name, TypeKind t, Expr *init, bool is_const) {
    Decl *d = ast_new_decl(&b->c.arena, DECL_VAR, ln(b, line));
    Symbol *s = ARENA_NEW(&b->c.arena, Symbol);
    d->var.name.name = nm(b, name);
    d->var.name.span = at(b, line, name);
    d->var.type = t_typex(b, d->var.name.span, t);
    d->var.init = init;
    d->var.is_const = is_const;
    s->kind = is_const ? SYM_CONST : SYM_GLOBAL;
    s->name = d->var.name.name;
    s->decl_span = d->var.name.span;
    s->index = (uint32_t)vec_len(b->m->globals);
    s->owner = d;
    s->type = ty(b, t);
    s->var = &d->var;
    d->var.sym = s;
    vec_push(&b->c.arena, b->m->globals, d);
    return s;
}

/* name(args...) of type ret (CALL_PAREN, in an expression) */
static Expr *t_call(B *b, Span sp, Decl *callee, int n, ...) {
    Expr *e = ast_new_expr(&b->c.arena, EXPR_CALL, sp);
    Expr *cn = ast_new_expr(&b->c.arena, EXPR_NAME, sp);
    va_list ap;
    int i;
    cn->name.name = callee->func.name.name;
    cn->name.span = sp;
    cn->sym = callee->func.sym;
    e->call.form = CALL_PAREN;
    e->call.callee = cn;
    e->type = callee->func.sig->ret;
    va_start(ap, n);
    for (i = 0; i < n; i++) vec_push(&b->c.arena, e->call.args, va_arg(ap, Expr *));
    va_end(ap);
    return e;
}

/* LET'S PARTY label (label_line, 0 = none) / TWO WEEKS var FROM a UNTIL b [BY s] */
static Stmt *s_for(B *b, unsigned label_line, const char *label, unsigned line, const char *var, TypeKind t, Expr *from,
                   Expr *until, Expr *by, int step_sign) {
    Stmt *s = add_stmt(b, STMT_FOR, line);
    s->for_.var.name = nm(b, var);
    s->for_.var.span = at(b, line, var);
    s->for_.from = from;
    s->for_.until = until;
    s->for_.by = by;
    s->for_.from_span = at(b, line, "FROM");
    s->for_.until_span = at(b, line, "UNTIL");
    if (by) s->for_.by_span = at(b, line, "BY");
    s->for_.step_sign = step_sign;
    if (label) {
        s->for_.loop.label.name = nm(b, label);
        s->for_.loop.label.span = at(b, label_line, label);
        s->for_.loop.label_span = ln(b, label_line);
    }
    s->for_.loop.loop_id = line; /* distinct per loop: its line */
    s->for_.sym = new_local(b, SYM_VAR, var, line);
    s->for_.sym->decl_span = s->for_.var.span;
    s->for_.sym->decl_stmt = s;
    s->for_.sym->type = ty(b, t);
    push_block(b, &s->for_.body, line);
    return s;
}

static void s_endfor(B *b, Stmt *s, unsigned line) {
    b->depth--;
    s->for_.end_span = ln(b, line);
}

static Stmt *s_switch(B *b, unsigned line, Expr *value) {
    Stmt *s = add_stmt(b, STMT_SWITCH, line);
    s->switch_.value = value;
    s->switch_.default_index = -1;
    b->depth++; /* placeholder so s_case can always close the previous arm */
    b->stack[b->depth - 1] = NULL;
    return s;
}

/* MY DADDY IS v... (n values) or, with n == 0, YOU LACK DISCIPLINE */
static void s_case(B *b, Stmt *sw, unsigned line, int n, ...) {
    SwitchCase c;
    va_list ap;
    int i;
    b->depth--;
    memset(&c, 0, sizeof c);
    c.span = ln(b, line);
    c.is_default = n == 0;
    va_start(ap, n);
    for (i = 0; i < n; i++) vec_push(&b->c.arena, c.values, va_arg(ap, Expr *));
    va_end(ap);
    if (c.is_default) sw->switch_.default_index = (int)vec_len(sw->switch_.cases);
    vec_push(&b->c.arena, sw->switch_.cases, c);
    push_block(b, &sw->switch_.cases[vec_len(sw->switch_.cases) - 1].body, line);
}

static void s_endswitch(B *b, Stmt *sw, unsigned line) {
    b->depth--;
    sw->switch_.end_span = ln(b, line);
}

static void s_jump(B *b, unsigned line, StmtKind k, Stmt *target, const char *label) {
    Stmt *s = add_stmt(b, k, line);
    s->jump.target = target;
    if (label) {
        s->jump.label.name = nm(b, label);
        s->jump.label.span = at(b, line, label);
    }
}

static Stmt *s_do(B *b, unsigned line) {
    Stmt *s = add_stmt(b, STMT_DO_WHILE, line);
    s->do_.loop.loop_id = line;
    push_block(b, &s->do_.body, line);
    return s;
}

static void s_enddo(B *b, Stmt *s, unsigned line, Expr *cond) {
    b->depth--;
    s->do_.cond = cond;
    s->do_.cond_span = at(b, line, "DO IT AGAIN");
}

/* ---- 11. CTL ------------------------------------------------------------------- */

static const char CTL_SRC[] =
    "HEY CHRISTMAS TREE g: i32 YOU SET US UP 5\n"                                  /* 1 */
    "LISTEN TO ME VERY CAREFULLY bump(n: i32) GIVE THESE PEOPLE AIR i32\n"         /* 2 */
    "GET TO THE CHOPPER g GET UP n\n"                                              /* 3 */
    "I'LL BE BACK g\n"                                                             /* 4 */
    "HASTA LA VISTA, BABY\n"                                                       /* 5 */
    "LISTEN TO ME VERY CAREFULLY add(a: i32, b: i32) GIVE THESE PEOPLE AIR i32\n"  /* 6 */
    "I'LL BE BACK a GET UP b\n"                                                    /* 7 */
    "HASTA LA VISTA, BABY\n"                                                       /* 8 */
    "IT'S SHOWTIME\n"                                                              /* 9 */
    "GIVE THESE PEOPLE AIR i32\n"                                                  /* 10 */
    "TALK TO THE HAND add(g, bump(10))\n"                                          /* 11 */
    "LET'S PARTY outer\n"                                                          /* 12 */
    "TWO WEEKS i FROM 0 UNTIL 10 BY 3\n"                                           /* 13 */
    "WHO IS YOUR DADDY AND WHAT DOES HE DO i\n"                                    /* 14 */
    "MY DADDY IS 3\n"                                                              /* 15 */
    "DON'T DISTURB MY FRIEND HE'S DEAD TIRED\n"                                    /* 16 */
    "MY DADDY IS 9\n"                                                              /* 17 */
    "GET OUT outer\n"                                                              /* 18 */
    "YOU LACK DISCIPLINE\n"                                                        /* 19 */
    "TALK TO THE HAND i\n"                                                         /* 20 */
    "STOP WHINING\n"                                                               /* 21 */
    "CHILL\n"                                                                      /* 22 */
    "HEY CHRISTMAS TREE k: i32 YOU SET US UP 0\n"                                  /* 23 */
    "COME ON DO IT\n"                                                              /* 24 */
    "IT'S TURBO TIME k\n"                                                          /* 25 */
    "BECAUSE I'M GOING TO SAY PLEASE k == 2\n"                                     /* 26 */
    "DON'T DISTURB MY FRIEND HE'S DEAD TIRED\n"                                    /* 27 */
    "YOU HAVE NO RESPECT FOR LOGIC\n"                                              /* 28 */
    "TALK TO THE HAND k\n"                                                         /* 29 */
    "DO IT AGAIN k < 4\n"                                                          /* 30 */
    "STICK AROUND k > 0 ONE MORE REP HE'LL LIVE k\n"                               /* 31 */
    "BECAUSE I'M GOING TO SAY PLEASE k == 3\n"                                     /* 32 */
    "DON'T DISTURB MY FRIEND HE'S DEAD TIRED\n"                                    /* 33 */
    "YOU HAVE NO RESPECT FOR LOGIC\n"                                              /* 34 */
    "TALK TO THE HAND k\n"                                                         /* 35 */
    "CHILL\n"                                                                      /* 36 */
    "I'LL BE BACK 3\n"                                                             /* 37 */
    "YOU HAVE BEEN TERMINATED\n";                                                  /* 38 */

#define CTL_STDOUT "20\n0\n6\n1\n3\n4\n4\n2\n1\n"

static void ctl_build(B *b) {
    Symbol *g, *n, *pa, *pb, *i, *k;
    Decl *bump, *add, *mn;
    Stmt *fr, *sw, *dw, *wl, *iff;
    g = b_global(b, 1, "g", TY_I32, t_lit(b, at(b, 1, "5"), TY_I32, 5), false);

    bump = b_tfunc(b, "bump", 2, t_sig(b, TY_I32, 1, (int)TY_I32));
    n = t_param(b, "n", 2, TY_I32);
    s_tassign(b, 3, ASSIGN_COMPOUND, g, BIN_ADD, t_var(b, at(b, 3, "n"), n), at(b, 3, "GET UP"));
    s_ret(b, 4, t_var(b, at(b, 4, "g"), g));
    b_end_func(b, 5);

    add = b_tfunc(b, "add", 6, t_sig(b, TY_I32, 2, (int)TY_I32, (int)TY_I32));
    pa = t_param(b, "a", 6, TY_I32);
    pb = t_param(b, "b", 6, TY_I32);
    s_ret(b, 7, t_bin(b, BIN_ADD, TY_I32, t_var(b, at(b, 7, "a"), pa), t_var(b, at_n(b, 7, "b", 1), pb),
                      at(b, 7, "GET UP")));
    b_end_func(b, 8);

    mn = b_main(b, 9);
    mn->func.returns_value = true;
    mn->func.returns_span = ln(b, 10);
    mn->func.ret_type = t_typex(b, at(b, 10, "i32"), TY_I32);
    mn->func.sig = t_sig(b, TY_I32, 0);
    s_tprint(b, 11, PRINT_LINE, 1,
             t_call(b, at(b, 11, "add"), add, 2, t_var(b, at_n(b, 11, "g", 1), g),
                    t_call(b, at(b, 11, "bump"), bump, 1, t_lit(b, at(b, 11, "10"), TY_I32, 10))));
    fr = s_for(b, 12, "outer", 13, "i", TY_I32, t_lit(b, at(b, 13, "0"), TY_I32, 0),
               t_lit(b, at(b, 13, "10"), TY_I32, 10), t_lit(b, at(b, 13, "3"), TY_I64, 3), 1);
    i = fr->for_.sym;
    sw = s_switch(b, 14, t_var(b, at_n(b, 14, "i", 1), i));
    s_case(b, sw, 15, 1, t_lit(b, at(b, 15, "3"), TY_I32, 3));
    s_jump(b, 16, STMT_CONTINUE, fr, NULL);
    s_case(b, sw, 17, 1, t_lit(b, at(b, 17, "9"), TY_I32, 9));
    s_jump(b, 18, STMT_BREAK, fr, "outer");
    s_case(b, sw, 19, 0);
    s_tprint(b, 20, PRINT_LINE, 1, t_var(b, at(b, 20, "i"), i));
    s_endswitch(b, sw, 21);
    s_endfor(b, fr, 22);

    k = s_tdecl(b, 23, "k", TY_I32, t_lit(b, at(b, 23, "0"), TY_I32, 0));
    dw = s_do(b, 24);
    s_tassign(b, 25, ASSIGN_INC, k, BIN_ADD, NULL, ln(b, 25));
    iff = s_if(b, 26, t_bin(b, BIN_EQ, TY_BOOL, t_var(b, at(b, 26, "k"), k), t_lit(b, at(b, 26, "2"), TY_I32, 2),
                            at(b, 26, "==")));
    s_jump(b, 27, STMT_CONTINUE, dw, NULL);
    s_endif(b, iff, 28);
    s_tprint(b, 29, PRINT_LINE, 1, t_var(b, at(b, 29, "k"), k));
    s_enddo(b, dw, 30, t_bin(b, BIN_LT, TY_BOOL, t_var(b, at(b, 30, "k"), k), t_lit(b, at(b, 30, "4"), TY_I32, 4),
                             at(b, 30, "<")));

    wl = s_while(b, 31, t_bin(b, BIN_GT, TY_BOOL, t_var(b, at(b, 31, "k"), k), t_lit(b, at(b, 31, "0"), TY_I32, 0),
                              at(b, 31, ">")));
    wl->while_.loop.loop_id = 31;
    wl->while_.step_span = at(b, 31, "ONE MORE REP");
    wl->while_.step = ast_new_stmt(&b->c.arena, STMT_ASSIGN, span_join(at(b, 31, "HE'LL LIVE"), at_n(b, 31, "k", 2)));
    wl->while_.step->assign.form = ASSIGN_DEC;
    wl->while_.step->assign.op = BIN_SUB;
    wl->while_.step->assign.op_span = at(b, 31, "HE'LL LIVE");
    wl->while_.step->assign.target = t_var(b, at_n(b, 31, "k", 2), k);
    iff = s_if(b, 32, t_bin(b, BIN_EQ, TY_BOOL, t_var(b, at(b, 32, "k"), k), t_lit(b, at(b, 32, "3"), TY_I32, 3),
                            at(b, 32, "==")));
    s_jump(b, 33, STMT_CONTINUE, wl, NULL);
    s_endif(b, iff, 34);
    s_tprint(b, 35, PRINT_LINE, 1, t_var(b, at(b, 35, "k"), k));
    s_endwhile(b, wl, 36);
    s_ret(b, 37, t_lit(b, at(b, 37, "3"), TY_I32, 3));
    b_end_func(b, 38);
}

static const Program CTL = {"ctl", CTL_SRC, ctl_build};

static void ctl_want(Want *wt) {
    w(wt, 1, 1, "global i32 @g = (i32 5)");
    w(wt, 0, 0, "");
    w(wt, 2, 1, "func bump(i32 $n) i32");
    w(wt, 0, 0, "  temp %%t1 i32");
    w(wt, 3, 1, "  set %%t1 = @g");
    w(wt, 3, 1, "  set @g = (add i32 %%t1 $n)");
    w(wt, 4, 1, "  return @g");
    w(wt, 5, 1, "  return (i32 0)");
    w(wt, 0, 0, "");
    w(wt, 6, 1, "func add(i32 $a, i32 $b) i32");
    w(wt, 7, 1, "  return (add i32 $a $b)");
    w(wt, 8, 1, "  return (i32 0)");
    w(wt, 0, 0, "");
    w(wt, 9, 1, "func main() i32");
    w(wt, 13, 11, "  local i32 $i");
    w(wt, 23, 20, "  local i32 $k");
    w(wt, 0, 0, "  temp %%t1 i32");
    w(wt, 0, 0, "  temp %%t2 i32");
    w(wt, 0, 0, "  temp %%t3 i32");
    w(wt, 0, 0, "  temp %%t4 u64");
    w(wt, 0, 0, "  temp %%t5 u64");
    w(wt, 0, 0, "  temp %%t6 u64");
    w(wt, 0, 0, "  temp %%t7 i32");
    w(wt, 0, 0, "  temp %%t8 i32");
    w(wt, 0, 0, "  temp %%t9 i32");
    /* g is read BEFORE bump(10) writes it: add(5, 15) == 20 */
    w(wt, 11, 1, "  set %%t1 = @g");
    w(wt, 11, 1, "  call %%t2 = bump((i32 10))");
    w(wt, 11, 1, "  call %%t3 = add(%%t1, %%t2)");
    w(wt, 11, 1, "  print_int %%t3");
    w(wt, 11, 1, "  print_newline");
    /* constant step 3 (an i64): only the up path, no zero check */
    w(wt, 13, 1, "  branch (le bool (i32 10) (i32 0)) L1 L2");
    w(wt, 13, 1, "  L2:");
    w(wt, 13, 1, "  set %%t6 = (div u64 (sub u64 (sub u64 (conv u64 (i32 10)) (conv u64 (i32 0))) (u64 1)) (conv u64 (i64 3)))");
    w(wt, 13, 1, "  set %%t4 = (add u64 %%t6 (u64 1))");
    w(wt, 13, 1, "  set %%t5 = (u64 0)");
    w(wt, 13, 1, "  L3:");
    w(wt, 13, 1, "  branch (eq bool %%t5 %%t4) L1 L4");
    w(wt, 13, 1, "  L4:");
    w(wt, 13, 1, "  set $i = (conv i32 (add u64 (conv u64 (i32 0)) (mul u64 %%t5 (conv u64 (i64 3)))))");
    w(wt, 14, 1, "  set %%t7 = $i");
    w(wt, 14, 1, "  switch %%t7 [3 -> L6, 9 -> L7] default L8");
    w(wt, 15, 1, "  L6:");
    /* continue in a switch arm -> the counting loop's Lcont (L9) */
    w(wt, 16, 1, "  jump L9");
    w(wt, 21, 1, "  jump L5");
    w(wt, 17, 1, "  L7:");
    /* GET OUT outer -> the loop's end (L1), not the switch's (L5) */
    w(wt, 18, 1, "  jump L1");
    w(wt, 21, 1, "  jump L5");
    w(wt, 19, 1, "  L8:");
    w(wt, 20, 1, "  print_int $i");
    w(wt, 20, 1, "  print_newline");
    w(wt, 21, 1, "  jump L5");
    w(wt, 21, 1, "  L5:");
    w(wt, 22, 1, "  L9:");
    w(wt, 22, 1, "  set %%t5 = (add u64 %%t5 (u64 1))");
    w(wt, 22, 1, "  jump L3");
    w(wt, 22, 1, "  L1:");
    w(wt, 23, 1, "  set $k = (i32 0)");
    w(wt, 24, 1, "  L10:");
    w(wt, 25, 1, "  set %%t8 = $k");
    w(wt, 25, 1, "  set $k = (add i32 %%t8 (i32 1))");
    w(wt, 26, 1, "  branch (eq bool $k (i32 2)) L12 L13");
    w(wt, 26, 1, "  L12:");
    /* do-while continue -> the condition (L14) */
    w(wt, 27, 1, "  jump L14");
    w(wt, 28, 1, "  L13:");
    w(wt, 29, 1, "  print_int $k");
    w(wt, 29, 1, "  print_newline");
    w(wt, 30, 1, "  L14:");
    w(wt, 30, 1, "  branch (lt bool $k (i32 4)) L10 L11");
    w(wt, 30, 1, "  L11:");
    w(wt, 31, 1, "  L15:");
    w(wt, 31, 1, "  branch (gt bool $k (i32 0)) L16 L17");
    w(wt, 31, 1, "  L16:");
    w(wt, 32, 1, "  branch (eq bool $k (i32 3)) L18 L19");
    w(wt, 32, 1, "  L18:");
    /* while-step continue -> the step (L20) */
    w(wt, 33, 1, "  jump L20");
    w(wt, 34, 1, "  L19:");
    w(wt, 35, 1, "  print_int $k");
    w(wt, 35, 1, "  print_newline");
    w(wt, 31, 33, "  L20:");
    w(wt, 31, 33, "  set %%t9 = $k");
    w(wt, 31, 33, "  set $k = (sub i32 %%t9 (i32 1))");
    w(wt, 36, 1, "  jump L15");
    w(wt, 36, 1, "  L17:");
    w(wt, 37, 1, "  return (i32 3)");
    w(wt, 38, 1, "  return (i32 0)");
}

/* ---- 12. FLOATS (LIR built directly) ------------------------------------------- */

typedef struct FlB {
    Compiler *c;
    Arena *a;
    LProgram *p;
    LFunc *f;
    StrBuf *want;
} FlB;

static double fl_bits(uint64_t b) {
    double d;
    memcpy(&d, &b, sizeof d);
    return d;
}

static float fl_bits32(uint32_t b) {
    float f;
    memcpy(&f, &b, sizeof f);
    return f;
}

static LLocalId fl_local(FlB *F, const char *name, LType t) {
    return lir_add_local(F->a, F->f, compiler_intern(F->c, name, strlen(name)), t, span_none(), false);
}

static void fl_set(FlB *F, LLocalId id, LExpr *v) {
    LStmt *s = lir_stmt(F->a, F->f, LS_SET_LOCAL, span_none());
    s->set_local.dst = id;
    s->set_local.value = v;
}

static LExpr *fl_c(FlB *F, LType t, double v) { return lir_float(F->a, t, v); }
static LExpr *fl_l(FlB *F, LLocalId id) { return lir_local(F->a, F->f, id); }

/* print e (float: shortest round-trip; otherwise as an integer), newline */
static void fl_print(FlB *F, LExpr *e, const char *want) {
    LStmt *s;
    if (ltype_is_float(e->type)) {
        s = lir_stmt(F->a, F->f, LS_PRINT_FLOAT, span_none());
        s->print_float.value = e;
    } else {
        s = lir_stmt(F->a, F->f, LS_PRINT_INT, span_none());
        s->print_int.value = e;
    }
    lir_stmt(F->a, F->f, LS_PRINT_NEWLINE, span_none());
    if (!want) return; /* never runs */
    strbuf_puts(F->want, want);
    strbuf_push(F->want, '\n');
}

static LExpr *fl_bin(FlB *F, BinOp op, LType t, LExpr *x, LExpr *y) {
    bool cmp = op == BIN_EQ || op == BIN_NE || op == BIN_LT || op == BIN_LE || op == BIN_GT || op == BIN_GE;
    return lir_binary(F->a, op, cmp ? LT_BOOL : t, x, y);
}

static LGlobalId fl_global(FlB *F, const char *name, LType t, LExpr *init) {
    LGlobal g;
    memset(&g, 0, sizeof g);
    g.name = compiler_intern(F->c, name, strlen(name));
    g.type = t;
    g.init = init;
    g.span = span_none();
    vec_push(F->a, F->p->globals, g);
    return (LGlobalId)(vec_len(F->p->globals) - 1);
}

static LProgram *floats_program(Compiler *c, const SourceFile *src, StrBuf *want) {
    FlB F;
    LLocalId a, b, x, y, ci, bl;
    LGlobalId gd, gn, gf, gz, gi, gu;
    LStmt *s;
    LCase cs;
    const double inf = fl_bits(UINT64_C(0x7ff0000000000000)), nan = fl_bits(UINT64_C(0x7ff8000000000000));
    LLabelId lt, lf, lend;
    F.c = c;
    F.a = &c->arena;
    F.want = want;
    F.p = ARENA_NEW(F.a, LProgram);
    F.p->src = src;
    F.p->module_path = "";
    F.f = ARENA_NEW(F.a, LFunc);
    F.f->is_main = true;
    F.f->ret = LT_I32;
    F.f->span = span_none();
    vec_push(F.a, F.p->funcs, F.f);
    F.p->main = F.f;
    a = fl_local(&F, "a", LT_F64);
    b = fl_local(&F, "b", LT_F64);
    x = fl_local(&F, "x", LT_F32);
    y = fl_local(&F, "y", LT_F32);
    ci = fl_local(&F, "ci", LT_I64);
    bl = fl_local(&F, "bl", LT_BOOL);
    /* globals with constant initialisers, non-finite ones included */
    gd = fl_global(&F, "gd", LT_F64, fl_c(&F, LT_F64, inf));
    gn = fl_global(&F, "gn", LT_F64, fl_c(&F, LT_F64, nan));
    gf = fl_global(&F, "gf", LT_F32, fl_c(&F, LT_F32, -inf));
    gz = fl_global(&F, "gz", LT_F64, fl_c(&F, LT_F64, -0.0));
    gi = fl_global(&F, "gi", LT_I64, lir_int(F.a, LT_I64, (uint64_t)(int64_t)-5));
    gu = fl_global(&F, "gu", LT_U8, NULL);
    {
        LGlobal k;
        memset(&k, 0, sizeof k); /* a constant: never emitted */
        k.name = compiler_intern(c, "K", 1);
        k.type = LT_I32;
        k.init = lir_int(F.a, LT_I32, 3);
        k.is_const = true;
        vec_push(F.a, F.p->globals, k);
    }

    /* §8 printing goldens (constants: hex literals and from_bits) */
    fl_print(&F, fl_c(&F, LT_F64, 0.1), "0.1");
    fl_print(&F, fl_c(&F, LT_F64, 100.0), "100");
    fl_print(&F, fl_c(&F, LT_F64, 10.0), "10");
    fl_print(&F, fl_c(&F, LT_F64, 123456.0), "123456");
    fl_print(&F, fl_c(&F, LT_F64, 1e16), "10000000000000000");
    fl_print(&F, fl_c(&F, LT_F64, 1e21), "1e+21");
    fl_print(&F, fl_c(&F, LT_F64, 1e300), "1e+300");
    fl_print(&F, fl_c(&F, LT_F64, -0.0), "-0");
    fl_print(&F, fl_c(&F, LT_F64, nan), "nan");
    fl_print(&F, fl_c(&F, LT_F64, inf), "inf");
    fl_print(&F, fl_c(&F, LT_F64, -inf), "-inf");
    fl_print(&F, fl_c(&F, LT_F64, 1.5e-7), "1.5e-07");
    fl_print(&F, fl_c(&F, LT_F64, 5e-324), "5e-324");
    fl_print(&F, fl_c(&F, LT_F64, 1.7976931348623157e308), "1.7976931348623157e+308");
    fl_print(&F, fl_c(&F, LT_F32, (double)0.1f), "0.1");
    fl_print(&F, fl_c(&F, LT_F32, (double)fl_bits32(0x7f7fffffu)), "3.4028235e+38");
    fl_print(&F, fl_c(&F, LT_F32, (double)fl_bits32(0x00000001u)), "1e-45");
    fl_print(&F, fl_c(&F, LT_F32, -inf), "-inf");
    fl_print(&F, fl_c(&F, LT_F32, nan), "nan");

    /* arithmetic on locals (not folded by the C compiler's constant rules) */
    fl_set(&F, a, fl_c(&F, LT_F64, 0.1));
    fl_set(&F, b, fl_c(&F, LT_F64, 0.2));
    fl_print(&F, fl_bin(&F, BIN_ADD, LT_F64, fl_l(&F, a), fl_l(&F, b)), "0.30000000000000004");
    fl_set(&F, x, fl_c(&F, LT_F32, (double)0.1f));
    fl_set(&F, y, fl_c(&F, LT_F32, (double)0.2f));
    fl_print(&F, fl_bin(&F, BIN_ADD, LT_F32, fl_l(&F, x), fl_l(&F, y)), "0.3");
    /* f32 stays f32: (16777216 + 1) - 16777216 == 0 in f32 (1 in f64) */
    fl_set(&F, x, fl_c(&F, LT_F32, 16777216.0));
    fl_set(&F, y, fl_c(&F, LT_F32, 1.0));
    fl_print(&F, fl_bin(&F, BIN_SUB, LT_F32, fl_bin(&F, BIN_ADD, LT_F32, fl_l(&F, x), fl_l(&F, y)), fl_l(&F, x)), "0");
    /* no FP contraction: a * b + c rounds twice (an fma gives -2^-54) */
    fl_set(&F, a, fl_c(&F, LT_F64, 1.0 + 1.0 / 134217728.0));
    fl_set(&F, b, fl_c(&F, LT_F64, 1.0 - 1.0 / 134217728.0));
    fl_print(&F, fl_bin(&F, BIN_ADD, LT_F64, fl_bin(&F, BIN_MUL, LT_F64, fl_l(&F, a), fl_l(&F, b)), fl_c(&F, LT_F64, -1.0)),
             "0");
    fl_set(&F, a, fl_c(&F, LT_F64, 1e308));
    fl_set(&F, b, fl_c(&F, LT_F64, 10.0));
    fl_print(&F, fl_bin(&F, BIN_MUL, LT_F64, fl_l(&F, a), fl_l(&F, b)), "inf");
    fl_set(&F, a, fl_c(&F, LT_F64, -1.0));
    fl_set(&F, b, fl_c(&F, LT_F64, 0.0));
    fl_print(&F, fl_bin(&F, BIN_DIV, LT_F64, fl_l(&F, a), fl_l(&F, b)), "-inf");
    fl_print(&F, fl_bin(&F, BIN_DIV, LT_F64, fl_l(&F, b), fl_l(&F, b)), "nan");
    fl_print(&F, fl_bin(&F, BIN_DIV, LT_F64, fl_l(&F, a), fl_c(&F, LT_F64, 0.0)), "-inf");
    fl_print(&F, lir_unary(F.a, UN_NEG, LT_F64, fl_l(&F, b)), "-0");
    fl_print(&F, fl_bin(&F, BIN_MUL, LT_F64, fl_c(&F, LT_F64, -0.0), fl_l(&F, b)), "-0");
    fl_set(&F, a, fl_c(&F, LT_F64, 7.5));
    fl_set(&F, b, fl_c(&F, LT_F64, 2.0));
    fl_print(&F, fl_bin(&F, BIN_MOD, LT_F64, fl_l(&F, a), fl_l(&F, b)), "1.5");
    fl_print(&F, fl_bin(&F, BIN_MOD, LT_F64, lir_unary(F.a, UN_NEG, LT_F64, fl_l(&F, a)), fl_l(&F, b)), "-1.5");
    fl_print(&F, fl_bin(&F, BIN_MOD, LT_F64, fl_l(&F, a), fl_c(&F, LT_F64, 0.0)), "nan");
    fl_set(&F, x, fl_c(&F, LT_F32, 7.5));
    fl_print(&F, fl_bin(&F, BIN_MOD, LT_F32, fl_l(&F, x), fl_c(&F, LT_F32, 2.0)), "1.5");
    fl_set(&F, x, fl_c(&F, LT_F32, 3e38));
    fl_print(&F, fl_bin(&F, BIN_MUL, LT_F32, fl_l(&F, x), fl_c(&F, LT_F32, 10.0)), "inf");
    /* IEEE comparisons */
    fl_set(&F, a, fl_c(&F, LT_F64, nan));
    fl_set(&F, b, fl_c(&F, LT_F64, 1.0));
    fl_print(&F, fl_bin(&F, BIN_EQ, LT_F64, fl_l(&F, a), fl_l(&F, a)), "0");
    fl_print(&F, fl_bin(&F, BIN_NE, LT_F64, fl_l(&F, a), fl_l(&F, a)), "1");
    fl_print(&F, fl_bin(&F, BIN_LT, LT_F64, fl_l(&F, a), fl_l(&F, b)), "0");
    fl_print(&F, fl_bin(&F, BIN_GE, LT_F64, fl_l(&F, a), fl_l(&F, b)), "0");
    fl_print(&F, fl_bin(&F, BIN_EQ, LT_F64, fl_c(&F, LT_F64, -0.0), fl_c(&F, LT_F64, 0.0)), "1");
    fl_print(&F, fl_bin(&F, BIN_GT, LT_F64, fl_c(&F, LT_F64, inf), fl_c(&F, LT_F64, 1.7976931348623157e308)), "1");
    fl_set(&F, x, fl_c(&F, LT_F32, (double)0.1f));
    fl_print(&F, fl_bin(&F, BIN_LE, LT_F32, fl_l(&F, x), fl_c(&F, LT_F32, (double)0.1f)), "1");
    /* conversions */
    fl_set(&F, a, fl_c(&F, LT_F64, 1e40));
    fl_print(&F, lir_conv(F.a, LT_F32, fl_l(&F, a)), "inf");
    fl_print(&F, lir_conv(F.a, LT_F32, lir_unary(F.a, UN_NEG, LT_F64, fl_l(&F, a))), "-inf");
    fl_set(&F, a, fl_c(&F, LT_F64, 0.1));
    fl_print(&F, lir_conv(F.a, LT_F32, fl_l(&F, a)), "0.1");
    fl_print(&F, lir_conv(F.a, LT_F64, fl_l(&F, x)), "0.10000000149011612");
    fl_set(&F, ci, lir_int(F.a, LT_I64, UINT64_C(0x7fffffffffffffff)));
    fl_print(&F, lir_conv(F.a, LT_F64, fl_l(&F, ci)), "9223372036854776000");
    fl_print(&F, lir_conv(F.a, LT_F32, lir_conv(F.a, LT_U64, lir_unary(F.a, UN_NEG, LT_I64, lir_int(F.a, LT_I64, 1)))),
             "18446744000000000000");
    fl_set(&F, ci, lir_int(F.a, LT_I64, 16777217));
    fl_print(&F, lir_conv(F.a, LT_F32, fl_l(&F, ci)), "16777216");
    fl_set(&F, a, fl_c(&F, LT_F64, nan));
    fl_print(&F, lir_conv(F.a, LT_I32, fl_l(&F, a)), "0");
    fl_set(&F, a, fl_c(&F, LT_F64, -inf));
    fl_print(&F, lir_conv(F.a, LT_U8, fl_l(&F, a)), "0");
    fl_print(&F, lir_conv(F.a, LT_I8, fl_l(&F, a)), "-128");
    fl_set(&F, a, fl_c(&F, LT_F64, 1e10));
    fl_print(&F, lir_conv(F.a, LT_I32, fl_l(&F, a)), "2147483647");
    fl_set(&F, a, fl_c(&F, LT_F64, -2.9));
    fl_print(&F, lir_conv(F.a, LT_I32, fl_l(&F, a)), "-2");
    fl_set(&F, x, fl_c(&F, LT_F32, 3e9));
    fl_print(&F, lir_conv(F.a, LT_U32, fl_l(&F, x)), "3000000000");
    fl_print(&F, lir_conv(F.a, LT_I32, fl_l(&F, x)), "2147483647");
    /* globals: constant initialisers (inf / NaN / -0 as constant expressions) */
    fl_print(&F, lir_global(F.a, F.p, gd), "inf");
    fl_print(&F, lir_global(F.a, F.p, gn), "nan");
    fl_print(&F, lir_global(F.a, F.p, gf), "-inf");
    fl_print(&F, lir_global(F.a, F.p, gz), "-0");
    fl_print(&F, lir_global(F.a, F.p, gi), "-5");
    fl_print(&F, lir_global(F.a, F.p, gu), "0");
    s = lir_stmt(F.a, F.f, LS_SET_GLOBAL, span_none());
    s->set_global.dst = gd;
    s->set_global.value = fl_bin(&F, BIN_MUL, LT_F64, lir_global(F.a, F.p, gd), fl_c(&F, LT_F64, -1.0));
    s = lir_stmt(F.a, F.f, LS_SET_GLOBAL, span_none());
    s->set_global.dst = gu;
    s->set_global.value = lir_global(F.a, F.p, gu); /* `gu = gu` */
    fl_print(&F, lir_global(F.a, F.p, gd), "-inf");
    /* a switch on a bool: C switch over int, every arm a goto */
    fl_set(&F, bl, lir_int(F.a, LT_BOOL, 1));
    lt = lir_new_label(F.f);
    lf = lir_new_label(F.f);
    lend = lir_new_label(F.f);
    s = lir_stmt(F.a, F.f, LS_SWITCH, span_none());
    s->sw.value = fl_l(&F, bl);
    cs.value = 1;
    cs.target = lt;
    vec_push(F.a, s->sw.cases, cs);
    s->sw.default_label = lf;
    lir_stmt(F.a, F.f, LS_LABEL, span_none())->label = lt;
    fl_print(&F, lir_int(F.a, LT_I32, 11), "11");
    lir_stmt(F.a, F.f, LS_JUMP, span_none())->label = lend;
    lir_stmt(F.a, F.f, LS_LABEL, span_none())->label = lf;
    fl_print(&F, lir_int(F.a, LT_I32, 22), NULL);
    lir_stmt(F.a, F.f, LS_JUMP, span_none())->label = lend;
    lir_stmt(F.a, F.f, LS_LABEL, span_none())->label = lend;
    /* I WON'T BE BACK 7: stdout flushed, nothing after it runs */
    s = lir_stmt(F.a, F.f, LS_EXIT, span_none());
    s->exit_.code = lir_int(F.a, LT_I32, 7);
    fl_print(&F, lir_int(F.a, LT_I32, 99), NULL);
    s = lir_stmt(F.a, F.f, LS_RETURN, span_none());
    s->ret.value = lir_int(F.a, LT_I32, 0);
    return F.p;
}

static void test_floats(TestState *ts, Env *env) {
    Compiler *c = calloc(1, sizeof *c);
    Options o;
    StrBuf want, dump;
    LProgram *p;
    Exe exe;
    const SourceFile *src;
    const char *ctext;
    options_init(&o);
    o.plain = true;
    o.color = COLOR_NEVER;
    compiler_init(c, &o);
    src = source_add(&c->sources, "floats.arnoldc", "", 0);
    strbuf_init(&want, &c->arena);
    p = floats_program(c, src, &want);
    ctext = build(ts, env, c, p, "floats", &exe);
    /* C shape: exact hex literals, from_bits in bodies, constant
     * expressions in initialisers, saturating helpers, goto-only switch */
    CHECK(ts, strstr(ctext, "static AR_UNUSED double a_g__2gd = (1.0 / 0.0);\n") != NULL);
    CHECK(ts, strstr(ctext, "static AR_UNUSED double a_g__2gn = (0.0 / 0.0);\n") != NULL);
    CHECK(ts, strstr(ctext, "static AR_UNUSED float a_g__2gf = (-1.0f / 0.0f);\n") != NULL);
    CHECK(ts, strstr(ctext, "static AR_UNUSED double a_g__2gz = (-0x0p+0);\n") != NULL);
    CHECK(ts, strstr(ctext, "static AR_UNUSED int64_t a_g__2gi = ((int64_t)-5LL);\n") != NULL);
    CHECK(ts, strstr(ctext, "static AR_UNUSED uint8_t a_g__2gu = 0;\n") != NULL);
    CHECK(ts, strstr(ctext, "a_g__1K") == NULL); /* constants are not emitted */
    CHECK(ts, strstr(ctext, "    ar_print_f64((0x1.999999999999ap-4));\n") != NULL);
    CHECK(ts, strstr(ctext, "    ar_print_f32((0x1.99999ap-4f));\n") != NULL);
    CHECK(ts, strstr(ctext, "    ar_print_f64(ar_f64_from_bits((uint64_t)0x7ff8000000000000ULL));\n") != NULL);
    CHECK(ts, strstr(ctext, "    ar_print_f32(ar_f32_from_bits((uint32_t)0xff800000UL));\n") != NULL);
    CHECK(ts, strstr(ctext, "    ar_print_f64((0x0.0000000000001p-1022));\n") != NULL);
    CHECK(ts, strstr(ctext, "    ar_print_f64(((double)(v_a + v_b)));\n") != NULL);
    CHECK(ts, strstr(ctext, "    ar_print_f64(ar_fmod_f64(v_a, v_b));\n") != NULL);
    CHECK(ts, strstr(ctext, "    ar_print_i64((int64_t)ar_eq_f((double)v_a, (double)v_a));\n") != NULL);
    CHECK(ts, strstr(ctext, "    ar_print_i64((int64_t)ar_f2i_i32_f64(v_a));\n") != NULL);
    CHECK(ts, strstr(ctext, "    ar_print_f32(ar_f64_to_f32(v_a));\n") != NULL);
    CHECK(ts, strstr(ctext, "    switch ((int32_t)v_bl) {\n    case ((int32_t)1LL): goto a_L1;\n    default: goto a_L2;\n    }\n") !=
                  NULL);
    CHECK(ts, strstr(ctext, "    ar_exit(((int32_t)7LL));\n") != NULL);
    CHECK(ts, strstr(ctext, "    (void)a_g__2gu;\n") != NULL);
    CHECK(ts, strstr(ctext, "#pragma STDC FP_CONTRACT OFF\n") != NULL);
    CHECK(ts, strstr(ctext, " return a__showtime(); }\n") != NULL); /* M8: one-line C main */
    CHECK(ts, strstr(ctext, "break;") == NULL && strstr(ctext, "continue;") == NULL);
    run_expect(ts, env, &exe, "floats", "", strbuf_cstr(&want), 7, NULL);
    /* the dump formats of the new kinds */
    strbuf_init(&dump, &c->arena);
    lir_dump(p, &dump);
    CHECK(ts, strstr(dump.data, "global f64 @gd = (f64 inf)\n") != NULL);
    CHECK(ts, strstr(dump.data, "global f32 @gf = (f32 -inf)\n") != NULL);
    CHECK(ts, strstr(dump.data, "global u8 @gu\n") != NULL);
    CHECK(ts, strstr(dump.data, "const i32 @K = (i32 3)\n") != NULL);
    CHECK(ts, strstr(dump.data, "  print_float (f64 0.1)\n") != NULL);
    CHECK(ts, strstr(dump.data, "  print_float (f32 0.1)\n") != NULL);
    CHECK(ts, strstr(dump.data, "  print_float (f64 -0)\n") != NULL);
    CHECK(ts, strstr(dump.data, "  print_float (f64 nan)\n") != NULL);
    CHECK(ts, strstr(dump.data, "  print_float (f64 1e+21)\n") != NULL);
    CHECK(ts, strstr(dump.data, "  set @gd = (mul f64 @gd (f64 -1))\n") != NULL);
    CHECK(ts, strstr(dump.data, "  switch $bl [true -> L1] default L2\n") != NULL);
    CHECK(ts, strstr(dump.data, "  exit (i32 7)\n") != NULL);
    CHECK(ts, strstr(dump.data, "  print_int (conv i32 $a)\n") != NULL);
    compiler_free(c);
    free(c);
}

/* ---- 13. F2I matrix (LIR built directly) ---------------------------------------- */
#if defined(HAVE_REF128)
/* Independent reference: exact truncation from the IEEE bits, saturated in
 * 128-bit arithmetic. */
static ref_i128 f2i_ref(double x, LType t) {
    uint64_t b;
    int ex, sh;
    uint64_t m;
    ref_i128 v, lo = mx_min(t), hi = mx_max(t);
    memcpy(&b, &x, sizeof b);
    ex = (int)((b >> 52) & 0x7ff);
    m = b & ((UINT64_C(1) << 52) - 1);
    if (ex == 0x7ff) {
        if (m) return 0;                    /* NaN */
        return (b >> 63) ? lo : hi;         /* +-inf */
    }
    if (ex == 0) {
        v = 0;
    } else {
        m |= UINT64_C(1) << 52;
        sh = ex - 1075;
        if (sh >= 0) v = sh > 70 ? ((ref_i128)1 << 100) : (ref_i128)m << sh;
        else v = -sh >= 64 ? 0 : (ref_i128)(m >> -sh);
        if (b >> 63) v = -v;
    }
    return v < lo ? lo : v > hi ? hi : v;
}

static double f2i_up(double x, LType ft) {
    if (ft == LT_F32) {
        float f = (float)x;
        uint32_t u;
        memcpy(&u, &f, 4);
        u = (u >> 31) ? (u == 0x80000000u ? 1u : u - 1) : u + 1;
        memcpy(&f, &u, 4);
        return (double)f;
    } else {
        uint64_t u;
        memcpy(&u, &x, 8);
        u = (u >> 63) ? (u == UINT64_C(0x8000000000000000) ? 1u : u - 1) : u + 1;
        memcpy(&x, &u, 8);
        return x;
    }
}

static double f2i_down(double x, LType ft) { return -f2i_up(-x, ft); }

static LProgram *f2i_program(Compiler *c, const SourceFile *src, StrBuf *want, size_t *count) {
    static const LType FTS[] = {LT_F32, LT_F64};
    Arena *a = &c->arena;
    LProgram *p = ARENA_NEW(a, LProgram);
    LFunc *f = ARENA_NEW(a, LFunc);
    MxBuilder m;
    LLocalId xs[2];
    double vals[400];
    size_t nv = 0, ti, fi, i;
    int k, sg;
    p->src = src;
    p->module_path = "";
    f->is_main = true;
    f->ret = LT_VOID;
    vec_push(a, p->funcs, f);
    p->main = f;
    m.a = a;
    m.f = f;
    m.want = want;
    m.space = compiler_intern(c, " ", 1);
    xs[0] = lir_add_local(a, f, compiler_intern(c, "x32", 3), LT_F32, span_none(), false);
    xs[1] = lir_add_local(a, f, compiler_intern(c, "x64", 3), LT_F64, span_none(), false);
    vals[nv++] = fl_bits(UINT64_C(0x7ff8000000000000));
    vals[nv++] = fl_bits(UINT64_C(0xfff8000000000001));
    vals[nv++] = fl_bits(UINT64_C(0x7ff0000000000000));
    vals[nv++] = fl_bits(UINT64_C(0xfff0000000000000));
    vals[nv++] = 0.0;
    vals[nv++] = -0.0;
    vals[nv++] = 0.5;
    vals[nv++] = -0.5;
    vals[nv++] = 0.99999;
    vals[nv++] = -1.5;
    vals[nv++] = 340282346638528859811704183484516925440.0; /* FLT_MAX */
    vals[nv++] = -340282346638528859811704183484516925440.0;
    vals[nv++] = 1.7976931348623157e308;
    vals[nv++] = -1.7976931348623157e308;
    for (k = 6; k <= 65; k++) {
        double pw = 1.0;
        int j;
        if (!(k <= 9 || (k >= 14 && k <= 17) || (k >= 30 && k <= 33) || k >= 62)) continue;
        for (j = 0; j < k; j++) pw *= 2.0;
        for (sg = -1; sg <= 1; sg += 2) {
            double v = sg * pw;
            vals[nv++] = v;
            vals[nv++] = v - 1.0;
            vals[nv++] = v + 1.0;
            vals[nv++] = v - 0.5;
            for (fi = 0; fi < 2; fi++) {
                vals[nv++] = f2i_up(v, FTS[fi]);
                vals[nv++] = f2i_down(v, FTS[fi]);
            }
        }
    }
    for (ti = 0; ti < MX_NTYPES; ti++) {
        LType t = MX_TYPES[ti];
        for (fi = 0; fi < 2; fi++) {
            LType ft = FTS[fi];
            for (i = 0; i < nv; i++) {
                double v = vals[i];
                LStmt *s;
                if (ft == LT_F32 && v == v && (v > 3.4028234663852886e38 || v < -3.4028234663852886e38) &&
                    v != fl_bits(UINT64_C(0x7ff0000000000000)) && v != fl_bits(UINT64_C(0xfff0000000000000)))
                    continue; /* not an f32 value */
                if (ft == LT_F32 && v == v && (double)(float)v != v) continue;
                s = lir_stmt(a, f, LS_SET_LOCAL, span_none());
                s->set_local.dst = xs[fi];
                s->set_local.value = lir_float(a, ft, v);
                mx_print(&m, lir_conv(a, t, lir_local(a, f, xs[fi])), f2i_ref(v, t));
                (*count)++;
            }
            lir_stmt(a, f, LS_PRINT_NEWLINE, span_none());
            strbuf_push(want, '\n');
        }
    }
    lir_stmt(a, f, LS_RETURN, span_none());
    return p;
}

static void test_f2i(TestState *ts, Env *env) {
    Compiler *c = calloc(1, sizeof *c);
    Options o;
    StrBuf want;
    LProgram *p;
    Exe exe;
    size_t count = 0;
    options_init(&o);
    o.plain = true;
    o.color = COLOR_NEVER;
    compiler_init(c, &o);
    strbuf_init(&want, &c->arena);
    p = f2i_program(c, source_add(&c->sources, "f2i.arnoldc", "", 0), &want, &count);
    CHECK(ts, count > 1500);
    (void)build(ts, env, c, p, "f2i", &exe);
    run_expect(ts, env, &exe, "f2i", "", strbuf_cstr(&want), 0, NULL);
    compiler_free(c);
    free(c);
}
#else
static void test_f2i(TestState *ts, Env *env) {
    (void)env;
    printf("test_lower: note: no 128-bit integers; skipping the float -> int matrix\n");
    ts->skipped++;
}
#endif

/* ---- M2 programs from source (parse_module + sema_check + lowering) ------------
 * End to end through the real front end (default dialect): the classic
 * goldens (fizzbuzz, gcd, Collatz), typed arithmetic at every width, casts,
 * literals, compound assignments, prints, panics with their column. */

typedef struct SrcRun {
    const char *name;
    const char *text;
    const char *want_out;
    int want_status;
    const char *want_err; /* NULL: empty */
} SrcRun;

static const SrcRun M2_RUNS[] = {
    {"fizzbuzz",
     "IT'S SHOWTIME\n"
     "HEY CHRISTMAS TREE i: i32 YOU SET US UP 1\n"
     "STICK AROUND i I'M AN OBSOLETE DESIGN 15\n"
     "BECAUSE I'M GOING TO SAY PLEASE i % 15 == 0\n"
     "TALK TO THE HAND \"FizzBuzz\"\n"
     "BULLSHIT BECAUSE I'M GOING TO SAY PLEASE i I LET HIM GO 3 YOU ARE NOT YOU YOU ARE ME 0\n"
     "TALK TO THE HAND \"Fizz\"\n"
     "BULLSHIT BECAUSE I'M GOING TO SAY PLEASE i % 5 == 0\n"
     "TALK TO THE HAND \"Buzz\"\n"
     "BULLSHIT\n"
     "TALK TO THE HAND i\n"
     "YOU HAVE NO RESPECT FOR LOGIC\n"
     "IT'S TURBO TIME i\n"
     "CHILL\n"
     "YOU HAVE BEEN TERMINATED\n",
     "1\n2\nFizz\n4\nBuzz\nFizz\n7\n8\nFizz\nBuzz\n11\nFizz\n13\n14\nFizzBuzz\n", 0, NULL},
    {"gcd",
     "IT'S SHOWTIME\n"
     "HEY CHRISTMAS TREE a: u64 YOU SET US UP 1071\n"
     "HEY CHRISTMAS TREE b: u64 YOU SET US UP 462\n"
     "STICK AROUND b IT'S NOT A TUMOR 0\n"
     "HEY CHRISTMAS TREE t: u64 YOU SET US UP b\n"
     "GET TO THE CHOPPER b HERE IS MY INVITATION a I LET HIM GO b\n"
     "GET TO THE CHOPPER a HERE IS MY INVITATION t\n"
     "CHILL\n"
     "TALK TO THE HAND \"gcd = \", a\n"
     "YOU HAVE BEEN TERMINATED\n",
     "gcd = 21\n", 0, NULL},
    {"collatz",
     "IT'S SHOWTIME\n"
     "HEY CHRISTMAS TREE n: i64 YOU SET US UP 27\n"
     "HEY CHRISTMAS TREE steps: i32\n"
     "HEY CHRISTMAS TREE peak: i64 YOU SET US UP n\n"
     "STICK AROUND n != 1\n"
     "GET TO THE CHOPPER n HERE IS MY INVITATION IF IT BLEEDS n % 2 == 0 WE CAN KILL IT n / 2 BULLSHIT 3 * n + 1\n"
     "BECAUSE I'M GOING TO SAY PLEASE n LET OFF SOME STEAM BENNET peak\n"
     "GET TO THE CHOPPER peak HERE IS MY INVITATION n\n"
     "YOU HAVE NO RESPECT FOR LOGIC\n"
     "IT'S TURBO TIME steps\n"
     "CHILL\n"
     "TALK TO THE HAND steps, \" \", peak\n"
     "YOU HAVE BEEN TERMINATED\n",
     "111 9232\n", 0, NULL},
    {"widths",
     "IT'S SHOWTIME\n"
     "HEY CHRISTMAS TREE b: u8 YOU SET US UP 200 + 100\n"
     "HEY CHRISTMAS TREE c: MILK IS FOR BABIES YOU SET US UP 127\n"
     "IT'S TURBO TIME c\n"
     "HEY CHRISTMAS TREE big: BIG MISTAKE YOU SET US UP @max(i64)\n"
     "HEY CHRISTMAS TREE u: u32 YOU SET US UP 0xFFFF_FFFF\n"
     "HEY CHRISTMAS TREE m: i32 YOU SET US UP -2147483648\n"
     "HEY CHRISTMAS TREE s: i16 YOU SET US UP -1\n"
     "TALK TO THE HAND b, \" \", c, \" \", big, \" \", u + 1, \" \", I'M A COP YOU IDIOT(u8, 300), \" \", I'M A COP YOU IDIOT(i8, u)\n"
     "TALK TO THE HAND m / -1, \" \", m % -1, \" \", -1 << 3, \" \", m >> 31, \" \", 0b1010 ^ 0xF, \" \", 'A'\n"
     "TALK TO THE HAND -m, \" \", ~0, \" \", NOT TO BE @I LIED, \" \", 1 << 33, \" \", s << 15, \" \", s >> 40\n"
     "TALK TO THE HAND I'M A COP YOU IDIOT(u16, s), \" \", I'M A COP YOU IDIOT(i64, u), \" \", I'M A COP YOU IDIOT(bool, m), \" \", @min(i8), \" \", @max(usize)\n"
     "HEY CHRISTMAS TREE sz: isize YOU SET US UP m\n"
     "HEY CHRISTMAS TREE us: usize YOU SET US UP u\n"
     "TALK TO THE HAND sz * 2, \" \", us * us, \" \", us - us - 1\n"
     "YOU HAVE BEEN TERMINATED\n",
     "44 -128 9223372036854775807 0 44 -1\n"
     "-2147483648 0 -8 -1 5 65\n"
     "-2147483648 -1 1 2 -32768 -1\n"
     "65535 4294967295 1 -128 18446744073709551615\n"
     "-4294967296 18446744065119617025 18446744073709551615\n",
     0, NULL},
    {"compound",
     "IT'S SHOWTIME\n"
     "HEY CHRISTMAS TREE x: i16 YOU SET US UP 1000\n"
     "GET TO THE CHOPPER x YOU'RE FIRED 40\n"
     "TALK TO THE HAND x\n"
     "GET TO THE CHOPPER x HE HAD TO SPLIT 7\n"
     "GET TO THE CHOPPER x I LET HIM GO 1000\n"
     "GET TO THE CHOPPER x WHAT A HOTHEAD 4\n"
     "GET TO THE CHOPPER x EVERYBODY CHILL 2\n"
     "GET TO THE CHOPPER x COOL PARTY 1\n"
     "GET TO THE CHOPPER x THEY WERE ALL BAD 0xFF\n"
     "GET TO THE CHOPPER x ONLY THEIR MOTHER CAN TELL THEM APART 0x100\n"
     "GET TO THE CHOPPER x GET DOWN 482\n"
     "GET TO THE CHOPPER x + 2\n"
     "TALK TO THE HAND x\n"
     "HEY CHRISTMAS TREE y: u8\n"
     "HE'LL LIVE y\n"
     "TALK TO THE HAND y\n"
     "GET TO THE CHOPPER x HERE IS MY INVITATION x + 2 * 3 - (4 - 1)\n"
     "TALK TO THE HAND x\n"
     "HEY CHRISTMAS TREE w: u8 YOU SET US UP 0\n"
     "GET TO THE CHOPPER w\n"
     "HERE IS MY INVITATION 250\n"
     "GET UP 10\n"
     "ENOUGH TALK\n"
     "TALK TO THE HAND w\n"
     "YOU HAVE BEEN TERMINATED\n",
     "-25536\n1\n255\n4\n4\n", 0, NULL},
    {"streams",
     "IT'S SHOWTIME\n"
     "WHISPER TO THE HAND \"a\", 1\n"
     "WHISPER TO THE HAND \"b\" \"c\"\n"
     "TALK TO THE HAND \"\"\n"
     "DILLON! YOU SON OF A BITCH \"err \", @NO PROBLEMO, \" \", 'x'\n"
     "TALK TO THE HAND \"done\" SHUT UP a trailing comment\n"
     "// a comment\n"
     "SHUT UP another one\n"
     "YOU HAVE BEEN TERMINATED\n",
     "a1bc\ndone\n", 0, "err 1 120\n"},
    {"logic",
     "IT'S SHOWTIME\n"
     "HEY CHRISTMAS TREE z: i32 YOU SET US UP 0\n"
     "HEY CHRISTMAS TREE ok: bool YOU SET US UP z == 0 || 1 / z == 1\n"
     "TALK TO THE HAND ok, \" \", z != 0 && 5 / z > 0, \" \", IF IT BLEEDS ok WE CAN KILL IT 10 BULLSHIT 20 + 1, \" \", "
     "IF IT BLEEDS z WE CAN KILL IT 10 BULLSHIT 20 + 1\n"
     "STICK AROUND z < 3 && 6 / (3 - z) > 1\n"
     "IT'S TURBO TIME z\n"
     "CHILL\n"
     "TALK TO THE HAND z\n"
     "YOU HAVE BEEN TERMINATED\n",
     "1 0 10 21\n3\n", 0, NULL},
    {"chain_short_circuit",
     "IT'S SHOWTIME\n"
     "HEY CHRISTMAS TREE z: i32 YOU SET US UP 0\n"
     "HEY CHRISTMAS TREE r: i32 YOU SET US UP 0\n"
     "GET TO THE CHOPPER r\n"
     "HERE IS MY INVITATION z\n"
     "KNOCK KNOCK 1 / z == 1\n"
     "CONSIDER THAT A DIVORCE 5 / (z + 1) == 5\n"
     "ENOUGH TALK\n"
     "TALK TO THE HAND r\n"
     "BECAUSE I'M GOING TO SAY PLEASE z > 0\n"
     "TALK TO THE HAND \"no\"\n"
     "BULLSHIT BECAUSE I'M GOING TO SAY PLEASE 10 / (z + 2) == 5\n"
     "TALK TO THE HAND \"five\"\n"
     "BULLSHIT BECAUSE I'M GOING TO SAY PLEASE 10 / z == 5\n"
     "TALK TO THE HAND \"not reached\"\n"
     "YOU HAVE NO RESPECT FOR LOGIC\n"
     "YOU HAVE BEEN TERMINATED\n",
     "1\nfive\n", 0, NULL},
    {"divpanic",
     "IT'S SHOWTIME\n"
     "HEY CHRISTMAS TREE z: i32 YOU SET US UP 0\n"
     "TALK TO THE HAND \"before\"\n"
     "TALK TO THE HAND 1 + 10 I LET HIM GO z\n"
     "YOU HAVE BEEN TERMINATED\n",
     "before\n", 1, "WHAT THE FUCK DID I DO WRONG: I LET HIM GO BY ZERO (prog.arnoldc:4:25)\n"},
    {"divpanic_paren",
     "IT'S SHOWTIME\n"
     "HEY CHRISTMAS TREE z: u8 YOU SET US UP 0\n"
     "TALK TO THE HAND (1 +\n"
     "    2 / z)\n"
     "YOU HAVE BEEN TERMINATED\n",
     "", 1, "WHAT THE FUCK DID I DO WRONG: HE HAD TO SPLIT BY ZERO (prog.arnoldc:4:7)\n"},
};

static void m2_run(TestState *ts, Env *env, const SrcRun *r);

/* An else-if chain far longer than the 1000-level nesting bound (E0111):
 * its arms do not nest in the source, and every pass walks them
 * iteratively, so it compiles and selects the right arm. */
static void test_long_else_if(TestState *ts, Env *env) {
    enum { ARMS = 3000 };
    StrBuf sb;
    SrcRun r;
    unsigned i;
    strbuf_init(&sb, &env->a);
    strbuf_puts(&sb, "IT'S SHOWTIME\nHEY CHRISTMAS TREE a YOU SET US UP 2999\nBECAUSE I'M GOING TO SAY PLEASE a == 0\n"
                     "TALK TO THE HAND 0\n");
    for (i = 1; i < ARMS; i++)
        strbuf_printf(&sb, "BULLSHIT BECAUSE I'M GOING TO SAY PLEASE a == %u\nHEY CHRISTMAS TREE q YOU SET US UP %u\n"
                           "TALK TO THE HAND q GET UP 1\n",
                      i, i);
    strbuf_puts(&sb, "BULLSHIT\nTALK TO THE HAND -1\nYOU HAVE NO RESPECT FOR LOGIC\nYOU HAVE BEEN TERMINATED\n");
    memset(&r, 0, sizeof r);
    r.name = "long_else_if";
    r.text = strbuf_cstr(&sb);
    r.want_out = "3000\n";
    r.want_status = 0;
    m2_run(ts, env, &r);
}

static void test_m2_pipeline(TestState *ts, Env *env) {
    size_t i;
    for (i = 0; i < sizeof M2_RUNS / sizeof M2_RUNS[0]; i++) m2_run(ts, env, &M2_RUNS[i]);
    test_long_else_if(ts, env);
}

static void m2_run(TestState *ts, Env *env, const SrcRun *r) {
    {
        Compiler *c = calloc(1, sizeof *c);
        Options o;
        const SourceFile *src;
        AstModule *m;
        Exe exe;
        bool ok;
        options_init(&o);
        o.plain = true;
        o.color = COLOR_NEVER;
        o.error_limit = 0;
        compiler_init(c, &o);
        src = source_add(&c->sources, "prog.arnoldc", r->text, strlen(r->text));
        m = parse_module(c, src);
        ok = !diag_has_errors(&c->diag) && sema_check(c, m) && !diag_has_errors(&c->diag);
        if (!ok) fprintf(stderr, "m2 %s: front-end errors:\n%s\n", r->name, all_diags(c));
        CHECK(ts, ok);
        if (ok) {
            LProgram *p = lower_program(c, m);
            CHECK(ts, !diag_has_errors(&c->diag));
            if (!diag_has_errors(&c->diag)) {
                /* warnings (W0311 ...) are expected in some programs; build
                 * checks that emission adds no diagnostic */
                (void)build(ts, env, c, p, arena_printf(&env->a, "m2_%s", r->name), &exe);
                run_expect(ts, env, &exe, r->name, "", r->want_out, r->want_status, r->want_err);
            } else {
                fprintf(stderr, "m2 %s: lowering errors:\n%s\n", r->name, all_diags(c));
            }
        }
        compiler_free(c);
        free(c);
    }
}

/* ---- M3 programs from source (parse_module + sema_check + lowering) ------------
 * Through the real front end: argument and operand order with side-effecting
 * calls that write a global (and a MARS target that is a global); counting
 * loops at the wraparound edges (u8 250..255 BY 10 runs once, i32 / i64 /
 * u64 near their extremes, i8 counting down, a runtime step whose sign is
 * tested at run time, assignment to the loop variable not changing the trip
 * count, variables named FROM / UNTIL / BY / IN, a runtime zero step
 * panicking at the BY expression's column); break and continue inside a
 * switch inside every loop kind (while, while-step, do-while, counting,
 * labelled); a switch with several values per case, i64 extremes and a bool
 * value; I WON'T BE BACK from a function (stdout flushed); main's exit
 * status; floats (Newton, IEEE division, fmod, saturating casts, @min /
 * @max, the §8 printing goldens). */
static const SrcRun M3_RUNS[] = {
    {"calls",
     "HEY CHRISTMAS TREE counter: i32\n"
     "LISTEN TO ME VERY CAREFULLY tick(v: i32) GIVE THESE PEOPLE AIR i32\n"
     "GET TO THE CHOPPER counter HERE IS MY INVITATION counter YOU'RE FIRED 10 GET UP v\n"
     "I'LL BE BACK counter\n"
     "HASTA LA VISTA, BABY\n"
     "LISTEN TO ME VERY CAREFULLY three(a: i32, b: i32, c: i32) GIVE THESE PEOPLE AIR i32\n"
     "I'LL BE BACK a YOU'RE FIRED 10000 GET UP b YOU'RE FIRED 100 GET UP c\n"
     "HASTA LA VISTA, BABY\n"
     "IT'S SHOWTIME\n"
     "TALK TO THE HAND three(tick(1), tick(2), tick(3))\n"
     "TALK TO THE HAND counter GET UP tick(4)\n"
     "GET TO THE CHOPPER counter GET UP tick(5)\n"
     "TALK TO THE HAND counter\n"
     "GET YOUR ASS TO MARS counter\n"
     "DO IT NOW tick(6)\n"
     "TALK TO THE HAND counter\n"
     "TALK TO THE HAND counter, \" \", tick(7), \" \", counter\n"
     "YOU HAVE BEEN TERMINATED\n",
     "11323\n1357\n13579\n135796\n135796 1357967 1357967\n", 0, NULL},
    {"loops",
     "IT'S SHOWTIME\n"
     "TWO WEEKS i: u8 FROM 250 UNTIL 255 BY 10\n"
     "TALK TO THE HAND \"u8 \", i\n"
     "CHILL\n"
     "TWO WEEKS i FROM 2147483640 UNTIL 2147483647 BY 3\n"
     "TALK TO THE HAND \"i32 \", i\n"
     "CHILL\n"
     "TWO WEEKS i: i32 FROM 2147483645 UNTIL @max(i32)\n"
     "TALK TO THE HAND \"i32+1 \", i\n"
     "CHILL\n"
     "TWO WEEKS i FROM 5 UNTIL -5 BY -3\n"
     "TALK TO THE HAND \"down \", i\n"
     "CHILL\n"
     "TWO WEEKS i: i64 FROM @min(i64) UNTIL @max(i64) BY 9223372036854775807\n"
     "TALK TO THE HAND \"i64 \", i\n"
     "CHILL\n"
     "TWO WEEKS i: u64 FROM 18446744073709551610 UNTIL @max(u64) BY 2\n"
     "TALK TO THE HAND \"u64 \", i\n"
     "CHILL\n"
     "TWO WEEKS i: i8 FROM 127 UNTIL -128 BY -100\n"
     "TALK TO THE HAND \"i8 \", i\n"
     "CHILL\n"
     "HEY CHRISTMAS TREE s: i32 YOU SET US UP -2\n"
     "TWO WEEKS i FROM 3 UNTIL -3 BY s\n"
     "TALK TO THE HAND \"rt \", i\n"
     "GET TO THE CHOPPER i HERE IS MY INVITATION 100\n"
     "CHILL\n"
     "HEY CHRISTMAS TREE UNTIL: i32 YOU SET US UP 3\n"
     "HEY CHRISTMAS TREE BY: i32 YOU SET US UP 1\n"
     "HEY CHRISTMAS TREE IN: i32 YOU SET US UP 0\n"
     "TWO WEEKS FROM FROM (IN) UNTIL (UNTIL) BY (BY)\n"
     "TALK TO THE HAND \"ctx \", FROM, \" \", UNTIL GET UP BY GET UP IN\n"
     "CHILL\n"
     "GET TO THE CHOPPER s HERE IS MY INVITATION 0\n"
     "TWO WEEKS i FROM 0 UNTIL 10 BY s\n"
     "TALK TO THE HAND \"never\"\n"
     "CHILL\n"
     "YOU HAVE BEEN TERMINATED\n",
     "u8 250\ni32 2147483640\ni32 2147483643\ni32 2147483646\ni32+1 2147483645\ni32+1 2147483646\ndown 5\ndown 2\ndown -1\ndown -4\ni64 -9223372036854775808\ni64 -1\ni64 9223372036854775806\nu64 18446744073709551610\nu64 18446744073709551612\nu64 18446744073709551614\ni8 127\ni8 27\ni8 -73\nrt 3\nrt 1\nrt -1\nctx 0 4\nctx 1 4\nctx 2 4\n", 1, "WHAT THE FUCK DID I DO WRONG: TWO WEEKS with a zero step (prog.arnoldc:35:32)\n"},
    {"switch_in_loops",
     "LISTEN TO ME VERY CAREFULLY classify(n: i64) GIVE THESE PEOPLE AIR i32\n"
     "WHO IS YOUR DADDY AND WHAT DOES HE DO n\n"
     "MY DADDY IS 0\n"
     "I'LL BE BACK 0\n"
     "MY DADDY IS 1, 2, 3\n"
     "I'LL BE BACK 1\n"
     "MY DADDY IS -9223372036854775808\n"
     "I'LL BE BACK -1\n"
     "YOU LACK DISCIPLINE\n"
     "I'LL BE BACK 9\n"
     "STOP WHINING\n"
     "HASTA LA VISTA, BABY\n"
     "LISTEN TO ME VERY CAREFULLY quit(code: i32)\n"
     "TALK TO THE HAND \"quitting\"\n"
     "WHISPER TO THE HAND \"no newline\"\n"
     "I WON'T BE BACK code\n"
     "HASTA LA VISTA, BABY\n"
     "IT'S SHOWTIME\n"
     "GIVE THESE PEOPLE AIR i32\n"
     "HEY CHRISTMAS TREE i: i32 YOU SET US UP 0\n"
     "STICK AROUND i < 6\n"
     "IT'S TURBO TIME i\n"
     "WHO IS YOUR DADDY AND WHAT DOES HE DO i\n"
     "MY DADDY IS 2\n"
     "DON'T DISTURB MY FRIEND HE'S DEAD TIRED\n"
     "MY DADDY IS 5\n"
     "GET OUT\n"
     "STOP WHINING\n"
     "WHISPER TO THE HAND \"w\", i, \" \"\n"
     "CHILL\n"
     "TALK TO THE HAND \"\"\n"
     "STICK AROUND i > 0 ONE MORE REP HE'LL LIVE i\n"
     "WHO IS YOUR DADDY AND WHAT DOES HE DO i\n"
     "MY DADDY IS 4\n"
     "DON'T DISTURB MY FRIEND HE'S DEAD TIRED\n"
     "MY DADDY IS 1\n"
     "GET OUT\n"
     "STOP WHINING\n"
     "WHISPER TO THE HAND \"s\", i, \" \"\n"
     "CHILL\n"
     "TALK TO THE HAND \"\"\n"
     "COME ON DO IT\n"
     "IT'S TURBO TIME i\n"
     "WHO IS YOUR DADDY AND WHAT DOES HE DO i\n"
     "MY DADDY IS 3\n"
     "DON'T DISTURB MY FRIEND HE'S DEAD TIRED\n"
     "MY DADDY IS 6\n"
     "GET OUT\n"
     "STOP WHINING\n"
     "WHISPER TO THE HAND \"d\", i, \" \"\n"
     "DO IT AGAIN i < 10\n"
     "TALK TO THE HAND \"\"\n"
     "LET'S PARTY rows\n"
     "TWO WEEKS r FROM 0 UNTIL 4\n"
     "TWO WEEKS c FROM 0 UNTIL 4\n"
     "WHO IS YOUR DADDY AND WHAT DOES HE DO c GET UP r\n"
     "MY DADDY IS 2\n"
     "DON'T DISTURB MY FRIEND HE'S DEAD TIRED rows\n"
     "MY DADDY IS 5\n"
     "GET OUT rows\n"
     "YOU LACK DISCIPLINE\n"
     "WHISPER TO THE HAND r, c, \" \"\n"
     "STOP WHINING\n"
     "CHILL\n"
     "CHILL\n"
     "TALK TO THE HAND \"\"\n"
     "WHO IS YOUR DADDY AND WHAT DOES HE DO i == 6\n"
     "MY DADDY IS @NO PROBLEMO\n"
     "TALK TO THE HAND \"six\"\n"
     "MY DADDY IS @I LIED\n"
     "TALK TO THE HAND \"not six\"\n"
     "STOP WHINING\n"
     "TALK TO THE HAND classify(0), classify(2), classify(-9223372036854775808), classify(77)\n"
     "BECAUSE I'M GOING TO SAY PLEASE i == 6\n"
     "DO IT NOW quit(42)\n"
     "YOU HAVE NO RESPECT FOR LOGIC\n"
     "I'LL BE BACK 3\n"
     "YOU HAVE BEEN TERMINATED\n",
     "w1 w3 w4 \ns5 s3 s2 \nd2 d4 d5 \n00 01 10 30 31 \nsix\n01-19\nquitting\nno newline", 42, NULL},
    {"floats",
     "LISTEN TO ME VERY CAREFULLY newton(x: f64) GIVE THESE PEOPLE AIR f64\n"
     "HEY CHRISTMAS TREE g: f64 YOU SET US UP x / 2.0\n"
     "TWO WEEKS k FROM 0 UNTIL 30\n"
     "GET TO THE CHOPPER g HERE IS MY INVITATION (g + x / g) / 2.0\n"
     "CHILL\n"
     "I'LL BE BACK g\n"
     "HASTA LA VISTA, BABY\n"
     "ICE TO SEE YOU HALF: f32 YOU SET US UP 0.5\n"
     "HEY CHRISTMAS TREE big: f64 YOU SET US UP 1e300\n"
     "IT'S SHOWTIME\n"
     "TALK TO THE HAND newton(2.0)\n"
     "TALK TO THE HAND newton(1e10)\n"
     "HEY CHRISTMAS TREE f: f32 YOU SET US UP 0.1\n"
     "TALK TO THE HAND f + 0.2, \" \", HALF, \" \", big * big, \" \", -big * big\n"
     "HEY CHRISTMAS TREE z: f64\n"
     "TALK TO THE HAND 1.0 / z, \" \", -1.0 / z, \" \", z / z, \" \", -z\n"
     "TALK TO THE HAND 7.5 % 2.0, \" \", -7.5 % 2.0\n"
     "TALK TO THE HAND I'M A COP YOU IDIOT(i32, big), \" \", I'M A COP YOU IDIOT(u8, -big), \" \", I'M A COP YOU IDIOT(i64, z / z)\n"
     "TALK TO THE HAND I'M A COP YOU IDIOT(i32, -2.9), \" \", I'M A COP YOU IDIOT(f32, big), \" \", I'M A COP YOU IDIOT(f64, f)\n"
     "TALK TO THE HAND @max(f64), \" \", @min(f32)\n"
     "TALK TO THE HAND z / z == z / z, z / z != z / z, -0.0 == 0.0\n"
     "GET TO THE CHOPPER f YOU'RE FIRED 4\n"
     "IT'S TURBO TIME f\n"
     "TALK TO THE HAND f\n"
     "TALK TO THE HAND 0.1, \" \", 100.0, \" \", 10.0, \" \", 123456.0, \" \", 1e16, \" \", 1e21, \" \", 1e300, \" \", -0.0\n"
     "YOU HAVE BEEN TERMINATED\n",
     "1.414213562373095\n100000\n0.3 0.5 inf -inf\ninf -inf nan -0\n1.5 -1.5\n2147483647 0 0\n-2 inf 0.10000000149011612\n1.7976931348623157e+308 -3.4028235e+38\n011\n1.4\n0.1 100 10 123456 10000000000000000 1e+21 1e+300 -0\n", 0, NULL},
};

/* The counting loop whose step sign is only known at run time, through the
 * real front end: zero check, both directions, one trip count. */
static const char M3_RT_STEP_SRC[] =
    "IT'S SHOWTIME\n"
    "HEY CHRISTMAS TREE s: i64 YOU SET US UP -2\n"
    "TWO WEEKS i FROM 3 UNTIL -3 BY s\n"
    "TALK TO THE HAND i\n"
    "CHILL\n"
    "YOU HAVE BEEN TERMINATED\n";

static const char M3_RT_STEP_LIR[] =
    "func main() void                        ; 1:1\n"
    "  local i64 $s                          ; 2:20\n"
    "  local i32 $i                          ; 3:11\n"
    "  temp %t1 i64\n"
    "  temp %t2 u64\n"
    "  temp %t3 u64\n"
    "  temp %t4 u64\n"
    "  temp %t5 u64\n"
    "  set $s = (i64 -2)                     ; 2:1\n"
    "  set %t1 = $s                          ; 3:1\n"
    "  branch (eq bool %t1 (i64 0)) L2 L3    ; 3:1\n"
    "  L2:                                   ; 3:1\n"
    "  panic zero_step                       ; 3:32\n"
    "  L3:                                   ; 3:1\n"
    "  branch (lt bool %t1 (i64 0)) L5 L4    ; 3:1\n"
    "  L4:                                   ; 3:1\n"
    "  branch (le bool (i32 -3) (i32 3)) L1 L7 ; 3:1\n"
    "  L7:                                   ; 3:1\n"
    "  set %t4 = (div u64 (sub u64 (sub u64 (conv u64 (i32 -3)) (conv u64 (i32 3))) (u64 1)) (conv u64 %t1)) ; 3:1\n"
    "  set %t2 = (add u64 %t4 (u64 1))       ; 3:1\n"
    "  jump L6                               ; 3:1\n"
    "  L5:                                   ; 3:1\n"
    "  branch (le bool (i32 3) (i32 -3)) L1 L8 ; 3:1\n"
    "  L8:                                   ; 3:1\n"
    "  set %t5 = (div u64 (sub u64 (sub u64 (conv u64 (i32 3)) (conv u64 (i32 -3))) (u64 1)) (sub u64 (u64 0) (conv u64 %t1))) ; 3:1\n"
    "  set %t2 = (add u64 %t5 (u64 1))       ; 3:1\n"
    "  L6:                                   ; 3:1\n"
    "  set %t3 = (u64 0)                     ; 3:1\n"
    "  L9:                                   ; 3:1\n"
    "  branch (eq bool %t3 %t2) L1 L10       ; 3:1\n"
    "  L10:                                  ; 3:1\n"
    "  set $i = (conv i32 (add u64 (conv u64 (i32 3)) (mul u64 %t3 (conv u64 %t1)))) ; 3:1\n"
    "  print_int $i                          ; 4:1\n"
    "  print_newline                         ; 4:1\n"
    "  set %t3 = (add u64 %t3 (u64 1))       ; 5:1\n"
    "  jump L9                               ; 5:1\n"
    "  L1:                                   ; 5:1\n"
    "  return                                ; 6:1\n";

static void test_m3_pipeline(TestState *ts, Env *env) {
    size_t i;
    for (i = 0; i < sizeof M3_RUNS / sizeof M3_RUNS[0]; i++) m2_run(ts, env, &M3_RUNS[i]);
    {
        Compiler *c = calloc(1, sizeof *c);
        Options o;
        AstModule *m;
        bool ok;
        options_init(&o);
        o.plain = true;
        o.color = COLOR_NEVER;
        compiler_init(c, &o);
        m = parse_module(c, source_add(&c->sources, "prog.arnoldc", M3_RT_STEP_SRC, strlen(M3_RT_STEP_SRC)));
        ok = !diag_has_errors(&c->diag) && sema_check(c, m) && !diag_has_errors(&c->diag);
        if (!ok) fprintf(stderr, "m3 rt_step: front-end errors:\n%s\n", all_diags(c));
        CHECK(ts, ok);
        if (ok) CHECK_STR(ts, lir_text(c, lower_program(c, m)), M3_RT_STEP_LIR);
        compiler_free(c);
        free(c);
    }
}

/* ==== M4: pointers, arrays, slices, strings, heap ==================================
 * Through the real front end (lir.h "M4 LOWERING CONTRACT"):
 *   - LIR goldens: the evaluation order of assignments, compound assignments
 *     and MARS targets whose indexes, dereferences and right-hand sides call
 *     a function that logs (address and checks BEFORE the right-hand side),
 *     under --checked and --unchecked; the forms of slices, members, string
 *     literals, heap, free, pointer printing and constant global trees;
 *   - every M4 program below is lowered in BOTH check modes when it runs in
 *     both, and its --checked LIR minus the `check` lines must equal its
 *     --unchecked LIR exactly (lowering's shape does not depend on the mode;
 *     only lower_checks.c does);
 *   - runs (strict -Wall -Wextra -Wpedantic -Werror -O2 C, UBSan when
 *     available): in-place quicksort over a slice, pointer swap, string
 *     reversal into a buffer, Game of Life on a heap grid, a sieve on a
 *     global array, globals with constant trees (addresses of globals,
 *     string literals, nested brace literals), array values copied and
 *     returned, volatile / const objects, pointer arithmetic, comparisons
 *     and casts, str with embedded NULs, short-circuit guards in front of
 *     checks, main's args, and the §7 panics (index, slice, null, out of
 *     memory) with their file:line:col - a check on an assignment target
 *     panics before the right-hand side runs;
 *   - C spellings of types (emit_c_type) and the typedef section, deep
 *     nesting (pointer chains cut by t_P typedefs, arrays nested 400 deep
 *     copied and zeroed byte-wise, flat designated global initialisers),
 *     long literals (a_s<k> byte arrays) and long brace literals. */

#define M4_CHECKED 1u
#define M4_UNCHECKED 2u
#define M4_BOTH (M4_CHECKED | M4_UNCHECKED)

typedef struct M4Run {
    const char *name;
    const char *text;
    const char *args;      /* shell words for the command line, or NULL */
    const char *want_out;  /* compared over want_len bytes (NULs allowed) */
    size_t want_len;
    int want_status;
    const char *want_err;  /* NULL: empty */
    unsigned modes;
} M4Run;

static const M4Run M4_RUNS[] = {
    {"qsort_swap_reverse",
     "LISTEN TO ME VERY CAREFULLY swap(a: *i32, b: *i32)\n"
     "HEY CHRISTMAS TREE t YOU SET US UP *a\n"
     "GET TO THE CHOPPER *a HERE IS MY INVITATION *b\n"
     "GET TO THE CHOPPER *b HERE IS MY INVITATION t\n"
     "HASTA LA VISTA, BABY\n"
     "LISTEN TO ME VERY CAREFULLY qsort(s: []i32)\n"
     "BECAUSE I'M GOING TO SAY PLEASE s.len < 2\n"
     "I'LL BE BACK\n"
     "YOU HAVE NO RESPECT FOR LOGIC\n"
     "HEY CHRISTMAS TREE pivot YOU SET US UP s[s.len - 1]\n"
     "HEY CHRISTMAS TREE i: usize YOU SET US UP 0\n"
     "TWO WEEKS j: usize FROM 0 UNTIL s.len - 1\n"
     "BECAUSE I'M GOING TO SAY PLEASE s[j] < pivot\n"
     "DO IT NOW swap(&s[i], &s[j])\n"
     "IT'S TURBO TIME i\n"
     "YOU HAVE NO RESPECT FOR LOGIC\n"
     "CHILL\n"
     "DO IT NOW swap(&s[i], &s[s.len - 1])\n"
     "DO IT NOW qsort(s[:i])\n"
     "DO IT NOW qsort(s[i + 1:])\n"
     "HASTA LA VISTA, BABY\n"
     "IT'S SHOWTIME\n"
     "HEY CHRISTMAS TREE a: [8]i32 YOU SET US UP {5, 3, 9, 1, 7, 2, 8, 6}\n"
     "DO IT NOW qsort(a)\n"
     "TWO WEEKS k: usize FROM 0 UNTIL a.len\n"
     "WHISPER TO THE HAND a[k], \" \"\n"
     "CHILL\n"
     "TALK TO THE HAND \"\"\n"
     "HEY CHRISTMAS TREE x: i32 YOU SET US UP 1\n"
     "HEY CHRISTMAS TREE y: i32 YOU SET US UP 2\n"
     "DO IT NOW swap(&x, &y)\n"
     "TALK TO THE HAND x, y\n"
     "HEY CHRISTMAS TREE s: str YOU SET US UP \"hello\"\n"
     "HEY CHRISTMAS TREE buf: [5]u8\n"
     "TWO WEEKS k: usize FROM 0 UNTIL s.len\n"
     "GET TO THE CHOPPER buf[s.len - 1 - k] HERE IS MY INVITATION s[k]\n"
     "CHILL\n"
     "TALK TO THE HAND I'M A COP YOU IDIOT(str, buf[:])\n"
     "YOU HAVE BEEN TERMINATED\n",
     NULL,
     "1 2 3 5 6 7 8 9 \n"
     "21\n"
     "olleh\n",
     26, 0, NULL, M4_BOTH},
    {"life",
     "LISTEN TO ME VERY CAREFULLY alive(g: []u8, w: isize, h: isize, x: isize, y: isize) GIVE THESE PEOPLE AIR i32\n"
     "BECAUSE I'M GOING TO SAY PLEASE x < 0 || y < 0 || x >= w || y >= h\n"
     "I'LL BE BACK 0\n"
     "YOU HAVE NO RESPECT FOR LOGIC\n"
     "I'LL BE BACK I'M A COP YOU IDIOT(i32, g[y * w + x])\n"
     "HASTA LA VISTA, BABY\n"
     "LISTEN TO ME VERY CAREFULLY step(g: []u8, next: []u8, w: isize, h: isize)\n"
     "TWO WEEKS y: isize FROM 0 UNTIL h\n"
     "TWO WEEKS x: isize FROM 0 UNTIL w\n"
     "HEY CHRISTMAS TREE n: i32 YOU SET US UP 0\n"
     "TWO WEEKS dy: isize FROM -1 UNTIL 2\n"
     "TWO WEEKS dx: isize FROM -1 UNTIL 2\n"
     "BECAUSE I'M GOING TO SAY PLEASE dx != 0 || dy != 0\n"
     "GET TO THE CHOPPER n GET UP alive(g, w, h, x + dx, y + dy)\n"
     "YOU HAVE NO RESPECT FOR LOGIC\n"
     "CHILL\n"
     "CHILL\n"
     "HEY CHRISTMAS TREE me: i32 YOU SET US UP alive(g, w, h, x, y)\n"
     "GET TO THE CHOPPER next[y * w + x] HERE IS MY INVITATION IF IT BLEEDS n == 3 || (me == 1 && n == 2) WE CAN KILL IT 1 BULLSHIT 0\n"
     "CHILL\n"
     "CHILL\n"
     "HASTA LA VISTA, BABY\n"
     "IT'S SHOWTIME\n"
     "HEY CHRISTMAS TREE w: isize YOU SET US UP 5\n"
     "HEY CHRISTMAS TREE h: isize YOU SET US UP 5\n"
     "HEY CHRISTMAS TREE g: []u8 YOU SET US UP REMEMBER IT FOR YOU WHOLESALE(u8, w * h)\n"
     "HEY CHRISTMAS TREE next: []u8 YOU SET US UP REMEMBER IT FOR YOU WHOLESALE(u8, w * h)\n"
     "GET TO THE CHOPPER g[1 * 5 + 2] HERE IS MY INVITATION 1\n"
     "GET TO THE CHOPPER g[2 * 5 + 2] HERE IS MY INVITATION 1\n"
     "GET TO THE CHOPPER g[3 * 5 + 2] HERE IS MY INVITATION 1\n"
     "TWO WEEKS gen: i32 FROM 0 UNTIL 3\n"
     "TWO WEEKS y: isize FROM 0 UNTIL h\n"
     "TWO WEEKS x: isize FROM 0 UNTIL w\n"
     "WHISPER TO THE HAND IF IT BLEEDS g[y * w + x] == 1 WE CAN KILL IT \"#\" BULLSHIT \".\"\n"
     "CHILL\n"
     "TALK TO THE HAND \"\"\n"
     "CHILL\n"
     "TALK TO THE HAND \"--\"\n"
     "DO IT NOW step(g, next, w, h)\n"
     "HEY CHRISTMAS TREE t: []u8 YOU SET US UP g\n"
     "GET TO THE CHOPPER g HERE IS MY INVITATION next\n"
     "GET TO THE CHOPPER next HERE IS MY INVITATION t\n"
     "CHILL\n"
     "YOU'VE JUST BEEN ERASED g\n"
     "YOU'VE JUST BEEN ERASED next\n"
     "TALK TO THE HAND g.len + next.len\n"
     "YOU HAVE BEEN TERMINATED\n",
     NULL,
     ".....\n"
     "..#..\n"
     "..#..\n"
     "..#..\n"
     ".....\n"
     "--\n"
     ".....\n"
     ".....\n"
     ".###.\n"
     ".....\n"
     ".....\n"
     "--\n"
     ".....\n"
     "..#..\n"
     "..#..\n"
     "..#..\n"
     ".....\n"
     "--\n"
     "0\n",
     101, 0, NULL, M4_BOTH},
    {"sieve_globals_heap",
     "HEY CHRISTMAS TREE sieve: [100]bool\n"
     "HEY CHRISTMAS TREE grid: [3][4]i32 YOU SET US UP {{1, 2}, {3}, @PLAIN ZERO}\n"
     "HEY CHRISTMAS TREE gp: *i32 YOU SET US UP &grid[1][0]\n"
     "HEY CHRISTMAS TREE gs: []i32 YOU SET US UP grid[2]\n"
     "HEY CHRISTMAS TREE name: str YOU SET US UP \"global\"\n"
     "HEY CHRISTMAS TREE cname: *const u8 YOU SET US UP \"cstr\"\n"
     "HEY CHRISTMAS TREE bytes: [8]u8 YOU SET US UP \"abc\"\n"
     "LISTEN TO ME VERY CAREFULLY mk(n: i32) GIVE THESE PEOPLE AIR [4]i32\n"
     "I'LL BE BACK {n, n + 1, n + 2, n + 3}\n"
     "HASTA LA VISTA, BABY\n"
     "HEY CHRISTMAS TREE calls: i32\n"
     "LISTEN TO ME VERY CAREFULLY tick(v: i32) GIVE THESE PEOPLE AIR i32\n"
     "IT'S TURBO TIME calls\n"
     "TALK TO THE HAND \"tick \", v\n"
     "I'LL BE BACK v\n"
     "HASTA LA VISTA, BABY\n"
     "IT'S SHOWTIME\n"
     "TWO WEEKS i: usize FROM 2 UNTIL 100\n"
     "BECAUSE I'M GOING TO SAY PLEASE sieve[i] == @I LIED\n"
     "HEY CHRISTMAS TREE j: usize YOU SET US UP i * i\n"
     "STICK AROUND j < 100\n"
     "GET TO THE CHOPPER sieve[j] HERE IS MY INVITATION @NO PROBLEMO\n"
     "GET TO THE CHOPPER j GET UP i\n"
     "CHILL\n"
     "YOU HAVE NO RESPECT FOR LOGIC\n"
     "CHILL\n"
     "HEY CHRISTMAS TREE count: i32\n"
     "TWO WEEKS i: usize FROM 2 UNTIL 100\n"
     "BECAUSE I'M GOING TO SAY PLEASE NOT TO BE sieve[i]\n"
     "IT'S TURBO TIME count\n"
     "YOU HAVE NO RESPECT FOR LOGIC\n"
     "CHILL\n"
     "TALK TO THE HAND \"primes \", count\n"
     "TALK TO THE HAND grid[0][1], grid[1][0], *gp, gs.len, \" \", name, \" \", bytes[2]\n"
     "TALK TO THE HAND mk(10)[2], \" \", PUMPING IRON([3][4]i32), \" \", PUMPING IRON(str)\n"
     "HEY CHRISTMAS TREE h: []i64 YOU SET US UP REMEMBER IT FOR YOU WHOLESALE(i64, 5)\n"
     "GET TO THE CHOPPER h[tick(1)] HERE IS MY INVITATION tick(2)\n"
     "TALK TO THE HAND h[1], h.len\n"
     "YOU'VE JUST BEEN ERASED h\n"
     "TALK TO THE HAND h.len\n"
     "HEY CHRISTMAS TREE q: *i32 YOU SET US UP REMEMBER IT FOR YOU WHOLESALE(i32)\n"
     "GET TO THE CHOPPER *q HERE IS MY INVITATION 7\n"
     "TALK TO THE HAND *q\n"
     "YOU'VE JUST BEEN ERASED q\n"
     "TALK TO THE HAND q == @PLAIN ZERO, \" \", q\n"
     "HEY CHRISTMAS TREE arr: [5]i32 YOU SET US UP {10, 20, 30, 40, 50}\n"
     "HEY CHRISTMAS TREE pa: *i32 YOU SET US UP &arr[0]\n"
     "HEY CHRISTMAS TREE pb: *i32 YOU SET US UP pa + 3\n"
     "TALK TO THE HAND pb - pa, \" \", *pb, \" \", pa < pb, \" \", pb[-1]\n"
     "HEY CHRISTMAS TREE ps: []i32 YOU SET US UP pa[1:3]\n"
     "TALK TO THE HAND ps[0] + ps[1], \" \", ps.len\n"
     "GET TO THE CHOPPER pa GET UP 2\n"
     "IT'S TURBO TIME pa\n"
     "TALK TO THE HAND *pa\n"
     "HEY CHRISTMAS TREE e: []i32\n"
     "TALK TO THE HAND e[0:0].len, \" \", e.len\n"
     "HEY CHRISTMAS TREE z: [2]i32 YOU SET US UP arr2()\n"
     "TALK TO THE HAND z[1]\n"
     "YOU HAVE BEEN TERMINATED\n"
     "LISTEN TO ME VERY CAREFULLY arr2() GIVE THESE PEOPLE AIR [2]i32\n"
     "HEY CHRISTMAS TREE r: [2]i32 YOU SET US UP {7, 8}\n"
     "HEY CHRISTMAS TREE w: [2]i32\n"
     "GET TO THE CHOPPER w HERE IS MY INVITATION r\n"
     "I'LL BE BACK w\n"
     "HASTA LA VISTA, BABY\n",
     NULL,
     "primes 25\n"
     "2334 global 99\n"
     "12 48 16\n"
     "tick 1\n"
     "tick 2\n"
     "25\n"
     "0\n"
     "7\n"
     "1 0x0\n"
     "3 40 1 30\n"
     "50 2\n"
     "40\n"
     "0 0\n"
     "8\n",
     85, 0, NULL, M4_BOTH},
    {"order",
     "HEY CHRISTMAS TREE log: i32\n"
     "LISTEN TO ME VERY CAREFULLY f(v: i32) GIVE THESE PEOPLE AIR i32\n"
     "GET TO THE CHOPPER log HERE IS MY INVITATION log YOU'RE FIRED 10 GET UP v\n"
     "I'LL BE BACK v\n"
     "HASTA LA VISTA, BABY\n"
     "IT'S SHOWTIME\n"
     "HEY CHRISTMAS TREE a: [4]i32\n"
     "HEY CHRISTMAS TREE p: *i32 YOU SET US UP &a[0]\n"
     "GET TO THE CHOPPER a[f(1)] HERE IS MY INVITATION f(2)\n"
     "GET TO THE CHOPPER a[f(3)] GET UP f(1)\n"
     "GET YOUR ASS TO MARS p[f(2)]\n"
     "DO IT NOW f(3)\n"
     "GET TO THE CHOPPER *(p + f(1)) HERE IS MY INVITATION a[f(2)] + f(3)\n"
     "TALK TO THE HAND log, \" \", a[0], a[1], a[2], a[3]\n"
     "YOU HAVE BEEN TERMINATED\n",
     NULL,
     "123123123 0631\n",
     15, 0, NULL, M4_BOTH},
    {"values",
     "HEY CHRISTMAS TREE vg: volatile i32 YOU SET US UP 3\n"
     "HEY CHRISTMAS TREE fwd: *[2]i32 YOU SET US UP &later\n"
     "HEY CHRISTMAS TREE later: [2]i32 YOU SET US UP {5, 6}\n"
     "HEY CHRISTMAS TREE strs: [2]str YOU SET US UP {\"ab\", \"cde\"}\n"
     "HEY CHRISTMAS TREE ss: []str YOU SET US UP strs\n"
     "LISTEN TO ME VERY CAREFULLY bump(a: [3]i32) GIVE THESE PEOPLE AIR [3]i32\n"
     "GET TO THE CHOPPER a[0] GET UP 100\n"
     "I'LL BE BACK a\n"
     "HASTA LA VISTA, BABY\n"
     "LISTEN TO ME VERY CAREFULLY lenof(p: *[]i32) GIVE THESE PEOPLE AIR usize\n"
     "I'LL BE BACK p.len\n"
     "HASTA LA VISTA, BABY\n"
     "IT'S SHOWTIME\n"
     "HEY CHRISTMAS TREE c: const i32 YOU SET US UP 9\n"
     "HEY CHRISTMAS TREE v: volatile i32 YOU SET US UP c\n"
     "IT'S TURBO TIME v\n"
     "GET TO THE CHOPPER vg GET UP v\n"
     "TALK TO THE HAND v, \" \", vg, \" \", (*fwd)[1], fwd.len, \" \", ss[1], ss.len\n"
     "HEY CHRISTMAS TREE x: i32 YOU SET US UP 1\n"
     "HEY CHRISTMAS TREE px: *i32 YOU SET US UP &x\n"
     "HEY CHRISTMAS TREE ppx: **i32 YOU SET US UP &px\n"
     "GET TO THE CHOPPER **ppx HERE IS MY INVITATION 77\n"
     "TALK TO THE HAND x, \" \", ***(&ppx) == 77\n"
     "HEY CHRISTMAS TREE a: [3]i32 YOU SET US UP {1, 2, 3}\n"
     "HEY CHRISTMAS TREE b: [3]i32 YOU SET US UP bump(a)\n"
     "TALK TO THE HAND a[0], \" \", b[0]\n"
     "GET TO THE CHOPPER b HERE IS MY INVITATION a\n"
     "TALK TO THE HAND b[0], b[1], b[2]\n"
     "HEY CHRISTMAS TREE m: [2][3]i32 YOU SET US UP {{1, 2, 3}, {4, 5, 6}}\n"
     "GET TO THE CHOPPER m[1] HERE IS MY INVITATION m[0]\n"
     "TALK TO THE HAND m[1][2], \" \", m.len, m[0].len\n"
     "HEY CHRISTMAS TREE sl: []i32 YOU SET US UP a\n"
     "HEY CHRISTMAS TREE ps: *[]i32 YOU SET US UP &sl\n"
     "TALK TO THE HAND lenof(ps), \" \", ps.len, \" \", sl[1:][1:][0]\n"
     "HEY CHRISTMAS TREE s: str YOU SET US UP \"a\\0b\\tc\"\n"
     "TALK TO THE HAND s, \"|\", s.len\n"
     "HEY CHRISTMAS TREE u: usize YOU SET US UP I'M A COP YOU IDIOT(usize, px)\n"
     "HEY CHRISTMAS TREE px2: *i32 YOU SET US UP I'M A COP YOU IDIOT(*i32, u)\n"
     "TALK TO THE HAND px2 == px, \" \", I'M A COP YOU IDIOT(*i32, 0), \" \", I'M A COP YOU IDIOT(*u8, 4096)\n"
     "HEY CHRISTMAS TREE cond: bool YOU SET US UP @NO PROBLEMO\n"
     "HEY CHRISTMAS TREE pick: *i32 YOU SET US UP IF IT BLEEDS cond WE CAN KILL IT px BULLSHIT @PLAIN ZERO\n"
     "TALK TO THE HAND *pick\n"
     "HEY CHRISTMAS TREE arr2: [3]i32 YOU SET US UP IF IT BLEEDS cond WE CAN KILL IT a BULLSHIT b\n"
     "TALK TO THE HAND arr2[2]\n"
     "GET TO THE CHOPPER a[1]\n"
     "HERE IS MY INVITATION 5\n"
     "GET UP 3\n"
     "ENOUGH TALK\n"
     "TALK TO THE HAND a[1]\n"
     "BECAUSE I'M GOING TO SAY PLEASE px\n"
     "TALK TO THE HAND \"px truthy\"\n"
     "YOU HAVE NO RESPECT FOR LOGIC\n"
     "HEY CHRISTMAS TREE bytes: []u8 YOU SET US UP REMEMBER IT FOR YOU WHOLESALE(u8, 3)\n"
     "GET TO THE CHOPPER bytes[0] HERE IS MY INVITATION 72\n"
     "GET TO THE CHOPPER bytes[1] HERE IS MY INVITATION 105\n"
     "GET TO THE CHOPPER bytes[2] HERE IS MY INVITATION 33\n"
     "TALK TO THE HAND I'M A COP YOU IDIOT(str, bytes), \" \", s.ptr == s.ptr\n"
     "YOU'VE JUST BEEN ERASED bytes\n"
     "TALK TO THE HAND bytes.len, \" \", \"lit\"[1], \" \", \"hey\".len\n"
     "YOU HAVE BEEN TERMINATED\n",
     NULL,
     "10 13 62 cde2\n"
     "77 1\n"
     "1 101\n"
     "123\n"
     "3 23\n"
     "3 3 3\n"
     "a\0""b\tc|5\n"
     "1 0x0 0x1000\n"
     "77\n"
     "3\n"
     "8\n"
     "px truthy\n"
     "Hi! 1\n"
     "0 105 3\n",
     92, 0, NULL, M4_BOTH},
    {"shortcircuit",
     "IT'S SHOWTIME\n"
     "HEY CHRISTMAS TREE a: [3]i32 YOU SET US UP {1, 2, 3}\n"
     "HEY CHRISTMAS TREE p: *i32\n"
     "HEY CHRISTMAS TREE i: i32 YOU SET US UP 7\n"
     "TALK TO THE HAND i < 3 && a[i] == 2, \" \", p != @PLAIN ZERO && *p == 1, \" \", IF IT BLEEDS i < 3 WE CAN KILL IT a[i] BULLSHIT -1\n"
     "HEY CHRISTMAS TREE s: []i32\n"
     "TALK TO THE HAND s.len > 0 && s[0] == 1, \" \", p == @PLAIN ZERO || p[0] == 1\n"
     "YOU HAVE BEEN TERMINATED\n",
     NULL,
     "0 0 -1\n"
     "0 1\n",
     11, 0, NULL, M4_BOTH},
    {"args",
     "IT'S SHOWTIME\n"
     "I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE args: []str\n"
     "GIVE THESE PEOPLE AIR i32\n"
     "TWO WEEKS i: usize FROM 1 UNTIL args.len\n"
     "TALK TO THE HAND i, \":\", args[i], \":\", args[i].len\n"
     "CHILL\n"
     "I'LL BE BACK I'M A COP YOU IDIOT(i32, args.len)\n"
     "YOU HAVE BEEN TERMINATED\n",
     "one 'two three' ''",
     "1:one:3\n"
     "2:two three:9\n"
     "3::0\n",
     27, 4, NULL, M4_BOTH},
    {"panic_index",
     "IT'S SHOWTIME\n"
     "HEY CHRISTMAS TREE a: [3]i32\n"
     "HEY CHRISTMAS TREE i: i32 YOU SET US UP -1\n"
     "TALK TO THE HAND \"before\"\n"
     "TALK TO THE HAND a[i]\n"
     "YOU HAVE BEEN TERMINATED\n",
     NULL,
     "before\n",
     7, 1, "WHAT THE FUCK DID I DO WRONG: index out of bounds: index -1, length 3 (prog.arnoldc:5:19)\n", M4_CHECKED},
    {"panic_target",
     "HEY CHRISTMAS TREE n: i32\n"
     "LISTEN TO ME VERY CAREFULLY rhs() GIVE THESE PEOPLE AIR i32\n"
     "TALK TO THE HAND \"rhs ran\"\n"
     "I'LL BE BACK 1\n"
     "HASTA LA VISTA, BABY\n"
     "IT'S SHOWTIME\n"
     "HEY CHRISTMAS TREE s: []i32 YOU SET US UP REMEMBER IT FOR YOU WHOLESALE(i32, 2)\n"
     "GET TO THE CHOPPER s[5] HERE IS MY INVITATION rhs()\n"
     "YOU HAVE BEEN TERMINATED\n",
     NULL,
     "",
     0, 1, "WHAT THE FUCK DID I DO WRONG: index out of bounds: index 5, length 2 (prog.arnoldc:8:21)\n", M4_CHECKED},
    {"panic_slice",
     "IT'S SHOWTIME\n"
     "HEY CHRISTMAS TREE s: str YOU SET US UP \"hello\"\n"
     "HEY CHRISTMAS TREE lo: usize YOU SET US UP 4\n"
     "TALK TO THE HAND s[lo:5], s[lo:\n"
     "    2]\n"
     "YOU HAVE BEEN TERMINATED\n",
     NULL,
     "",
     0, 1, "WHAT THE FUCK DID I DO WRONG: slice bounds out of range [4:2] with length 5 (prog.arnoldc:4:28)\n", M4_CHECKED},
    {"panic_null",
     "IT'S SHOWTIME\n"
     "HEY CHRISTMAS TREE p: *[]i32\n"
     "TALK TO THE HAND \"x\"\n"
     "TALK TO THE HAND p.len\n"
     "YOU HAVE BEEN TERMINATED\n",
     NULL,
     "x\n",
     2, 1, "WHAT THE FUCK DID I DO WRONG: null dereference (prog.arnoldc:4:19)\n", M4_CHECKED},
    {"panic_oom",
     "IT'S SHOWTIME\n"
     "HEY CHRISTMAS TREE n: i64 YOU SET US UP -5\n"
     "HEY CHRISTMAS TREE s: []u8 YOU SET US UP REMEMBER IT FOR YOU WHOLESALE(u8, n)\n"
     "YOU HAVE BEEN TERMINATED\n",
     NULL,
     "",
     0, 1, "WHAT THE FUCK DID I DO WRONG: out of memory: negative length (prog.arnoldc:3:42)\n", M4_BOTH},
};

/* parse + sema + lower `text` as prog.arnoldc in check mode `mode`; NULL
 * after a front-end error (reported). */
static LProgram *m4_lower(TestState *ts, Compiler *c, const char *name, const char *text, CheckMode mode) {
    Options o;
    AstModule *m;
    bool ok;
    options_init(&o);
    o.plain = true;
    o.color = COLOR_NEVER;
    o.error_limit = 0;
    o.checks = mode;
    compiler_init(c, &o);
    m = parse_module(c, source_add(&c->sources, "prog.arnoldc", text, strlen(text)));
    ok = !diag_has_errors(&c->diag) && sema_check(c, m) && !diag_has_errors(&c->diag);
    if (!ok) fprintf(stderr, "m4 %s: front-end errors:\n%s\n", name, all_diags(c));
    CHECK(ts, ok);
    if (!ok) return NULL;
    {
        LProgram *p = lower_program(c, m);
        if (diag_has_errors(&c->diag)) fprintf(stderr, "m4 %s: lowering errors:\n%s\n", name, all_diags(c));
        CHECK(ts, !diag_has_errors(&c->diag));
        return diag_has_errors(&c->diag) ? NULL : p;
    }
}

/* The LIR text without its `check` lines. */
static const char *strip_checks(Arena *a, const char *lir) {
    StrBuf sb;
    strbuf_init(&sb, a);
    while (*lir) {
        const char *e = strchr(lir, '\n');
        size_t n = e ? (size_t)(e - lir + 1) : strlen(lir);
        if (strncmp(lir, "  check ", 8) != 0) strbuf_append(&sb, lir, n);
        lir += n;
    }
    return strbuf_cstr(&sb);
}

static char *read_file_n(Arena *a, const char *path, size_t *len) {
    FILE *f = fopen(path, "rb");
    StrBuf sb;
    char buf[4096];
    size_t n;
    *len = 0;
    if (!f) return NULL;
    strbuf_init(&sb, a);
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) strbuf_append(&sb, buf, n);
    fclose(f);
    *len = sb.len;
    return (char *)strbuf_cstr(&sb);
}

static void m4_run(TestState *ts, Env *env, const M4Run *r) {
    const char *lir[2] = {NULL, NULL};
    unsigned k;
    for (k = 0; k < 2; k++) {
        unsigned mode = k == 0 ? M4_CHECKED : M4_UNCHECKED;
        Compiler *c;
        LProgram *p;
        Exe exe;
        if (!(r->modes & mode)) continue;
        c = calloc(1, sizeof *c);
        p = m4_lower(ts, c, r->name, r->text, mode == M4_CHECKED ? CHECKS_ON : CHECKS_OFF);
        if (p) {
            const char *label = arena_printf(&env->a, "m4_%s_%s", r->name, mode == M4_CHECKED ? "chk" : "unchk");
            lir[k] = arena_printf(&env->a, "%s", lir_text(c, p));
            (void)build(ts, env, c, p, label, &exe);
            if (exe.path) {
                const char *out = arena_printf(&env->a, "%s/stdout.txt", env->dir);
                const char *err = arena_printf(&env->a, "%s/stderr.txt", env->dir);
                const char *got_out, *got_err;
                size_t out_len, err_len;
                int st = run_cmd(arena_printf(&env->a, "'%s' %s < /dev/null > '%s' 2> '%s'", exe.path,
                                              r->args ? r->args : "", out, err));
                got_out = read_file_n(&env->a, out, &out_len);
                got_err = read_file_n(&env->a, err, &err_len);
                if (st != r->want_status || !got_out || out_len != r->want_len ||
                    memcmp(got_out, r->want_out, r->want_len) != 0 || !got_err ||
                    strcmp(got_err, r->want_err ? r->want_err : "") != 0)
                    fprintf(stderr, "m4 run %s: status %d (want %d)\n--- stdout ---\n%s--- stderr ---\n%s---\n", label, st,
                            r->want_status, got_out ? got_out : "(none)", got_err ? got_err : "(none)");
                CHECK(ts, st == r->want_status);
                CHECK(ts, got_out && out_len == r->want_len && memcmp(got_out, r->want_out, r->want_len) == 0);
                CHECK(ts, got_err && strcmp(got_err, r->want_err ? r->want_err : "") == 0);
            }
        }
        compiler_free(c);
        free(c);
    }
    if (lir[0] && lir[1]) {
        const char *s = strip_checks(&env->a, lir[0]);
        if (strcmp(s, lir[1]) != 0)
            fprintf(stderr, "m4 %s: --checked LIR without checks differs from --unchecked:\n%s---\n%s---\n", r->name, s,
                    lir[1]);
        CHECK(ts, strcmp(s, lir[1]) == 0);
    }
}

static const char M4_ORDER_SRC[] =
    "HEY CHRISTMAS TREE log: i32\n"
    "LISTEN TO ME VERY CAREFULLY f(v: i32) GIVE THESE PEOPLE AIR i32\n"
    "GET TO THE CHOPPER log HERE IS MY INVITATION log YOU'RE FIRED 10 GET UP v\n"
    "I'LL BE BACK v\n"
    "HASTA LA VISTA, BABY\n"
    "IT'S SHOWTIME\n"
    "HEY CHRISTMAS TREE a: [4]i32\n"
    "HEY CHRISTMAS TREE p: *i32 YOU SET US UP &a[0]\n"
    "GET TO THE CHOPPER a[f(1)] HERE IS MY INVITATION f(2)\n"
    "GET TO THE CHOPPER a[f(3)] GET UP f(1)\n"
    "GET YOUR ASS TO MARS p[f(2)]\n"
    "DO IT NOW f(3)\n"
    "GET TO THE CHOPPER *(p + f(1)) HERE IS MY INVITATION a[f(2)] + f(3)\n"
    "TALK TO THE HAND log, \" \", a[0], a[1], a[2], a[3]\n"
    "YOU HAVE BEEN TERMINATED\n";

/* GET TO THE CHOPPER a[f(1)] HERE IS MY INVITATION f(2): the index (its
 * call, its check) and the element address before f(2), then the store;
 * a compound assignment loads once and stores once; a MARS target's
 * address (with the null check of p) before the call's arguments. */
static const char M4_ORDER_CHECKED_LIR[] =
    "global i32 @log                         ; 1:1\n"
    "\n"
    "func f(i32 $v) i32                      ; 2:1\n"
    "  set @log = (add i32 (mul i32 @log (i32 10)) $v) ; 3:1\n"
    "  return $v                             ; 4:1\n"
    "  return (i32 0)                        ; 5:1\n"
    "\n"
    "func main() void                        ; 6:1\n"
    "  local [4]i32 $a                       ; 7:20\n"
    "  local *i32 $p                         ; 8:20\n"
    "  temp %t1 i32\n"
    "  temp %t2 *i32\n"
    "  temp %t3 i32\n"
    "  temp %t4 i32\n"
    "  temp %t5 *i32\n"
    "  temp %t6 i32\n"
    "  temp %t7 i32\n"
    "  temp %t8 *i32\n"
    "  temp %t9 i32\n"
    "  temp %t10 *i32\n"
    "  temp %t11 i32\n"
    "  temp %t12 *i32\n"
    "  temp %t13 i32\n"
    "  temp %t14 *i32\n"
    "  temp %t15 i32\n"
    "  temp %t16 i32\n"
    "  temp %t17 i32\n"
    "  set $a = (zero [4]i32)                ; 7:1\n"
    "  set $p = (ptradd (elems (addr $a)) (i64 0)) ; 8:1\n"
    "  call %t1 = f((i32 1))                 ; 9:1\n"
    "  check index %t1 (usize 4)             ; 9:21\n"
    "  set %t2 = (ptradd (elems (addr $a)) %t1) ; 9:1\n"
    "  call %t3 = f((i32 2))                 ; 9:1\n"
    "  store %t2 = %t3                       ; 9:1\n"
    "  call %t4 = f((i32 3))                 ; 10:1\n"
    "  check index %t4 (usize 4)             ; 10:21\n"
    "  set %t5 = (ptradd (elems (addr $a)) %t4) ; 10:1\n"
    "  set %t6 = (load %t5)                  ; 10:1\n"
    "  call %t7 = f((i32 1))                 ; 10:1\n"
    "  store %t5 = (add i32 %t6 %t7)         ; 10:1\n"
    "  set %t8 = $p                          ; 11:1\n"
    "  call %t9 = f((i32 2))                 ; 11:1\n"
    "  check null %t8                        ; 11:23\n"
    "  set %t10 = (ptradd %t8 %t9)           ; 11:1\n"
    "  call %t11 = f((i32 3))                ; 11:1\n"
    "  store %t10 = %t11                     ; 11:1\n"
    "  set %t12 = $p                         ; 13:1\n"
    "  call %t13 = f((i32 1))                ; 13:1\n"
    "  set %t14 = (ptradd %t12 %t13)         ; 13:1\n"
    "  check null %t14                       ; 13:20\n"
    "  call %t15 = f((i32 2))                ; 13:1\n"
    "  check index %t15 (usize 4)            ; 13:55\n"
    "  set %t16 = (load (ptradd (elems (addr $a)) %t15)) ; 13:1\n"
    "  call %t17 = f((i32 3))                ; 13:1\n"
    "  store %t14 = (add i32 %t16 %t17)      ; 13:1\n"
    "  print_int @log                        ; 14:1\n"
    "  print_str \" \"                         ; 14:1\n"
    "  print_int (load (ptradd (elems (addr $a)) (i64 0))) ; 14:1\n"
    "  print_int (load (ptradd (elems (addr $a)) (i64 1))) ; 14:1\n"
    "  print_int (load (ptradd (elems (addr $a)) (i64 2))) ; 14:1\n"
    "  print_int (load (ptradd (elems (addr $a)) (i64 3))) ; 14:1\n"
    "  print_newline                         ; 14:1\n"
    "  return                                ; 15:1\n";

static const char M4_ORDER_UNCHECKED_LIR[] =
    "global i32 @log                         ; 1:1\n"
    "\n"
    "func f(i32 $v) i32                      ; 2:1\n"
    "  set @log = (add i32 (mul i32 @log (i32 10)) $v) ; 3:1\n"
    "  return $v                             ; 4:1\n"
    "  return (i32 0)                        ; 5:1\n"
    "\n"
    "func main() void                        ; 6:1\n"
    "  local [4]i32 $a                       ; 7:20\n"
    "  local *i32 $p                         ; 8:20\n"
    "  temp %t1 i32\n"
    "  temp %t2 *i32\n"
    "  temp %t3 i32\n"
    "  temp %t4 i32\n"
    "  temp %t5 *i32\n"
    "  temp %t6 i32\n"
    "  temp %t7 i32\n"
    "  temp %t8 *i32\n"
    "  temp %t9 i32\n"
    "  temp %t10 *i32\n"
    "  temp %t11 i32\n"
    "  temp %t12 *i32\n"
    "  temp %t13 i32\n"
    "  temp %t14 *i32\n"
    "  temp %t15 i32\n"
    "  temp %t16 i32\n"
    "  temp %t17 i32\n"
    "  set $a = (zero [4]i32)                ; 7:1\n"
    "  set $p = (ptradd (elems (addr $a)) (i64 0)) ; 8:1\n"
    "  call %t1 = f((i32 1))                 ; 9:1\n"
    "  set %t2 = (ptradd (elems (addr $a)) %t1) ; 9:1\n"
    "  call %t3 = f((i32 2))                 ; 9:1\n"
    "  store %t2 = %t3                       ; 9:1\n"
    "  call %t4 = f((i32 3))                 ; 10:1\n"
    "  set %t5 = (ptradd (elems (addr $a)) %t4) ; 10:1\n"
    "  set %t6 = (load %t5)                  ; 10:1\n"
    "  call %t7 = f((i32 1))                 ; 10:1\n"
    "  store %t5 = (add i32 %t6 %t7)         ; 10:1\n"
    "  set %t8 = $p                          ; 11:1\n"
    "  call %t9 = f((i32 2))                 ; 11:1\n"
    "  set %t10 = (ptradd %t8 %t9)           ; 11:1\n"
    "  call %t11 = f((i32 3))                ; 11:1\n"
    "  store %t10 = %t11                     ; 11:1\n"
    "  set %t12 = $p                         ; 13:1\n"
    "  call %t13 = f((i32 1))                ; 13:1\n"
    "  set %t14 = (ptradd %t12 %t13)         ; 13:1\n"
    "  call %t15 = f((i32 2))                ; 13:1\n"
    "  set %t16 = (load (ptradd (elems (addr $a)) %t15)) ; 13:1\n"
    "  call %t17 = f((i32 3))                ; 13:1\n"
    "  store %t14 = (add i32 %t16 %t17)      ; 13:1\n"
    "  print_int @log                        ; 14:1\n"
    "  print_str \" \"                         ; 14:1\n"
    "  print_int (load (ptradd (elems (addr $a)) (i64 0))) ; 14:1\n"
    "  print_int (load (ptradd (elems (addr $a)) (i64 1))) ; 14:1\n"
    "  print_int (load (ptradd (elems (addr $a)) (i64 2))) ; 14:1\n"
    "  print_int (load (ptradd (elems (addr $a)) (i64 3))) ; 14:1\n"
    "  print_newline                         ; 14:1\n"
    "  return                                ; 15:1\n";

static const char M4_FORMS_SRC[] =
    "HEY CHRISTMAS TREE tab: [2]str YOU SET US UP {\"ab\", @PLAIN ZERO}\n"
    "HEY CHRISTMAS TREE ptab: *str YOU SET US UP &tab[1]\n"
    "LISTEN TO ME VERY CAREFULLY f(s: []u8, p: *[]u8) GIVE THESE PEOPLE AIR str\n"
    "HEY CHRISTMAS TREE n: usize YOU SET US UP p.len\n"
    "HEY CHRISTMAS TREE t: []u8 YOU SET US UP s[1:n]\n"
    "YOU'VE JUST BEEN ERASED t\n"
    "I'LL BE BACK I'M A COP YOU IDIOT(str, s[:])\n"
    "HASTA LA VISTA, BABY\n"
    "IT'S SHOWTIME\n"
    "HEY CHRISTMAS TREE h: *i64 YOU SET US UP REMEMBER IT FOR YOU WHOLESALE(i64)\n"
    "HEY CHRISTMAS TREE b: [4]u8 YOU SET US UP \"hi\"\n"
    "HEY CHRISTMAS TREE q: *u8 YOU SET US UP &b[0] + 1\n"
    "TALK TO THE HAND h, \" \", \"lit\", \" \", tab[0], \" \", q - &b[0], b.len\n"
    "DILLON! YOU SON OF A BITCH *ptab, I'M A COP YOU IDIOT(usize, q) != 0\n"
    "IT'S TURBO TIME q\n"
    "YOU HAVE BEEN TERMINATED\n";

static const char M4_FORMS_LIR[] =
    "global [2]str @tab = (array [2]str (strlit str \"ab\") (zero str)) ; 1:1\n"
    "global *str @ptab = (ptradd (elems (addr @tab)) (usize 1)) ; 2:1\n"
    "\n"
    "func f([]u8 $s, *[]u8 $p) str           ; 3:1\n"
    "  local usize $n                        ; 4:20\n"
    "  local []u8 $t                         ; 5:20\n"
    "  temp %t1 []u8\n"
    "  check null $p                         ; 4:44\n"
    "  set $n = (field len (load $p))        ; 4:1\n"
    "  check slice (i64 1) $n (field len $s) ; 5:43\n"
    "  set $t = (slice []u8 (ptradd? (field ptr $s) (i64 1)) (sub usize $n (usize 1))) ; 5:1\n"
    "  free (field ptr $t)                   ; 6:1\n"
    "  set $t = (zero []u8)                  ; 6:1\n"
    "  set %t1 = (slice []u8 (field ptr $s) (field len $s)) ; 7:1\n"
    "  return (slice str (conv *const u8 (field ptr %t1)) (field len %t1)) ; 7:1\n"
    "  return (zero str)                     ; 8:1\n"
    "\n"
    "func main() void                        ; 9:1\n"
    "  local *i64 $h                         ; 10:20\n"
    "  local [4]u8 $b                        ; 11:20\n"
    "  local *u8 $q                          ; 12:20\n"
    "  temp %t1 *i64\n"
    "  temp %t2 *str\n"
    "  temp %t3 *u8\n"
    "  alloc %t1 = i64                       ; 10:42\n"
    "  set $h = %t1                          ; 10:1\n"
    "  set $b = (strlit [4]u8 \"hi\")          ; 11:1\n"
    "  set $q = (ptradd (ptradd (elems (addr $b)) (i64 0)) (isize 1)) ; 12:1\n"
    "  print_ptr $h                          ; 13:1\n"
    "  print_str \" \"                         ; 13:1\n"
    "  print_str \"lit\"                       ; 13:1\n"
    "  print_str \" \"                         ; 13:1\n"
    "  print_bytes (load (ptradd (elems (addr @tab)) (i64 0))) ; 13:1\n"
    "  print_str \" \"                         ; 13:1\n"
    "  print_int (sub isize $q (ptradd (elems (addr $b)) (i64 0))) ; 13:1\n"
    "  print_int (usize 4)                   ; 13:1\n"
    "  print_newline                         ; 13:1\n"
    "  set %t2 = @ptab                       ; 14:1\n"
    "  check null %t2                        ; 14:28\n"
    "  print_bytes stderr (load %t2)         ; 14:1\n"
    "  print_int stderr (ne bool (conv usize $q) (usize 0)) ; 14:1\n"
    "  print_newline stderr                  ; 14:1\n"
    "  set %t3 = $q                          ; 15:1\n"
    "  set $q = (ptradd %t3 (isize 1))       ; 15:1\n"
    "  return                                ; 16:1\n";

static void m4_dump(TestState *ts, const char *name, const char *src, CheckMode mode, const char *want) {
    Compiler *c = calloc(1, sizeof *c);
    LProgram *p = m4_lower(ts, c, name, src, mode);
    if (p) CHECK_STR(ts, lir_text(c, p), want);
    compiler_free(c);
    free(c);
}

/* emit_c_type: qualifiers after the pointee, pointer chains cut every 16
 * levels by a named typedef, aggregates by id, str / []str from the
 * runtime. */
static void test_m4_ctypes(TestState *ts) {
    static const struct { const char *spelling, *want; } rows[] = {
        {"*const u8", "uint8_t const *"},
        {"**const i32", "int32_t const * *"},
        {"*const *i32", "int32_t * const *"},
        {"*volatile u32", "uint32_t volatile *"},
        {"*void", "void *"},
        {"*const void", "void const *"},
        {"const volatile i64", "const volatile int64_t"},
        {"str", "ar_str"},
        {"[]str", "ar_str_slice"},
        {"*str", "ar_str *"},
        {"isize", "ptrdiff_t"},
        {"usize", "size_t"},
        {"bool", "bool"},
        {"f32", "float"},
    };
    Compiler c;
    Options o;
    size_t i;
    options_init(&o);
    compiler_init(&c, &o);
    for (i = 0; i < sizeof rows / sizeof rows[0]; i++) {
        const Type *t = type_from_spelling(&c, rows[i].spelling);
        CHECK(ts, t != NULL);
        if (t) CHECK_STR(ts, emit_c_type(&c, t), rows[i].want);
    }
    {
        const Type *a3 = type_from_spelling(&c, "[3]i32");
        const Type *pa = type_from_spelling(&c, "*[3]i32");
        const Type *s = type_from_spelling(&c, "[][3]i32");
        const Type *vp = type_qualified(&c, type_from_spelling(&c, "*u32"), TQ_VOLATILE);
        CHECK(ts, a3 && pa && s && vp);
        if (a3 && pa && s && vp) {
            /* M6: structural names, t_A_<16 hex> / t_S_<16 hex>, the same in
             * every compilation (headers of several objects agree) */
            const char *na = emit_c_type(&c, a3);
            CHECK(ts, strncmp(na, "t_A_", 4) == 0 && strlen(na) == 20);
            CHECK_STR(ts, emit_c_type(&c, pa), arena_printf(&c.arena, "%s *", na));
            CHECK(ts, strncmp(emit_c_type(&c, s), "t_S_", 4) == 0 && strlen(emit_c_type(&c, s)) == 20);
            CHECK_STR(ts, emit_c_type(&c, vp), "uint32_t * volatile");
            {
                Compiler c2;
                const Type *b3, *b4, *bpad;
                compiler_init(&c2, &o);
                bpad = type_from_spelling(&c2, "[7]u8"); /* other ids first: the name does not depend on them */
                b4 = type_from_spelling(&c2, "[4]i32");
                b3 = type_from_spelling(&c2, "[3]i32");
                CHECK(ts, bpad && b3 && b4);
                if (b3 && b4) {
                    CHECK(ts, b3->id != a3->id);
                    CHECK_STR(ts, emit_c_type(&c2, b3), na);
                    CHECK(ts, strcmp(emit_c_type(&c2, b4), na) != 0);
                    CHECK_STR(ts, emit_c_type(&c2, type_from_spelling(&c2, "[][3]i32")), emit_c_type(&c, s));
                }
                compiler_free(&c2);
            }
        }
    }
    {
        /* a 10^4-deep pointer chain: spelled with at most 16 stars, no
         * recursion */
        const Type *t = type_from_spelling(&c, "i32");
        const char *sp;
        size_t stars = 0;
        for (i = 0; i < 10000; i++) t = type_ptr(&c, t);
        sp = emit_c_type(&c, t);
        for (i = 0; sp[i]; i++) stars += sp[i] == '*';
        CHECK(ts, strncmp(sp, "t_P", 3) == 0 && stars <= 16);
    }
    compiler_free(&c);
}

/* The typedef section and a few C shapes of an M4 program. */
static void test_m4_c_shape(TestState *ts) {
    Compiler *c = calloc(1, sizeof *c);
    LProgram *p = m4_lower(ts, c, "forms", M4_FORMS_SRC, CHECKS_ON);
    if (p) {
        StrBuf out;
        const char *s;
        strbuf_init(&out, &c->arena);
        CHECK(ts, emit_c_program(c, p, &out));
        s = strbuf_cstr(&out);
        CHECK(ts, strstr(s, "/* ---- types ---- */\n") != NULL);
        CHECK(ts, strstr(s, " a[2]; } t_A") != NULL && strstr(s, "typedef struct t_A") != NULL);
        CHECK(ts, strstr(s, "_Static_assert(sizeof(t_A") != NULL && strstr(s, "== 32u, \"[2]str\");") != NULL);
        CHECK(ts, strstr(s, "{ uint8_t *ptr; size_t len; } t_S") != NULL);
        CHECK(ts, strstr(s, "ar_chk_slice((uint64_t)(int64_t)((int64_t)1LL), 1, (uint64_t)v_n, 0, (size_t)(v_s.len), "
                            "__FILE__, 5, 43);") != NULL);
        CHECK(ts, strstr(s, "ar_chk_null(v_p, __FILE__, 4, 44);") != NULL);
        CHECK(ts, strstr(s, "ar_free((void *)(v_t.ptr));") != NULL);
        CHECK(ts, strstr(s, "ar_write_ptr(AR_STREAM_STDOUT, v_h);") != NULL);
        CHECK(ts, strstr(s, "a_t1 = (int64_t *)ar_alloc(1u, sizeof(int64_t), _Alignof(int64_t), __FILE__, 10, 42);") != NULL);
        CHECK(ts, strstr(s, "ar_write_bytes(AR_STREAM_STDERR, a_sv.ptr, a_sv.len); }") != NULL);
        CHECK(ts, strstr(s, "= {{{(const uint8_t *)\"ab\", 2u}}};") != NULL); /* @tab, its zero element left out */
        CHECK(ts, strstr(s, "static AR_UNUSED ar_str * a_g__4ptab = (((&a_g__3tab)->a) + ((size_t)1ULL));") != NULL);
        CHECK(ts, strstr(s, "v_b = ((t_A") != NULL && strstr(s, "){{104, 105}});") != NULL);
        CHECK(ts, strstr(s, "ar_eq_u((uint64_t)(uintptr_t)") == NULL); /* no pointer == here */
        CHECK(ts, strstr(s, "((ptrdiff_t)(v_q - ") != NULL);
        CHECK(ts, strstr(s, "ar_ne_u((uint64_t)((size_t)(uintptr_t)(v_q)), (uint64_t)((size_t)0ULL))") != NULL);
    }
    compiler_free(c);
    free(c);
    /* PUMPING IRON is folded by sema; the C compiler checks the value */
    c = calloc(1, sizeof *c);
    p = m4_lower(ts, c, "sizes",
                 "IT'S SHOWTIME\nTALK TO THE HAND PUMPING IRON(str), PUMPING IRON(*u8), PUMPING IRON([2][3]u16), "
                 "PUMPING IRON(str) GET UP 1\nYOU HAVE BEEN TERMINATED\n",
                 CHECKS_ON);
    if (p) {
        StrBuf out;
        const char *s;
        strbuf_init(&out, &c->arena);
        CHECK(ts, emit_c_program(c, p, &out));
        s = strbuf_cstr(&out);
        CHECK(ts, strstr(s, "_Static_assert(sizeof(ar_str) == 16u, \"PUMPING IRON str\");\n") != NULL);
        CHECK(ts, strstr(s, "_Static_assert(sizeof(uint8_t *) == 8u, \"PUMPING IRON *u8\");\n") != NULL);
        CHECK(ts, strstr(s, "== 12u, \"[2][3]u16\");\n") != NULL);
        CHECK(ts, vec_len(p->sizeof_types) == 3); /* str once, though used twice */
    }
    compiler_free(c);
    free(c);
}

/* Built at run time (C string literals stop at 4095 bytes): arrays nested
 * 400 deep (a global with a nested brace initialiser, locals copied and
 * re-zeroed byte-wise, addresses through 200-deep index chains), a 2000-
 * deep pointer type, brace literals longer than LIR_MAX_ARRAY_LIT in a
 * function and in a global, and string literals longer than the C limit. */
static void test_m4_deep(TestState *ts, Env *env) {
    enum { N = 400, K = 200 };
    StrBuf sb;
    M4Run r;
    unsigned i;
    strbuf_init(&sb, &env->a);
#define REP(s, n) for (i = 0; i < (unsigned)(n); i++) strbuf_puts(&sb, s)
    strbuf_puts(&sb, "HEY CHRISTMAS TREE g: "); REP("[1]", N); strbuf_puts(&sb, "i32 YOU SET US UP ");
    REP("{", N); strbuf_puts(&sb, "9"); REP("}", N);
    strbuf_puts(&sb, "\nHEY CHRISTMAS TREE gl: [300]i32 YOU SET US UP {");
    for (i = 0; i < 300; i++) strbuf_printf(&sb, "%s%u", i ? ", " : "", i);
    strbuf_puts(&sb, "}\nHEY CHRISTMAS TREE gs: str YOU SET US UP \""); REP("x", 4100);
    strbuf_puts(&sb, "\"\nIT'S SHOWTIME\nHEY CHRISTMAS TREE a: "); REP("[1]", N);
    strbuf_puts(&sb, "i32\nHEY CHRISTMAS TREE b: "); REP("[1]", N);
    strbuf_puts(&sb, "i32\nGET TO THE CHOPPER a"); REP("[0]", K); strbuf_puts(&sb, " HERE IS MY INVITATION (*&g)"); REP("[0]", K);
    strbuf_puts(&sb, "\nGET TO THE CHOPPER b HERE IS MY INVITATION a\nGET TO THE CHOPPER a HERE IS MY INVITATION @PLAIN ZERO\n");
    strbuf_puts(&sb, "HEY CHRISTMAS TREE q: *"); REP("[1]", N - K); strbuf_puts(&sb, "i32 YOU SET US UP &b"); REP("[0]", K);
    strbuf_puts(&sb, "\nHEY CHRISTMAS TREE r: *i32 YOU SET US UP &(*q)"); REP("[0]", K);
    strbuf_puts(&sb, "\nHEY CHRISTMAS TREE ra: *i32 YOU SET US UP &a"); REP("[0]", N);
    strbuf_puts(&sb, "\nTALK TO THE HAND PUMPING IRON("); REP("[1]", N); strbuf_puts(&sb, "i32), \" \", *r, \" \", *ra\n");
    strbuf_puts(&sb, "HEY CHRISTMAS TREE p: "); REP("*", 2000);
    strbuf_puts(&sb, "i32\nTALK TO THE HAND p == @PLAIN ZERO, \" \", PUMPING IRON("); REP("*", 2000);
    strbuf_puts(&sb, "i32)\nHEY CHRISTMAS TREE l: [300]i32 YOU SET US UP {");
    for (i = 0; i < 300; i++) strbuf_printf(&sb, "%s%u", i ? ", " : "", i);
    strbuf_puts(&sb, "}\nTALK TO THE HAND l[299] + gl[298], \" \", gs.len, \" \", gs[4099]\n");
    strbuf_puts(&sb, "HEY CHRISTMAS TREE ls: str YOU SET US UP \""); REP("y", 4200);
    strbuf_puts(&sb, "z\"\nTALK TO THE HAND ls.len, \" \", ls[4200]\nYOU HAVE BEEN TERMINATED\n");
#undef REP
    memset(&r, 0, sizeof r);
    r.name = "deep_and_long";
    r.text = strbuf_cstr(&sb);
    r.want_out = "4 9 0\n1 8\n597 4100 120\n4201 122\n";
    r.want_len = strlen(r.want_out);
    r.modes = M4_BOTH;
    m4_run(ts, env, &r);
}

static void test_m4_pipeline(TestState *ts, Env *env) {
    size_t i;
    m4_dump(ts, "order", M4_ORDER_SRC, CHECKS_ON, M4_ORDER_CHECKED_LIR);
    m4_dump(ts, "order", M4_ORDER_SRC, CHECKS_OFF, M4_ORDER_UNCHECKED_LIR);
    /* the default mode follows the -O level */
    m4_dump(ts, "forms", M4_FORMS_SRC, CHECKS_DEFAULT, M4_FORMS_LIR);
    test_m4_c_shape(ts);
    for (i = 0; i < sizeof M4_RUNS / sizeof M4_RUNS[0]; i++) m4_run(ts, env, &M4_RUNS[i]);
    test_m4_deep(ts, env);
}

/* ==== M5: records, unions, enums, function values, layout =========================
 * (lir.h "M5 LOWERING CONTRACT", emit.h "M5")
 *   - hand-built LIR (independent of the front end): the four-phase typedef
 *     section (forward typedefs, enum / fn typedefs, bodies in by-value
 *     order whatever the creation order, anonymous members inline,
 *     AR_PACKED / AR_ALIGNED, sizeof / _Alignof / offsetof assertions), C
 *     lvalue paths for fields (never the address of an @packed member),
 *     record literals, union literals by an anonymous leaf, zero records,
 *     fn values in locals, fields, a global dispatch table and a global
 *     record, fn <-> *void through uintptr_t, fn comparisons and truth
 *     tests, the null-function check; compiled strictly, run under UBSan;
 *   - emit_c_type of records, enums and fn types;
 *   - through the real front end: LIR goldens of the evaluation order of
 *     field targets (address, its checks, then the right-hand side),
 *     indirect calls (callee, arguments, check, call) and composite
 *     literals (source order), in both check modes; runs of records (copy,
 *     pass, return, nested, arrays of records, heap lists, free of a
 *     field), @packed / unions / anonymous members / @align, enums
 *     (CHILL / BULLSHIT members, switch, casts), fn values (dispatch
 *     tables, fields, call results, typedefs, *void round trips), the
 *     checked panics (null function call at the `(`, null field access at
 *     the `.`, before the right-hand side), and a 120-deep chain of records
 *     nested by value inside a @packed one (iterative paths and type
 *     ordering). Each runs in both modes; --checked minus `check` lines ==
 *     --unchecked. */

typedef struct M5H {
    Compiler c;
    Arena *a;
    LProgram *p;
} M5H;

static StrId m5h_nm(M5H *h, const char *s) { return compiler_intern(&h->c, s, strlen(s)); }
static const Type *m5h_t(M5H *h, TypeKind k) { return type_scalar(types_get(&h->c), k); }

static Field m5h_field(M5H *h, const char *name, const Type *t, uint32_t align_attr) {
    Field f;
    memset(&f, 0, sizeof f);
    f.name = name ? m5h_nm(h, name) : NULL;
    f.type = t;
    f.align_attr = align_attr;
    f.span = span_none();
    return f;
}

/* Set the fields of a record created earlier and lay it out. */
static bool m5h_fields(M5H *h, Type *r, const Field *fs, uint32_t n, bool packed, uint32_t align) {
    Field *copy = ARENA_NEW_ARRAY(h->a, Field, n);
    memcpy(copy, fs, n * sizeof *fs);
    type_record_set_fields(r, copy, n, packed, align);
    return type_record_layout(&h->c, r, NULL, NULL) == LAYOUT_OK;
}

static Type *m5h_rec(M5H *h, TypeKind k, const char *name, const Type *parent) {
    return type_record_new(&h->c, k, name ? m5h_nm(h, name) : NULL, false, parent, span_none());
}

static const Field *m5h_f(const Type *r, M5H *h, const char *n) {
    const FieldHit *hit = type_record_lookup(r, m5h_nm(h, n));
    return hit ? hit->field : NULL;
}

static LExpr *m5h_fa(M5H *h, LExpr *p, const Type *r, const char *n, bool unal) {
    const FieldHit *hit = type_record_lookup(r, m5h_nm(h, n));
    return lir_field_addr(h->a, p, hit->field, hit->offset, type_ptr(&h->c, hit->field->type), unal);
}

static LFunc *m5h_func(M5H *h, const char *name, LType ret, const Type *ret_sty) {
    LFunc *f = ARENA_NEW(h->a, LFunc);
    f->name = name ? m5h_nm(h, name) : NULL;
    f->is_main = name == NULL;
    f->ret = ret;
    f->ret_sty = ret_sty;
    f->span = span_none();
    vec_push(h->a, h->p->funcs, f);
    return f;
}

static LLocalId m5h_local(M5H *h, LFunc *f, const char *name, const Type *t, bool param) {
    LLocalId id = lir_add_local(h->a, f, m5h_nm(h, name), ltype_of(t), span_none(), param);
    f->locals[id].sty = t;
    if (param) f->nparams++;
    return id;
}

static LStmt *m5h_st(M5H *h, LFunc *f, LStmtKind k) { return lir_stmt(h->a, f, k, span_none()); }

static LExpr *m5h_addr(M5H *h, LFunc *f, LLocalId id) {
    return lir_addr(h->a, LADDR_LOCAL, id, type_ptr(&h->c, f->locals[id].sty));
}

static LExpr *m5h_load(M5H *h, LExpr *p, const Type *t, bool unal) {
    LExpr *e = lir_load(h->a, p, ltype_of(t), ltype_of(t) == LT_PTR || ltype_of(t) == LT_AGG || ltype_of(t) == LT_FN ? t : NULL, false);
    e->load.unaligned = unal;
    return e;
}

static void m5h_store(M5H *h, LFunc *f, LExpr *p, LExpr *v, bool unal) {
    LStmt *s = m5h_st(h, f, LS_STORE);
    s->store.ptr = p;
    s->store.value = v;
    s->store.unaligned = unal;
}

static void m5h_print(M5H *h, LFunc *f, LExpr *v) {
    m5h_st(h, f, LS_PRINT_INT)->print_int.value = v;
    m5h_st(h, f, LS_PRINT_NEWLINE);
}

static LExpr *m5h_elem(M5H *h, LExpr *arr_addr, const Type *at, uint64_t i) {
    return lir_ptr_add(h->a, lir_array_elems(h->a, arr_addr, type_ptr(&h->c, at->elem)), lir_int(h->a, LT_USIZE, i),
                       false);
}

static void m5h_set_local(M5H *h, LFunc *f, LLocalId id, LExpr *v) {
    LStmt *s = m5h_st(h, f, LS_SET_LOCAL);
    s->set_local.dst = id;
    s->set_local.value = v;
}

/* Hand-built LIR over records created in "wrong" orders: Node's fn field
 * names Node by value, Outer (created last) contains Packed by value, the
 * union U has an anonymous struct and @align(16), Packed has a field
 * @align(8). */
static void test_m5_handbuilt(TestState *ts, Env *env) {
    M5H *h = calloc(1, sizeof *h);
    Options o;
    const Type *i32, *u16, *fn_ii, *fn_node, *pts2, *arr3, *disp, *pnode, *vptr, *pmood;
    Type *Point, *Node, *Packed, *U, *anon, *Mood, *Outer;
    LFunc *dbl, *inc, *mk, *m;
    LLocalId n, k, u, fv, pm, oo, vp, x;
    bool ok = true;
    options_init(&o);
    compiler_init(&h->c, &o);
    h->a = &h->c.arena;
    h->p = ARENA_NEW(h->a, LProgram);
    h->p->module_path = "";
    i32 = m5h_t(h, TY_I32);
    u16 = m5h_t(h, TY_U16);
    fn_ii = type_fn(&h->c, &i32, 1, i32);
    Point = m5h_rec(h, TY_STRUCT, "Point", NULL);
    {
        Field fs[2];
        fs[0] = m5h_field(h, "x", i32, 0);
        fs[1] = m5h_field(h, "y", i32, 0);
        ok = ok && m5h_fields(h, Point, fs, 2, false, 0);
    }
    pts2 = type_array(&h->c, Point, 2);
    Node = m5h_rec(h, TY_STRUCT, "Node", NULL);
    pnode = type_ptr(&h->c, Node);
    {
        const Type *np = Node;
        Field fs[5];
        fn_node = type_fn(&h->c, &np, 1, m5h_t(h, TY_VOID));
        fs[0] = m5h_field(h, "val", i32, 0);
        fs[1] = m5h_field(h, "next", pnode, 0);
        fs[2] = m5h_field(h, "pts", pts2, 0);
        fs[3] = m5h_field(h, "cb", fn_ii, 0);
        fs[4] = m5h_field(h, "visit", fn_node, 0);
        ok = ok && m5h_fields(h, Node, fs, 5, false, 0);
    }
    arr3 = type_array(&h->c, i32, 3);
    Packed = m5h_rec(h, TY_STRUCT, "Packed", NULL);
    {
        Field fs[5];
        fs[0] = m5h_field(h, "a", m5h_t(h, TY_U8), 0);
        fs[1] = m5h_field(h, "b", i32, 0);
        fs[2] = m5h_field(h, "arr", arr3, 0);
        fs[3] = m5h_field(h, "inner", Point, 0);
        fs[4] = m5h_field(h, "w", m5h_t(h, TY_I64), 8);
        ok = ok && m5h_fields(h, Packed, fs, 5, true, 0);
    }
    U = m5h_rec(h, TY_UNION, "U", NULL);
    anon = m5h_rec(h, TY_STRUCT, NULL, U);
    {
        Field as[2], us[3];
        as[0] = m5h_field(h, "lo", u16, 0);
        as[1] = m5h_field(h, "hi", u16, 0);
        type_record_set_fields(anon, ARENA_NEW_ARRAY(h->a, Field, 2), 2, false, 0);
        memcpy(anon->rec->fields, as, sizeof as);
        type_record_set_fields(anon, anon->rec->fields, 2, false, 0);
        us[0] = m5h_field(h, "i", i32, 0);
        us[1] = m5h_field(h, "f", m5h_t(h, TY_F32), 0);
        us[2] = m5h_field(h, NULL, anon, 0);
        ok = ok && m5h_fields(h, U, us, 3, false, 16);
    }
    Mood = type_enum_new(&h->c, m5h_nm(h, "Mood"), m5h_t(h, TY_U8), span_none());
    pmood = type_ptr(&h->c, Mood);
    disp = type_array(&h->c, fn_ii, 2);
    vptr = type_ptr(&h->c, m5h_t(h, TY_VOID));
    Outer = m5h_rec(h, TY_STRUCT, "Outer", NULL);
    {
        Field fs[2];
        fs[0] = m5h_field(h, "k", Packed, 0);
        fs[1] = m5h_field(h, "n", Node, 0);
        ok = ok && m5h_fields(h, Outer, fs, 2, false, 0);
    }
    CHECK(ts, ok);
    if (!ok) goto done;
    CHECK(ts, Packed->size == 40 && Packed->align == 8 && U->size == 16 && U->align == 16 && Outer->size == 88);
    vec_push(h->a, h->p->layout_types, (const Type *)Mood);
    vec_push(h->a, h->p->layout_types, (const Type *)Outer);

    dbl = m5h_func(h, "dbl", LT_I32, NULL);
    x = m5h_local(h, dbl, "x", i32, true);
    m5h_st(h, dbl, LS_RETURN)->ret.value = lir_binary(h->a, BIN_ADD, LT_I32, lir_local(h->a, dbl, x), lir_local(h->a, dbl, x));
    inc = m5h_func(h, "inc", LT_I32, NULL);
    x = m5h_local(h, inc, "x", i32, true);
    m5h_st(h, inc, LS_RETURN)->ret.value = lir_binary(h->a, BIN_ADD, LT_I32, lir_local(h->a, inc, x), lir_int(h->a, LT_I32, 1));
    mk = m5h_func(h, "mk", LT_AGG, Point);
    x = m5h_local(h, mk, "v", i32, true);
    {
        LRecordInit *ri = NULL, r;
        r.field = m5h_f(Point, h, "y");
        r.value = lir_local(h->a, mk, x);
        vec_push(h->a, ri, r);
        m5h_st(h, mk, LS_RETURN)->ret.value = lir_record_lit(h->a, Point, ri);
    }
    {
        /* globals: a dispatch table (@align(32)), a record holding a fn
         * value and its own address, a fn value */
        LGlobal g;
        LExpr **el = NULL;
        LRecordInit *ri = NULL, r;
        memset(&g, 0, sizeof g);
        g.name = m5h_nm(h, "table");
        g.type = LT_AGG;
        g.sty = disp;
        vec_push(h->a, el, lir_func(h->a, dbl, fn_ii));
        vec_push(h->a, el, lir_func(h->a, inc, fn_ii));
        g.init = lir_array_lit(h->a, disp, el);
        g.align = 32;
        vec_push(h->a, h->p->globals, g);
        memset(&g, 0, sizeof g);
        g.name = m5h_nm(h, "gn");
        g.type = LT_AGG;
        g.sty = Node;
        r.field = m5h_f(Node, h, "cb");
        r.value = lir_func(h->a, inc, fn_ii);
        vec_push(h->a, ri, r);
        r.field = m5h_f(Node, h, "val");
        r.value = lir_int(h->a, LT_I32, 0);
        vec_push(h->a, ri, r);
        r.field = m5h_f(Node, h, "next");
        r.value = lir_addr(h->a, LADDR_GLOBAL, 1, pnode);
        vec_push(h->a, ri, r);
        g.init = lir_record_lit(h->a, Node, ri);
        vec_push(h->a, h->p->globals, g);
        memset(&g, 0, sizeof g);
        g.name = m5h_nm(h, "gfn");
        g.type = LT_FN;
        g.sty = fn_ii;
        g.init = lir_func(h->a, dbl, fn_ii);
        vec_push(h->a, h->p->globals, g);
    }
    m = m5h_func(h, NULL, LT_VOID, NULL);
    h->p->main = m;
    n = m5h_local(h, m, "n", Node, false);
    k = m5h_local(h, m, "k", Packed, false);
    u = m5h_local(h, m, "u", U, false);
    fv = m5h_local(h, m, "f", fn_ii, false);
    pm = m5h_local(h, m, "pm", pmood, false);
    oo = m5h_local(h, m, "o", Outer, false);
    vp = m5h_local(h, m, "vp", vptr, false);
    m->locals[fv].align = 16;
    m5h_set_local(h, m, fv, lir_func(h->a, dbl, fn_ii));
    m5h_store(h, m, m5h_fa(h, m5h_addr(h, m, n), Node, "val", false), lir_int(h->a, LT_I32, 5), false);
    m5h_store(h, m, m5h_fa(h, m5h_addr(h, m, n), Node, "cb", false), lir_local(h->a, m, fv), false);
    {
        /* n.cb(21) through a temp, with its check */
        LTempId t = lir_new_temp_sty(h->a, m, LT_FN, fn_ii);
        LTempId r = lir_new_temp(h->a, m, LT_I32);
        LStmt *s = m5h_st(h, m, LS_SET_TEMP);
        s->set_temp.dst = t;
        s->set_temp.value = m5h_load(h, m5h_fa(h, m5h_addr(h, m, n), Node, "cb", false), fn_ii, false);
        s = m5h_st(h, m, LS_CHECK);
        s->check.kind = LCHK_FN;
        s->check.a = lir_temp(h->a, m, t);
        s = m5h_st(h, m, LS_CALL);
        s->call.dst = r;
        s->call.callee_value = lir_temp(h->a, m, t);
        vec_push(h->a, s->call.args, lir_int(h->a, LT_I32, 21));
        m5h_print(h, m, lir_temp(h->a, m, r)); /* 42 */
    }
    /* @packed: k.b = 7; k.arr[2] = 9; k.inner.y = 11; k.w = 100 */
    m5h_store(h, m, m5h_fa(h, m5h_addr(h, m, k), Packed, "b", true), lir_int(h->a, LT_I32, 7), true);
    m5h_store(h, m, m5h_elem(h, m5h_fa(h, m5h_addr(h, m, k), Packed, "arr", true), arr3, 2), lir_int(h->a, LT_I32, 9), true);
    m5h_store(h, m, m5h_fa(h, m5h_fa(h, m5h_addr(h, m, k), Packed, "inner", true), Point, "y", true),
              lir_int(h->a, LT_I32, 11), true);
    m5h_store(h, m, m5h_fa(h, m5h_addr(h, m, k), Packed, "w", true), lir_int(h->a, LT_I64, 100), true);
    m5h_print(h, m,
              lir_binary(h->a, BIN_ADD, LT_I32,
                         lir_binary(h->a, BIN_ADD, LT_I32, m5h_load(h, m5h_fa(h, m5h_addr(h, m, k), Packed, "b", true), i32, true),
                                    m5h_load(h, m5h_elem(h, m5h_fa(h, m5h_addr(h, m, k), Packed, "arr", true), arr3, 2), i32, true)),
                         m5h_load(h, m5h_fa(h, m5h_fa(h, m5h_addr(h, m, k), Packed, "inner", true), Point, "y", true), i32, true))); /* 27 */
    /* o.k.inner.x (aligned record, packed inside) */
    m5h_store(h, m, m5h_fa(h, m5h_fa(h, m5h_fa(h, m5h_addr(h, m, oo), Outer, "k", false), Packed, "inner", true), Point, "x", true),
              lir_int(h->a, LT_I32, 3), true);
    m5h_print(h, m, m5h_load(h, m5h_fa(h, m5h_fa(h, m5h_fa(h, m5h_addr(h, m, oo), Outer, "k", false), Packed, "inner", true), Point, "x", true), i32, true)); /* 3 */
    /* n.pts[1].y = 8 */
    m5h_store(h, m, m5h_fa(h, m5h_elem(h, m5h_fa(h, m5h_addr(h, m, n), Node, "pts", false), pts2, 1), Point, "y", false),
              lir_int(h->a, LT_I32, 8), false);
    m5h_print(h, m, m5h_load(h, m5h_fa(h, m5h_elem(h, m5h_fa(h, m5h_addr(h, m, n), Node, "pts", false), pts2, 1), Point, "y", false), i32, false));
    /* the union: u.i = 0x20001 -> lo 1, hi 2 */
    m5h_store(h, m, m5h_fa(h, m5h_addr(h, m, u), U, "i", false), lir_int(h->a, LT_I32, 0x20001), false);
    m5h_print(h, m, m5h_load(h, m5h_fa(h, m5h_addr(h, m, u), U, "lo", false), u16, false));
    m5h_print(h, m, m5h_load(h, m5h_fa(h, m5h_addr(h, m, u), U, "hi", false), u16, false));
    {
        /* fields of a record value: mk(6).y, .x */
        LTempId t = lir_new_temp_sty(h->a, m, LT_AGG, Point);
        LStmt *s = m5h_st(h, m, LS_CALL);
        s->call.dst = t;
        s->call.callee = mk;
        vec_push(h->a, s->call.args, lir_int(h->a, LT_I32, 6));
        m5h_print(h, m, lir_record_field(h->a, lir_temp(h->a, m, t), m5h_f(Point, h, "y"), LT_I32, NULL));
        m5h_print(h, m, lir_record_field(h->a, lir_temp(h->a, m, t), m5h_f(Point, h, "x"), LT_I32, NULL));
    }
    m5h_set_local(h, m, n, lir_zero(h->a, LT_AGG, Node));
    {
        /* U{hi: 3}: a leaf of the anonymous member, the rest zero */
        LRecordInit *ri = NULL, r;
        r.field = m5h_f(U, h, "hi");
        r.value = lir_int(h->a, LT_U16, 3);
        vec_push(h->a, ri, r);
        m5h_set_local(h, m, u, lir_record_lit(h->a, U, ri));
        m5h_print(h, m, m5h_load(h, m5h_fa(h, m5h_addr(h, m, u), U, "i", false), i32, false)); /* 196608 */
    }
    m5h_print(h, m, m5h_load(h, m5h_fa(h, m5h_addr(h, m, n), Node, "val", false), i32, false)); /* 0 */
    {
        /* fn -> *void -> fn, comparisons, truth */
        LExpr *to = lir_conv(h->a, LT_PTR, lir_local(h->a, m, fv)), *back;
        to->sty = vptr;
        m5h_set_local(h, m, vp, to);
        back = lir_conv(h->a, LT_FN, lir_local(h->a, m, vp));
        back->sty = fn_ii;
        m5h_set_local(h, m, fv, back);
        m5h_print(h, m, lir_binary(h->a, BIN_EQ, LT_BOOL, lir_local(h->a, m, fv), lir_func(h->a, dbl, fn_ii)));
        m5h_print(h, m, lir_binary(h->a, BIN_NE, LT_BOOL, lir_func(h->a, dbl, fn_ii), lir_zero(h->a, LT_FN, fn_ii)));
        m5h_print(h, m, lir_conv(h->a, LT_BOOL, lir_func(h->a, inc, fn_ii)));
    }
    {
        /* table[1](41), gn.cb(1) */
        LTempId r = lir_new_temp(h->a, m, LT_I32);
        LStmt *s = m5h_st(h, m, LS_CALL);
        s->call.dst = r;
        s->call.callee_value =
            m5h_load(h, m5h_elem(h, lir_addr(h->a, LADDR_GLOBAL, 0, type_ptr(&h->c, disp)), disp, 1), fn_ii, false);
        vec_push(h->a, s->call.args, lir_int(h->a, LT_I32, 41));
        m5h_print(h, m, lir_temp(h->a, m, r)); /* 42 */
        r = lir_new_temp(h->a, m, LT_I32);
        s = m5h_st(h, m, LS_CALL);
        s->call.dst = r;
        s->call.callee_value = m5h_load(h, m5h_fa(h, lir_addr(h->a, LADDR_GLOBAL, 1, pnode), Node, "cb", false), fn_ii, false);
        vec_push(h->a, s->call.args, lir_int(h->a, LT_I32, 1));
        m5h_print(h, m, lir_temp(h->a, m, r)); /* 2 */
    }
    m5h_set_local(h, m, pm, lir_zero(h->a, LT_PTR, pmood));
    m5h_st(h, m, LS_RETURN);
    {
        Exe exe;
        const char *s = build(ts, env, &h->c, h->p, "m5_handbuilt", &exe);
        const char *pt = emit_c_type(&h->c, pts2);
        const char *spt = arena_printf(h->a, "typedef struct %s { t___5Point a[2]; } %s;", pt, pt);
        const char *body_node = strstr(s, "struct t___4Node {");
        const char *body_point = strstr(s, "struct t___5Point {");
        const char *body_pts = strstr(s, spt);
        const char *body_packed = strstr(s, "struct AR_PACKED t___6Packed {");
        const char *body_outer = strstr(s, "struct t___5Outer {");
        /* phases: forward typedefs, enum and fn typedefs, bodies (by value
         * first), assertions */
        CHECK(ts, strstr(s, "typedef struct t___4Node t___4Node;\n") != NULL);
        CHECK(ts, strstr(s, "typedef union t___1U t___1U;\n") != NULL);
        CHECK(ts, strstr(s, "typedef uint8_t t___4Mood;\n") != NULL);
        CHECK(ts, strstr(s, arena_printf(h->a, "typedef int32_t (*%s)(int32_t);\n", emit_c_type(&h->c, fn_ii))) != NULL);
        CHECK(ts, strstr(s, arena_printf(h->a, "typedef void (*%s)(t___4Node);\n", emit_c_type(&h->c, fn_node))) != NULL);
        CHECK(ts, body_node && body_point && body_pts && body_packed && body_outer);
        if (body_node && body_point && body_pts && body_packed && body_outer)
            CHECK(ts, body_point < body_pts && body_pts < body_node && body_packed < body_outer && body_node < body_outer);
        CHECK(ts, strstr(s, "    AR_ALIGNED(8) int64_t f_w;\n") != NULL);
        CHECK(ts, strstr(s, "union AR_ALIGNED(16) t___1U {\n    int32_t f_i;\n    float f_f;\n    struct {\n"
                            "        uint16_t f_lo;\n        uint16_t f_hi;\n    };\n};\n") != NULL);
        CHECK(ts, strstr(s, "_Static_assert(offsetof(t___6Packed, f_inner) == 17u, \"Packed.inner\");") != NULL);
        CHECK(ts, strstr(s, "_Static_assert(offsetof(t___1U, f_hi) == 2u, \"U.hi\");") != NULL);
        CHECK(ts, strstr(s, "_Static_assert(_Alignof(t___5Outer) == 8u, \"Outer\");") != NULL);
        CHECK(ts, strstr(s, "_Static_assert(_Alignof(t___4Mood) == 1u, \"@align_of Mood\");") != NULL);
        /* paths: no `&` of a packed member, no a_dp */
        CHECK(ts, strstr(s, "    v_k.f_arr.a[((size_t)2ULL)] = ((int32_t)9LL);\n") != NULL);
        CHECK(ts, strstr(s, "    v_o.f_k.f_inner.f_x = ((int32_t)3LL);\n") != NULL);
        CHECK(ts, strstr(s, "&v_k") == NULL);
        CHECK(ts, strstr(s, "    v_n.f_pts.a[((size_t)1ULL)].f_y = ((int32_t)8LL);\n") != NULL);
        CHECK(ts, strstr(s, "    v_n = ((t___4Node){ .f_val = 0 });\n") != NULL);
        CHECK(ts, strstr(s, "    v_u = ((t___1U){ .f_hi = ((uint16_t)3ULL) });\n") != NULL);
        CHECK(ts, strstr(s, "_Alignas(16) t_F") != NULL && strstr(s, "_Alignas(32) t_A") != NULL);
        CHECK(ts, strstr(s, "ar_chk_fn(ar_nz((uint64_t)(uintptr_t)(a_t1)), ") != NULL);
        CHECK(ts, strstr(s, "    a_t2 = (a_t1)(((int32_t)21LL));\n") != NULL);
        CHECK(ts, strstr(s, "v_vp = ((void *)(uintptr_t)(v_f));") != NULL);
        CHECK(ts, strstr(s, "(uintptr_t)(a___3dbl)") != NULL && strstr(s, "a___3dbl != 0") == NULL);
        CHECK(ts, strstr(s, "= { .f_cb = a___3inc, .f_next = (&a_g__2gn) };") != NULL);
        CHECK(ts, strstr(s, "a_g__3gfn = a___3dbl;") != NULL);
        /* prototypes before the globals that name functions */
        CHECK(ts, strstr(s, "a___3dbl(int32_t v_x);") && strstr(s, "a_g__5table") &&
                      strstr(s, "a___3dbl(int32_t v_x);") < strstr(s, "a_g__5table"));
        run_expect(ts, env, &exe, "m5_handbuilt", "", "42\n27\n3\n8\n1\n2\n6\n0\n196608\n0\n1\n1\n1\n42\n2\n", 0, NULL);
        CHECK_STR(ts, lir_text(&h->c, h->p),
                  "global [2]fn(i32) i32 @table = (array [2]fn(i32) i32 (func @dbl) (func @inc))\n"
                  "global Node @gn = (record Node .cb=(func @inc) .val=(i32 0) .next=(addr @gn))\n"
                  "global fn(i32) i32 @gfn = (func @dbl)\n"
                  "\n"
                  "func dbl(i32 $x) i32\n"
                  "  return (add i32 $x $x)\n"
                  "\n"
                  "func inc(i32 $x) i32\n"
                  "  return (add i32 $x (i32 1))\n"
                  "\n"
                  "func mk(i32 $v) Point\n"
                  "  return (record Point .y=$v)\n"
                  "\n"
                  "func main() void\n"
                  "  local Node $n\n"
                  "  local Packed $k\n"
                  "  local U $u\n"
                  "  local fn(i32) i32 $f\n"
                  "  local *Mood $pm\n"
                  "  local Outer $o\n"
                  "  local *void $vp\n"
                  "  temp %t1 fn(i32) i32\n"
                  "  temp %t2 i32\n"
                  "  temp %t3 Point\n"
                  "  temp %t4 i32\n"
                  "  temp %t5 i32\n"
                  "  set $f = (func @dbl)\n"
                  "  store (fieldaddr (addr $n) .val +0) = (i32 5)\n"
                  "  store (fieldaddr (addr $n) .cb +32) = $f\n"
                  "  set %t1 = (load (fieldaddr (addr $n) .cb +32))\n"
                  "  check fn %t1\n"
                  "  call %t2 = *(%t1)((i32 21))\n"
                  "  print_int %t2\n"
                  "  print_newline\n"
                  "  store unaligned (fieldaddr (addr $k) .b +1 unaligned) = (i32 7)\n"
                  "  store unaligned (ptradd (elems (fieldaddr (addr $k) .arr +5 unaligned)) (usize 2)) = (i32 9)\n"
                  "  store unaligned (fieldaddr (fieldaddr (addr $k) .inner +17 unaligned) .y +4 unaligned) = (i32 11)\n"
                  "  store unaligned (fieldaddr (addr $k) .w +32 unaligned) = (i64 100)\n"
                  "  print_int (add i32 (add i32 (load unaligned (fieldaddr (addr $k) .b +1 unaligned)) (load unaligned "
                  "(ptradd (elems (fieldaddr (addr $k) .arr +5 unaligned)) (usize 2)))) (load unaligned (fieldaddr "
                  "(fieldaddr (addr $k) .inner +17 unaligned) .y +4 unaligned)))\n"
                  "  print_newline\n"
                  "  store unaligned (fieldaddr (fieldaddr (fieldaddr (addr $o) .k +0) .inner +17 unaligned) .x +0 "
                  "unaligned) = (i32 3)\n"
                  "  print_int (load unaligned (fieldaddr (fieldaddr (fieldaddr (addr $o) .k +0) .inner +17 unaligned) "
                  ".x +0 unaligned))\n"
                  "  print_newline\n"
                  "  store (fieldaddr (ptradd (elems (fieldaddr (addr $n) .pts +16)) (usize 1)) .y +4) = (i32 8)\n"
                  "  print_int (load (fieldaddr (ptradd (elems (fieldaddr (addr $n) .pts +16)) (usize 1)) .y +4))\n"
                  "  print_newline\n"
                  "  store (fieldaddr (addr $u) .i +0) = (i32 131073)\n"
                  "  print_int (load (fieldaddr (addr $u) .lo +0))\n"
                  "  print_newline\n"
                  "  print_int (load (fieldaddr (addr $u) .hi +2))\n"
                  "  print_newline\n"
                  "  call %t3 = mk((i32 6))\n"
                  "  print_int (field %t3 .y)\n"
                  "  print_newline\n"
                  "  print_int (field %t3 .x)\n"
                  "  print_newline\n"
                  "  set $n = (zero Node)\n"
                  "  set $u = (record U .hi=(u16 3))\n"
                  "  print_int (load (fieldaddr (addr $u) .i +0))\n"
                  "  print_newline\n"
                  "  print_int (load (fieldaddr (addr $n) .val +0))\n"
                  "  print_newline\n"
                  "  set $vp = (conv *void $f)\n"
                  "  set $f = (conv fn(i32) i32 $vp)\n"
                  "  print_int (eq bool $f (func @dbl))\n"
                  "  print_newline\n"
                  "  print_int (ne bool (func @dbl) (zero fn(i32) i32))\n"
                  "  print_newline\n"
                  "  print_int (conv bool (func @inc))\n"
                  "  print_newline\n"
                  "  call %t4 = *((load (ptradd (elems (addr @table)) (usize 1))))((i32 41))\n"
                  "  print_int %t4\n"
                  "  print_newline\n"
                  "  call %t5 = *((load (fieldaddr (addr @gn) .cb +32)))((i32 1))\n"
                  "  print_int %t5\n"
                  "  print_newline\n"
                  "  set $pm = (zero *Mood)\n"
                  "  return\n");
    }
done:
    compiler_free(&h->c);
    free(h);
}

/* emit_c_type of user and fn types. */
static void test_m5_ctypes(TestState *ts) {
    Compiler c;
    Options o;
    Map user;
    Type *pt, *mood;
    options_init(&o);
    compiler_init(&c, &o);
    map_init(&user, &c.arena);
    pt = type_record_new(&c, TY_STRUCT, compiler_intern(&c, "Point", 5), false, NULL, span_none());
    mood = type_enum_new(&c, compiler_intern(&c, "my_Mood", 7), type_scalar(types_get(&c), TY_U8), span_none());
    map_put(&user, compiler_intern(&c, "Point", 5), pt);
    map_put(&user, compiler_intern(&c, "my_Mood", 7), mood);
    {
        static const struct { const char *spelling, *want; } rows[] = {
            {"Point", "t___5Point"},
            {"*Point", "t___5Point *"},
            {"*const Point", "t___5Point const *"},
            {"my_Mood", "t___8my__Mood"},
            {"**my_Mood", "t___8my__Mood * *"},
        };
        size_t i;
        for (i = 0; i < sizeof rows / sizeof rows[0]; i++) {
            const Type *t = type_from_spelling_in(&c, rows[i].spelling, &user);
            CHECK(ts, t != NULL);
            if (t) CHECK_STR(ts, emit_c_type(&c, t), rows[i].want);
        }
    }
    {
        const Type *f = type_from_spelling_in(&c, "fn(Point, *u8) i32", &user);
        const Type *pf = f ? type_ptr(&c, f) : NULL;
        CHECK(ts, f && pf);
        if (f && pf) {
            CHECK(ts, strncmp(emit_c_type(&c, f), "t_F_", 4) == 0 && strlen(emit_c_type(&c, f)) == 20);
            CHECK_STR(ts, emit_c_type(&c, pf), arena_printf(&c.arena, "%s *", emit_c_type(&c, f)));
        }
    }
    compiler_free(&c);
}

/* ---- M5 through the front end ---------------------------------------------------- */

static const M4Run M5_RUNS[] = {
    {"records",
     "I'M A CYBERNETIC ORGANISM Point\n"
     "HEY CHRISTMAS TREE x: i32\n"
     "HEY CHRISTMAS TREE y: i32\n"
     "LIVING TISSUE OVER A METAL ENDOSKELETON\n"
     "I'M A CYBERNETIC ORGANISM Rect\n"
     "HEY CHRISTMAS TREE lo: Point\n"
     "HEY CHRISTMAS TREE hi: Point\n"
     "HEY CHRISTMAS TREE tag: str\n"
     "LIVING TISSUE OVER A METAL ENDOSKELETON\n"
     "I'M CYBERNETIC ORGANISM Link\n"
     "HEY CHRISTMAS TREE v: i32\n"
     "HEY CHRISTMAS TREE next: *Link\n"
     "LIVING TISSUE OVER A METAL ENDOSKELETON\n"
     "LISTEN TO ME VERY CAREFULLY area(r: Rect) GIVE THESE PEOPLE AIR i32\n"
     "I'LL BE BACK (r.hi.x - r.lo.x) * (r.hi.y - r.lo.y)\n"
     "HASTA LA VISTA, BABY\n"
     "LISTEN TO ME VERY CAREFULLY grow(r: Rect, d: i32) GIVE THESE PEOPLE AIR Rect\n"
     "HEY CHRISTMAS TREE q: Rect YOU SET US UP r\n"
     "GET TO THE CHOPPER q.hi.x GET UP d\n"
     "GET TO THE CHOPPER q.hi.y GET UP d\n"
     "I'LL BE BACK q\n"
     "HASTA LA VISTA, BABY\n"
     "IT'S SHOWTIME\n"
     "HEY CHRISTMAS TREE a: Rect YOU SET US UP Rect{Point{1, 2}, {x: 4, y: 6}, \"a\"}\n"
     "HEY CHRISTMAS TREE b: Rect YOU SET US UP a\n"
     "GET TO THE CHOPPER b.lo.x HERE IS MY INVITATION 0\n"
     "GET TO THE CHOPPER b.tag HERE IS MY INVITATION \"b\"\n"
     "TALK TO THE HAND area(a), \" \", area(b), \" \", area(grow(a, 2)), \" \", a.hi.x, \" \", grow(b, 1).hi.y, \" \", a.tag, b.tag\n"
     "HEY CHRISTMAS TREE ps: [3]Point\n"
     "TWO WEEKS i FROM 0 UNTIL 3\n"
     "GET TO THE CHOPPER ps[i].x HERE IS MY INVITATION i\n"
     "GET TO THE CHOPPER ps[i].y HERE IS MY INVITATION i * i\n"
     "CHILL\n"
     "HEY CHRISTMAS TREE pp: *Point YOU SET US UP &ps[2]\n"
     "IT'S TURBO TIME pp.x\n"
     "TALK TO THE HAND ps[1].y, \" \", ps[2].x, \" \", pp.y, \" \", (pp - 1).x\n"
     "HEY CHRISTMAS TREE head: *Link\n"
     "TWO WEEKS i FROM 1 UNTIL 5\n"
     "HEY CHRISTMAS TREE n: *Link YOU SET US UP REMEMBER IT FOR YOU WHOLESALE(Link)\n"
     "GET TO THE CHOPPER n.v HERE IS MY INVITATION i\n"
     "GET TO THE CHOPPER n.next HERE IS MY INVITATION head\n"
     "GET TO THE CHOPPER head HERE IS MY INVITATION n\n"
     "CHILL\n"
     "HEY CHRISTMAS TREE sum: i32\n"
     "HEY CHRISTMAS TREE c: *Link YOU SET US UP head\n"
     "STICK AROUND c != @PLAIN ZERO\n"
     "WHISPER TO THE HAND c.v, \" \"\n"
     "GET TO THE CHOPPER sum HERE IS MY INVITATION sum + c.v\n"
     "GET TO THE CHOPPER c HERE IS MY INVITATION c.next\n"
     "CHILL\n"
     "TALK TO THE HAND sum\n"
     "YOU'VE JUST BEEN ERASED head.next.next\n"
     "TALK TO THE HAND head.next.next == @PLAIN ZERO\n"
     "STICK AROUND head != @PLAIN ZERO\n"
     "HEY CHRISTMAS TREE nx: *Link YOU SET US UP head.next\n"
     "YOU'VE JUST BEEN ERASED head\n"
     "GET TO THE CHOPPER head HERE IS MY INVITATION nx\n"
     "CHILL\n"
     "TALK TO THE HAND PUMPING IRON(Rect), \" \", @align_of(Rect), \" \", @offset_of(Rect, hi.y), \" \", "
     "@offset_of(Rect, tag), \" \", PUMPING IRON(Link)\n"
     "YOU HAVE BEEN TERMINATED\n",
     NULL,
     "12 16 30 4 7 ab\n"
     "1 3 4 1\n"
     "4 3 2 1 10\n"
     "1\n"
     "32 8 12 16 16\n",
     0, 0, NULL, M4_BOTH},
    {"packed_unions",
     "I'M A CYBERNETIC ORGANISM Point\n"
     "HEY CHRISTMAS TREE x: i32\n"
     "HEY CHRISTMAS TREE y: i32\n"
     "LIVING TISSUE OVER A METAL ENDOSKELETON\n"
     "@packed\n"
     "I'M A CYBERNETIC ORGANISM Hdr\n"
     "HEY CHRISTMAS TREE kind: u8\n"
     "HEY CHRISTMAS TREE len: u32\n"
     "HEY CHRISTMAS TREE data: [3]u16\n"
     "HEY CHRISTMAS TREE at: Point\n"
     "LIVING TISSUE OVER A METAL ENDOSKELETON\n"
     "WE'RE TWINS Word\n"
     "HEY CHRISTMAS TREE u: u32\n"
     "HEY CHRISTMAS TREE f: f32\n"
     "I'M A CYBERNETIC ORGANISM\n"
     "HEY CHRISTMAS TREE lo: u16\n"
     "HEY CHRISTMAS TREE hi: u16\n"
     "LIVING TISSUE OVER A METAL ENDOSKELETON\n"
     "SEPARATED AT BIRTH\n"
     "@align(16)\n"
     "I'M A CYBERNETIC ORGANISM Vec\n"
     "HEY CHRISTMAS TREE x: f32\n"
     "LIVING TISSUE OVER A METAL ENDOSKELETON\n"
     "HEY CHRISTMAS TREE calls: i32\n"
     "LISTEN TO ME VERY CAREFULLY five() GIVE THESE PEOPLE AIR u32\n"
     "IT'S TURBO TIME calls\n"
     "I'LL BE BACK 5\n"
     "HASTA LA VISTA, BABY\n"
     "IT'S SHOWTIME\n"
     "HEY CHRISTMAS TREE h: Hdr\n"
     "GET TO THE CHOPPER h.len HERE IS MY INVITATION 70000\n"
     "GET TO THE CHOPPER h.data[2] HERE IS MY INVITATION 7\n"
     "GET TO THE CHOPPER h.at.y HERE IS MY INVITATION 9\n"
     "GET TO THE CHOPPER h.len GET UP five()\n"
     "IT'S TURBO TIME h.data[2]\n"
     "GET TO THE CHOPPER h.at.x HERE IS MY INVITATION h.at.y * 2\n"
     "HEY CHRISTMAS TREE hp: *Hdr YOU SET US UP &h\n"
     "GET TO THE CHOPPER hp.len GET UP 1\n"
     "GET TO THE CHOPPER hp.data[I'M A COP YOU IDIOT(usize, five()) - 5] HERE IS MY INVITATION I'M A COP YOU IDIOT(u16, five())\n"
     "TALK TO THE HAND PUMPING IRON(Hdr), \" \", @align_of(Hdr), \" \", @offset_of(Hdr, at.y), \" \", h.len, \" \", "
     "h.data[2], \" \", h.at.x, \" \", hp.at.y, \" \", hp.data[0], \" \", calls\n"
     "HEY CHRISTMAS TREE copy: Hdr YOU SET US UP *hp\n"
     "GET TO THE CHOPPER h HERE IS MY INVITATION Hdr{1, 2, {3, 4, 5}, Point{6, 7}}\n"
     "TALK TO THE HAND copy.len, \" \", h.len, \" \", h.data[1], \" \", h.at.y\n"
     "HEY CHRISTMAS TREE w: Word YOU SET US UP Word{u: 327683}\n"
     "TALK TO THE HAND w.lo, \" \", w.hi, \" \", PUMPING IRON(Word)\n"
     "GET TO THE CHOPPER w.hi HERE IS MY INVITATION 1\n"
     "TALK TO THE HAND w.u\n"
     "HEY CHRISTMAS TREE w2: Word YOU SET US UP {lo: 2}\n"
     "TALK TO THE HAND w2.u, \" \", Word{}.u\n"
     "@align(64)\n"
     "HEY CHRISTMAS TREE big: i32 YOU SET US UP 5\n"
     "TALK TO THE HAND I'M A COP YOU IDIOT(usize, &big) % 64, \" \", @align_of(Vec), \" \", PUMPING IRON(Vec)\n"
     "YOU HAVE BEEN TERMINATED\n",
     NULL,
     "19 1 15 70006 8 18 9 5 3\n"
     "70006 2 4 7\n"
     "3 5 4\n"
     "65539\n"
     "2 0\n"
     "0 16 16\n",
     0, 0, NULL, M4_BOTH},
    {"enums",
     "CRUSH YOUR ENEMIES Mood: u8\n"
     "CALM\n"
     "CHILL\n"
     "ANGRY YOU SET US UP 10\n"
     "BULLSHIT\n"
     "HEAR THE LAMENTATION OF THEIR WOMEN\n"
     "CRUSH YOUR ENEMIES Big: i64\n"
     "LO YOU SET US UP -5\n"
     "HI\n"
     "HEAR THE LAMENTATION OF THEIR WOMEN\n"
     "LISTEN TO ME VERY CAREFULLY name(m: Mood) GIVE THESE PEOPLE AIR str\n"
     "WHO IS YOUR DADDY AND WHAT DOES HE DO m\n"
     "MY DADDY IS Mood.CALM\n"
     "I'LL BE BACK \"calm\"\n"
     "MY DADDY IS Mood.CHILL, Mood.BULLSHIT\n"
     "I'LL BE BACK \"meh\"\n"
     "YOU LACK DISCIPLINE\n"
     "I'LL BE BACK \"angry\"\n"
     "STOP WHINING\n"
     "HASTA LA VISTA, BABY\n"
     "IT'S SHOWTIME\n"
     "HEY CHRISTMAS TREE m: Mood YOU SET US UP Mood.ANGRY\n"
     "TALK TO THE HAND m, \" \", Mood.BULLSHIT, \" \", name(m), \" \", name(Mood.CHILL), \" \", PUMPING IRON(Mood), "
     "\" \", Big.LO, \" \", Big.HI\n"
     "TALK TO THE HAND m == Mood.ANGRY, \" \", Mood.CALM < Mood.CHILL, \" \", I'M A COP YOU IDIOT(u8, m) + 1, \" \", "
     "name(I'M A COP YOU IDIOT(Mood, 0))\n"
     "HEY CHRISTMAS TREE z: Mood YOU SET US UP @PLAIN ZERO\n"
     "HEY CHRISTMAS TREE ms: [2]Mood YOU SET US UP {Mood.CHILL, m}\n"
     "TALK TO THE HAND z, \" \", ms[1], \" \", name(ms[0])\n"
     "YOU HAVE BEEN TERMINATED\n",
     NULL,
     "10 11 angry meh 1 -5 -4\n"
     "1 1 11 calm\n"
     "0 10 meh\n",
     0, 0, NULL, M4_BOTH},
    {"fn_values",
     "I'M A CYBERNETIC ORGANISM Op\n"
     "HEY CHRISTMAS TREE name: str\n"
     "HEY CHRISTMAS TREE f: fn(i32, i32) i32\n"
     "LIVING TISSUE OVER A METAL ENDOSKELETON\n"
     "IF I'M NOT ME THEN WHO THE HELL AM I Bin: fn(i32, i32) i32\n"
     "HEY CHRISTMAS TREE ops: [3]Op YOU SET US UP {{\"add\", add}, {\"sub\", sub}, Op{name: \"mul\", f: mul}}\n"
     "HEY CHRISTMAS TREE dflt: Bin YOU SET US UP add\n"
     "LISTEN TO ME VERY CAREFULLY add(a: i32, b: i32) GIVE THESE PEOPLE AIR i32\n"
     "I'LL BE BACK a + b\n"
     "HASTA LA VISTA, BABY\n"
     "LISTEN TO ME VERY CAREFULLY sub(a: i32, b: i32) GIVE THESE PEOPLE AIR i32\n"
     "I'LL BE BACK a - b\n"
     "HASTA LA VISTA, BABY\n"
     "LISTEN TO ME VERY CAREFULLY mul(a: i32, b: i32) GIVE THESE PEOPLE AIR i32\n"
     "I'LL BE BACK a * b\n"
     "HASTA LA VISTA, BABY\n"
     "LISTEN TO ME VERY CAREFULLY twice(f: Bin, x: i32) GIVE THESE PEOPLE AIR i32\n"
     "I'LL BE BACK f(f(x, x), x)\n"
     "HASTA LA VISTA, BABY\n"
     "LISTEN TO ME VERY CAREFULLY choose(i: i32) GIVE THESE PEOPLE AIR Bin\n"
     "BECAUSE I'M GOING TO SAY PLEASE i < 0\n"
     "I'LL BE BACK @PLAIN ZERO\n"
     "YOU HAVE NO RESPECT FOR LOGIC\n"
     "I'LL BE BACK ops[i].f\n"
     "HASTA LA VISTA, BABY\n"
     "IT'S SHOWTIME\n"
     "TWO WEEKS i FROM 0 UNTIL 3\n"
     "TALK TO THE HAND ops[i].name, \" \", ops[i].f(7, 3), \" \", choose(i)(2, 5), \" \", twice(ops[i].f, 3)\n"
     "CHILL\n"
     "HEY CHRISTMAS TREE g: Bin YOU SET US UP dflt\n"
     "HEY CHRISTMAS TREE v: *void YOU SET US UP I'M A COP YOU IDIOT(*void, g)\n"
     "HEY CHRISTMAS TREE h: Bin YOU SET US UP I'M A COP YOU IDIOT(Bin, v)\n"
     "TALK TO THE HAND h(1, 2), \" \", h == add, \" \", h != sub, \" \", choose(-1) == @PLAIN ZERO\n"
     "BECAUSE I'M GOING TO SAY PLEASE g\n"
     "TALK TO THE HAND \"g set\"\n"
     "YOU HAVE NO RESPECT FOR LOGIC\n"
     "DO IT NOW ops[1].f(1, 1)\n"
     "HEY CHRISTMAS TREE r: i32\n"
     "GET YOUR ASS TO MARS r\n"
     "DO IT NOW g(20, 22)\n"
     "GET TO THE CHOPPER ops[0].f HERE IS MY INVITATION sub\n"
     "TALK TO THE HAND r, \" \", ops[0].f(r, 2), \" \", I'M A COP YOU IDIOT(fn(i32, i32) i32, mul)(3, 4)\n"
     "YOU HAVE BEEN TERMINATED\n",
     NULL,
     "add 10 7 9\n"
     "sub 4 -3 -3\n"
     "mul 21 10 27\n"
     "3 1 1 1\n"
     "g set\n"
     "42 40 12\n",
     0, 0, NULL, M4_BOTH},
    {"panic_null_fn",
     "IT'S SHOWTIME\n"
     "HEY CHRISTMAS TREE f: fn(i32) i32\n"
     "TALK TO THE HAND \"x\"\n"
     "TALK TO THE HAND f(1)\n"
     "YOU HAVE BEEN TERMINATED\n",
     NULL,
     "x\n",
     2, 1, "WHAT THE FUCK DID I DO WRONG: null function call (prog.arnoldc:4:19)\n", M4_CHECKED},
    {"panic_null_field",
     "I'M A CYBERNETIC ORGANISM P\n"
     "HEY CHRISTMAS TREE x: i32\n"
     "LIVING TISSUE OVER A METAL ENDOSKELETON\n"
     "LISTEN TO ME VERY CAREFULLY f() GIVE THESE PEOPLE AIR i32\n"
     "TALK TO THE HAND \"rhs\"\n"
     "I'LL BE BACK 1\n"
     "HASTA LA VISTA, BABY\n"
     "IT'S SHOWTIME\n"
     "HEY CHRISTMAS TREE p: *P\n"
     "TALK TO THE HAND \"x\"\n"
     "GET TO THE CHOPPER p.x HERE IS MY INVITATION f()\n"
     "YOU HAVE BEEN TERMINATED\n",
     NULL,
     "x\n",
     2, 1, "WHAT THE FUCK DID I DO WRONG: null dereference (prog.arnoldc:11:21)\n", M4_CHECKED},
};

/* GET TO THE CHOPPER s[f(1)].a[f(2)] HERE IS MY INVITATION f(3): the index
 * calls and checks, the field address, then f(3); p.x GET UP f(1): the
 * address (null check of p), the load, f(1), the store; an indirect call
 * whose callee is a call: pick(3) (which logs 3) before f(4); a record
 * literal's elements in SOURCE order (a: f(1), f(2) before x: f(3)). */
static const char M5_ORDER_SRC[] =
    "HEY CHRISTMAS TREE log: i32\n"
    "LISTEN TO ME VERY CAREFULLY f(v: i32) GIVE THESE PEOPLE AIR i32\n"
    "GET TO THE CHOPPER log HERE IS MY INVITATION log YOU'RE FIRED 10 GET UP v\n"
    "I'LL BE BACK v\n"
    "HASTA LA VISTA, BABY\n"
    "I'M A CYBERNETIC ORGANISM P\n"
    "HEY CHRISTMAS TREE x: i32\n"
    "HEY CHRISTMAS TREE a: [4]i32\n"
    "LIVING TISSUE OVER A METAL ENDOSKELETON\n"
    "LISTEN TO ME VERY CAREFULLY id(v: i32) GIVE THESE PEOPLE AIR i32\n"
    "I'LL BE BACK v\n"
    "HASTA LA VISTA, BABY\n"
    "LISTEN TO ME VERY CAREFULLY pick(v: i32) GIVE THESE PEOPLE AIR fn(i32) i32\n"
    "DO IT NOW f(v)\n"
    "I'LL BE BACK id\n"
    "HASTA LA VISTA, BABY\n"
    "IT'S SHOWTIME\n"
    "HEY CHRISTMAS TREE s: [2]P\n"
    "HEY CHRISTMAS TREE p: *P YOU SET US UP &s[1]\n"
    "GET TO THE CHOPPER s[f(1)].a[f(2)] HERE IS MY INVITATION f(3)\n"
    "GET TO THE CHOPPER p.x GET UP f(1)\n"
    "GET TO THE CHOPPER p.a[f(2)] HERE IS MY INVITATION pick(3)(f(4))\n"
    "HEY CHRISTMAS TREE q: P YOU SET US UP P{a: {f(1), f(2)}, x: f(3)}\n"
    "TALK TO THE HAND log, \" \", s[1].a[2], \" \", p.x, \" \", q.x, \" \", q.a[1]\n"
    "YOU HAVE BEEN TERMINATED\n";

static const M4Run M5_ORDER_RUN = {"m5_order", M5_ORDER_SRC, NULL, "1231234123 4 1 3 2\n", 0, 0, NULL, M4_BOTH};

/* (m5_dump prints the LIR when a golden is empty, to fill one in) */
static const char M5_ORDER_CHECKED_LIR[] =
    "global i32 @log                         ; 1:1\n"
    "\n"
    "func f(i32 $v) i32                      ; 2:1\n"
    "  set @log = (add i32 (mul i32 @log (i32 10)) $v) ; 3:1\n"
    "  return $v                             ; 4:1\n"
    "  return (i32 0)                        ; 5:1\n"
    "\n"
    "func id(i32 $v) i32                     ; 10:1\n"
    "  return $v                             ; 11:1\n"
    "  return (i32 0)                        ; 12:1\n"
    "\n"
    "func pick(i32 $v) fn(i32) i32           ; 13:1\n"
    "  call f($v)                            ; 14:1\n"
    "  return (func @id)                     ; 15:1\n"
    "  return (zero fn(i32) i32)             ; 16:1\n"
    "\n"
    "func main() void                        ; 17:1\n"
    "  local [2]P $s                         ; 18:20\n"
    "  local *P $p                           ; 19:20\n"
    "  local P $q                            ; 23:20\n"
    "  temp %t1 i32\n"
    "  temp %t2 *[4]i32\n"
    "  temp %t3 i32\n"
    "  temp %t4 *i32\n"
    "  temp %t5 i32\n"
    "  temp %t6 *i32\n"
    "  temp %t7 i32\n"
    "  temp %t8 i32\n"
    "  temp %t9 *[4]i32\n"
    "  temp %t10 i32\n"
    "  temp %t11 *i32\n"
    "  temp %t12 fn(i32) i32\n"
    "  temp %t13 i32\n"
    "  temp %t14 i32\n"
    "  temp %t15 i32\n"
    "  temp %t16 i32\n"
    "  temp %t17 [4]i32\n"
    "  temp %t18 i32\n"
    "  temp %t19 i32\n"
    "  temp %t20 i32\n"
    "  set $s = (zero [2]P)                  ; 18:1\n"
    "  set $p = (ptradd (elems (addr $s)) (i64 1)) ; 19:1\n"
    "  call %t1 = f((i32 1))                 ; 20:1\n"
    "  check index %t1 (usize 2)             ; 20:21\n"
    "  set %t2 = (fieldaddr (ptradd (elems (addr $s)) %t1) .a +4) ; 20:1\n"
    "  call %t3 = f((i32 2))                 ; 20:1\n"
    "  check index %t3 (usize 4)             ; 20:29\n"
    "  set %t4 = (ptradd (elems %t2) %t3)    ; 20:1\n"
    "  call %t5 = f((i32 3))                 ; 20:1\n"
    "  store %t4 = %t5                       ; 20:1\n"
    "  check null $p                         ; 21:21\n"
    "  set %t6 = (fieldaddr $p .x +0)        ; 21:1\n"
    "  set %t7 = (load %t6)                  ; 21:1\n"
    "  call %t8 = f((i32 1))                 ; 21:1\n"
    "  store %t6 = (add i32 %t7 %t8)         ; 21:1\n"
    "  check null $p                         ; 22:21\n"
    "  set %t9 = (fieldaddr $p .a +4)        ; 22:1\n"
    "  call %t10 = f((i32 2))                ; 22:1\n"
    "  check index %t10 (usize 4)            ; 22:23\n"
    "  set %t11 = (ptradd (elems %t9) %t10)  ; 22:1\n"
    "  call %t12 = pick((i32 3))             ; 22:1\n"
    "  call %t13 = f((i32 4))                ; 22:1\n"
    "  check fn %t12                         ; 22:59\n"
    "  call %t14 = *(%t12)(%t13)             ; 22:1\n"
    "  store %t11 = %t14                     ; 22:1\n"
    "  call %t15 = f((i32 1))                ; 23:1\n"
    "  call %t16 = f((i32 2))                ; 23:1\n"
    "  set %t17 = (array [4]i32 %t15 %t16)   ; 23:1\n"
    "  call %t18 = f((i32 3))                ; 23:1\n"
    "  set $q = (record P .x=%t18 .a=%t17)   ; 23:1\n"
    "  set %t19 = @log                       ; 24:1\n"
    "  set %t20 = (load (ptradd (elems (fieldaddr (ptradd (elems (addr $s)) (i64 1)) .a +4)) (i64 2))) ; 24:1\n"
    "  check null $p                         ; 24:45\n"
    "  print_int %t19                        ; 24:1\n"
    "  print_str \" \"                         ; 24:1\n"
    "  print_int %t20                        ; 24:1\n"
    "  print_str \" \"                         ; 24:1\n"
    "  print_int (load (fieldaddr $p .x +0)) ; 24:1\n"
    "  print_str \" \"                         ; 24:1\n"
    "  print_int (load (fieldaddr (addr $q) .x +0)) ; 24:1\n"
    "  print_str \" \"                         ; 24:1\n"
    "  print_int (load (ptradd (elems (fieldaddr (addr $q) .a +4)) (i64 1))) ; 24:1\n"
    "  print_newline                         ; 24:1\n"
    "  return                                ; 25:1\n";

static const char M5_ORDER_UNCHECKED_LIR[] =
    "global i32 @log                         ; 1:1\n"
    "\n"
    "func f(i32 $v) i32                      ; 2:1\n"
    "  set @log = (add i32 (mul i32 @log (i32 10)) $v) ; 3:1\n"
    "  return $v                             ; 4:1\n"
    "  return (i32 0)                        ; 5:1\n"
    "\n"
    "func id(i32 $v) i32                     ; 10:1\n"
    "  return $v                             ; 11:1\n"
    "  return (i32 0)                        ; 12:1\n"
    "\n"
    "func pick(i32 $v) fn(i32) i32           ; 13:1\n"
    "  call f($v)                            ; 14:1\n"
    "  return (func @id)                     ; 15:1\n"
    "  return (zero fn(i32) i32)             ; 16:1\n"
    "\n"
    "func main() void                        ; 17:1\n"
    "  local [2]P $s                         ; 18:20\n"
    "  local *P $p                           ; 19:20\n"
    "  local P $q                            ; 23:20\n"
    "  temp %t1 i32\n"
    "  temp %t2 *[4]i32\n"
    "  temp %t3 i32\n"
    "  temp %t4 *i32\n"
    "  temp %t5 i32\n"
    "  temp %t6 *i32\n"
    "  temp %t7 i32\n"
    "  temp %t8 i32\n"
    "  temp %t9 *[4]i32\n"
    "  temp %t10 i32\n"
    "  temp %t11 *i32\n"
    "  temp %t12 fn(i32) i32\n"
    "  temp %t13 i32\n"
    "  temp %t14 i32\n"
    "  temp %t15 i32\n"
    "  temp %t16 i32\n"
    "  temp %t17 [4]i32\n"
    "  temp %t18 i32\n"
    "  temp %t19 i32\n"
    "  temp %t20 i32\n"
    "  set $s = (zero [2]P)                  ; 18:1\n"
    "  set $p = (ptradd (elems (addr $s)) (i64 1)) ; 19:1\n"
    "  call %t1 = f((i32 1))                 ; 20:1\n"
    "  set %t2 = (fieldaddr (ptradd (elems (addr $s)) %t1) .a +4) ; 20:1\n"
    "  call %t3 = f((i32 2))                 ; 20:1\n"
    "  set %t4 = (ptradd (elems %t2) %t3)    ; 20:1\n"
    "  call %t5 = f((i32 3))                 ; 20:1\n"
    "  store %t4 = %t5                       ; 20:1\n"
    "  set %t6 = (fieldaddr $p .x +0)        ; 21:1\n"
    "  set %t7 = (load %t6)                  ; 21:1\n"
    "  call %t8 = f((i32 1))                 ; 21:1\n"
    "  store %t6 = (add i32 %t7 %t8)         ; 21:1\n"
    "  set %t9 = (fieldaddr $p .a +4)        ; 22:1\n"
    "  call %t10 = f((i32 2))                ; 22:1\n"
    "  set %t11 = (ptradd (elems %t9) %t10)  ; 22:1\n"
    "  call %t12 = pick((i32 3))             ; 22:1\n"
    "  call %t13 = f((i32 4))                ; 22:1\n"
    "  call %t14 = *(%t12)(%t13)             ; 22:1\n"
    "  store %t11 = %t14                     ; 22:1\n"
    "  call %t15 = f((i32 1))                ; 23:1\n"
    "  call %t16 = f((i32 2))                ; 23:1\n"
    "  set %t17 = (array [4]i32 %t15 %t16)   ; 23:1\n"
    "  call %t18 = f((i32 3))                ; 23:1\n"
    "  set $q = (record P .x=%t18 .a=%t17)   ; 23:1\n"
    "  set %t19 = @log                       ; 24:1\n"
    "  set %t20 = (load (ptradd (elems (fieldaddr (ptradd (elems (addr $s)) (i64 1)) .a +4)) (i64 2))) ; 24:1\n"
    "  print_int %t19                        ; 24:1\n"
    "  print_str \" \"                         ; 24:1\n"
    "  print_int %t20                        ; 24:1\n"
    "  print_str \" \"                         ; 24:1\n"
    "  print_int (load (fieldaddr $p .x +0)) ; 24:1\n"
    "  print_str \" \"                         ; 24:1\n"
    "  print_int (load (fieldaddr (addr $q) .x +0)) ; 24:1\n"
    "  print_str \" \"                         ; 24:1\n"
    "  print_int (load (ptradd (elems (fieldaddr (addr $q) .a +4)) (i64 1))) ; 24:1\n"
    "  print_newline                         ; 24:1\n"
    "  return                                ; 25:1\n";

static void m5_dump(TestState *ts, const char *name, const char *src, CheckMode mode, const char *want) {
    Compiler *c = calloc(1, sizeof *c);
    LProgram *p = m4_lower(ts, c, name, src, mode);
    if (p) {
        const char *got = lir_text(c, p);
        if (!*want) fprintf(stderr, "m5 %s (mode %d): LIR golden missing:\n%s---\n", name, (int)mode, got);
        CHECK_STR(ts, got, want);
    }
    compiler_free(c);
    free(c);
}

/* A chain of N records nested by value, declared innermost LAST (the C
 * bodies must come out innermost first), wrapped in a @packed record:
 * `o.r.r. ... .r.v` is an N + 1 step member chain written as one C path,
 * assigned (with a right-hand side that calls) and read. */
static void test_m5_deep(TestState *ts, Env *env) {
    enum { N = 120 };
    StrBuf sb;
    M4Run r;
    unsigned i;
    strbuf_init(&sb, &env->a);
    strbuf_puts(&sb, "@packed\nI'M A CYBERNETIC ORGANISM Top\nHEY CHRISTMAS TREE pad: u8\nHEY CHRISTMAS TREE r: R0\n"
                     "LIVING TISSUE OVER A METAL ENDOSKELETON\n");
    for (i = 0; i < N; i++) {
        strbuf_printf(&sb, "I'M A CYBERNETIC ORGANISM R%u\n", i);
        if (i + 1 < N) strbuf_printf(&sb, "HEY CHRISTMAS TREE r: R%u\n", i + 1);
        strbuf_puts(&sb, "HEY CHRISTMAS TREE v: i32\nLIVING TISSUE OVER A METAL ENDOSKELETON\n");
    }
    strbuf_puts(&sb, "LISTEN TO ME VERY CAREFULLY seven() GIVE THESE PEOPLE AIR i32\nI'LL BE BACK 7\nHASTA LA VISTA, BABY\n"
                     "IT'S SHOWTIME\nHEY CHRISTMAS TREE t: Top\nGET TO THE CHOPPER t");
    for (i = 0; i < N; i++) strbuf_puts(&sb, ".r");
    strbuf_puts(&sb, ".v HERE IS MY INVITATION seven()\nGET TO THE CHOPPER t");
    for (i = 0; i < N; i++) strbuf_puts(&sb, ".r");
    strbuf_puts(&sb, ".v GET UP seven()\nHEY CHRISTMAS TREE p: *Top YOU SET US UP &t\nTALK TO THE HAND p");
    for (i = 0; i < N; i++) strbuf_puts(&sb, ".r");
    strbuf_printf(&sb, ".v, \" \", PUMPING IRON(Top), \" \", @offset_of(Top, r");
    for (i = 1; i < N; i++) strbuf_puts(&sb, ".r");
    strbuf_puts(&sb, ".v)\nYOU HAVE BEEN TERMINATED\n");
    memset(&r, 0, sizeof r);
    r.name = "m5_deep";
    r.text = strbuf_cstr(&sb);
    r.want_out = arena_printf(&env->a, "14 %u 1\n", 1u + 4u * N);
    r.want_len = strlen(r.want_out);
    r.modes = M4_BOTH;
    m4_run(ts, env, &r);
}

/* m4_run with want_len 0 meaning strlen(want_out). */
static void m5_run(TestState *ts, Env *env, const M4Run *r) {
    M4Run x = *r;
    if (!x.want_len && x.want_out) x.want_len = strlen(x.want_out);
    m4_run(ts, env, &x);
}

static void test_m5_pipeline(TestState *ts, Env *env) {
    size_t i;
    m5_dump(ts, "m5_order", M5_ORDER_SRC, CHECKS_ON, M5_ORDER_CHECKED_LIR);
    m5_dump(ts, "m5_order", M5_ORDER_SRC, CHECKS_OFF, M5_ORDER_UNCHECKED_LIR);
    m5_run(ts, env, &M5_ORDER_RUN);
    for (i = 0; i < sizeof M5_RUNS / sizeof M5_RUNS[0]; i++) m5_run(ts, env, &M5_RUNS[i]);
    test_m5_deep(ts, env);
}

/* ==== test drivers ==================================================================== */

static LProgram *lower_built(TestState *ts, B *b, const Program *pg) {
    LProgram *p;
    pg->build(b);
    p = lower_program(&b->c, b->m);
    if (vec_len(b->c.diag.diags)) fprintf(stderr, "%s: lowering diagnostics:\n%s\n", pg->name, all_diags(&b->c));
    CHECK(ts, vec_len(b->c.diag.diags) == 0);
    return p;
}

typedef void (*WantFn)(Want *wt);

static void check_dump(TestState *ts, const Program *pg, WantFn want) {
    B b;
    Want wt;
    LProgram *p;
    b_init(&b, "prog.arnoldc", pg->text);
    p = lower_built(ts, &b, pg);
    w_init(&wt, &b.c.arena);
    want(&wt);
    CHECK_STR(ts, lir_text(&b.c, p), strbuf_cstr(&wt.sb));
    compiler_free(&b.c);
}

static void test_dumps(TestState *ts) {
    check_dump(ts, &CHAIN, chain_want);
    check_dump(ts, &LOGIC, logic_want);
    check_dump(ts, &FLOW, flow_want);
    check_dump(ts, &METHODS, methods_want);
    check_dump(ts, &SCOPES, scopes_want);
    check_dump(ts, &READ1, read_want);
    check_dump(ts, &EXPR, expr_want);
    check_dump(ts, &CONV, conv_want);
    check_dump(ts, &CTL, ctl_want);
}

/* Structural checks of the generated C that do not need a C compiler. */
static void test_c_shape(TestState *ts, Env *env) {
    B b;
    LProgram *p;
    const char *c;
    (void)env;
    b_init(&b, "prog.arnoldc", METHODS_SRC);
    p = lower_built(ts, &b, &METHODS);
    {
        StrBuf out;
        strbuf_init(&out, &b.c.arena);
        CHECK(ts, emit_c_program(&b.c, p, &out));
        c = strbuf_cstr(&out);
    }
    CHECK(ts, strstr(c, "static AR_UNUSED void a___5shout(int32_t v_v);\n") != NULL);
    CHECK(ts, strstr(c, "static AR_UNUSED int32_t a___4fact(int32_t v_n);\n") != NULL);
    CHECK(ts, strstr(c, "static AR_UNUSED int32_t a___3one(void);\n") != NULL);
    CHECK(ts, strstr(c, "static AR_UNUSED int32_t a___3sub(int32_t v_a, int32_t v_b);\n") != NULL);
    CHECK(ts, strstr(c, "#line 10 \"prog.arnoldc\"\n    a_t1 = a___4fact(((int32_t)10LL));\n") != NULL);
    CHECK(ts, strstr(c, "#line 16 \"prog.arnoldc\"\n    a___5shout(v_r);\n") != NULL);
    /* M8 review: the closing brace on the last statement's line */
    CHECK(ts, strstr(c, "#line 48 \"prog.arnoldc\"\n    return ((int32_t)1LL);\n#line 48 \"prog.arnoldc\"\n}\n") != NULL);
    CHECK(ts, strstr(c, "#line 29 \"prog.arnoldc\"\n    a_t2 = ((int32_t)ar_b2u(ar_gt_s((int64_t)a_t1, (int64_t)v_n)));\n") !=
                  NULL);
    compiler_free(&b.c);

    b_init(&b, "prog.arnoldc", SCOPES_SRC);
    p = lower_built(ts, &b, &SCOPES);
    {
        StrBuf out;
        strbuf_init(&out, &b.c.arena);
        CHECK(ts, emit_c_program(&b.c, p, &out));
        c = strbuf_cstr(&out);
    }
    /* M8 review: each prologue line under the function header's #line */
    CHECK(ts, strstr(c, "    int32_t v_x = 0;\n#line ") != NULL && strstr(c, "    int32_t a_l1_x = 0;\n") != NULL);
    CHECK(ts, strstr(c, "    a_l1_x = ((int32_t)2LL);\n") != NULL);
    CHECK(ts, strstr(c, "a_L1:;\n") != NULL);
    compiler_free(&b.c);

    b_init(&b, "prog.arnoldc", LOGIC_SRC);
    p = lower_built(ts, &b, &LOGIC);
    {
        StrBuf out;
        strbuf_init(&out, &b.c.arena);
        CHECK(ts, emit_c_program(&b.c, p, &out));
        c = strbuf_cstr(&out);
    }
    /* integer operands of && / || are tested with != 0 (through ar_nz, and
     * bool -> int through ar_b2u: gcc's tautology checks see calls) */
    CHECK(ts, strstr(c, "a_t3 = ((int32_t)ar_b2u((ar_nz((uint64_t)(a_t2)) && ar_nz((uint64_t)(v_b)))));\n") != NULL);
    CHECK(ts, strstr(c, "a_t4 = ((int32_t)ar_b2u((ar_nz((uint64_t)(a_t3)) || ar_nz((uint64_t)(((int32_t)0LL))))));\n") !=
                  NULL);
    compiler_free(&b.c);

    b_init(&b, "prog.arnoldc", READ_DISCARD_SRC);
    p = lower_built(ts, &b, &READ_DISCARD);
    {
        StrBuf out;
        strbuf_init(&out, &b.c.arena);
        CHECK(ts, emit_c_program(&b.c, p, &out));
        c = strbuf_cstr(&out);
    }
    CHECK(ts, strstr(c, "#line 5 \"prog.arnoldc\"\n    (void)ar_read_int(__FILE__, __LINE__, 1);\n") != NULL);
    CHECK(ts, strstr(c, "#line 8 \"prog.arnoldc\"\n    a_t1 = ar_read_int(__FILE__, __LINE__, 1);\n") != NULL);
    compiler_free(&b.c);

    b_init(&b, "prog.arnoldc", EXPR_SRC);
    p = lower_built(ts, &b, &EXPR);
    {
        StrBuf out;
        strbuf_init(&out, &b.c.arena);
        CHECK(ts, emit_c_program(&b.c, p, &out));
        c = strbuf_cstr(&out);
    }
    /* typed locals and temps; wrapping arithmetic at the operation's width */
    CHECK(ts, strstr(c, "    int8_t v_a = 0;\n") != NULL);
    CHECK(ts, strstr(c, "    uint16_t v_u = 0;\n") != NULL);
    CHECK(ts, strstr(c, "    bool v_ok = 0;\n") != NULL);
    CHECK(ts, strstr(c, "    a_t1 = ((int8_t)ar_add_u((uint64_t)v_a, (uint64_t)v_a));\n") != NULL);
    CHECK(ts, strstr(c, "    a_t3 = ar_shl_u16(v_u, (uint64_t)((int32_t)15LL));\n") != NULL);
    /* the division panic gets the operator's line and column */
    CHECK(ts, strstr(c, "    a_t11 = ar_div_i32(((int32_t)7LL), v_z, __FILE__, 22, 20);\n") != NULL);
    CHECK(ts, strstr(c, "    a_t6 = ar_div_i32(((int32_t)10LL), v_z, __FILE__, 8, 56);\n") != NULL);
    /* conditions without double parentheses (-Wparentheses-equality) */
    CHECK(ts, strstr(c, "    if (ar_eq_s((int64_t)v_z, (int64_t)((int32_t)0LL))) goto a_L9; else goto a_L10;\n") != NULL);
    CHECK(ts, strstr(c, "    if (v_ok) goto a_L3; else goto a_L4;\n") != NULL);
    /* stderr through ar_write_*, stdout through the ar_print_* shorthands */
    CHECK(ts, strstr(c, "    ar_write_str(AR_STREAM_STDERR, \"to stderr \", 10);\n") != NULL);
    CHECK(ts, strstr(c, "    ar_write_i64(AR_STREAM_STDERR, (int64_t)v_z);\n") != NULL);
    CHECK(ts, strstr(c, "    ar_write_newline(AR_STREAM_STDERR);\n") != NULL);
    CHECK(ts, strstr(c, "    ar_print_u64((uint64_t)((uint64_t)18446744071562067968ULL));\n") != NULL);
    compiler_free(&b.c);
}

static void run_program(TestState *ts, Env *env, const Program *pg, Exe *exe, Compiler **keep) {
    B *b = calloc(1, sizeof *b);
    LProgram *p;
    b_init(b, "prog.arnoldc", pg->text);
    p = lower_built(ts, b, pg);
    (void)build(ts, env, &b->c, p, pg->name, exe);
    *keep = &b->c;
}

static void free_program(Compiler *c) {
    compiler_free(c);
    free(c); /* B starts with its Compiler */
}

static void test_run(TestState *ts, Env *env) {
    Exe exe;
    Compiler *c;
    char want_panic[256];

    run_program(ts, env, &CHAIN, &exe, &c);
    /* x = ((((10 + 5) * 10) / -3) % 4) - -7 = ((150 / -3) % 4) + 7 = (-50 % 4) + 7 = -2 + 7 */
    run_expect(ts, env, &exe, "chain", "", "5\n", 0, NULL);
    free_program(c);

    run_program(ts, env, &LOGIC, &exe, &c);
    run_expect(ts, env, &exe, "logic", "", "1\n0\n", 0, NULL);
    free_program(c);

    run_program(ts, env, &FLOW, &exe, &c);
    run_expect(ts, env, &exe, "flow", "", "3\n2\n1\n-1 is true\n", 0, NULL);
    free_program(c);

    run_program(ts, env, &METHODS, &exe, &c);
    run_expect(ts, env, &exe, "methods", "", "3628800\nin one\n1\n1\n-4\n", 0, NULL);
    free_program(c);

    run_program(ts, env, &SCOPES, &exe, &c);
    run_expect(ts, env, &exe, "scopes", "", "1\n3\n2\n1\n", 0, NULL);
    free_program(c);

    run_program(ts, env, &DIVZ, &exe, &c);
    snprintf(want_panic, sizeof want_panic, "WHAT THE FUCK DID I DO WRONG: HE HAD TO SPLIT BY ZERO (prog.arnoldc:8:1)\n");
    run_expect(ts, env, &exe, "divz", "", "before\n", 1, want_panic);
    free_program(c);

    run_program(ts, env, &MODZ, &exe, &c);
    /* modulo by zero has its own text (I LET HIM GO, not HE HAD TO SPLIT) */
    snprintf(want_panic, sizeof want_panic, "WHAT THE FUCK DID I DO WRONG: I LET HIM GO BY ZERO (prog.arnoldc:8:1)\n");
    run_expect(ts, env, &exe, "modz", "", "before\n", 1, want_panic);
    free_program(c);

    run_program(ts, env, &EXPR, &exe, &c);
    run_expect(ts, env, &exe, "expr", "", EXPR_STDOUT, 1, EXPR_STDERR);
    free_program(c);

    run_program(ts, env, &CONV, &exe, &c);
    run_expect(ts, env, &exe, "conv", "", CONV_STDOUT, 0, NULL);
    free_program(c);

    /* M3: main gives i32 -> the C main returns it (exit status 3) */
    run_program(ts, env, &CTL, &exe, &c);
    run_expect(ts, env, &exe, "ctl", "", CTL_STDOUT, 3, NULL);
    free_program(c);

    {
        static Program arith = {"arith", NULL, arith_build};
        Arena a;
        const char *want = NULL;
        arena_init(&a, 0);
        arith.text = arith_text(&a, &want);
        run_program(ts, env, &arith, &exe, &c);
        run_expect(ts, env, &exe, "arith", "", want, 0, NULL);
        free_program(c);
        arena_free(&a);
    }
}

/* §4.11 read-int grammar. */
static void test_read_int(TestState *ts, Env *env) {
    static const char BAD[] = "WHAT THE FUCK DID I DO WRONG: bad numeric input (prog.arnoldc:6:1)\n";
    static const char EOI[] = "WHAT THE FUCK DID I DO WRONG: bad numeric input: end of input (prog.arnoldc:6:1)\n";
    static const char OOR[] = "WHAT THE FUCK DID I DO WRONG: bad numeric input: value out of range (prog.arnoldc:6:1)\n";
    Exe exe;
    Compiler *c;

    run_program(ts, env, &READ1, &exe, &c);
    run_expect(ts, env, &exe, "read1", "123", "123\n", 0, NULL);
    run_expect(ts, env, &exe, "read1", "  -45\n", "-45\n", 0, NULL);
    run_expect(ts, env, &exe, "read1", "+7", "7\n", 0, NULL);
    run_expect(ts, env, &exe, "read1", "\t\r\n 42\r\n", "42\n", 0, NULL);
    run_expect(ts, env, &exe, "read1", "007\n", "7\n", 0, NULL);
    run_expect(ts, env, &exe, "read1", "5", "5\n", 0, NULL); /* no trailing newline */
    run_expect(ts, env, &exe, "read1", "2147483647\n", "2147483647\n", 0, NULL);
    run_expect(ts, env, &exe, "read1", "-2147483648\n", "-2147483648\n", 0, NULL);
    run_expect(ts, env, &exe, "read1", "12x\n", "", 1, BAD);
    run_expect(ts, env, &exe, "read1", "1,234\n", "", 1, BAD);
    run_expect(ts, env, &exe, "read1", "x\n", "", 1, BAD);
    run_expect(ts, env, &exe, "read1", "-x\n", "", 1, BAD);
    run_expect(ts, env, &exe, "read1", "- 5\n", "", 1, BAD);
    run_expect(ts, env, &exe, "read1", "1.5\n", "", 1, BAD);
    run_expect(ts, env, &exe, "read1", "2147483648\n", "", 1, OOR);
    run_expect(ts, env, &exe, "read1", "-2147483649\n", "", 1, OOR);
    run_expect(ts, env, &exe, "read1", "99999999999999999999999\n", "", 1, OOR);
    run_expect(ts, env, &exe, "read1", "", "", 1, EOI);
    run_expect(ts, env, &exe, "read1", "  \n\t", "", 1, EOI);
    run_expect(ts, env, &exe, "read1", "+", "", 1, EOI);
    free_program(c);

    run_program(ts, env, &READ2, &exe, &c);
    run_expect(ts, env, &exe, "read2", "1 2", "1\n2\n", 0, NULL);
    run_expect(ts, env, &exe, "read2", "1\n2\n", "1\n2\n", 0, NULL);
    run_expect(ts, env, &exe, "read2", "  -1\n\n  +2  \n", "-1\n2\n", 0, NULL);
    /* the first value is printed (stdout flushed) before the second read panics */
    run_expect(ts, env, &exe, "read2", "1\n",
               "1\n", 1, "WHAT THE FUCK DID I DO WRONG: bad numeric input: end of input (prog.arnoldc:10:1)\n");
    run_expect(ts, env, &exe, "read2", "1 x",
               "1\n", 1, "WHAT THE FUCK DID I DO WRONG: bad numeric input (prog.arnoldc:10:1)\n");
    run_expect(ts, env, &exe, "read2", "1x 2", "", 1, BAD);
    free_program(c);

    run_program(ts, env, &READ_DISCARD, &exe, &c);
    run_expect(ts, env, &exe, "read_discard", "5 6", "6\n", 0, NULL);
    run_expect(ts, env, &exe, "read_discard", "5\n", "", 1,
               "WHAT THE FUCK DID I DO WRONG: bad numeric input: end of input (prog.arnoldc:8:1)\n");
    free_program(c);
}

/* The same programs through parse_module + sema_check: identical LIR. */
static void pipeline_one(TestState *ts, const Program *pg, LangStd std) {
    B b, h;
    Options o;
    LProgram *p, *hp;
    bool ok;
    options_init(&o);
    o.plain = true;
    o.color = COLOR_NEVER;
    o.error_limit = 0;
    o.std = std;
    memset(&b, 0, sizeof b);
    compiler_init(&b.c, &o);
    b.src = source_add(&b.c.sources, "prog.arnoldc", pg->text, strlen(pg->text));
    b.m = parse_module(&b.c, b.src);
    ok = !diag_has_errors(&b.c.diag) && sema_check(&b.c, b.m) && !diag_has_errors(&b.c.diag);
    if (!ok) fprintf(stderr, "pipeline %s: front-end errors:\n%s\n", pg->name, all_diags(&b.c));
    CHECK(ts, ok);
    if (ok) {
        p = lower_program(&b.c, b.m);
        CHECK(ts, !diag_has_errors(&b.c.diag));
        b_init(&h, "prog.arnoldc", pg->text);
        hp = lower_built(ts, &h, pg);
        {
            const char *got = lir_text(&b.c, p);
            const char *want = lir_text(&h.c, hp);
            if (strcmp(got, want) != 0) fprintf(stderr, "pipeline %s (std %d): LIR differs\n", pg->name, (int)std);
            CHECK_STR(ts, got, want);
        }
        compiler_free(&h.c);
    }
    compiler_free(&b.c);
}

static void test_pipeline(TestState *ts) {
    static const Program *const progs[] = {&CHAIN, &LOGIC, &FLOW, &METHODS, &SCOPES,
                                           &READ1, &READ2, &READ_DISCARD, &DIVZ, &MODZ};
    size_t i;
    for (i = 0; i < sizeof progs / sizeof progs[0]; i++) {
        pipeline_one(ts, progs[i], STD_T2);
        /* SCOPES uses sibling redeclarations and a declaration without an
         * initialiser, READ_DISCARD a read without GET YOUR ASS TO MARS
         * (E0109 under t1): default dialect only. The others are valid 1.x. */
        if (progs[i] != &SCOPES && progs[i] != &READ_DISCARD) pipeline_one(ts, progs[i], STD_T1);
    }
}

/* lir_add_local numbers same-named locals (LVar.dup) through a per-function
 * name -> count map: O(1) per local, so a function with 100,000 locals
 * lowers in linear time, and the numbering is the same as counting the
 * earlier locals of that name. */
static void test_add_local(TestState *ts) {
    Compiler c;
    Options o;
    LFunc *f;
    StrId x, y;
    size_t i;
    bool ok = true;
    options_init(&o);
    compiler_init(&c, &o);
    f = ARENA_NEW(&c.arena, LFunc);
    x = compiler_intern(&c, "x", 1);
    y = compiler_intern(&c, "y", 1);
    CHECK(ts, lir_add_local(&c.arena, f, x, LT_I32, span_none(), true) == 0);
    CHECK(ts, lir_add_local(&c.arena, f, y, LT_I32, span_none(), false) == 1);
    CHECK(ts, lir_add_local(&c.arena, f, x, LT_I32, span_none(), false) == 2);
    CHECK(ts, lir_add_local(&c.arena, f, x, LT_I32, span_none(), false) == 3);
    CHECK(ts, f->locals[0].dup == 0 && f->locals[1].dup == 0 && f->locals[2].dup == 1 && f->locals[3].dup == 2);
    for (i = 0; i < 100000; i++) {
        char name[32];
        int n = snprintf(name, sizeof name, "v%zu", i % 1000);
        LLocalId id = lir_add_local(&c.arena, f, compiler_intern(&c, name, (size_t)n), LT_I32, span_none(), false);
        if (f->locals[id].dup != i / 1000) ok = false;
    }
    CHECK(ts, ok && vec_len(f->locals) == 100004);
    compiler_free(&c);
}

/* ==== M6: externs, exports, variadics, c_* spellings, module paths ========
 * Hand-built LIR (no front end): an extern printf / vprintf, a variadic
 * definition reading its extras with va_arg, a vprintf wrapper forwarding
 * its va_list through a va_copy slot (@va_rest), an @export function, a
 * c_long local whose address is taken (its C type must be `long`), an
 * extern variable, functions of two modules with the same name, and a main
 * calling them; the dump text, the C shape, and the program's output
 * (compiled with -Wall -Wextra -Wpedantic -Werror). */
static LFunc *m6_func(Compiler *c, LProgram *p, const char *mod, const char *name, LType ret, const Type *ret_sty) {
    LFunc *f = ARENA_NEW(&c->arena, LFunc);
    f->name = name ? compiler_intern(c, name, strlen(name)) : NULL;
    f->is_main = name == NULL;
    f->module_path = mod;
    f->ret = ret;
    f->ret_sty = ret_sty;
    vec_push(&c->arena, p->funcs, f);
    if (f->is_main) p->main = f;
    return f;
}

static FuncSig *m6_sig(Compiler *c, const Type *ret, const Type *const *params, uint32_t n, bool variadic) {
    FuncSig *s = ARENA_NEW(&c->arena, FuncSig);
    const Type **ps = ARENA_NEW_ARRAY(&c->arena, const Type *, n ? n : 1);
    uint32_t i;
    for (i = 0; i < n; i++) ps[i] = params[i];
    s->ret = ret;
    s->params = ps;
    s->nparams = n;
    s->variadic = variadic;
    s->fn_type = type_fn_v(c, params, n, ret, variadic);
    return s;
}

static LLocalId m6_param(Compiler *c, LFunc *f, const char *name, const Type *t) {
    LLocalId id = lir_add_local(&c->arena, f, compiler_intern(c, name, strlen(name)), ltype_of(t), span_none(), true);
    f->locals[id].sty = t;
    f->nparams++;
    return id;
}

static LStmt *m6_call(Compiler *c, LFunc *in, const LFunc *callee, LTempId dst, int n, ...) {
    LStmt *s = lir_stmt(&c->arena, in, LS_CALL, span_none());
    va_list ap;
    int i;
    s->call.dst = dst;
    s->call.callee = callee;
    va_start(ap, n);
    for (i = 0; i < n; i++) vec_push(&c->arena, s->call.args, va_arg(ap, LExpr *));
    va_end(ap);
    return s;
}

static LExpr *m6_str(Compiler *c, const Type *ccp, const char *s) {
    return lir_strlit(&c->arena, LT_PTR, ccp, compiler_intern(c, s, strlen(s)), strlen(s));
}

static LExpr *m6_spelled(Compiler *c, LExpr *x, const Type *cty) {
    LExpr *e = lir_conv(&c->arena, ltype_of(cty), x);
    e->sty = cty;
    return e;
}

static void test_m6_handbuilt(TestState *ts, Env *env) {
    Compiler cc;
    Compiler *c = &cc;
    Options o;
    LProgram *p;
    const Type *c_int, *c_char, *c_long, *ccp, *vaty, *i32, *plong;
    LFunc *printf_f, *vprintf_f, *sum, *vp, *score, *m, *dupa, *dupb;
    LLocalId n, fmt, lv;
    LTempId t1, t2, t3;
    LStmt *st;
    const char *dump, *csrc;
    Exe exe;
    options_init(&o);
    compiler_init(c, &o);
    p = ARENA_NEW(&c->arena, LProgram);
    p->module_path = "";
    c_int = type_scalar(types_get(c), TY_C_INT);
    c_char = type_scalar(types_get(c), TY_C_CHAR);
    c_long = type_scalar(types_get(c), TY_C_LONG);
    vaty = type_scalar(types_get(c), TY_C_VA_LIST);
    i32 = type_scalar(types_get(c), TY_I32);
    ccp = type_ptr(c, type_qualified(c, c_char, TQ_CONST));
    plong = type_ptr(c, c_long);
    /* externs (no body) */
    printf_f = m6_func(c, p, "", "printf", LT_I32, c_int);
    printf_f->linkage = LLINK_EXTERN;
    printf_f->c_name = printf_f->name;
    printf_f->sig = m6_sig(c, c_int, &ccp, 1, true);
    printf_f->variadic = true;
    printf_f->nparams = 1;
    {
        const Type *ps[2];
        ps[0] = ccp;
        ps[1] = vaty;
        vprintf_f = m6_func(c, p, "", "vprintf", LT_I32, c_int);
        vprintf_f->linkage = LLINK_EXTERN;
        vprintf_f->c_name = vprintf_f->name;
        vprintf_f->sig = m6_sig(c, c_int, ps, 2, false);
        vprintf_f->nparams = 2;
    }
    /* sum(n: c_int, ...) c_int: n + two va_arg c_int */
    sum = m6_func(c, p, "prog", "sum", LT_I32, c_int);
    sum->variadic = true;
    sum->uses_va = true;
    n = m6_param(c, sum, "n", c_int);
    lir_stmt(&c->arena, sum, LS_VA_START, span_none());
    t1 = lir_new_temp_sty(&c->arena, sum, LT_I32, c_int);
    lir_stmt(&c->arena, sum, LS_VA_ARG, span_none())->va.dst = t1;
    t2 = lir_new_temp_sty(&c->arena, sum, LT_I64, c_long);
    lir_stmt(&c->arena, sum, LS_VA_ARG, span_none())->va.dst = t2;
    lir_stmt(&c->arena, sum, LS_VA_END, span_none());
    st = lir_stmt(&c->arena, sum, LS_RETURN, span_none());
    st->ret.value = lir_binary(&c->arena, BIN_ADD, LT_I32,
                               lir_binary(&c->arena, BIN_ADD, LT_I32, lir_local(&c->arena, sum, n), lir_temp(&c->arena, sum, t1)),
                               lir_conv(&c->arena, LT_I32, lir_temp(&c->arena, sum, t2)));
    /* vp(fmt: *const c_char, ...) c_int = vprintf(fmt, @va_rest()) */
    vp = m6_func(c, p, "prog", "vp", LT_I32, c_int);
    vp->variadic = true;
    vp->uses_va = true;
    vp->nva_copies = 1;
    fmt = m6_param(c, vp, "fmt", ccp);
    lir_stmt(&c->arena, vp, LS_VA_START, span_none());
    lir_stmt(&c->arena, vp, LS_VA_COPY, span_none())->va.slot = 0;
    t3 = lir_new_temp_sty(&c->arena, vp, LT_I32, c_int);
    {
        LExpr *va = ARENA_NEW(&c->arena, LExpr);
        va->kind = LE_VA_LIST;
        va->type = LT_VA_LIST;
        va->sty = vaty;
        va->depth = 1;
        va->va.slot = 0;
        m6_call(c, vp, vprintf_f, t3, 2, lir_local(&c->arena, vp, fmt), va);
    }
    lir_stmt(&c->arena, vp, LS_VA_END_COPY, span_none())->va.slot = 0;
    lir_stmt(&c->arena, vp, LS_VA_END, span_none());
    st = lir_stmt(&c->arena, vp, LS_RETURN, span_none());
    st->ret.value = lir_temp(&c->arena, vp, t3);
    /* @export("arnold_score") score(x: c_long) c_long: x * 2 */
    score = m6_func(c, p, "prog", "score", LT_I64, c_long);
    score->linkage = LLINK_EXPORT;
    score->c_name = compiler_intern(c, "arnold_score", 12);
    score->sig = m6_sig(c, c_long, &c_long, 1, false);
    lv = m6_param(c, score, "x", c_long);
    st = lir_stmt(&c->arena, score, LS_RETURN, span_none());
    st->ret.value = lir_binary(&c->arena, BIN_MUL, LT_I64, lir_local(&c->arena, score, lv), lir_int(&c->arena, LT_I64, 2));
    /* two modules, one name: distinct static functions */
    dupa = m6_func(c, p, "a/util", "dup", LT_I32, i32);
    st = lir_stmt(&c->arena, dupa, LS_RETURN, span_none());
    st->ret.value = lir_int(&c->arena, LT_I32, 1);
    dupb = m6_func(c, p, "b/util", "dup", LT_I32, i32);
    st = lir_stmt(&c->arena, dupb, LS_RETURN, span_none());
    st->ret.value = lir_int(&c->arena, LT_I32, 2);
    /* main */
    m = m6_func(c, p, "prog", NULL, LT_VOID, NULL);
    {
        LLocalId L = lir_add_local(&c->arena, m, compiler_intern(c, "L", 1), LT_I64, span_none(), false);
        LTempId r1 = lir_new_temp_sty(&c->arena, m, LT_I32, c_int), r2 = lir_new_temp(&c->arena, m, LT_I32),
                r3 = lir_new_temp(&c->arena, m, LT_I32), r4 = lir_new_temp_sty(&c->arena, m, LT_I64, c_long);
        LExpr *addr;
        m->locals[L].sty = c_long;
        st = lir_stmt(&c->arena, m, LS_SET_LOCAL, span_none());
        st->set_local.dst = L;
        st->set_local.value = lir_int(&c->arena, LT_I64, 21);
        /* &L is a `long *` */
        addr = lir_addr(&c->arena, LADDR_LOCAL, L, plong);
        st = lir_stmt(&c->arena, m, LS_STORE, span_none());
        st->store.ptr = addr;
        st->store.value = lir_int(&c->arena, LT_I64, 20);
        m6_call(c, m, sum, r1, 3, lir_int(&c->arena, LT_I32, 3), m6_spelled(c, lir_int(&c->arena, LT_I32, 4), c_int),
                m6_spelled(c, lir_int(&c->arena, LT_I64, 5), c_long));
        m6_call(c, m, printf_f, 0, 4, m6_str(c, ccp, "%d %s %ld|"), m6_spelled(c, lir_temp(&c->arena, m, r1), c_int),
                m6_str(c, ccp, "str"), m6_spelled(c, lir_local(&c->arena, m, L), c_long));
        m6_call(c, m, vp, 0, 3, m6_str(c, ccp, "%d-%d|"), m6_spelled(c, lir_int(&c->arena, LT_I32, 1), c_int),
                m6_spelled(c, lir_int(&c->arena, LT_I32, 2), c_int));
        m6_call(c, m, dupa, r2, 0);
        m6_call(c, m, dupb, r3, 0);
        m6_call(c, m, score, r4, 1, lir_int(&c->arena, LT_I64, 21));
        st = lir_stmt(&c->arena, m, LS_PRINT_INT, span_none());
        st->print_int.value = lir_binary(&c->arena, BIN_ADD, LT_I32, lir_temp(&c->arena, m, r2),
                                         lir_binary(&c->arena, BIN_MUL, LT_I32, lir_temp(&c->arena, m, r3), lir_int(&c->arena, LT_I32, 10)));
        st = lir_stmt(&c->arena, m, LS_PRINT_INT, span_none());
        st->print_int.value = lir_temp(&c->arena, m, r4);
        lir_stmt(&c->arena, m, LS_PRINT_NEWLINE, span_none());
        lir_stmt(&c->arena, m, LS_RETURN, span_none());
    }
    dump = lir_text(c, p);
    CHECK(ts, strstr(dump, "extern func printf(*const c_char, ...) c_int") != NULL);
    CHECK(ts, strstr(dump, "extern func vprintf(*const c_char, c_va_list) c_int") != NULL);
    CHECK(ts, strstr(dump, "func prog::sum(c_int $n, ...) c_int") != NULL);
    CHECK(ts, strstr(dump, "  va_start") != NULL && strstr(dump, "  va_end\n") != NULL);
    CHECK(ts, strstr(dump, "set %t1 = va_arg c_int") != NULL && strstr(dump, "set %t2 = va_arg c_long") != NULL);
    CHECK(ts, strstr(dump, "va_copy #0") != NULL && strstr(dump, "(va_list #0)") != NULL && strstr(dump, "va_end #0") != NULL);
    CHECK(ts, strstr(dump, "export func score(c_long $x) c_long as \"arnold_score\"") != NULL);
    CHECK(ts, strstr(dump, "func a/util::dup()") != NULL && strstr(dump, "func b/util::dup()") != NULL);
    if (!strstr(dump, "extern func printf")) fprintf(stderr, "m6 dump:\n%s\n", dump);
    csrc = build(ts, env, c, p, "m6_handbuilt", &exe);
    CHECK(ts, strstr(csrc, "int printf(char const *, ...);") != NULL);
    CHECK(ts, strstr(csrc, "int vprintf(char const *, va_list);") != NULL);
    CHECK(ts, strstr(csrc, "AR_EXPORT long arnold_score(long v_x);") != NULL);
    CHECK(ts, strstr(csrc, "long v_L = 0;") != NULL);
    CHECK(ts, strstr(csrc, "va_start(a_ap, v_n);") != NULL && strstr(csrc, "va_arg(a_ap, long)") != NULL);
    CHECK(ts, strstr(csrc, "va_copy(a_va0, a_ap);") != NULL && strstr(csrc, "va_end(a_va0);") != NULL);
    CHECK(ts, strstr(csrc, "static AR_UNUSED int sum") == NULL); /* c_int spelled... */
    CHECK(ts, strstr(csrc, "(int v_n, ...)") != NULL);
    CHECK(ts, strstr(csrc, "((long)(") != NULL);
    /* the extern prototype comes before everything that uses it */
    CHECK(ts, strstr(csrc, "int printf(char const *, ...);") < strstr(csrc, "va_start(a_ap"));
    if (exe.path) run_expect(ts, env, &exe, "m6_handbuilt", "", "12 str 20|1-2|2142\n", 0, NULL);
    /* -c: no C main */
    {
        StrBuf out;
        p->ast = ast_program_single(&c->arena, ARENA_NEW(&c->arena, AstModule));
        p->emit_c_main = false;
        strbuf_init(&out, &c->arena);
        CHECK(ts, emit_c_program(c, p, &out));
        CHECK(ts, strstr(strbuf_cstr(&out), "int main(int argc") == NULL);
        p->emit_c_main = true;
        strbuf_clear(&out);
        CHECK(ts, emit_c_program(c, p, &out));
        CHECK(ts, strstr(strbuf_cstr(&out), "int main(int argc") != NULL);
        p->ast = NULL;
    }
    compiler_free(c);
}

/* M6 through the front end (parse + comptime + sema_check_program, as the
 * driver does for one file): the variadic prologue / epilogue on every
 * return, @va_arg into a temp, @va_rest as a va_copy slot ended after its
 * call, default promotions of the extras made explicit (c_int / f64, the
 * string literal as *const c_char), extern references and @link. */
static const char M6_PIPE_SRC[] =
    "I'M A FRIEND OF SARAH CONNOR printf(fmt: *const c_char, ...) GIVE THESE PEOPLE AIR c_int\n"
    "I'M A FRIEND OF SARAH CONNOR vprintf(fmt: *const c_char, ap: c_va_list) GIVE THESE PEOPLE AIR c_int\n"
    "@link(\"m\")\n"
    "I'M A FRIEND OF SARAH CONNOR sqrt(x: f64) GIVE THESE PEOPLE AIR f64\n"
    "LISTEN TO ME VERY CAREFULLY say(fmt: *const c_char, ...) GIVE THESE PEOPLE AIR c_int\n"
    "    BECAUSE I'M GOING TO SAY PLEASE @va_arg(c_int) == 0\n"
    "        I'LL BE BACK 0\n"
    "    YOU HAVE NO RESPECT FOR LOGIC\n"
    "    I'LL BE BACK vprintf(fmt, @va_rest())\n"
    "HASTA LA VISTA, BABY\n"
    "IT'S SHOWTIME\n"
    "    HEY CHRISTMAS TREE b: u8 YOU SET US UP 7\n"
    "    HEY CHRISTMAS TREE x: f32 YOU SET US UP 1.5\n"
    "    DO IT NOW printf(\"%d %f %s %d\\n\", b, x, \"s\", 5)\n"
    "    DO IT NOW say(\"%d\\n\", 1, 2)\n"
    "    TALK TO THE HAND sqrt(4.0)\n"
    "YOU HAVE BEEN TERMINATED\n";

static const char M6_PIPE_LIR[] =
    "func say(*const c_char $fmt, ...) c_int ; 5:1\n"
    "  temp %t1 c_int\n"
    "  temp %t2 *const c_char\n"
    "  temp %t3 c_int\n"
    "  va_start                              ; 5:1\n"
    "  set %t1 = va_arg c_int                ; 6:5\n"
    "  branch (eq bool %t1 (i32 0)) L1 L2    ; 6:5\n"
    "  L1:                                   ; 6:5\n"
    "  va_end                                ; 7:9\n"
    "  return (i32 0)                        ; 7:9\n"
    "  L2:                                   ; 8:5\n"
    "  set %t2 = $fmt                        ; 9:5\n"
    "  va_copy #0                            ; 9:5\n"
    "  call %t3 = vprintf(%t2, (va_list #0)) ; 9:5\n"
    "  va_end #0                             ; 9:5\n"
    "  va_end                                ; 9:5\n"
    "  return %t3                            ; 9:5\n"
    "  va_end                                ; 10:1\n"
    "  return (i32 0)                        ; 10:1\n"
    "\n"
    "func main() void                        ; 11:1\n"
    "  local u8 $b                           ; 12:24\n"
    "  local f32 $x                          ; 13:24\n"
    "  temp %t1 f64\n"
    "  set $b = (u8 7)                       ; 12:5\n"
    "  set $x = (f32 1.5)                    ; 13:5\n"
    "  call printf((strlit *const c_char \"%d %f %s %d\\n\"), (conv c_int (conv i32 $b)), (conv f64 $x), (strlit *const c_char \"s\"), (conv c_int (i32 5))) ; 14:5\n"
    "  call say((strlit *const c_char \"%d\\n\"), (conv c_int (i32 1)), (conv c_int (i32 2))) ; 15:5\n"
    "  call %t1 = sqrt((f64 4))              ; 16:5\n"
    "  print_float %t1                       ; 16:5\n"
    "  print_newline                         ; 16:5\n"
    "  return                                ; 17:1\n"
    "\n"
    "extern func printf(*const c_char, ...) c_int ; 1:1\n"
    "\n"
    "extern func vprintf(*const c_char, c_va_list) c_int ; 2:1\n"
    "\n"
    "extern func sqrt(f64) f64 link \"m\"      ; 4:1\n";

static void test_m6_pipeline(TestState *ts, Env *env) {
    Compiler c;
    Options o;
    AstModule *m;
    AstProgram *prog;
    LProgram *p;
    Exe exe;
    const char *csrc;
    options_init(&o);
    o.plain = true;
    o.color = COLOR_NEVER;
    compiler_init(&c, &o);
    m = parse_module(&c, source_add(&c.sources, "prog.arnoldc", M6_PIPE_SRC, strlen(M6_PIPE_SRC)));
    (void)comptime_apply(&c, m, compiler_build_config(&c));
    prog = ast_program_single(&c.arena, m);
    m->mangle_path = "prog";
    if (diag_has_errors(&c.diag) || !sema_check_program(&c, prog) || diag_has_errors(&c.diag)) {
        fprintf(stderr, "m6 pipeline: front-end errors:\n%s\n", all_diags(&c));
        CHECK(ts, !"m6 pipeline front end");
        compiler_free(&c);
        return;
    }
    p = lower_program_ast(&c, prog);
    CHECK(ts, !diag_has_errors(&c.diag));
    CHECK_STR(ts, lir_text(&c, p), M6_PIPE_LIR);
    CHECK(ts, vec_len(p->link_libs) == 1 && strcmp(p->link_libs[0], "m") == 0);
    csrc = build(ts, env, &c, p, "m6_pipeline", &exe);
    CHECK(ts, strstr(csrc, "double sqrt(double);") != NULL);
    if (exe.path) run_expect(ts, env, &exe, "m6_pipeline", "", "7 1.500000 s 5\n2\n2\n", 0, NULL);
    compiler_free(&c);
}

/* ==== M7: statics, run-time str panics, defers, gotos, for-in ================
 * Hand-built LIR (no front end): STAY HERE statics are C block-scope statics
 * with constant initialisers (also `&` of an earlier static), never
 * re-zeroed, one object across calls; LS_PANIC with a run-time str message
 * (ar_panic_str, API 7: a str is NOT NUL-terminated, embedded NULs are
 * written) and the exact §7 texts of the panic statement and of a failed
 * TRUST ME (condition text escaped exactly, a long one through a_s<k>),
 * stdout flushed first. Through the front end (test_m7_pipeline): defer
 * ordering at every exit kind, gotos, for-in, and the expansion bounds:
 * 200 defers x 200 exits, 990 nested scopes with a defer each, 10^4
 * sequential blocks with defers and a chain of 5000 labels. */

/* Run exe; *out / *err get its stdout / stderr. Returns the exit status
 * (-1 when it did not run). */
static int run_capture(Env *env, const Exe *exe, const char **out, const char **err) {
    const char *o = arena_printf(&env->a, "%s/stdout.txt", env->dir);
    const char *e = arena_printf(&env->a, "%s/stderr.txt", env->dir);
    int st;
    *out = *err = NULL;
    if (!exe->path) return -1;
    st = run_cmd(arena_printf(&env->a, "'%s' < /dev/null > '%s' 2> '%s'", exe->path, o, e));
    *out = read_file(&env->a, o);
    *err = read_file(&env->a, e);
    return st;
}

/* The bytes of a file (with embedded NULs) and their count. */
static const char *read_bytes(Env *env, const char *path, size_t *len) {
    FILE *f = fopen(path, "rb");
    StrBuf sb;
    char buf[4096];
    size_t n;
    *len = 0;
    if (!f) return NULL;
    strbuf_init(&sb, &env->a);
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) strbuf_append(&sb, buf, n);
    fclose(f);
    *len = sb.len;
    return sb.data ? sb.data : "";
}

static LExpr *m7_str(Compiler *c, const char *s, size_t n) {
    return lir_strlit(&c->arena, LT_AGG, type_str(c), compiler_intern(c, s, n), n);
}

static void m7_print_local(Compiler *c, LFunc *f, LLocalId id) {
    LStmt *st = lir_stmt(&c->arena, f, LS_PRINT_INT, span_none());
    st->print_int.value = lir_local(&c->arena, f, id);
    lir_stmt(&c->arena, f, LS_PRINT_NEWLINE, span_none());
}

static void test_m7_statics(TestState *ts, Env *env) {
    Compiler cc;
    Compiler *c = &cc;
    Options o;
    LProgram *p;
    LFunc *bump, *m;
    LLocalId cnt, pc, arr, big;
    const Type *i32, *pi32, *a2, *deep;
    LStmt *st;
    const char *csrc, *dump;
    Exe exe;
    int k;
    options_init(&o);
    compiler_init(c, &o);
    p = ARENA_NEW(&c->arena, LProgram);
    p->module_path = "";
    i32 = type_scalar(types_get(c), TY_I32);
    pi32 = type_ptr(c, i32);
    a2 = type_array(c, i32, 2);
    deep = i32;
    for (k = 0; k < 70; k++) deep = type_array(c, deep, 1); /* agg_nesting >= DEEP_ARRAY_NESTING */
    /* bump(): STAY HERE count = 41, p = &count, arr = {5, 0}, big (deep, zero);
     * count += 1 through p; arr[1] += 1; print count, arr[1] */
    bump = m6_func(c, p, "prog", "bump", LT_VOID, NULL);
    cnt = lir_add_local(&c->arena, bump, compiler_intern(c, "count", 5), LT_I32, span_none(), false);
    bump->locals[cnt].sty = i32;
    bump->locals[cnt].is_static = true;
    bump->locals[cnt].init = lir_int(&c->arena, LT_I32, 41);
    pc = lir_add_local(&c->arena, bump, compiler_intern(c, "pc", 2), LT_PTR, span_none(), false);
    bump->locals[pc].sty = pi32;
    bump->locals[pc].is_static = true;
    bump->locals[pc].init = lir_addr(&c->arena, LADDR_LOCAL, cnt, pi32);
    arr = lir_add_local(&c->arena, bump, compiler_intern(c, "arr", 3), LT_AGG, span_none(), false);
    bump->locals[arr].sty = a2;
    bump->locals[arr].is_static = true;
    {
        LExpr **el = NULL;
        vec_push(&c->arena, el, lir_int(&c->arena, LT_I32, 5));
        vec_push(&c->arena, el, lir_int(&c->arena, LT_I32, 0));
        bump->locals[arr].init = lir_array_lit(&c->arena, a2, el);
    }
    big = lir_add_local(&c->arena, bump, compiler_intern(c, "big", 3), LT_AGG, span_none(), false);
    bump->locals[big].sty = deep;
    bump->locals[big].is_static = true;
    {
        LExpr *pv = lir_local(&c->arena, bump, pc);
        st = lir_stmt(&c->arena, bump, LS_STORE, span_none());
        st->store.ptr = pv;
        st->store.value = lir_binary(&c->arena, BIN_ADD, LT_I32, lir_load(&c->arena, pv, LT_I32, i32, false),
                                     lir_int(&c->arena, LT_I32, 1));
    }
    {
        LExpr *e1 = lir_ptr_add(&c->arena,
                                lir_array_elems(&c->arena, lir_addr(&c->arena, LADDR_LOCAL, arr, type_ptr(c, a2)), pi32),
                                lir_int(&c->arena, LT_USIZE, 1), false);
        st = lir_stmt(&c->arena, bump, LS_STORE, span_none());
        st->store.ptr = e1;
        st->store.value = lir_binary(&c->arena, BIN_ADD, LT_I32, lir_load(&c->arena, e1, LT_I32, i32, false),
                                     lir_int(&c->arena, LT_I32, 1));
        m7_print_local(c, bump, cnt);
        st = lir_stmt(&c->arena, bump, LS_PRINT_INT, span_none());
        st->print_int.value = lir_load(&c->arena, e1, LT_I32, i32, false);
        lir_stmt(&c->arena, bump, LS_PRINT_NEWLINE, span_none());
    }
    lir_stmt(&c->arena, bump, LS_RETURN, span_none());
    m = m6_func(c, p, "prog", NULL, LT_VOID, NULL);
    m6_call(c, m, bump, 0, 0);
    m6_call(c, m, bump, 0, 0);
    m6_call(c, m, bump, 0, 0);
    lir_stmt(&c->arena, m, LS_RETURN, span_none());
    dump = lir_text(c, p);
    CHECK(ts, strstr(dump, "  local static i32 $count = (i32 41)\n") != NULL);
    CHECK(ts, strstr(dump, "  local static *i32 $pc = (addr $count)\n") != NULL);
    CHECK(ts, strstr(dump, "  local static [2]i32 $arr = (array [2]i32 (i32 5) (i32 0))\n") != NULL);
    csrc = build(ts, env, c, p, "m7_statics", &exe);
    CHECK(ts, strstr(csrc, "    static int32_t v_count = ((int32_t)41LL);\n") != NULL);
    CHECK(ts, strstr(csrc, "    static int32_t * v_pc = (&v_count);\n") != NULL);
    /* zero statics have no initialiser and are never re-zeroed on entry */
    CHECK(ts, strstr(csrc, "ar_zero_bytes(&v_big") == NULL);
    CHECK(ts, strstr(csrc, " v_big;\n") != NULL);
    if (exe.path) run_expect(ts, env, &exe, "m7_statics", "", "42\n1\n43\n2\n44\n3\n", 0, NULL);
    compiler_free(c);
}

/* One LS_PANIC case: stdout "out\n" first (flushed by the panic), then the
 * panic; `want_err` is the stderr prefix up to " (" and the position. */
typedef struct M7Panic {
    const char *name;
    int kind;
    const char *msg;      /* LStmt.panic.msg (NULL: none) */
    size_t msg_len;
    const char *value;    /* the str message (NULL: none) */
    size_t value_len;
    bool value_in_temp;   /* through an LS_SET_TEMP (else a string literal) */
    const char *want_err; /* exact stderr before " (<file>:<line>)\n" */
    size_t want_len;
} M7Panic;

static void m7_panic_case(TestState *ts, Env *env, const M7Panic *pc) {
    Compiler cc;
    Compiler *c = &cc;
    Options o;
    LProgram *p;
    LFunc *m;
    LStmt *st;
    const char *csrc, *out, *err;
    Exe exe;
    options_init(&o);
    compiler_init(c, &o);
    p = ARENA_NEW(&c->arena, LProgram);
    p->module_path = "";
    m = m6_func(c, p, "prog", NULL, LT_VOID, NULL);
    st = lir_stmt(&c->arena, m, LS_PRINT_STR, span_none());
    st->print_str.bytes = compiler_intern(c, "out", 3);
    st->print_str.len = 3;
    lir_stmt(&c->arena, m, LS_PRINT_NEWLINE, span_none());
    st = lir_stmt(&c->arena, m, LS_PANIC, span_none());
    st->panic.kind = pc->kind;
    st->panic.msg = pc->msg ? compiler_intern(c, pc->msg, pc->msg_len) : NULL;
    if (pc->value) {
        LExpr *v = m7_str(c, pc->value, pc->value_len);
        if (pc->value_in_temp) {
            LTempId t = lir_new_temp_sty(&c->arena, m, LT_AGG, type_str(c));
            LStmt *set;
            /* the LS_PANIC was appended first: move it after the set */
            vec_truncate(m->body, vec_len(m->body) - 1);
            set = lir_stmt(&c->arena, m, LS_SET_TEMP, span_none());
            set->set_temp.dst = t;
            set->set_temp.value = v;
            vec_push(&c->arena, m->body, st);
            v = lir_temp(&c->arena, m, t);
        }
        st->panic.value = v;
    }
    lir_stmt(&c->arena, m, LS_RETURN, span_none());
    csrc = build(ts, env, c, p, pc->name, &exe);
    CHECK(ts, strstr(csrc, pc->value ? "ar_panic_str(" : "ar_panic(") != NULL);
    if (exe.path) {
        size_t elen = 0;
        int stt = run_capture(env, &exe, &out, &err);
        const char *eb = read_bytes(env, arena_printf(&env->a, "%s/stderr.txt", env->dir), &elen);
        bool ok = stt == 1 && out && strcmp(out, "out\n") == 0 && eb && elen > pc->want_len + 2 &&
                  memcmp(eb, pc->want_err, pc->want_len) == 0 && eb[pc->want_len] == ' ' &&
                  eb[pc->want_len + 1] == '(' && eb[elen - 1] == '\n';
        if (!ok)
            fprintf(stderr, "m7 panic %s: status %d, stdout [%s], stderr (%zu bytes) [%s]\n", pc->name, stt,
                    out ? out : "", elen, err ? err : "");
        CHECK(ts, ok);
    }
    compiler_free(c);
}

static void test_m7_panics(TestState *ts, Env *env) {
    static const char nul_msg[] = "boom\0x";
    static const char nul_want[] = "WHAT THE FUCK DID I DO WRONG: boom\0x";
    static const char cond[] = "s == \"a\\\"b\" ?" "?= x";
    static const char cond_want[] = "WHAT THE FUCK DID I DO WRONG: assertion failed: s == \"a\\\"b\" ?" "?= x: m";
    static const char cond2_want[] = "WHAT THE FUCK DID I DO WRONG: assertion failed: s == \"a\\\"b\" ?" "?= x";
    M7Panic cases[7];
    StrBuf longc, longw;
    Arena *a = &env->a;
    size_t i;
    memset(cases, 0, sizeof cases);
    /* the panic statement: str literal with an embedded NUL, a temp, none */
    cases[0].name = "m7_panic_nul";
    cases[0].kind = LIR_PANIC_EXPLICIT;
    cases[0].value = nul_msg;
    cases[0].value_len = sizeof nul_msg - 1;
    cases[0].want_err = nul_want;
    cases[0].want_len = sizeof nul_want - 1;
    cases[1].name = "m7_panic_temp";
    cases[1].kind = LIR_PANIC_EXPLICIT;
    cases[1].value = "dynamic";
    cases[1].value_len = 7;
    cases[1].value_in_temp = true;
    cases[1].want_err = "WHAT THE FUCK DID I DO WRONG: dynamic";
    cases[2].name = "m7_panic_plain";
    cases[2].kind = LIR_PANIC_EXPLICIT;
    cases[2].want_err = "WHAT THE FUCK DID I DO WRONG: panic";
    /* a failed TRUST ME: condition text escaped exactly (quotes, backslash,
     * a would-be trigraph), with and without a message */
    cases[3].name = "m7_assert_msg";
    cases[3].kind = LIR_PANIC_ASSERT;
    cases[3].msg = cond;
    cases[3].msg_len = sizeof cond - 1;
    cases[3].value = "m";
    cases[3].value_len = 1;
    cases[3].value_in_temp = true;
    cases[3].want_err = cond_want;
    cases[4].name = "m7_assert_plain";
    cases[4].kind = LIR_PANIC_ASSERT;
    cases[4].msg = cond;
    cases[4].msg_len = sizeof cond - 1;
    cases[4].want_err = cond2_want;
    /* an empty str message */
    cases[5].name = "m7_panic_empty";
    cases[5].kind = LIR_PANIC_EXPLICIT;
    cases[5].value = "";
    cases[5].value_len = 0;
    cases[5].want_err = "WHAT THE FUCK DID I DO WRONG: ";
    /* a condition longer than a C string literal may be (a_s<k>) */
    strbuf_init(&longc, a);
    for (i = 0; i < 1200; i++) strbuf_puts(&longc, "x + ");
    strbuf_puts(&longc, "1 == 0");
    strbuf_init(&longw, a);
    strbuf_puts(&longw, "WHAT THE FUCK DID I DO WRONG: assertion failed: ");
    strbuf_append(&longw, longc.data, longc.len);
    cases[6].name = "m7_assert_long";
    cases[6].kind = LIR_PANIC_ASSERT;
    cases[6].msg = strbuf_cstr(&longc);
    cases[6].msg_len = longc.len;
    cases[6].want_err = strbuf_cstr(&longw);
    for (i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        if (!cases[i].want_len) cases[i].want_len = strlen(cases[i].want_err);
        m7_panic_case(ts, env, &cases[i]);
    }
    CHECK(ts, LIR_PANIC_EXPLICIT == AR_PANIC_EXPLICIT);
    CHECK(ts, LIR_PANIC_ASSERT == AR_PANIC_ASSERT);
}

/* ---- M7 through the front end ---------------------------------------------- */

/* Parse, check and lower src (one module "prog"; --checked or
 * --unchecked); NULL after front-end errors (reported). */
static LProgram *m7_front(TestState *ts, Compiler *c, const char *label, const char *src, bool checked) {
    Options o;
    AstModule *m;
    AstProgram *prog;
    options_init(&o);
    o.plain = true;
    o.color = COLOR_NEVER;
    o.checks = checked ? CHECKS_ON : CHECKS_OFF;
    compiler_init(c, &o);
    m = parse_module(c, source_add(&c->sources, arena_printf(&c->arena, "%s.arnoldc", label), src, strlen(src)));
    (void)comptime_apply(c, m, compiler_build_config(c));
    prog = ast_program_single(&c->arena, m);
    m->mangle_path = "prog";
    if (diag_has_errors(&c->diag) || !sema_check_program(c, prog) || diag_has_errors(&c->diag)) {
        fprintf(stderr, "m7 %s: front-end errors:\n%s\n", label, all_diags(c));
        CHECK(ts, !"m7 front end");
        return NULL;
    }
    return lower_program_ast(c, prog);
}

/* Count the LIR statements of kind k in f. */
static size_t m7_count(const LFunc *f, LStmtKind k) {
    size_t i, n = 0;
    for (i = 0; i < vec_len(f->body); i++)
        if (f->body[i]->kind == k) n++;
    return n;
}

static const LFunc *m7_func(const LProgram *p, const char *name) {
    size_t i;
    for (i = 0; i < vec_len(p->funcs); i++)
        if (p->funcs[i]->name && strcmp(p->funcs[i]->name, name) == 0) return p->funcs[i];
    return NULL;
}

static void m7_run_src(TestState *ts, Env *env, const char *label, const char *src, bool checked,
                       const char *want_out, int want_status, const char *err_part) {
    Compiler c;
    LProgram *p = m7_front(ts, &c, label, src, checked);
    Exe exe;
    const char *out, *err;
    if (p) {
        CHECK(ts, !diag_has_errors(&c.diag));
        (void)build(ts, env, &c, p, label, &exe);
        if (exe.path) {
            int st = run_capture(env, &exe, &out, &err);
            bool ok = st == want_status && out && strcmp(out, want_out) == 0 &&
                      (err_part ? err && strstr(err, err_part) != NULL : err && !*err);
            if (!ok)
                fprintf(stderr, "m7 %s: status %d (want %d)\n--- stdout ---\n%s--- want ---\n%s--- stderr ---\n%s---\n",
                        label, st, want_status, out ? out : "", want_out, err ? err : "");
            CHECK(ts, ok);
        }
    }
    compiler_free(&c);
}

static const char M7_EXITS_SRC[] =
    "HEY CHRISTMAS TREE g: i32\n"
    "IT'S SHOWTIME\n"
    "TALK TO THE HAND ret(2)\n"
    "DO IT NOW loops()\n"
    "DO IT NOW gotos()\n"
    "REMEMBER WHEN I SAID I'D KILL YOU LAST TALK TO THE HAND \"never\"\n"
    "BECAUSE I'M GOING TO SAY PLEASE g == 0\n"
    "    REMEMBER WHEN I SAID I'D KILL YOU LAST TALK TO THE HAND \"never either\"\n"
    "    TALK TO THE HAND \"exiting\"\n"
    "    I WON'T BE BACK 3\n"
    "YOU HAVE NO RESPECT FOR LOGIC\n"
    "YOU HAVE BEEN TERMINATED\n"
    "\n"
    "LISTEN TO ME VERY CAREFULLY ret(n: i32) GIVE THESE PEOPLE AIR i32\n"
    "    REMEMBER WHEN I SAID I'D KILL YOU LAST TALK TO THE HAND \"r1 \", n\n"
    "    BECAUSE I'M GOING TO SAY PLEASE n > 1\n"
    "        REMEMBER WHEN I SAID I'D KILL YOU LAST GET TO THE CHOPPER n YOU'RE FIRED 10\n"
    "        REMEMBER WHEN I SAID I'D KILL YOU LAST TALK TO THE HAND \"r2 \", n\n"
    "        I'LL BE BACK n GET UP 1\n"
    "    YOU HAVE NO RESPECT FOR LOGIC\n"
    "    I'LL BE BACK 0\n"
    "HASTA LA VISTA, BABY\n"
    "\n"
    "LISTEN TO ME VERY CAREFULLY loops()\n"
    "    HEY CHRISTMAS TREE xs: [3]i32 YOU SET US UP {1, 2, 3}\n"
    "    LET'S PARTY outer\n"
    "    TWO WEEKS x IN xs\n"
    "        REMEMBER WHEN I SAID I'D KILL YOU LAST TALK TO THE HAND \"x\", x\n"
    "        TWO WEEKS j FROM 0 UNTIL 3\n"
    "            REMEMBER WHEN I SAID I'D KILL YOU LAST TALK TO THE HAND \"j\", j\n"
    "            BECAUSE I'M GOING TO SAY PLEASE j == 1\n"
    "                DON'T DISTURB MY FRIEND HE'S DEAD TIRED outer\n"
    "            YOU HAVE NO RESPECT FOR LOGIC\n"
    "        CHILL\n"
    "    CHILL\n"
    "HASTA LA VISTA, BABY\n"
    "\n"
    "LISTEN TO ME VERY CAREFULLY gotos()\n"
    "    HEY CHRISTMAS TREE k: i32\n"
    "    LET'S PARTY top\n"
    "    REMEMBER WHEN I SAID I'D KILL YOU LAST TALK TO THE HAND \"t\", k\n"
    "    IT'S TURBO TIME k\n"
    "    WHO IS YOUR DADDY AND WHAT DOES HE DO k\n"
    "    MY DADDY IS 1\n"
    "        REMEMBER WHEN I SAID I'D KILL YOU LAST TALK TO THE HAND \"c\", k\n"
    "        SEE YOU AT THE PARTY top\n"
    "    STOP WHINING\n"
    "HASTA LA VISTA, BABY\n";

static const char M7_EXITS_OUT[] = "r2 2\nr1 20\n3\n"          /* ret(2): value 3 computed before the defers */
                                   "j0\nj1\nx1\nj0\nj1\nx2\nj0\nj1\nx3\n" /* continue outer leaves two bodies */
                                   "c1\nt1\nt2\n"               /* backward goto from a case: case, then t */
                                   "exiting\n";                 /* I WON'T BE BACK: no defers */

static void test_m7_pipeline(TestState *ts, Env *env) {
    Compiler c;
    LProgram *p;
    StrBuf src, want;
    int i, j;
    clock_t t0;
    m7_run_src(ts, env, "m7_exits", M7_EXITS_SRC, false, M7_EXITS_OUT, 3, NULL);
    m7_run_src(ts, env, "m7_exits_checked", M7_EXITS_SRC, true, M7_EXITS_OUT, 3, NULL);
    /* a panic skips the pending defers; stdout is flushed */
    m7_run_src(ts, env, "m7_panic_skips",
               "IT'S SHOWTIME\n"
               "REMEMBER WHEN I SAID I'D KILL YOU LAST TALK TO THE HAND \"no\"\n"
               "HEY CHRISTMAS TREE s: str YOU SET US UP \"bad\"\n"
               "TALK TO THE HAND \"before\"\n"
               "TRUST ME s.len == 4, s\n"
               "YOU HAVE BEEN TERMINATED\n",
               false, "before\n", 1, "assertion failed: s.len == 4: bad (m7_panic_skips.arnoldc:5:10)");
    /* 200 defers x 200 exits: 40,200 copies, lowered in well under a
     * second; the C is compiled at -O2 like every test here */
    strbuf_init(&src, &env->a);
    strbuf_puts(&src, "HEY CHRISTMAS TREE g: i32\nIT'S SHOWTIME\nTALK TO THE HAND f(150), \" \", g\n"
                      "YOU HAVE BEEN TERMINATED\n"
                      "LISTEN TO ME VERY CAREFULLY f(n: i32) GIVE THESE PEOPLE AIR i32\n");
    for (i = 0; i < 200; i++) strbuf_puts(&src, "    REMEMBER WHEN I SAID I'D KILL YOU LAST IT'S TURBO TIME g\n");
    for (i = 0; i < 200; i++)
        strbuf_printf(&src, "    BECAUSE I'M GOING TO SAY PLEASE n == %d\n        I'LL BE BACK %d\n"
                            "    YOU HAVE NO RESPECT FOR LOGIC\n", i, i);
    strbuf_puts(&src, "    I'LL BE BACK -1\nHASTA LA VISTA, BABY\n");
    t0 = clock();
    p = m7_front(ts, &c, "m7_stress", strbuf_cstr(&src), false);
    if (p) {
        const LFunc *f = m7_func(p, "f");
        double secs = (double)(clock() - t0) / CLOCKS_PER_SEC;
        Exe exe;
        CHECK(ts, f != NULL);
        /* every return copies all 200 (the body's end is unreachable);
         * the copies of one defer share its first copy's temp, so the C
         * function has 200 temps, not 40,200 (clang's SROA is quadratic
         * in function-wide locals: minutes at -O2 otherwise) */
        if (f) CHECK(ts, m7_count(f, LS_SET_GLOBAL) == 201u * 200u);
        if (f) CHECK(ts, vec_len(f->temp_types) == 201u);
        if (secs > 5.0) fprintf(stderr, "m7 stress: front end + lowering took %.2fs\n", secs);
        CHECK(ts, secs < 5.0);
        (void)build(ts, env, &c, p, "m7_stress", &exe);
        if (exe.path) run_expect(ts, env, &exe, "m7_stress", "", "150 200\n", 0, NULL);
    }
    compiler_free(&c);
    /* 990 nested scopes (near MAX_BLOCK_DEPTH) with a defer each and a
     * return innermost: 990 copies, innermost first */
    strbuf_init(&src, &env->a);
    strbuf_init(&want, &env->a);
    strbuf_puts(&src, "IT'S SHOWTIME\nDO IT NOW deep()\nYOU HAVE BEEN TERMINATED\nLISTEN TO ME VERY CAREFULLY deep()\n");
    for (i = 0; i < 990; i++) {
        strbuf_printf(&src, "REMEMBER WHEN I SAID I'D KILL YOU LAST TALK TO THE HAND %d\n", i);
        strbuf_puts(&src, "BECAUSE I'M GOING TO SAY PLEASE @NO PROBLEMO\n");
    }
    strbuf_puts(&src, "I'LL BE BACK\n");
    for (i = 0; i < 990; i++) strbuf_puts(&src, "YOU HAVE NO RESPECT FOR LOGIC\n");
    strbuf_puts(&src, "HASTA LA VISTA, BABY\n");
    for (i = 989; i >= 0; i--) strbuf_printf(&want, "%d\n", i);
    m7_run_src(ts, env, "m7_deep", strbuf_cstr(&src), false, strbuf_cstr(&want), 0, NULL);
    /* 10^4 sequential blocks with a defer each, and a chain of 5000 labels
     * (forward gotos, each to the next label) */
    strbuf_init(&src, &env->a);
    strbuf_puts(&src, "HEY CHRISTMAS TREE g: i32\nIT'S SHOWTIME\n");
    for (i = 0; i < 10000; i++)
        strbuf_puts(&src, "BECAUSE I'M GOING TO SAY PLEASE @NO PROBLEMO\n"
                          "    REMEMBER WHEN I SAID I'D KILL YOU LAST IT'S TURBO TIME g\n"
                          "YOU HAVE NO RESPECT FOR LOGIC\n");
    strbuf_puts(&src, "SEE YOU AT THE PARTY l0\n");
    for (j = 0; j < 5000; j++)
        strbuf_printf(&src, "LET'S PARTY l%d\nIT'S TURBO TIME g\nSEE YOU AT THE PARTY l%d\n", j, j + 1);
    strbuf_puts(&src, "LET'S PARTY l5000\nTALK TO THE HAND g\nYOU HAVE BEEN TERMINATED\n");
    m7_run_src(ts, env, "m7_wide", strbuf_cstr(&src), false, "15000\n", 0, NULL);
}

int main(int argc, char **argv) {
    TestState ts = {0, 0, 0};
    Env env;
    bool pipeline = true;
    int i;
    for (i = 1; i < argc; i++)
        if (strcmp(argv[i], "--no-pipeline") == 0) pipeline = false;
    memset(&env, 0, sizeof env);
    env_init(&env);
    if (!env.have_cc) {
        printf("test_lower: note: no working C compiler or embedded runtime; skipping compile-and-run checks\n");
        ts.skipped++;
    } else if (!*env.san) {
        printf("test_lower: note: -fsanitize=undefined unavailable; programs run without UBSan\n");
    }
    test_dumps(&ts);
    test_add_local(&ts);
    test_c_shape(&ts, &env);
    test_run(&ts, &env);
    test_read_int(&ts, &env);
    test_matrix(&ts, &env);
    test_floats(&ts, &env);
    test_f2i(&ts, &env);
    CHECK(&ts, LIR_PANIC_ZERO_STEP == AR_PANIC_ZERO_STEP);
    if (pipeline) test_pipeline(&ts);
    if (pipeline && !getenv("TEST_LOWER_NO_M2_PIPELINE")) test_m2_pipeline(&ts, &env);
    if (pipeline && !getenv("TEST_LOWER_NO_M3_PIPELINE")) test_m3_pipeline(&ts, &env);
    test_m4_ctypes(&ts);
    if (pipeline && !getenv("TEST_LOWER_NO_M4_PIPELINE")) test_m4_pipeline(&ts, &env);
    test_m5_ctypes(&ts);
    test_m5_handbuilt(&ts, &env);
    test_m6_handbuilt(&ts, &env);
    if (pipeline && !getenv("TEST_LOWER_NO_M6_PIPELINE")) test_m6_pipeline(&ts, &env);
    if (pipeline && !getenv("TEST_LOWER_NO_M5_PIPELINE")) test_m5_pipeline(&ts, &env);
    test_m7_statics(&ts, &env);
    test_m7_panics(&ts, &env);
    if (pipeline && !getenv("TEST_LOWER_NO_M7_PIPELINE")) test_m7_pipeline(&ts, &env);
    if (ts.failures || getenv("TEST_LOWER_KEEP")) fprintf(stderr, "test_lower: test files kept in %s\n", env.dir);
    env_free(&env, ts.failures != 0 || getenv("TEST_LOWER_KEEP") != NULL);
    printf("test_lower: %d checks, %d failures\n", ts.checks, ts.failures);
    return ts.failures ? 1 : 0;
}
