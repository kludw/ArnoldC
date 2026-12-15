/* test_fmt.c - unit tests for `arnoldc fmt` (src/tools/fmt*.c, the parser's
 * fmt trace in src/front/fmt_trace.c and parse*.c, AST_DUMP_NO_SPANS).
 * Owner: P1.
 *
 * In process (fmt_source on in-memory text): the edge cases of the layout
 * that the goldens under tests/fmt cannot hold (an empty file, a file with
 * only blanks, a missing final newline, NUL-free CR handling), the `-`
 * rule, --arnold's merge guard, refusals, the trace's line depths, and
 * --migrate's refusals. Through the real binary ($ARNOLDC, set by `make
 * unit`; skipped with a note otherwise): in-place atomic rewrite keeping
 * the permission bits, an unchanged file left alone, --check, --stdout,
 * standard input, several files with one broken, the exit statuses.
 */
#if !defined(_POSIX_C_SOURCE) || _POSIX_C_SOURCE < 200809L
#undef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE /* mkdtemp */
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "compiler.h"
#include "driver/cc.h"
#include "front/ast.h"
#include "front/fmt_trace.h"
#include "front/parse.h"
#include "tools/fmt.h"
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

/* fmt of `src` (len bytes) in `std` with `modes`; NULL when refused, with
 * the first error's code in *code (if code). Result: malloc'd. */
static char *fmt_ex(const char *src, size_t len, LangStd std, unsigned modes, char *code) {
    Compiler c;
    Options o;
    const SourceFile *s;
    StrBuf sb;
    char *r = NULL;
    options_init(&o);
    o.plain = true;
    o.color = COLOR_NEVER;
    o.std = std;
    compiler_init(&c, &o);
    s = source_add(&c.sources, "t.arnoldc", src, len);
    strbuf_init(&sb, &c.arena);
    if (code) code[0] = '\0';
    if (fmt_source(&c, s, modes, &sb)) {
        r = malloc(sb.len + 1);
        memcpy(r, sb.data ? sb.data : "", sb.len);
        r[sb.len] = '\0';
    } else if (code) {
        size_t i;
        for (i = 0; i < vec_len(c.diag.diags); i++)
            if (c.diag.diags[i]->severity == SEV_ERROR) {
                snprintf(code, 8, "%s", diag_info(c.diag.diags[i]->code)->id);
                break;
            }
    }
    compiler_free(&c);
    return r;
}

/* fmt of `len` bytes with `modes` (default dialect); the output length in
 * *olen. malloc'd; NULL when refused. */
static char *fmt_n(const char *src, size_t len, unsigned modes, size_t *olen) {
    Compiler c;
    Options o;
    const SourceFile *s;
    StrBuf sb;
    char *r = NULL;
    options_init(&o);
    o.plain = true;
    o.color = COLOR_NEVER;
    compiler_init(&c, &o);
    s = source_add(&c.sources, "t.arnoldc", src, len);
    strbuf_init(&sb, &c.arena);
    *olen = 0;
    if (fmt_source(&c, s, modes, &sb)) {
        r = malloc(sb.len + 1);
        memcpy(r, sb.data ? sb.data : "", sb.len);
        r[sb.len] = '\0';
        *olen = sb.len;
    }
    compiler_free(&c);
    return r;
}

static char *fmt_s(const char *src, unsigned modes) { return fmt_ex(src, strlen(src), STD_T2, modes, NULL); }

static void check_fmt(TestState *ts, const char *src, unsigned modes, const char *want) {
    char *got = fmt_s(src, modes), *again;
    CHECK_STR(ts, got, want);
    if (got) {
        again = fmt_s(got, modes); /* idempotent */
        CHECK_STR(ts, again, got);
        free(again);
    }
    free(got);
}

#define MAIN(body) "IT'S SHOWTIME\n" body "YOU HAVE BEEN TERMINATED\n"

/* ---- the layout --------------------------------------------------------------------------- */

