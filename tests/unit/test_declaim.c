/* test_declaim.c - unit tests for src/tools/declaim.c (`arnoldc declaim`,
 * legacy `-declaim`).
 *
 *   - declaim_text: the exact utterances for a program using every M1
 *     statement (main and methods in source order, parameters, GIVE THESE
 *     PEOPLE AIR, declarations with and without YOU SET US UP, chains with
 *     operators, if/else, while, calls with MARS, read-int, return, strings
 *     with a raw newline, booleans, negative literals);
 *   - declaim_run with ARNOLDC_DECLAIM=txt writes <stem>.txt next to the
 *     input (and <input>.txt when there is no .arnoldc extension), never the
 *     input itself; an unknown ARNOLDC_DECLAIM value is E0637;
 *   - on macOS, the default voice (`say`) writes <stem>.aiff (skipped with a
 *     message when `say` is missing or fails, e.g. without audio services).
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
#include "diag/diag.h"
#include "front/ast.h"
#include "front/parse.h"
#include "tools/declaim.h"
#include "util/path.h"
#include "util/strbuf.h"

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

static const char PROGRAM[] =
    "IT'S SHOWTIME\n"
    "HEY CHRISTMAS TREE x\n"
    "YOU SET US UP -5\n"
    "HEY CHRISTMAS TREE y\n"
    "GET TO THE CHOPPER y\n"
    "HERE IS MY INVITATION x\n"
    "GET UP 2\n"
    "KNOCK KNOCK @NO PROBLEMO\n"
    "ENOUGH TALK\n"
    "BECAUSE I'M GOING TO SAY PLEASE y\n"
    "TALK TO THE HAND \"two\nlines\"\n"
    "BULLSHIT\n"
    "TALK TO THE HAND y\n"
    "YOU HAVE NO RESPECT FOR LOGIC\n"
    "BECAUSE I'M GOING TO SAY PLEASE @I LIED\n"
    "BULLSHIT\n"
    "YOU HAVE NO RESPECT FOR LOGIC\n"
    "STICK AROUND x\n"
    "GET YOUR ASS TO MARS x\n"
    "DO IT NOW add x 1\n"
    "CHILL\n"
    "GET YOUR ASS TO MARS y\n"
    "DO IT NOW\n"
    "I WANT TO ASK YOU A BUNCH OF QUESTIONS AND I WANT TO HAVE THEM ANSWERED IMMEDIATELY\n"
    "DO IT NOW shout\n"
    "YOU HAVE BEEN TERMINATED\n"
    "LISTEN TO ME VERY CAREFULLY add\n"
    "I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE a\n"
    "I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE b\n"
    "GIVE THESE PEOPLE AIR\n"
    "GET TO THE CHOPPER a\n"
    "HERE IS MY INVITATION a\n"
    "GET UP b\n"
    "ENOUGH TALK\n"
    "I'LL BE BACK a\n"
    "HASTA LA VISTA, BABY\n"
    "LISTEN TO ME VERY CAREFULLY shout\n"
    "I'LL BE BACK\n"
    "HASTA LA VISTA, BABY\n";

static const char EXPECTED[] =
    "IT'S SHOWTIME!\n"
    "HEY CHRISTMAS TREE x!\n"
    "YOU SET US UP -5!\n"
    "HEY CHRISTMAS TREE y!\n"
    "GET TO THE CHOPPER y!\n"
    "HERE IS MY INVITATION!\n"
    "x!\n"
    "GET UP!\n"
    "2!\n"
    "KNOCK KNOCK!\n"
    "NO PROBLEMO!\n"
    "ENOUGH TALK!\n"
    "BECAUSE I'M GOING TO SAY PLEASE!\n"
    "y!\n"
    "TALK TO THE HAND!\n"
    "two lines!\n"
    "BULLSHIT!\n"
    "TALK TO THE HAND!\n"
    "y!\n"
    "YOU HAVE NO RESPECT FOR LOGIC!\n"
    "BECAUSE I'M GOING TO SAY PLEASE!\n"
    "I LIED!\n"
    "YOU HAVE NO RESPECT FOR LOGIC!\n"
    "STICK AROUND!\n"
    "x!\n"
    "GET YOUR ASS TO MARS x!\n"
    "DO IT NOW add!\n"
    "x!\n"
    "1!\n"
    "CHILL!\n"
    "GET YOUR ASS TO MARS y!\n"
    "DO IT NOW!\n"
    "I WANT TO ASK YOU A BUNCH OF QUESTIONS AND I WANT TO HAVE THEM ANSWERED IMMEDIATELY!\n"
    "DO IT NOW shout!\n"
    "YOU HAVE BEEN TERMINATED!\n"
    "LISTEN TO ME VERY CAREFULLY add!\n"
    "I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE a!\n"
    "I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE b!\n"
    "GIVE THESE PEOPLE AIR!\n"
    "GET TO THE CHOPPER a!\n"
    "HERE IS MY INVITATION!\n"
    "a!\n"
    "GET UP!\n"
    "b!\n"
    "ENOUGH TALK!\n"
    "I'LL BE BACK!\n"
    "a!\n"
    "HASTA LA VISTA, BABY!\n"
    "LISTEN TO ME VERY CAREFULLY shout!\n"
    "I'LL BE BACK!\n"
    "HASTA LA VISTA, BABY!\n";

static void init_compiler(Compiler *c) {
    Options o;
    options_init(&o);
    o.plain = true;
    o.color = COLOR_NEVER;
    o.command = CMD_DECLAIM;
    compiler_init(c, &o);
}

static char *read_all(const char *path) {
    FILE *f = fopen(path, "rb");
    char *buf;
    long n;
    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END) != 0 || (n = ftell(f)) < 0 || fseek(f, 0, SEEK_SET) != 0) {
        fclose(f);
        return NULL;
    }
    buf = calloc((size_t)n + 1, 1);
    if (buf && n > 0 && fread(buf, 1, (size_t)n, f) != (size_t)n) {
        free(buf);
        buf = NULL;
    }
    fclose(f);
    return buf;
}

static bool write_all(const char *path, const char *text) {
    FILE *f = fopen(path, "wb");
    bool ok;
    if (!f) return false;
    ok = fwrite(text, 1, strlen(text), f) == strlen(text);
    return fclose(f) == 0 && ok;
}

static void test_text(TestState *ts) {
    Compiler c;
    const SourceFile *src;
    AstModule *m;
    StrBuf sb;
    init_compiler(&c);
    src = source_add(&c.sources, "prog.arnoldc", PROGRAM, sizeof PROGRAM - 1);
    m = parse_module(&c, src);
    CHECK(ts, !diag_has_errors(&c.diag));
    strbuf_init(&sb, &c.arena);
    declaim_text(&c, m, &sb);
    CHECK_STR(ts, strbuf_cstr(&sb), EXPECTED);
    compiler_free(&c);
}

/* Run declaim_command on `input` with ARNOLDC_DECLAIM=voice (NULL: unset).
 * Returns the exit status; *errors tells whether diagnostics were reported. */
