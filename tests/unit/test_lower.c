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
#include <unistd.h>

#include "compiler.h"
#include "diag/diag.h"
#include "driver/rtcache.h"
#include "emit/emit.h"
#include "front/ast.h"
#include "front/parse.h"
#include "lir/lir.h"
#include "sema/scope.h"
#include "sema/sema.h"
#include "sema/types.h"
#include "util/strbuf.h"
#include "util/vec.h"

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
                                   "%s %s -o probe probe.c arnold_rt.o 2>>rt.err && ./probe",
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
static const char *build(TestState *ts, Env *env, Compiler *c, const LProgram *p, const char *name, Exe *exe) {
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
    cmd = arena_printf(&env->a, "cd '%s' && %s -std=c11 -Wall -Wextra -Wpedantic -Werror -O2 %s -o '%s.exe' '%s.c' arnold_rt.o",
                       env->dir, env->cc, env->san, name, name);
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
    CHECK(ts, strstr(c, "#line 48 \"prog.arnoldc\"\n    return ((int32_t)1LL);\n}\n") != NULL);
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
    CHECK(ts, strstr(c, "    int32_t v_x = 0;\n    int32_t a_l1_x = 0;\n") != NULL);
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
    if (pipeline) test_pipeline(&ts);
    if (pipeline && !getenv("TEST_LOWER_NO_M2_PIPELINE")) test_m2_pipeline(&ts, &env);
    if (ts.failures || getenv("TEST_LOWER_KEEP")) fprintf(stderr, "test_lower: test files kept in %s\n", env.dir);
    env_free(&env, ts.failures != 0 || getenv("TEST_LOWER_KEEP") != NULL);
    printf("test_lower: %d checks, %d failures\n", ts.checks, ts.failures);
    return ts.failures ? 1 : 0;
}