static void test_files(TestState *ts) {
    char code[8];
    char *r;
    /* an empty file, blanks only, comments only: a module, formatted */
    check_fmt(ts, "", 0, "");
    check_fmt(ts, "  \n\t\n\n", 0, "");
    check_fmt(ts, "\n\n   // c\n\n\n// d   \n\n", 0, "// c\n\n// d\n");
    /* the final newline is added, extra ones removed, the BOM dropped */
    check_fmt(ts, "IT'S SHOWTIME\nYOU HAVE BEEN TERMINATED", 0, MAIN(""));
    check_fmt(ts, "\xEF\xBB\xBFIT'S SHOWTIME\r\nYOU HAVE BEEN TERMINATED\r\n\r\n\r\n", 0, MAIN(""));
    /* a CR inside a multi-line string literal is part of its value */
    r = fmt_s("IT'S SHOWTIME\r\nTALK TO THE HAND \"a\r\nb\"\r\nYOU HAVE BEEN TERMINATED\r\n", 0);
    CHECK_STR(ts, r, "IT'S SHOWTIME\n    TALK TO THE HAND \"a\r\nb\"\nYOU HAVE BEEN TERMINATED\n");
    free(r);
    /* a lone CR (whitespace to the lexer) disappears */
    check_fmt(ts, "IT'S SHOWTIME\nTALK TO THE HAND\r1\nYOU HAVE BEEN TERMINATED\n", 0,
              MAIN("    TALK TO THE HAND 1\n"));
    /* refusals: lexical and syntax errors, and E0108 is not one for fmt */
    {
        const char *lexbad = "IT'S SHOWTIME\nHEY CHRISTMAS TREE 1VAR\nYOU HAVE BEEN TERMINATED\n";
        r = fmt_ex(lexbad, strlen(lexbad), STD_T2, 0, code);
    }
    CHECK(ts, r == NULL);
    CHECK_STR(ts, code, "E0012");
    r = fmt_ex("IT'S SHOWTIME\n", 14, STD_T2, 0, code);
    CHECK(ts, r == NULL);
    CHECK_STR(ts, code, "E0103");
    /* t1: SHUT UP and symbols are not 1.x, so not formatted under --std=t1 */
    r = fmt_ex(MAIN("TALK TO THE HAND 1 + 2\n"), strlen(MAIN("TALK TO THE HAND 1 + 2\n")), STD_T1, 0, code);
    CHECK(ts, r == NULL);
    CHECK_STR(ts, code, "E0109");
    {
        /* review fix: a NUL byte in a comment is kept, in a SHUT UP comment
         * as in a // one (no comment is ever shortened) */
        static const char in[] = "IT'S SHOWTIME\nTALK TO THE HAND 1 SHUT UP ab\0cd\nTALK TO THE HAND 2 // ef\0gh\n"
                                 "YOU HAVE BEEN TERMINATED\n";
        static const char want[] = "IT'S SHOWTIME\n    TALK TO THE HAND 1 SHUT UP ab\0cd\n"
                                   "    TALK TO THE HAND 2 // ef\0gh\nYOU HAVE BEEN TERMINATED\n";
        size_t n = 0;
        r = fmt_n(in, sizeof in - 1, 0, &n);
        CHECK(ts, r != NULL && n == sizeof want - 1 && memcmp(r, want, n) == 0);
        free(r);
        /* --migrate never rewrites a form whose comments hold a NUL (its
         * edits are C strings): the chain stays, every byte kept */
        {
            static const char lin[] = "IT'S SHOWTIME\nHEY CHRISTMAS TREE a YOU SET US UP 1\nGET TO THE CHOPPER a\n"
                                      "HERE IS MY INVITATION a // x\0y\nGET UP 1\nENOUGH TALK\n"
                                      "YOU HAVE BEEN TERMINATED\n";
            static const char lwant[] = "IT'S SHOWTIME\n    HEY CHRISTMAS TREE a YOU SET US UP 1\n"
                                        "    GET TO THE CHOPPER a\n        HERE IS MY INVITATION a // x\0y\n"
                                        "        GET UP 1\n    ENOUGH TALK\nYOU HAVE BEEN TERMINATED\n";
            r = fmt_n(lin, sizeof lin - 1, FMT_MIGRATE, &n);
            CHECK(ts, r != NULL && n == sizeof lwant - 1 && memcmp(r, lwant, n) == 0);
            if (r && (n != sizeof lwant - 1 || memcmp(r, lwant, n) != 0)) fwrite(r, 1, n, stderr);
            free(r);
        }
    }
}

