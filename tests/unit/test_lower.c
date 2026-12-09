/* test_lower.c - unit tests for M1 lowering (src/lir/lower.c, lower_expr.c),
 * the LIR dump, C emission and the runtime (runtime/arnold_rt.c).
 *
 * The programs are built as HAND-ANNOTATED ASTs (exactly what sema_check
 * promises lowering, sema.h G1-G7), so lowering is tested independently of
 * the parser and sema. Every program also has its ArnoldC source text: the
 * builder takes its spans from that text, and test_pipeline() runs the same
 * text through parse_module + sema_check and requires the identical LIR.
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
    int rc;
    exe->path = NULL;
    strbuf_init(&out, &c->arena);
    CHECK(ts, emit_c_program(c, p, &out));
    if (vec_len(c->diag.diags)) fprintf(stderr, "%s: unexpected diagnostics:\n%s\n", name, all_diags(c));
    CHECK(ts, vec_len(c->diag.diags) == 0);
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
    b_main(b, 1);
    iff = s_if(b, 2, e_bool(b, 2, true));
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
    w(wt, 2, 1, "  branch (i32 1) L1 L2");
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
    CHECK(ts, strstr(c, "#line 29 \"prog.arnoldc\"\n    a_t2 = ((int32_t)((a_t1 > v_n)));\n") != NULL);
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
    /* integer operands of && / || are tested with != 0 */
    CHECK(ts, strstr(c, "a_t3 = ((int32_t)(((a_t2 != 0) && (v_b != 0))));\n") != NULL);
    CHECK(ts, strstr(c, "a_t4 = ((int32_t)(((a_t3 != 0) || (((int32_t)0LL) != 0))));\n") != NULL);
    compiler_free(&b.c);

    b_init(&b, "prog.arnoldc", READ_DISCARD_SRC);
    p = lower_built(ts, &b, &READ_DISCARD);
    {
        StrBuf out;
        strbuf_init(&out, &b.c.arena);
        CHECK(ts, emit_c_program(&b.c, p, &out));
        c = strbuf_cstr(&out);
    }
    CHECK(ts, strstr(c, "#line 5 \"prog.arnoldc\"\n    (void)ar_read_int(__FILE__, __LINE__);\n") != NULL);
    CHECK(ts, strstr(c, "#line 8 \"prog.arnoldc\"\n    a_t1 = ar_read_int(__FILE__, __LINE__);\n") != NULL);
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
    snprintf(want_panic, sizeof want_panic, "WHAT THE FUCK DID I DO WRONG: HE HAD TO SPLIT BY ZERO (prog.arnoldc:8)\n");
    run_expect(ts, env, &exe, "divz", "", "before\n", 1, want_panic);
    free_program(c);

    run_program(ts, env, &MODZ, &exe, &c);
    /* modulo by zero has its own text (I LET HIM GO, not HE HAD TO SPLIT) */
    snprintf(want_panic, sizeof want_panic, "WHAT THE FUCK DID I DO WRONG: I LET HIM GO BY ZERO (prog.arnoldc:8)\n");
    run_expect(ts, env, &exe, "modz", "", "before\n", 1, want_panic);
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
    static const char BAD[] = "WHAT THE FUCK DID I DO WRONG: bad numeric input (prog.arnoldc:6)\n";
    static const char EOI[] = "WHAT THE FUCK DID I DO WRONG: bad numeric input: end of input (prog.arnoldc:6)\n";
    static const char OOR[] = "WHAT THE FUCK DID I DO WRONG: bad numeric input: value out of range (prog.arnoldc:6)\n";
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
               "1\n", 1, "WHAT THE FUCK DID I DO WRONG: bad numeric input: end of input (prog.arnoldc:10)\n");
    run_expect(ts, env, &exe, "read2", "1 x",
               "1\n", 1, "WHAT THE FUCK DID I DO WRONG: bad numeric input (prog.arnoldc:10)\n");
    run_expect(ts, env, &exe, "read2", "1x 2", "", 1, BAD);
    free_program(c);

    run_program(ts, env, &READ_DISCARD, &exe, &c);
    run_expect(ts, env, &exe, "read_discard", "5 6", "6\n", 0, NULL);
    run_expect(ts, env, &exe, "read_discard", "5\n", "", 1,
               "WHAT THE FUCK DID I DO WRONG: bad numeric input: end of input (prog.arnoldc:8)\n");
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
    if (pipeline) test_pipeline(&ts);
    if (ts.failures || getenv("TEST_LOWER_KEEP")) fprintf(stderr, "test_lower: test files kept in %s\n", env.dir);
    env_free(&env, ts.failures != 0 || getenv("TEST_LOWER_KEEP") != NULL);
    printf("test_lower: %d checks, %d failures\n", ts.checks, ts.failures);
    return ts.failures ? 1 : 0;
}