static int run_command(const char *input, const char *voice, bool *errors) {
    Compiler c;
    int st;
    init_compiler(&c);
    c.opts.input_path = input;
    if (voice) setenv("ARNOLDC_DECLAIM", voice, 1);
    else unsetenv("ARNOLDC_DECLAIM");
    fflush(stdout);
    st = declaim_command(&c);
    *errors = diag_has_errors(&c.diag);
    if (c.temp_dir) { /* the text handed to `say`; driver_run would remove it */
        char p[1024];
        snprintf(p, sizeof p, "%s/declaim.txt", c.temp_dir);
        remove(p);
        rmdir(c.temp_dir);
    }
    compiler_free(&c);
    return st;
}

static void test_files(TestState *ts) {
    char tmpl[] = "/tmp/test_declaim.XXXXXX";
    char path[512], out[512];
    const char *dir;
    char *got;
    bool errors = false;
    const char *tmp = getenv("TMPDIR");
    char tbuf[512];
    if (tmp && *tmp && strlen(tmp) < 400) {
        size_t n = strlen(tmp);
        while (n > 1 && tmp[n - 1] == '/') n--;
        snprintf(tbuf, sizeof tbuf, "%.*s/test_declaim.XXXXXX", (int)n, tmp);
        dir = mkdtemp(tbuf);
    } else {
        dir = mkdtemp(tmpl);
    }
    CHECK(ts, dir != NULL);
    if (!dir) return;

    /* <stem>.txt next to the input */
    snprintf(path, sizeof path, "%s/hello.arnoldc", dir);
    CHECK(ts, write_all(path, PROGRAM));
    CHECK(ts, run_command(path, "txt", &errors) == 0);
    CHECK(ts, !errors);
    snprintf(out, sizeof out, "%s/hello.txt", dir);
    got = read_all(out);
    CHECK_STR(ts, got, EXPECTED);
    free(got);
    remove(out);

    /* no .arnoldc extension: <input>.txt; the input is untouched */
    snprintf(path, sizeof path, "%s/plain", dir);
    CHECK(ts, write_all(path, PROGRAM));
    CHECK(ts, run_command(path, "txt", &errors) == 0);
    snprintf(out, sizeof out, "%s/plain.txt", dir);
    got = read_all(out);
    CHECK_STR(ts, got, EXPECTED);
    free(got);
    got = read_all(path);
    CHECK_STR(ts, got, PROGRAM);
    free(got);
    remove(out);
    remove(path);

    /* bad voice name, missing file, parse error: status 1 with an error */
    snprintf(path, sizeof path, "%s/hello.arnoldc", dir);
    CHECK(ts, run_command(path, "bagpipes", &errors) == 1 && errors);
    snprintf(out, sizeof out, "%s/missing.arnoldc", dir);
    CHECK(ts, run_command(out, "txt", &errors) == 1 && errors);
    snprintf(out, sizeof out, "%s/broken.arnoldc", dir);
    CHECK(ts, write_all(out, "IT'S SHOWTIME\nTALK TO THE HAND\nYOU HAVE BEEN TERMINATED\n"));
    CHECK(ts, run_command(out, "txt", &errors) == 1 && errors);
    remove(out);
    snprintf(out, sizeof out, "%s/broken.txt", dir);
    CHECK(ts, access(out, F_OK) != 0);

#if defined(__APPLE__)
    /* the real voice, if this machine can speak */
    if (access("/usr/bin/say", X_OK) == 0) {
        snprintf(out, sizeof out, "%s/hello.aiff", dir);
        if (run_command(path, NULL, &errors) == 0 && access(out, F_OK) == 0) {
            struct stat st;
            CHECK(ts, stat(out, &st) == 0 && st.st_size > 0);
            remove(out);
        } else {
            fprintf(stderr, "test_declaim: note: `say` did not produce %s; fell back to text\n", out);
            snprintf(out, sizeof out, "%s/hello.txt", dir);
            remove(out);
        }
    }
#endif
    remove(path);
    rmdir(dir);
}

int main(void) {
    TestState ts = {0, 0};
    test_text(&ts);
    test_files(&ts);
    printf("test_declaim: %d checks, %d failures\n", ts.checks, ts.failures);
    return ts.failures ? 1 : 0;
}