static void test_blanks(TestState *ts) {
    /* the `-` rule: a legacy negative atom, a folded literal and a binary
     * minus never trade places */
    check_fmt(ts,
              "LISTEN TO ME VERY CAREFULLY f\nI NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE a\n"
              "I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE b\nHASTA LA VISTA, BABY\n"
              "IT'S SHOWTIME\nHEY CHRISTMAS TREE a YOU SET US UP 1\nDO IT NOW f a -1\nDO IT NOW f(a -1, a-1)\n"
              "TALK TO THE HAND a - -1, - 1, -(1), a- 1\nYOU HAVE BEEN TERMINATED\n",
              0,
              "LISTEN TO ME VERY CAREFULLY f\n    I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE a\n"
              "    I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE b\nHASTA LA VISTA, BABY\n"
              "IT'S SHOWTIME\n    HEY CHRISTMAS TREE a YOU SET US UP 1\n    DO IT NOW f a -1\n"
              "    DO IT NOW f(a - 1, a - 1)\n    TALK TO THE HAND a - -1, - 1, -(1), a - 1\nYOU HAVE BEEN TERMINATED\n");
    /* glued symbols that would lex as one token keep a blank */
    check_fmt(ts, MAIN("HEY CHRISTMAS TREE x: i32\nHEY CHRISTMAS TREE p: *i32 YOU SET US UP &x\n"
                       "HEY CHRISTMAS TREE q: **i32 YOU SET US UP & &x\nTALK TO THE HAND **q\n"),
              0,
              MAIN("    HEY CHRISTMAS TREE x: i32\n    HEY CHRISTMAS TREE p: *i32 YOU SET US UP &x\n"
                   "    HEY CHRISTMAS TREE q: **i32 YOU SET US UP & &x\n    TALK TO THE HAND **q\n"));
    /* TRUST ME keeps its condition's blanks (the failure message quotes it) */
    check_fmt(ts, MAIN("TRUST ME 1+1==2,  \"math\"\n"), 0, MAIN("    TRUST ME 1+1==2, \"math\"\n"));
    /* runs of blanks inside a phrase collapse; the comma comes back */
    check_fmt(ts, "LISTEN TO ME   VERY CAREFULLY f\nHASTA LA VISTA BABY\n", 0,
              "LISTEN TO ME VERY CAREFULLY f\nHASTA LA VISTA, BABY\n");
}

