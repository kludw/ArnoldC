/* test_util.c - unit tests for src/util, src/front/source.c, src/diag and
 * src/compiler.c. No framework: CHECK records a failure and continues. */
#if !defined(_POSIX_C_SOURCE) || _POSIX_C_SOURCE < 200809L
#undef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE /* mkdtemp */
#endif

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "compiler.h"
#include "diag/diag.h"
#include "front/source.h"
#include "util/arena.h"
#include "util/intern.h"
#include "util/map.h"
#include "util/path.h"
#include "util/strbuf.h"
#include "util/utf8.h"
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

#define CHECK_STR(ts, got, want)                                                              \
    do {                                                                                      \
        const char *g_ = (got), *w_ = (want);                                                 \
        (ts)->checks++;                                                                       \
        if (!g_ || strcmp(g_, w_) != 0) {                                                     \
            (ts)->failures++;                                                                 \
            fprintf(stderr, "%s:%d: CHECK_STR failed\n--- got ---\n%s\n--- want ---\n%s\n---\n", \
                    __FILE__, __LINE__, g_ ? g_ : "(null)", w_);                              \
        }                                                                                     \
    } while (0)

/* ---------------------------------------------------------------- arena -- */
static void test_arena(TestState *ts) {
    Arena a;
    size_t i;
    char *p, *q;
    ArenaMark m;
    arena_init(&a, 256);
    for (i = 0; i < 1000; i++) {
        unsigned char *b = (unsigned char *)arena_alloc(&a, i % 37 + 1);
        size_t k;
        int zero = 1;
        CHECK(ts, ((uintptr_t)b % sizeof(max_align_t)) == 0 || ((uintptr_t)b % 16) == 0);
        for (k = 0; k < i % 37 + 1; k++) zero &= b[k] == 0;
        CHECK(ts, zero);
        memset(b, 0xAB, i % 37 + 1);
    }
    /* large allocation bigger than a chunk */
    p = (char *)arena_alloc(&a, 10000);
    CHECK(ts, p[0] == 0 && p[9999] == 0);
    /* aligned */
    p = (char *)arena_alloc_aligned(&a, 3, 64);
    CHECK(ts, ((uintptr_t)p % 64) == 0);
    /* realloc in place for the newest allocation */
    p = (char *)arena_alloc(&a, 8);
    memcpy(p, "abcdefg", 8);
    q = (char *)arena_realloc(&a, p, 8, 16);
    CHECK(ts, q == p);
    CHECK(ts, memcmp(q, "abcdefg", 8) == 0 && q[15] == 0);
    /* realloc of an older block copies */
    p = (char *)arena_alloc(&a, 4);
    memcpy(p, "xyz", 4);
    (void)arena_alloc(&a, 4);
    q = (char *)arena_realloc(&a, p, 4, 400);
    CHECK(ts, q != p && strcmp(q, "xyz") == 0 && q[399] == 0);
    CHECK_STR(ts, arena_strdup(&a, "hello"), "hello");
    CHECK_STR(ts, arena_strndup(&a, "hello", 3), "hel");
    CHECK_STR(ts, arena_printf(&a, "%s-%d-%05.1f", "x", 42, 2.5), "x-42-002.5");
    /* mark / reset */
    m = arena_mark(&a);
    for (i = 0; i < 100; i++) (void)arena_alloc(&a, 100);
    arena_reset_to(&a, m);
    p = (char *)arena_alloc(&a, 16);
    CHECK(ts, p[0] == 0 && p[15] == 0);
    CHECK(ts, ARENA_NEW(&a, double) != NULL);
    arena_free(&a);
    CHECK(ts, a.head == NULL);
}

/* ------------------------------------------------------------------ vec -- */
static void test_vec(TestState *ts) {
    Arena a;
    int *v = NULL;
    const char **sv = NULL;
    int more[3] = {7, 8, 9};
    size_t i;
    int ok = 1;
    arena_init(&a, 0);
    CHECK(ts, vec_len(v) == 0 && vec_empty(v));
    for (i = 0; i < 1000; i++) vec_push(&a, v, (int)i * 3);
    CHECK(ts, vec_len(v) == 1000);
    for (i = 0; i < 1000; i++) ok &= v[i] == (int)i * 3;
    CHECK(ts, ok);
    CHECK(ts, vec_last(v) == 2997);
    CHECK(ts, vec_pop(v) == 2997 && vec_len(v) == 999);
    vec_append(&a, v, more, 3);
    CHECK(ts, vec_len(v) == 1002 && v[999] == 7 && v[1001] == 9);
    vec_truncate(v, 2);
    CHECK(ts, vec_len(v) == 2 && v[1] == 3);
    vec_clear(v);
    CHECK(ts, vec_len(v) == 0 && vec_cap(v) >= 1002);
    vec_push(&a, sv, "a");
    vec_push(&a, sv, "b");
    CHECK(ts, vec_len(sv) == 2 && strcmp(sv[1], "b") == 0);
    CHECK(ts, ((uintptr_t)sv % sizeof(void *)) == 0);
    arena_free(&a);
}