static void test_arnold(TestState *ts) {
    /* every symbol in its parsed role */
    check_fmt(ts, MAIN("HEY CHRISTMAS TREE a: i32 YOU SET US UP 6\nHEY CHRISTMAS TREE p: *i32 YOU SET US UP &a\n"
                       "TALK TO THE HAND -a * *p - 1, !(a < 2), ~a & 3\n"),
              FMT_ARNOLD,
              MAIN("    HEY CHRISTMAS TREE a: i32 YOU SET US UP 6\n"
                   "    HEY CHRISTMAS TREE p: *i32 YOU SET US UP SARAH CONNOR a\n"
                   "    TALK TO THE HAND GET DOWN a YOU'RE FIRED OPEN YOUR MIND p GET DOWN 1, NOT TO BE (a YOU HIT "
                   "LIKE A VEGETARIAN 2), TONIGHT HELL FREEZES OVER a THEY WERE ALL BAD 3\n"));
    /* a replacement that would form a longer phrase with its neighbour
     * (`KNOCK KNOCK KNOCK`) keeps the symbol; a literal's `-` stays */
    check_fmt(ts, MAIN("HEY CHRISTMAS TREE KNOCK: bool YOU SET US UP @NO PROBLEMO\nTALK TO THE HAND KNOCK && -1 < 0\n"),
              FMT_ARNOLD,
              MAIN("    HEY CHRISTMAS TREE KNOCK: bool YOU SET US UP @NO PROBLEMO\n"
                   "    TALK TO THE HAND KNOCK && -1 YOU HIT LIKE A VEGETARIAN 0\n"));
    /* review fix: the lexer decides, not a phrase prefix - `I`, `IF`,
     * `DILLON` before a phrase start no phrase that completes, so the
     * symbols go; consecutive replacements see each other */
    check_fmt(ts, MAIN("HEY CHRISTMAS TREE I: i32 YOU SET US UP 2\nHEY CHRISTMAS TREE IF: i32 YOU SET US UP 2\n"
                       "HEY CHRISTMAS TREE DILLON: i32 YOU SET US UP 2\n"
                       "TALK TO THE HAND I > 1, IF <= 1, DILLON == 1, I - -I\n"),
              FMT_ARNOLD,
              MAIN("    HEY CHRISTMAS TREE I: i32 YOU SET US UP 2\n    HEY CHRISTMAS TREE IF: i32 YOU SET US UP 2\n"
                   "    HEY CHRISTMAS TREE DILLON: i32 YOU SET US UP 2\n"
                   "    TALK TO THE HAND I LET OFF SOME STEAM BENNET 1, IF I'M AN OBSOLETE DESIGN 1, DILLON YOU ARE "
                   "NOT YOU YOU ARE ME 1, I GET DOWN GET DOWN I\n"));
    /* review fix: a TRUST ME condition keeps its symbols (a failing
     * assertion prints it: fmt never changes a program's output) */
    check_fmt(ts, MAIN("HEY CHRISTMAS TREE a: i32 YOU SET US UP 5\nTRUST ME a > 6 && a != 5\nTALK TO THE HAND a > 6\n"),
              FMT_ARNOLD,
              MAIN("    HEY CHRISTMAS TREE a: i32 YOU SET US UP 5\n    TRUST ME a > 6 && a != 5\n"
                   "    TALK TO THE HAND a LET OFF SOME STEAM BENNET 6\n"));
}