/* ------------------------------------------------------------------ map -- */
static void test_map(TestState *ts) {
    Arena a;
    Map m;
    int keys[500];
    size_t i, n = 0, it = 0;
    uint64_t k;
    void *v;
    int ok = 1;
    arena_init(&a, 0);
    map_init(&m, &a);
    CHECK(ts, map_get(&m, &keys[0]) == NULL && !map_has(&m, &keys[0]));
    for (i = 0; i < 500; i++) CHECK(ts, map_put(&m, &keys[i], (void *)(uintptr_t)(i + 1)) == NULL);
    CHECK(ts, map_len(&m) == 500);
    for (i = 0; i < 500; i++) ok &= map_get(&m, &keys[i]) == (void *)(uintptr_t)(i + 1);
    CHECK(ts, ok);
    CHECK(ts, map_put(&m, &keys[7], (void *)(uintptr_t)99) == (void *)(uintptr_t)8);
    CHECK(ts, map_get(&m, &keys[7]) == (void *)(uintptr_t)99 && map_len(&m) == 500);
    /* stored NULL vs absent */
    map_put(&m, "lit", NULL);
    CHECK(ts, map_get_ex(&m, "lit", &v) && v == NULL);
    /* integer keys including 0 */
    CHECK(ts, !map_get_u64(&m, 0, &v));
    map_put_u64(&m, 0, (void *)(uintptr_t)5);
    CHECK(ts, map_get_u64(&m, 0, &v) && v == (void *)(uintptr_t)5);
    map_put_u64(&m, UINT64_MAX, (void *)(uintptr_t)6);
    CHECK(ts, map_get_u64(&m, UINT64_MAX, &v) && v == (void *)(uintptr_t)6);
    while (map_next(&m, &it, &k, &v)) n++;
    CHECK(ts, n == map_len(&m) && n == 503);
    CHECK(ts, hash_bytes("abc", 3) == hash_bytes("abc", 3) && hash_bytes("abc", 3) != hash_bytes("abd", 3));
    CHECK(ts, hash_combine(1, 2) != hash_combine(2, 1));
    arena_free(&a);
}

/* --------------------------------------------------------------- intern -- */
static void test_intern(TestState *ts) {
    Arena a;
    Interner in;
    char buf[32];
    StrId first[2000];
    size_t i;
    int ok = 1;
    StrId x, y, z, e1, e2, nul1, nul2;
    arena_init(&a, 0);
    interner_init(&in, &a);
    x = intern_cstr(&in, "HEY CHRISTMAS TREE");
    memcpy(buf, "HEY CHRISTMAS TREE", 19);
    y = intern(&in, buf, 18);
    z = intern_cstr(&in, "HEY CHRISTMAS TRE");
    CHECK(ts, x == y);
    CHECK(ts, x != z);
    CHECK(ts, x != buf);
    CHECK(ts, intern_len(x) == 18 && strcmp(x, "HEY CHRISTMAS TREE") == 0);
    e1 = intern(&in, "", 0);
    e2 = intern_cstr(&in, "");
    CHECK(ts, e1 == e2 && intern_len(e1) == 0 && e1[0] == '\0');
    nul1 = intern(&in, "a\0b", 3);
    nul2 = intern(&in, "a\0c", 3);
    CHECK(ts, nul1 != nul2 && intern_len(nul1) == 3 && nul1 == intern(&in, "a\0b", 3));
    CHECK(ts, nul1 != intern_cstr(&in, "a"));
    for (i = 0; i < 2000; i++) {
        snprintf(buf, sizeof buf, "name%zu", i);
        first[i] = intern_cstr(&in, buf);
    }
    for (i = 0; i < 2000; i++) {
        snprintf(buf, sizeof buf, "name%zu", i);
        ok &= intern_cstr(&in, buf) == first[i];
    }
    CHECK(ts, ok);
    CHECK(ts, intern_cstr(&in, "HEY CHRISTMAS TREE") == x); /* survives growth */
    arena_free(&a);
}

/* --------------------------------------------------------------- strbuf -- */
static void test_strbuf(TestState *ts) {
    Arena a;
    StrBuf sb;
    size_t i;
    arena_init(&a, 128);
    strbuf_init(&sb, &a);
    CHECK_STR(ts, strbuf_cstr(&sb), "");
    strbuf_puts(&sb, "IT'S");
    strbuf_push(&sb, ' ');
    strbuf_printf(&sb, "%s %d", "SHOWTIME", 1);
    CHECK_STR(ts, strbuf_cstr(&sb), "IT'S SHOWTIME 1");
    CHECK(ts, sb.len == 15);
    for (i = 0; i < 1000; i++) strbuf_printf(&sb, "%03zu", i % 1000);
    CHECK(ts, sb.len == 15 + 3000 && sb.data[sb.len] == '\0');
    CHECK(ts, memcmp(sb.data + 15 + 3 * 999, "999", 3) == 0);
    strbuf_clear(&sb);
    CHECK_STR(ts, strbuf_cstr(&sb), "");
    strbuf_repeat(&sb, '^', 4);
    CHECK_STR(ts, strbuf_cstr(&sb), "^^^^");
    strbuf_clear(&sb);
    strbuf_append_escaped(&sb, "a\"b\\c\nd\t?\?=\x01\xc3\xa4", 14, ESC_C);
    CHECK_STR(ts, strbuf_cstr(&sb), "a\\\"b\\\\c\\nd\\t\\?\\?=\\001\\303\\244");
    strbuf_clear(&sb);
    strbuf_append_escaped(&sb, "a\"\n\x01\xc3\xa4?", 7, ESC_JSON);
    CHECK_STR(ts, strbuf_cstr(&sb), "a\\\"\\n\\u0001\xc3\xa4?");
    strbuf_clear(&sb);
    strbuf_append_escaped(&sb, "\xc3\xa4\x01?", 4, ESC_SHOW);
    CHECK_STR(ts, strbuf_cstr(&sb), "\xc3\xa4\\001?");
    CHECK_STR(ts, strbuf_dup(&sb, &a), "\xc3\xa4\\001?");
    /* Invalid UTF-8 never reaches JSON (U+FFFD) or a terminal (\ooo); C1
     * controls are escaped for display. */
    strbuf_clear(&sb);
    strbuf_append_escaped(&sb, "a\xff\xc3\x1b\xe2\x82\xac", 7, ESC_JSON);
    CHECK_STR(ts, strbuf_cstr(&sb), "a\\ufffd\\ufffd\\u001b\xe2\x82\xac");
    strbuf_clear(&sb);
    strbuf_append_escaped(&sb, "a\xff\xc2\x9b\x1b\xe2\x82\xac", 8, ESC_SHOW);
    CHECK_STR(ts, strbuf_cstr(&sb), "a\\377\\302\\233\\033\xe2\x82\xac");
    /* path_for_argv: never an option, never a $PATH lookup */
    CHECK_STR(ts, path_for_argv(&a, "myprog"), "./myprog");
    CHECK_STR(ts, path_for_argv(&a, "-lfoo.c"), "./-lfoo.c");
    CHECK_STR(ts, path_for_argv(&a, "-x/y"), "./-x/y");
    CHECK_STR(ts, path_for_argv(&a, "dir/prog"), "dir/prog");
    CHECK_STR(ts, path_for_argv(&a, "/abs/-x"), "/abs/-x");
    arena_free(&a);
}

/* ----------------------------------------------------------------- utf8 -- */
static void test_utf8(TestState *ts) {
    uint32_t cp;
    size_t adv, bad = 0;
    char out[4];
    CHECK(ts, utf8_decode("A", 1, &cp, &adv) && cp == 'A' && adv == 1);
    CHECK(ts, utf8_decode("\xc3\xa4", 2, &cp, &adv) && cp == 0xE4 && adv == 2);
    CHECK(ts, utf8_decode("\xe2\x82\xac", 3, &cp, &adv) && cp == 0x20AC && adv == 3);
    CHECK(ts, utf8_decode("\xf0\x9f\x92\xaa", 4, &cp, &adv) && cp == 0x1F4AA && adv == 4);
    CHECK(ts, !utf8_decode("\xc0\x80", 2, &cp, &adv) && adv == 1);     /* overlong */
    CHECK(ts, !utf8_decode("\xe0\x80\x80", 3, &cp, &adv) && adv == 1); /* overlong */
    CHECK(ts, !utf8_decode("\xed\xa0\x80", 3, &cp, &adv));             /* surrogate */
    CHECK(ts, !utf8_decode("\xf4\x90\x80\x80", 4, &cp, &adv));         /* > U+10FFFF */
    CHECK(ts, !utf8_decode("\xf5\x80\x80\x80", 4, &cp, &adv));
    CHECK(ts, !utf8_decode("\xc3", 1, &cp, &adv) && adv == 1);         /* truncated */
    CHECK(ts, !utf8_decode("\x80", 1, &cp, &adv) && cp == 0x80);       /* lone continuation */
    CHECK(ts, utf8_valid("h\xc3\xa4llo", 6, NULL));
    CHECK(ts, !utf8_valid("ab\xe4" "cd", 5, &bad) && bad == 2); /* Latin-1 a-umlaut */
    CHECK(ts, utf8_count_columns("\xc3\xa4\xc3\xb6\xc3\xa4", 6) == 3);
    CHECK(ts, utf8_count_columns("a\xe4z", 3) == 3);
    CHECK(ts, utf8_column("\xc3\xa4x", 2) == 2);
    CHECK(ts, utf8_column("abc", 0) == 1);
    CHECK(ts, utf8_encode(0x20AC, out) == 3 && memcmp(out, "\xe2\x82\xac", 3) == 0);
    CHECK(ts, utf8_encode(0x1F4AA, out) == 4 && utf8_decode(out, 4, &cp, &adv) && cp == 0x1F4AA);
    CHECK(ts, utf8_encode(0xD800, out) == 0 && utf8_encode(0x110000, out) == 0);
}