static void test_migrate(TestState *ts) {
    char code[8];
    char *r;
    const char *bad = "IT'S SHOWTIME\nTALK TO THE HAND nope\nYOU HAVE BEEN TERMINATED\n";
    /* sema errors: refused */
    r = fmt_ex(bad, strlen(bad), STD_T2, FMT_MIGRATE, code);
    CHECK(ts, r == NULL);
    CHECK_STR(ts, code, "E0202");
    /* --std=t1: refused (the output is ArnoldC 2) */
    r = fmt_ex(MAIN(""), strlen(MAIN("")), STD_T1, FMT_MIGRATE, code);
    CHECK(ts, r == NULL);
    CHECK_STR(ts, code, "E0637");
    /* a chain: only the parentheses the grouping (and W0406) needs, with
     * --arnold on top (migrate first) */
    check_fmt(ts,
              MAIN("HEY CHRISTMAS TREE a\nYOU SET US UP 2\nGET TO THE CHOPPER a\nHERE IS MY INVITATION a\n"
                   "GET UP 3\nYOU'RE FIRED a\nLET OFF SOME STEAM BENNET 9\nKNOCK KNOCK a\n"
                   "CONSIDER THAT A DIVORCE 0\nENOUGH TALK\nTALK TO THE HAND a\n"),
              FMT_MIGRATE | FMT_ARNOLD,
              MAIN("    HEY CHRISTMAS TREE a YOU SET US UP 2\n    GET TO THE CHOPPER a HERE IS MY INVITATION "
                   "((a GET UP 3) YOU'RE FIRED a LET OFF SOME STEAM BENNET 9 KNOCK KNOCK a) CONSIDER THAT A "
                   "DIVORCE 0\n    TALK TO THE HAND a\n"));
    /* a void legacy method: no GIVE THESE PEOPLE AIR, no return added */
    check_fmt(ts,
              "LISTEN TO ME VERY CAREFULLY hi\nTALK TO THE HAND \"hi\"\nHASTA LA VISTA, BABY\n" MAIN("DO IT NOW hi\n"),
              FMT_MIGRATE,
              "LISTEN TO ME VERY CAREFULLY hi()\n    TALK TO THE HAND \"hi\"\nHASTA LA VISTA, BABY\n"
              MAIN("    DO IT NOW hi()\n"));
    /* review fix: a warning the original already has inside a form (W0205
     * on a parameter or a variable, W0504 on the first method of a module)
     * does not keep the form legacy */
    check_fmt(ts,
              "LISTEN TO ME VERY CAREFULLY twice\nI NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE thrice\n"
              "GIVE THESE PEOPLE AIR\nI'LL BE BACK thrice\nHASTA LA VISTA, BABY\n"
              "LISTEN TO ME VERY CAREFULLY thrice\nHEY CHRISTMAS TREE twice\nYOU SET US UP 3\n"
              "TALK TO THE HAND twice\nHASTA LA VISTA, BABY\n",
              FMT_MIGRATE,
              "LISTEN TO ME VERY CAREFULLY twice(thrice: i32) GIVE THESE PEOPLE AIR i32\n    I'LL BE BACK thrice\n"
              "HASTA LA VISTA, BABY\nLISTEN TO ME VERY CAREFULLY thrice()\n    HEY CHRISTMAS TREE twice YOU SET US UP 3\n"
              "    TALK TO THE HAND twice\nHASTA LA VISTA, BABY\n");
    /* review fix: a legacy call that has to stay (a variable has the
     * method's name) gets hexadecimal literals instead of W0005 ones */
    check_fmt(ts,
              "LISTEN TO ME VERY CAREFULLY f\nI NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE a\n"
              "I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE b\nTALK TO THE HAND a\nHASTA LA VISTA, BABY\n"
              MAIN("HEY CHRISTMAS TREE f\nYOU SET US UP 0\nDO IT NOW f -96181 40000\nDO IT NOW f 7 -32768\n"),
              FMT_MIGRATE,
              "LISTEN TO ME VERY CAREFULLY f(a: i32, b: i32)\n    TALK TO THE HAND a\nHASTA LA VISTA, BABY\n"
              MAIN("    HEY CHRISTMAS TREE f YOU SET US UP 0\n    DO IT NOW f -0x177B5 0x9C40\n"
                   "    DO IT NOW f 7 -32768\n"));
    {
        /* review fix: a chain too long for one line (E0111) is kept
         * without building the line, and a long chain is linear */
        StrBuf b;
        Arena a;
        char *out;
        size_t i, n = 0;
        arena_init(&a, 0);
        strbuf_init(&b, &a);
        strbuf_puts(&b, "IT'S SHOWTIME\nHEY CHRISTMAS TREE x YOU SET US UP 0\nGET TO THE CHOPPER x\n"
                        "HERE IS MY INVITATION 1\n");
        for (i = 0; i < 60000; i++) strbuf_puts(&b, "GET UP x\n");
        strbuf_puts(&b, "ENOUGH TALK\nYOU HAVE BEEN TERMINATED\n");
        out = fmt_n(b.data, b.len, FMT_MIGRATE, &n);
        CHECK(ts, out != NULL && strstr(out, "    GET TO THE CHOPPER x\n        HERE IS MY INVITATION 1\n") != NULL);
        free(out);
        arena_free(&a);
    }
}

/* ---- the trace ------------------------------------------------------------------------------ */

static int line_depth(const FmtTrace *tr, uint32_t lo) {
    size_t i;
    int d = -1;
    for (i = 0; i < vec_len(tr->lines); i++)
        if (tr->lines[i].lo == lo) d = tr->lines[i].depth;
    return d;
}