/* ----------------------------------------------------------------- path -- */
static void test_path(TestState *ts, const char *tmpdir) {
    Arena a;
    char *f1, *f2, *dir;
    FILE *fp;
    arena_init(&a, 0);
    CHECK(ts, path_is_absolute("/x") && !path_is_absolute("x"));
    CHECK_STR(ts, path_join(&a, "a", "b"), "a/b");
    CHECK_STR(ts, path_join(&a, "a/", "b"), "a/b");
    CHECK_STR(ts, path_join(&a, "a", "/b"), "/b");
    CHECK_STR(ts, path_join(&a, "", "b"), "b");
    CHECK_STR(ts, path_normalize(&a, "a//b/./c/"), "a/b/c");
    CHECK_STR(ts, path_normalize(&a, "a/b/../../c"), "c");
    CHECK_STR(ts, path_normalize(&a, "../a/../../b"), "../../b");
    CHECK_STR(ts, path_normalize(&a, "/../x"), "/x");
    CHECK_STR(ts, path_normalize(&a, "/"), "/");
    CHECK_STR(ts, path_normalize(&a, ""), ".");
    CHECK_STR(ts, path_normalize(&a, "a/.."), ".");
    CHECK_STR(ts, path_normalize(&a, "./std/io"), "std/io");
    CHECK_STR(ts, path_basename("dir/hello.arnoldc"), "hello.arnoldc");
    CHECK_STR(ts, path_basename("hello"), "hello");
    CHECK_STR(ts, path_dirname(&a, "dir/sub/x"), "dir/sub");
    CHECK_STR(ts, path_dirname(&a, "x"), ".");
    CHECK_STR(ts, path_dirname(&a, "/x"), "/");
    CHECK_STR(ts, path_extension("dir/hello.arnoldc"), ".arnoldc");
    CHECK_STR(ts, path_extension("dir.d/hello"), "");
    CHECK_STR(ts, path_extension(".profile"), "");
    CHECK_STR(ts, path_extension("a.tar.gz"), ".gz");
    CHECK(ts, path_has_extension("x.arnoldc", ".arnoldc") && !path_has_extension("x.arnoldc.c", ".arnoldc"));
    CHECK_STR(ts, path_strip_extension(&a, "dir/hello.arnoldc"), "dir/hello");
    CHECK_STR(ts, path_strip_extension(&a, "dir.d/prog"), "dir.d/prog");
    /* filesystem helpers */
    dir = path_join(&a, tmpdir, "p/q/r");
    CHECK(ts, path_mkdir_p(&a, dir, false) && path_is_dir(dir));
    f1 = path_join(&a, dir, "prog");
    fp = fopen(f1, "w");
    CHECK(ts, fp != NULL);
    if (fp) fclose(fp);
    f2 = path_join(&a, tmpdir, "p/q/../q/r/prog");
    CHECK(ts, path_exists(f1) && !path_is_dir(f1));
    CHECK(ts, path_same_file(f1, f2));
    CHECK(ts, !path_same_file(f1, dir));
    CHECK(ts, !path_same_file(f1, path_join(&a, dir, "missing")));
    arena_free(&a);
}

/* --------------------------------------------------------------- source -- */
/* M8: SourceFile.col_marks (column checkpoints on long lines, found by
 * fuzzing) must give exactly the column a scan from the line start gives,
 * at every offset: ASCII, multi-byte and invalid UTF-8, short and long
 * lines, a final line without a newline. */
static void test_source_col_marks(TestState *ts) {
    Arena a;
    SourceMap sm;
    const SourceFile *f;
    char *text;
    size_t n = 0, cap = 9000, i;
    unsigned seed = 12345u;
    bool ok = true;
    arena_init(&a, 0);
    text = malloc(cap);
    if (!text) abort();
    while (n + 8 < cap) {
        unsigned r;
        seed = seed * 1103515245u + 12345u;
        r = (seed >> 16) % 100u;
        if (r < 60) text[n++] = 'A';
        else if (r < 75) { text[n++] = (char)0xC3; text[n++] = (char)0xA4; }
        else if (r < 85) { text[n++] = (char)0xE2; text[n++] = (char)0x80; text[n++] = (char)0x9C; }
        else if (r < 92) text[n++] = (char)0xC3; /* truncated sequence */
        else if (r < 97) text[n++] = (char)0x80; /* stray continuation */
        else if (r < 98) text[n++] = '\n';
        else { text[n++] = (char)0xF0; text[n++] = (char)0x9F; text[n++] = (char)0x92; text[n++] = (char)0xAA; }
    }
    source_map_init(&sm, &a);
    f = source_add(&sm, "long.arnoldc", text, n);
    CHECK(ts, vec_len(f->col_marks) > 0);
    for (i = 0; i <= f->len && ok; i++) {
        LineCol lc = source_line_col(f, (uint32_t)i);
        uint32_t start = f->line_starts[lc.line - 1];
        if (lc.col != utf8_column(f->text + start, i - start)) {
            fprintf(stderr, "col_marks: offset %zu: column %u, expected %u\n", i, lc.col,
                    utf8_column(f->text + start, i - start));
            ok = false;
        }
    }
    CHECK(ts, ok);
    free(text);
    arena_free(&a);
}