static void test_trace(TestState *ts) {
    Compiler c;
    Options o;
    FmtTrace tr;
    const char *src = "IT'S SHOWTIME\n"                               /* 0 */
                      "WHO IS YOUR DADDY AND WHAT DOES HE DO 1\n"     /* 14 */
                      "MY DADDY IS 1\n"                               /* 54 */
                      "TALK TO THE HAND 1\n"                          /* 68 */
                      "STOP WHINING\n"                                /* 87 */
                      "YOU HAVE BEEN TERMINATED\n";                   /* 100 */
    const SourceFile *s;
    options_init(&o);
    compiler_init(&c, &o);
    s = source_add(&c.sources, "t.arnoldc", src, strlen(src));
    memset(&tr, 0, sizeof tr);
    (void)parse_module_traced(&c, s, &tr);
    CHECK(ts, !diag_has_errors(&c.diag));
    CHECK(ts, line_depth(&tr, 0) == 0);
    CHECK(ts, line_depth(&tr, 14) == 1);
    CHECK(ts, line_depth(&tr, 54) == 2);
    CHECK(ts, line_depth(&tr, 68) == 3);
    CHECK(ts, line_depth(&tr, 87) == 1);
    CHECK(ts, line_depth(&tr, 100) == 0);
    compiler_free(&c);
}

/* ---- the command ---------------------------------------------------------------------------- */

static bool write_file(const char *path, const char *s) {
    FILE *f = fopen(path, "wb");
    if (!f) return false;
    fputs(s, f);
    return fclose(f) == 0;
}

static char *read_file(const char *path) {
    FILE *f = fopen(path, "rb");
    char *b;
    long n;
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    fseek(f, 0, SEEK_SET);
    b = malloc((size_t)n + 1);
    if (n > 0 && fread(b, 1, (size_t)n, f) != (size_t)n) n = 0;
    fclose(f);
    b[n] = '\0';
    return b;
}

static ProcResult sh(Compiler *c, const char *cmd) {
    const char *argv[4];
    ProcResult r;
    argv[0] = "/bin/sh";
    argv[1] = "-c";
    argv[2] = cmd;
    argv[3] = NULL;
    proc_run(c, argv, true, true, &r);
    return r;
}

#define UGLY "IT'S SHOWTIME\nTALK TO THE HAND 1+2\nYOU HAVE BEEN TERMINATED\n"
#define PRETTY "IT'S SHOWTIME\n    TALK TO THE HAND 1 + 2\nYOU HAVE BEEN TERMINATED\n"