static void test_source(TestState *ts, const char *tmpdir) {
    Arena a;
    SourceMap sm;
    SourceFile *f;
    LineCol lc;
    size_t len;
    const char *t;
    int err = 0;
    char *path;
    FILE *fp;
    static const char crlf[] = "\xEF\xBB\xBFIT'S SHOWTIME\r\nTALK TO THE HAND \"h\xc3\xa4llo\"\r\nYOU HAVE BEEN TERMINATED";
    arena_init(&a, 0);
    source_map_init(&sm, &a);
    f = source_add(&sm, "t.arnoldc", crlf, sizeof crlf - 1);
    CHECK(ts, f->id == 1 && source_get(&sm, 1) == f && source_get(&sm, 0) == NULL && source_get(&sm, 2) == NULL);
    CHECK(ts, f->had_bom && f->had_crlf);
    CHECK_STR(ts, f->text, "IT'S SHOWTIME\nTALK TO THE HAND \"h\xc3\xa4llo\"\nYOU HAVE BEEN TERMINATED");
    CHECK(ts, f->len == strlen(f->text));
    CHECK(ts, f->line_count == 3);
    lc = source_line_col(f, 0);
    CHECK(ts, lc.line == 1 && lc.col == 1);
    lc = source_line_col(f, 13); /* the '\n' ending line 1 */
    CHECK(ts, lc.line == 1 && lc.col == 14);
    lc = source_line_col(f, 14);
    CHECK(ts, lc.line == 2 && lc.col == 1);
    lc = source_line_col(f, 14 + 21); /* byte after the 2-byte a-umlaut: 'l' */
    CHECK(ts, lc.line == 2 && lc.col == 21);
    lc = source_line_col(f, f->len); /* end of file, no final newline */
    CHECK(ts, lc.line == 3 && lc.col == 25);
    t = source_line_text(f, 3, &len);
    CHECK(ts, t && len == 24 && memcmp(t, "YOU HAVE BEEN TERMINATED", 24) == 0);
    t = source_line_text(f, 1, &len);
    CHECK(ts, t && len == 13);
    CHECK(ts, source_line_text(f, 4, &len) == NULL && source_line_text(f, 0, &len) == NULL);
    /* trailing newline -> empty last line; lone CR kept; empty file */
    f = source_add(&sm, "u.arnoldc", "a\rb\n", 4);
    CHECK(ts, f->id == 2 && !f->had_bom && !f->had_crlf && f->len == 4 && f->line_count == 2);
    CHECK(ts, source_line_of(f, 4) == 2 && source_line_text(f, 2, &len) != NULL && len == 0);
    f = source_add(&sm, "empty.arnoldc", "", 0);
    CHECK(ts, f->len == 0 && f->line_count == 1 && f->text[0] == '\0');
    lc = source_line_col(f, 0);
    CHECK(ts, lc.line == 1 && lc.col == 1);
    f = source_add(&sm, "bomonly", "\xEF\xBB\xBF", 3);
    CHECK(ts, f->had_bom && f->len == 0);
    /* load from disk */
    path = path_join(&a, tmpdir, "load.arnoldc");
    fp = fopen(path, "wb");
    CHECK(ts, fp != NULL);
    if (fp) {
        fputs("X\r\nY", fp);
        fclose(fp);
    }
    f = source_load(&sm, path, &err);
    CHECK(ts, f && err == 0 && f->len == 3 && strcmp(f->text, "X\nY") == 0 && f->had_crlf);
    CHECK(ts, source_count(&sm) == 5);
    f = source_load(&sm, path_join(&a, tmpdir, "nope.arnoldc"), &err);
    CHECK(ts, f == NULL && err == ENOENT);
    f = source_load(&sm, tmpdir, &err);
    CHECK(ts, f == NULL && err == EISDIR);
    CHECK(ts, span_join(span_make(1, 5, 7), span_make(1, 2, 6)).lo == 2 && span_join(span_make(1, 5, 7), span_make(1, 2, 6)).hi == 7);
    CHECK(ts, span_join(span_none(), span_make(1, 2, 3)).file == 1);
    arena_free(&a);
}

/* ----------------------------------------------------------------- diag -- */
static char *render_one(DiagEngine *e, Diagnostic *d, bool json) {
    StrBuf sb;
    strbuf_init(&sb, e->arena);
    if (json) diag_render_json(e, d, &sb);
    else diag_render_human(e, d, &sb, false);
    return (char *)strbuf_cstr(&sb);
}

static char *read_stream(Arena *a, FILE *fp) {
    StrBuf sb;
    char buf[512];
    size_t n;
    strbuf_init(&sb, a);
    rewind(fp);
    while ((n = fread(buf, 1, sizeof buf, fp)) > 0) strbuf_append(&sb, buf, n);
    return (char *)strbuf_cstr(&sb);
}

static void test_diag(TestState *ts) {
    Arena a;
    SourceMap sm;
    DiagEngine e;
    SourceFile *f, *g;
    Diagnostic *d;
    DiagCode code;
    FILE *fp;
    char *out;
    uint32_t base;
    static const char prog[] = "IT'S SHOWTIME\nTALK TO THE HAND \"hi\nYOU HAVE BEEN TERMINATED\n";
    static const char score[] =
        "\n\n\n\n\n\n\n\nHEY CHRISTMAS TREE score: i64\n\n\n\n\n"
        "    GET TO THE CHOPPER score HERE IS MY INVITATION \"42\"\n";
    arena_init(&a, 0);
    source_map_init(&sm, &a);
    diag_init(&e, &a, &sm);
    f = source_add(&sm, "t.arnoldc", prog, sizeof prog - 1);

    /* info table */
    CHECK(ts, diag_info(DIAG_E0003)->severity == SEV_ERROR);
    CHECK_STR(ts, diag_info(DIAG_W0002)->id, "W0002");
    CHECK_STR(ts, diag_info(DIAG_W0002)->flag, "missing-comma");
    CHECK(ts, diag_code_from_id("E0199", &code) && code == DIAG_E0199);
    CHECK(ts, !diag_code_from_id("E9999", &code));
    CHECK(ts, diag_code_from_flag("invalid-utf8", &code) && code == DIAG_W0004);
    CHECK(ts, diag_info(DIAG_CODE_COUNT) == NULL);

    /* error with help + fix-it, human */
    d = diag_report(&e, DIAG_E0007, span_make(f->id, 31, 34), "unterminated string literal");
    CHECK(ts, d != NULL && e.error_count == 1);
    diag_primary_label(&e, d, "string starts here");
    diag_help(&e, d, "close it with `%s`", "\"");
    diag_fixit(&e, d, span_make(f->id, 34, 34), "\"");
    CHECK_STR(ts, render_one(&e, d, false),
              "t.arnoldc:2:18: error[E0007]: unterminated string literal\n"
              "   2 | TALK TO THE HAND \"hi\n"
              "     |                  ^^^ string starts here\n"
              "   = help: close it with `\"`\n"
              "   = fix-it: insert `\\\"` at t.arnoldc:2:21\n");
    CHECK_STR(ts, render_one(&e, d, true),
              "{\"code\":\"E0007\",\"severity\":\"error\",\"file\":\"t.arnoldc\",\"line\":2,\"col\":18,"
              "\"end\":{\"line\":2,\"col\":21},\"message\":\"unterminated string literal\","
              "\"labels\":[{\"file\":\"t.arnoldc\",\"line\":2,\"col\":18,\"end\":{\"line\":2,\"col\":21},"
              "\"primary\":true,\"message\":\"string starts here\"}],"
              "\"notes\":[{\"kind\":\"help\",\"message\":\"close it with `\\\"`\",\"file\":null,\"line\":0,\"col\":0}],"
              "\"fixits\":[{\"file\":\"t.arnoldc\",\"line\":2,\"col\":21,\"end\":{\"line\":2,\"col\":21},"
              "\"replacement\":\"\\\"\"}]}\n");

    /* the §7 example layout: secondary label + note on another file position */
    g = source_add(&sm, "score.arnoldc", score, sizeof score - 1);
    base = g->line_starts[13];
    d = diag_report(&e, DIAG_E0101, span_make(g->id, base + 51, base + 55), "cannot assign `str` to `i64`");
    diag_primary_label(&e, d, "this is `str`");
    diag_label(&e, d, span_make(g->id, base + 23, base + 28), "this is `i64`");
    diag_note(&e, d, span_make(g->id, g->line_starts[8] + 19, g->line_starts[8] + 24), "`score` declared here");
    diag_help(&e, d, "parse it: `str.parse_int(\"42\")`");
    CHECK_STR(ts, render_one(&e, d, false),
              "score.arnoldc:14:52: error[E0101]: cannot assign `str` to `i64`\n"
              "   14 |     GET TO THE CHOPPER score HERE IS MY INVITATION \"42\"\n"
              "      |                        -----                       ^^^^ this is `str`\n"
              "      |                        |\n"
              "      |                        this is `i64`\n"
              "   = note: `score` declared here: score.arnoldc:9:20\n"
              "   = help: parse it: `str.parse_int(\"42\")`\n");
    /* primary LEFT of a labelled secondary (W0406's layout): the inline text
     * is the rightmost mark's, the primary's hangs from its own connector */
    d = diag_report(&e, DIAG_E0101, span_make(g->id, base + 23, base + 28), "left primary");
    diag_primary_label(&e, d, "this is `i64`");
    diag_label(&e, d, span_make(g->id, base + 51, base + 55), "this is `str`");
    CHECK_STR(ts, render_one(&e, d, false),
              "score.arnoldc:14:24: error[E0101]: left primary\n"
              "   14 |     GET TO THE CHOPPER score HERE IS MY INVITATION \"42\"\n"
              "      |                        ^^^^^                       ---- this is `str`\n"
              "      |                        |\n"
              "      |                        this is `i64`\n");

    /* label on another line, empty span at end of line, tabs, no file */
    d = diag_report(&e, DIAG_E0103, span_make(f->id, 14, 30), "TALK TO THE HAND never ends");
    diag_label(&e, d, span_make(f->id, 0, 13), "opened here");
    diag_fixit(&e, d, span_make(f->id, 14, 30), "");
    diag_fixit(&e, d, span_make(f->id, 0, 4), "IT IS");
    CHECK_STR(ts, render_one(&e, d, false),
              "t.arnoldc:2:1: error[E0103]: TALK TO THE HAND never ends\n"
              "   2 | TALK TO THE HAND \"hi\n"
              "     | ^^^^^^^^^^^^^^^^\n"
              "   1 | IT'S SHOWTIME\n"
              "     | ------------- opened here\n"
              "   = fix-it: remove `TALK TO THE HAND`\n"
              "   = fix-it: replace `IT'S` with `IT IS`\n");
    d = diag_report(&e, DIAG_E0633, span_none(), "no C compiler found");
    diag_help(&e, d, "run `xcode-select --install`");
    CHECK_STR(ts, render_one(&e, d, false),
              "arnoldc: error[E0633]: no C compiler found\n"
              "   = help: run `xcode-select --install`\n");
    CHECK_STR(ts, render_one(&e, d, true),
              "{\"code\":\"E0633\",\"severity\":\"error\",\"file\":null,\"line\":0,\"col\":0,\"end\":null,"
              "\"message\":\"no C compiler found\",\"labels\":[],"
              "\"notes\":[{\"kind\":\"help\",\"message\":\"run `xcode-select --install`\",\"file\":null,\"line\":0,\"col\":0}],"
              "\"fixits\":[]}\n");
    {
        SourceFile *h = source_add(&sm, "tab.arnoldc", "\tX \xe4 Y\n", 7);
        d = diag_report(&e, DIAG_W0004, span_make(h->id, 3, 4), "invalid UTF-8");
        CHECK(ts, d && d->severity == SEV_WARNING && e.warning_count == 1);
        CHECK_STR(ts, render_one(&e, d, false),
                  "tab.arnoldc:1:4: warning[W0004]: invalid UTF-8\n"
                  "   1 |     X \xEF\xBF\xBD Y\n"
                  "     |       ^\n");
        d = diag_report(&e, DIAG_E0102, span_make(h->id, 6, 6), "at end of line");
        CHECK_STR(ts, render_one(&e, d, false),
                  "tab.arnoldc:1:7: error[E0102]: at end of line\n"
                  "   1 |     X \xEF\xBF\xBD Y\n"
                  "     |          ^\n");
    }
    {
        /* M8 exit audit: a line wider than 200 cells is shown as a window
         * of 160 cells, 40 before the primary mark, cut with `...`; marks
         * outside it point at the `...` on their side */
        char line[402];
        SourceFile *h;
        StrBuf want;
        memset(line, 'x', 100);
        memcpy(line + 100, "PRIMARY", 7);
        memset(line + 107, 'y', 293);
        line[400] = '\n';
        line[401] = '\0';
        h = source_add(&sm, "long.arnoldc", line, 401);
        d = diag_report(&e, DIAG_E0006, span_make(h->id, 100, 107), "long line");
        diag_primary_label(&e, d, "here");
        diag_label(&e, d, span_make(h->id, 0, 5), "left");
        diag_label(&e, d, span_make(h->id, 390, 395), "right");
        strbuf_init(&want, &a);
        strbuf_puts(&want, "long.arnoldc:1:101: error[E0006]: long line\n   1 | ...");
        strbuf_repeat(&want, 'x', 40);
        strbuf_puts(&want, "PRIMARY");
        strbuf_repeat(&want, 'y', 113);
        strbuf_puts(&want, "...\n     | ---");
        strbuf_repeat(&want, ' ', 40);
        strbuf_puts(&want, "^^^^^^^");
        strbuf_repeat(&want, ' ', 113);
        strbuf_puts(&want, "--- right\n     | |");
        strbuf_repeat(&want, ' ', 42);
        strbuf_puts(&want, "|\n     | |");
        strbuf_repeat(&want, ' ', 42);
        strbuf_puts(&want, "here\n     | |\n     | left\n");
        CHECK_STR(ts, render_one(&e, d, false), strbuf_cstr(&want));
        /* a line of exactly 200 cells is shown whole */
        line[200] = '\n';
        h = source_add(&sm, "edge.arnoldc", line, 201);
        d = diag_report(&e, DIAG_E0006, span_make(h->id, 199, 200), "edge");
        out = render_one(&e, d, false);
        CHECK(ts, strstr(out, "...") == NULL && strstr(out, "PRIMARYyyy") != NULL);
        /* the window stops at the end of the line */
        line[200] = 'y';
        h = source_add(&sm, "end.arnoldc", line, 401);
        d = diag_report(&e, DIAG_E0006, span_make(h->id, 399, 400), "end");
        out = render_one(&e, d, false);
        CHECK(ts, strstr(out, "   1 | ...y") != NULL && strstr(out, "y\n     |") != NULL);
        CHECK(ts, strstr(out, "y...") == NULL);
        /* fuzz finding: two labelled marks left of the window share the
         * `...` cell; their connectors share one '|' (the padding before a
         * second mark at the same cell used to be -1 bytes) */
        line[200] = 'y';
        h = source_add(&sm, "two.arnoldc", line, 401);
        d = diag_report(&e, DIAG_E0006, span_make(h->id, 100, 107), "two left");
        diag_primary_label(&e, d, "here");
        diag_label(&e, d, span_make(h->id, 0, 5), "left one");
        diag_label(&e, d, span_make(h->id, 10, 15), "left two");
        out = render_one(&e, d, false);
        CHECK(ts, strstr(out, "\n     | left one\n") != NULL || strstr(out, "\n     | left two\n") != NULL);
        CHECK(ts, strstr(out, "left one") != NULL && strstr(out, "left two") != NULL && strstr(out, "here") != NULL);
        CHECK(ts, strlen(out) < 2000);
    }

    /* -W flags, -Werror */
    CHECK(ts, diag_apply_wflag(&e, "no-missing-comma"));
    CHECK(ts, !diag_is_enabled(&e, DIAG_W0002));
    CHECK(ts, diag_report(&e, DIAG_W0002, span_none(), "x") == NULL);
    CHECK(ts, diag_apply_wflag(&e, "missing-comma") && diag_is_enabled(&e, DIAG_W0002));
    CHECK(ts, !diag_apply_wflag(&e, "no-such-warning") && !diag_apply_wflag(&e, "no-"));
    diag_set_enabled(&e, DIAG_E0003, false); /* errors cannot be disabled */
    CHECK(ts, diag_is_enabled(&e, DIAG_E0003));
    CHECK(ts, diag_apply_wflag(&e, "error") && e.werror);
    {
        uint32_t before = e.error_count;
        d = diag_report(&e, DIAG_W0002, span_make(f->id, 0, 4), "missing comma");
        CHECK(ts, d && d->severity == SEV_ERROR && e.error_count == before + 1);
        CHECK(ts, strncmp(render_one(&e, d, false), "t.arnoldc:1:1: error[W0002]: missing comma\n", 43) == 0);
    }
    CHECK(ts, diag_apply_wflag(&e, "no-error") && !e.werror);
    CHECK(ts, diag_has_errors(&e) && !diag_should_stop(&e));

    /* flush: banner once before the first error; plain mode; JSON lines */
    fp = tmpfile();
    CHECK(ts, fp != NULL);
    if (fp) {
        DiagEngine e2;
        diag_init(&e2, &a, &sm);
        diag_report(&e2, DIAG_W0004, span_make(f->id, 0, 1), "first a warning");
        diag_report(&e2, DIAG_E0006, span_make(f->id, 0, 1), "then an error");
        diag_report(&e2, DIAG_E0006, span_make(f->id, 1, 2), "and another");
        diag_flush(&e2, fp);
        diag_flush(&e2, fp); /* nothing new: no output */
        out = read_stream(&a, fp);
        CHECK_STR(ts, out,
                  "t.arnoldc:1:1: warning[W0004]: first a warning\n"
                  "   1 | IT'S SHOWTIME\n"
                  "     | ^\n"
                  DIAG_BANNER "\n"
                  "t.arnoldc:1:1: error[E0006]: then an error\n"
                  "   1 | IT'S SHOWTIME\n"
                  "     | ^\n"
                  "t.arnoldc:1:2: error[E0006]: and another\n"
                  "   1 | IT'S SHOWTIME\n"
                  "     |  ^\n");
        fclose(fp);
    }
    fp = tmpfile();
    if (fp) {
        DiagEngine e3;
        diag_init(&e3, &a, &sm);
        e3.render.plain = true;
        e3.error_limit = 2;
        CHECK(ts, diag_report(&e3, DIAG_E0006, span_none(), "one") != NULL);
        CHECK(ts, diag_report(&e3, DIAG_E0006, span_none(), "two") != NULL);
        CHECK(ts, diag_report(&e3, DIAG_E0006, span_none(), "three") == NULL);
        CHECK(ts, diag_should_stop(&e3) && e3.error_count == 2);
        diag_note(&e3, NULL, span_none(), "NULL-safe"); /* must not crash */
        diag_flush(&e3, fp);
        out = read_stream(&a, fp);
        CHECK_STR(ts, out,
                  "arnoldc: error[E0006]: one\n"
                  "arnoldc: error[E0006]: two\n"
                  "arnoldc: error: too many errors (--error-limit=2); stopping\n");
        fclose(fp);
    }
    fp = tmpfile();
    if (fp) {
        DiagEngine e4;
        diag_init(&e4, &a, &sm);
        e4.render.format = DIAG_FORMAT_JSON;
        diag_report(&e4, DIAG_E0006, span_make(f->id, 0, 1), "x");
        diag_report(&e4, DIAG_W0004, span_make(f->id, 1, 2), "y");
        diag_flush(&e4, fp);
        out = read_stream(&a, fp);
        CHECK(ts, strncmp(out, "{\"code\":\"E0006\"", 15) == 0);
        CHECK(ts, strstr(out, "}\n{\"code\":\"W0004\",\"severity\":\"warning\"") != NULL);
        CHECK(ts, strstr(out, DIAG_BANNER) == NULL);
        fclose(fp);
    }
    arena_free(&a);
}