static void test_cli(TestState *ts) {
    const char *bin = getenv("ARNOLDC"), *tdir = getenv("TMPDIR");
    char tmpl[512];
    char *dir, path[600], *got;
    Compiler c;
    Options o;
    ProcResult r;
    struct stat st;
    if (!bin || !*bin) {
        printf("test_fmt: note: $ARNOLDC not set, skipping the CLI tests\n");
        return;
    }
    snprintf(tmpl, sizeof tmpl, "%s/arnoldc-test-fmt-XXXXXX", tdir && *tdir && strlen(tdir) < 400 ? tdir : "/tmp");
    dir = mkdtemp(tmpl);
    CHECK(ts, dir != NULL);
    if (!dir) return;
    options_init(&o);
    compiler_init(&c, &o);
#define CMD(...) sh(&c, arena_printf(&c.arena, "cd '%s' && " __VA_ARGS__))
    snprintf(path, sizeof path, "%s/a.arnoldc", dir);
    CHECK(ts, write_file(path, UGLY));
    CHECK(ts, chmod(path, 0640) == 0);
    snprintf(path, sizeof path, "%s/b.arnoldc", dir);
    CHECK(ts, write_file(path, PRETTY));
    snprintf(path, sizeof path, "%s/c.arnoldc", dir);
    CHECK(ts, write_file(path, "IT'S SHOWTIME\n"));

    /* --check: names what would change, rewrites nothing, exit 1 */
    r = CMD("%s", dir, arena_printf(&c.arena, "'%s' fmt --check a.arnoldc b.arnoldc", bin));
    CHECK(ts, r.exited && r.exit_code == 1);
    CHECK_STR(ts, r.out, "a.arnoldc\n");
    r = CMD("%s", dir, arena_printf(&c.arena, "'%s' fmt --check b.arnoldc", bin));
    CHECK(ts, r.exited && r.exit_code == 0);
    /* --stdout prints, rewrites nothing */
    r = CMD("%s", dir, arena_printf(&c.arena, "'%s' fmt --stdout a.arnoldc", bin));
    CHECK(ts, r.exited && r.exit_code == 0);
    CHECK_STR(ts, r.out, PRETTY);
    snprintf(path, sizeof path, "%s/a.arnoldc", dir);
    got = read_file(path);
    CHECK_STR(ts, got, UGLY);
    free(got);
    /* standard input to standard output */
    r = CMD("%s", dir, arena_printf(&c.arena, "'%s' fmt < a.arnoldc", bin));
    CHECK(ts, r.exited && r.exit_code == 0);
    CHECK_STR(ts, r.out, PRETTY);
    r = CMD("%s", dir, arena_printf(&c.arena, "'%s' fmt - < a.arnoldc", bin));
    CHECK_STR(ts, r.out, PRETTY);
    /* in place, several files, one broken: the others are still rewritten,
     * the broken one is untouched and reported, exit 1 */
    r = CMD("%s", dir, arena_printf(&c.arena, "'%s' --plain fmt a.arnoldc c.arnoldc b.arnoldc", bin));
    CHECK(ts, r.exited && r.exit_code == 1);
    CHECK(ts, r.err && strstr(r.err, "E0103") != NULL);
    got = read_file(path);
    CHECK_STR(ts, got, PRETTY);
    free(got);
    CHECK(ts, stat(path, &st) == 0 && (st.st_mode & 07777) == 0640); /* permissions kept */
    snprintf(path, sizeof path, "%s/c.arnoldc", dir);
    got = read_file(path);
    CHECK_STR(ts, got, "IT'S SHOWTIME\n");
    free(got);
    /* no temporary file left behind */
    r = CMD("%s", dir, "ls -A | grep -c fmt- || true");
    CHECK_STR(ts, r.out, "0\n");
    /* a symbolic link: its target is rewritten, the link stays */
    snprintf(path, sizeof path, "%s/target.arnoldc", dir);
    CHECK(ts, write_file(path, UGLY));
    r = CMD("%s", dir, arena_printf(&c.arena, "ln -s target.arnoldc link.arnoldc && '%s' fmt link.arnoldc", bin));
    CHECK(ts, r.exited && r.exit_code == 0);
    got = read_file(path);
    CHECK_STR(ts, got, PRETTY);
    free(got);
    snprintf(path, sizeof path, "%s/link.arnoldc", dir);
    CHECK(ts, lstat(path, &st) == 0 && S_ISLNK(st.st_mode));
    /* usage errors exit 2 */
    r = CMD("%s", dir, arena_printf(&c.arena, "'%s' fmt --check --stdout a.arnoldc", bin));
    CHECK(ts, r.exited && r.exit_code == 2);
    /* exit audit: --std=t1 with --migrate is a usage error found before any
     * file is read (it used to be reported only after the file parsed, so a
     * modern file gave t1 E0109 errors and exit 1); the file is untouched */
    snprintf(path, sizeof path, "%s/modern.arnoldc", dir);
    CHECK(ts, write_file(path, UGLY));
    r = CMD("%s", dir, arena_printf(&c.arena, "'%s' --plain fmt --std=t1 --migrate modern.arnoldc", bin));
    CHECK(ts, r.exited && r.exit_code == 2);
    CHECK(ts, r.err && strstr(r.err, "error[E0637]") != NULL && strstr(r.err, "--std=t1") != NULL);
    CHECK(ts, r.err && strstr(r.err, "E0109") == NULL);
    got = read_file(path);
    CHECK_STR(ts, got, UGLY);
    free(got);
    /* a missing file: E0630, exit 1 */
    r = CMD("%s", dir, arena_printf(&c.arena, "'%s' --plain fmt nope.arnoldc", bin));
    CHECK(ts, r.exited && r.exit_code == 1);
    CHECK(ts, r.err && strstr(r.err, "E0630") != NULL);
#undef CMD
    sh(&c, arena_printf(&c.arena, "rm -rf '%s'", dir));
    compiler_free(&c);
}

int main(void) {
    TestState ts = {0, 0};
    test_files(&ts);
    test_blanks(&ts);
    test_arnold(&ts);
    test_migrate(&ts);
    test_trace(&ts);
    test_cli(&ts);
    printf("test_fmt: %d checks, %d failures\n", ts.checks, ts.failures);
    return ts.failures ? 1 : 0;
}