/* ------------------------------------------------------------- compiler -- */
static void test_compiler(TestState *ts) {
    Options o;
    Compiler c;
    const char *wflags[3] = {"error", "no-missing-comma", "bogus"};
    SourceFile *f;
    options_init(&o);
    CHECK(ts, o.command == CMD_BUILD && o.emit == EMIT_EXE && o.error_limit == 20 && o.std == STD_T2);
    o.wflags = wflags;
    o.nwflags = 3;
    o.color = COLOR_NEVER;
    o.plain = true;
    o.error_limit = 5;
    compiler_init(&c, &o);
    CHECK(ts, c.diag.werror && !diag_is_enabled(&c.diag, DIAG_W0002));
    CHECK(ts, c.diag.error_count == 1 && c.diag.diags[0]->code == DIAG_E0637);
    CHECK(ts, c.diag.error_limit == 5 && c.diag.render.plain && !c.diag.render.color);
    CHECK(ts, compiler_intern(&c, "x", 1) == intern_cstr(&c.strs, "x"));
    f = source_add(&c.sources, "m.arnoldc", "IT'S SHOWTIME\n", 14);
    CHECK(ts, source_get(c.diag.sources, f->id) == f);
    compiler_free(&c);
    CHECK(ts, c.arena.head == NULL);
}

int main(void) {
    TestState ts = {0, 0};
    char tmpl[] = "/tmp/arnoldc-test-util-XXXXXX";
    const char *tmpdir = getenv("TMPDIR");
    char *dir;
    char cmd[1200];
    char path[1024];
    if (tmpdir && tmpdir[0]) {
        snprintf(path, sizeof path, "%s/arnoldc-test-util-XXXXXX", tmpdir);
        dir = mkdtemp(path);
    } else {
        dir = mkdtemp(tmpl);
    }
    if (!dir) {
        perror("mkdtemp");
        return 1;
    }
    test_arena(&ts);
    test_vec(&ts);
    test_map(&ts);
    test_intern(&ts);
    test_strbuf(&ts);
    test_utf8(&ts);
    test_path(&ts, dir);
    test_source(&ts, dir);
    test_source_col_marks(&ts);
    test_diag(&ts);
    test_compiler(&ts);
    snprintf(cmd, sizeof cmd, "rm -rf '%s'", dir);
    if (system(cmd) != 0) fprintf(stderr, "warning: could not remove %s\n", dir);
    printf("test_util: %d checks, %d failures\n", ts.checks, ts.failures);
    return ts.failures ? 1 : 0;
}
