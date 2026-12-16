/* test_mangle.c - unit tests for src/emit/mangle.c (§4.9): the plan's
 * examples, round trips through mangle_parse_global, injectivity over a
 * generated corpus of `_`-heavy names and module paths with '-' and '.',
 * rejection of non-canonical input, the local/field/type prefixes for names
 * that are C keywords or libc symbols, and the reserved-name check. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "emit/mangle.h"
#include "util/arena.h"
#include "util/map.h"
#include "util/intern.h"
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
            fprintf(stderr, "%s:%d: CHECK_STR failed: got \"%s\", want \"%s\"\n", __FILE__,     \
                    __LINE__, g_ ? g_ : "(null)", w_);                                           \
        }                                                                                        \
    } while (0)

static bool is_c_identifier(const char *s) {
    size_t i;
    if (!s[0]) return false;
    if (!((s[0] >= 'A' && s[0] <= 'Z') || (s[0] >= 'a' && s[0] <= 'z') || s[0] == '_')) return false;
    for (i = 1; s[i]; i++) {
        char ch = s[i];
        if (!((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '_'))
            return false;
    }
    return true;
}

/* Normalise a module path the way mangle_global reads it: empty components dropped. */
static const char *norm_module(Arena *a, const char *m) {
    StrBuf sb;
    const char *p = m ? m : "";
    strbuf_init(&sb, a);
    while (*p) {
        const char *slash = strchr(p, '/');
        size_t n = slash ? (size_t)(slash - p) : strlen(p);
        if (n) {
            if (sb.len) strbuf_push(&sb, '/');
            strbuf_append(&sb, p, n);
        }
        if (!slash) break;
        p = slash + 1;
    }
    return strbuf_cstr(&sb);
}

static void check_round_trip(TestState *ts, Arena *a, const char *module, const char *name) {
    const char *m = mangle_global(a, module, name);
    const char *pm = NULL, *pn = NULL;
    bool ok = mangle_parse_global(a, m, &pm, &pn);
    CHECK(ts, is_c_identifier(m));
    CHECK(ts, ok);
    if (ok) {
        CHECK_STR(ts, pm, norm_module(a, module));
        CHECK_STR(ts, pn, name);
    }
}

static void test_plan_examples(TestState *ts, Arena *a) {
    CHECK_STR(ts, mangle_global(a, "net/proto-v2", "send_all"), "a_3net11proto_x2dv2__9send__all");
    CHECK_STR(ts, mangle_global(a, "mod", "f"), "a_3mod__1f");
    CHECK_STR(ts, mangle_global(a, "", "f"), "a___1f");
    CHECK_STR(ts, mangle_global(a, NULL, "f"), "a___1f");
    CHECK_STR(ts, mangle_global(a, "std/io", "print"), "a_3std2io__5print");
    /* empty components are skipped */
    CHECK_STR(ts, mangle_global(a, "/net//proto-v2/", "send_all"), "a_3net11proto_x2dv2__9send__all");
    /* the plan's injectivity example: foo + bar__baz vs foo__bar + baz */
    {
        const char *x = mangle_global(a, "foo", "bar__baz");
        const char *y = mangle_global(a, "foo__bar", "baz");
        CHECK_STR(ts, x, "a_3foo__10bar____baz");
        CHECK_STR(ts, y, "a_10foo____bar__3baz");
        CHECK(ts, strcmp(x, y) != 0);
    }
    /* leading digit and escapes */
    CHECK_STR(ts, mangle_global(a, "", "1abc"), "a___7_x31abc");
    CHECK_STR(ts, mangle_global(a, "a.b", "x"), "a_6a_x2eb__1x");
    CHECK_STR(ts, mangle_global(a, "", "_"), "a___2__");
    CHECK_STR(ts, mangle_global(a, "", "\xc3\xa9"), "a___8_xc3_xa9");
    /* segment helper */
    {
        StrBuf sb;
        strbuf_init(&sb, a);
        mangle_segment(&sb, "proto-v2", 8);
        CHECK_STR(ts, strbuf_cstr(&sb), "11proto_x2dv2");
        strbuf_clear(&sb);
        mangle_segment(&sb, "", 0);
        CHECK_STR(ts, strbuf_cstr(&sb), "0");
    }
    /* the IT'S SHOWTIME function can never be produced by mangle_global */
    {
        const char *pm, *pn;
        CHECK(ts, !mangle_parse_global(a, MANGLE_MAIN_FUNC, &pm, &pn));
    }
}

static void test_round_trips(TestState *ts, Arena *a) {
    static const char *const modules[] = {"", "net/proto-v2", "std/libc/stdio", "a.b/c-d", "_/__", "x_",
                                          "9lives", "x/y/z", "foo__bar", "\xff/\x01"};
    static const char *const names[] = {"f", "send_all", "_", "__", "___x", "a1", "9", "int", "main",
                                        "x_x2d", "_x41", "bar__baz", "CHILL", "a-b.c", "\x7f\x80"};
    size_t i, j;
    for (i = 0; i < sizeof modules / sizeof modules[0]; i++)
        for (j = 0; j < sizeof names / sizeof names[0]; j++) check_round_trip(ts, a, modules[i], names[j]);
    check_round_trip(ts, a, "", "");
}

/* Every (module, name) pair over a small alphabet maps to a distinct string. */
static void test_injectivity(TestState *ts, Arena *a) {
    static const char alphabet[] = {'a', '_', '1', '-', 'x'};
    char strs[200][4];
    size_t nstr = 0, i, j, len;
    Map seen;
    Interner in;
    size_t collisions = 0, total = 0;
    /* all strings of length 1..3 over the alphabet */
    for (len = 1; len <= 3; len++) {
        size_t count = 1, k, idx;
        for (k = 0; k < len; k++) count *= sizeof alphabet;
        for (idx = 0; idx < count && nstr < 200; idx++) {
            size_t v = idx;
            for (k = 0; k < len; k++) {
                strs[nstr][k] = alphabet[v % sizeof alphabet];
                v /= sizeof alphabet;
            }
            strs[nstr][len] = '\0';
            nstr++;
        }
    }
    interner_init(&in, a);
    map_init(&seen, a);
    for (i = 0; i < nstr; i++) {
        for (j = 0; j < nstr; j += 3) {
            /* module path made of one or two components */
            const char *mod1 = strs[i];
            const char *mod2 = arena_printf(a, "%s/%s", strs[j], strs[i]);
            const char *mods[2];
            size_t k;
            mods[0] = mod1;
            mods[1] = mod2;
            for (k = 0; k < 2; k++) {
                const char *m = mangle_global(a, mods[k], strs[j]);
                StrId id = intern_cstr(&in, m);
                const char *key = arena_printf(a, "%s|%s", norm_module(a, mods[k]), strs[j]);
                const char *prev = (const char *)map_get(&seen, id);
                total++;
                if (prev && strcmp(prev, key) != 0) {
                    collisions++;
                    if (collisions < 5) fprintf(stderr, "collision: %s and %s -> %s\n", prev, key, m);
                }
                if (!prev) map_put(&seen, id, (void *)(uintptr_t)key);
            }
        }
    }
    CHECK(ts, total > 1000);
    CHECK(ts, collisions == 0);
}

static void test_parse_rejects(TestState *ts, Arena *a) {
    static const char *const bad[] = {
        "",              /* no prefix */
        "b_3net__1f",    /* wrong prefix */
        "a_",            /* no separator */
        "a__1f",         /* missing "__" separator (single) */
        "a___",          /* no name segment */
        "a___2f",        /* length longer than the rest */
        "a___1fx",       /* trailing garbage */
        "a___01f",       /* leading zero in the length */
        "a___4_x41",     /* 'A' escaped although it need not be */
        "a___4_X2d",     /* upper-case escape */
        "a___4_x2D",     /* upper-case hex */
        "a___1_",        /* lone underscore */
        "a___11",        /* unescaped leading digit */
        "a_0__1f",       /* empty module component */
        "a_4_x2f__1f",   /* '/' inside a module component */
        "a___4_x5f",     /* '_' written as an escape */
        "a___2_y",       /* unknown escape */
        "a___99999999999999999999999f", /* length overflow */
        "a__showtime",   /* MANGLE_MAIN_FUNC */
        "a___4_x00",     /* NUL in the name */
    };
    size_t i;
    for (i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        const char *pm = NULL, *pn = NULL;
        bool ok = mangle_parse_global(a, bad[i], &pm, &pn);
        if (ok) fprintf(stderr, "unexpectedly parsed: %s\n", bad[i]);
        CHECK(ts, !ok);
    }
}

static void test_prefixes(TestState *ts, Arena *a) {
    /* names that are C keywords or libc symbols are safe as locals/fields/types */
    static const char *const names[] = {"int", "default", "main", "exit", "printf", "register", "double", "x"};
    size_t i;
    for (i = 0; i < sizeof names / sizeof names[0]; i++) {
        const char *v = mangle_local(a, names[i]);
        const char *f = mangle_field(a, names[i]);
        const char *t = mangle_type(a, names[i]);
        const char *g = mangle_global(a, "", names[i]);
        CHECK(ts, strncmp(v, "v_", 2) == 0 && strcmp(v + 2, names[i]) == 0);
        CHECK(ts, strncmp(f, "f_", 2) == 0 && strcmp(f + 2, names[i]) == 0);
        CHECK(ts, strncmp(t, "t_", 2) == 0 && strcmp(t + 2, names[i]) == 0);
        CHECK(ts, is_c_identifier(v) && is_c_identifier(f) && is_c_identifier(t) && is_c_identifier(g));
        /* the C spelling never equals the source name */
        CHECK(ts, strcmp(v, names[i]) != 0 && strcmp(g, names[i]) != 0);
    }
    CHECK_STR(ts, mangle_local(a, "int"), "v_int");
    CHECK_STR(ts, mangle_local(a, "my_var"), "v_my_var");
    CHECK_STR(ts, mangle_field(a, "default"), "f_default");
    CHECK_STR(ts, mangle_type(a, "Point"), "t_Point");
    CHECK_STR(ts, mangle_global(a, "", "main"), "a___4main");
    CHECK_STR(ts, mangle_global(a, "", "printf"), "a___6printf");
    CHECK_STR(ts, mangle_global(a, "", "exit"), "a___4exit");
    /* M3: global variables have their own C names, distinct from a function
     * of the same source name (W0205 allows both) and from every function,
     * temp (a_t<N>), label (a_L<N>) and renamed local (a_l<N>_...) */
    for (i = 0; i < sizeof names / sizeof names[0]; i++) {
        const char *gv = mangle_global_var(a, "", names[i]);
        const char *pm, *pn;
        CHECK(ts, is_c_identifier(gv) && strncmp(gv, "a_g", 3) == 0);
        CHECK(ts, strcmp(gv, mangle_global(a, "", names[i])) != 0);
        CHECK(ts, !mangle_parse_global(a, gv, &pm, &pn)); /* not a function name */
        CHECK(ts, gv[3] == '_' || (gv[3] >= '0' && gv[3] <= '9'));
    }
    CHECK_STR(ts, mangle_global_var(a, "", "g"), "a_g__1g");
    CHECK_STR(ts, mangle_global_var(a, NULL, "counter"), "a_g__7counter");
    CHECK_STR(ts, mangle_global_var(a, "net/proto-v2", "send_all"), "a_g3net11proto_x2dv2__9send__all");
    /* defensive encoding of non-identifiers stays a C identifier and cannot
     * collide with any v_<identifier> or global */
    {
        const char *odd = mangle_local(a, "a-b");
        const char *pm, *pn;
        CHECK(ts, is_c_identifier(odd));
        CHECK(ts, strncmp(odd, "v_", 2) != 0);
        CHECK(ts, !mangle_parse_global(a, odd, &pm, &pn));
    }
}

static void test_reserved(TestState *ts) {
    static const char *const reserved[] = {"ar_print", "a_x", "v_count", "f_x", "t_T", "main", "int",
                                           "default", "_Bool", "bool", "true", "NULL", "offsetof",
                                           "va_list", "int32_t", "SIZE_MAX", "INT64_C", "register"};
    static const char *const ok[] = {"printf", "qsort", "count", "arnold_score", "exit", "a", "v", "ar",
                                     "Main", "sqrt", "environ"};
    size_t i;
    for (i = 0; i < sizeof reserved / sizeof reserved[0]; i++) {
        if (!mangle_is_reserved_c_name(reserved[i])) fprintf(stderr, "not reserved: %s\n", reserved[i]);
        CHECK(ts, mangle_is_reserved_c_name(reserved[i]));
    }
    for (i = 0; i < sizeof ok / sizeof ok[0]; i++) {
        if (mangle_is_reserved_c_name(ok[i])) fprintf(stderr, "unexpectedly reserved: %s\n", ok[i]);
        CHECK(ts, !mangle_is_reserved_c_name(ok[i]));
    }
}

/* M5: user record / enum typedef names (mangle_user_type) are injective
 * over names and module paths, C identifiers, and disjoint from the
 * generated type names t_A<id> / t_S<id> / t_P<id> / t_F<id> (a capital
 * letter after "t_"), from every function / global (a_...) and from
 * mangle_type of any identifier other than ones starting with '_' and a
 * digit; fields are f_<name> and distinct per name. */
static void test_user_types(TestState *ts, Arena *a) {
    static const char *const names[] = {"Point", "A12", "S3", "F9", "P1", "_", "__x", "x_", "my_Mood", "int",
                                        "t", "a", "9lives", "Node", "node", "A", "F"};
    static const char *const modules[] = {"", "net/proto-v2", "a", "a/b", "a_b"};
    Map seen;
    Interner in;
    size_t i, j, collisions = 0;
    interner_init(&in, a);
    map_init(&seen, a);
    CHECK_STR(ts, mangle_user_type(a, "", "Point"), "t___5Point");
    CHECK_STR(ts, mangle_user_type(a, NULL, "Mood"), "t___4Mood");
    CHECK_STR(ts, mangle_user_type(a, "net/proto-v2", "my_Rec"), "t_3net11proto_x2dv2__7my__Rec");
    CHECK_STR(ts, mangle_field(a, "next"), "f_next");
    CHECK_STR(ts, mangle_field(a, "len"), "f_len");
    for (i = 0; i < sizeof names / sizeof names[0]; i++) {
        for (j = 0; j < sizeof modules / sizeof modules[0]; j++) {
            const char *t = mangle_user_type(a, modules[j], names[i]);
            StrId id = intern_cstr(&in, t);
            const char *key = arena_printf(a, "%s|%s", modules[j], names[i]);
            const char *prev = (const char *)map_get(&seen, id);
            const char *pm, *pn;
            if (prev && strcmp(prev, key) != 0) collisions++;
            if (!prev) map_put(&seen, id, (void *)(uintptr_t)key);
            CHECK(ts, is_c_identifier(t));
            CHECK(ts, strncmp(t, "t_", 2) == 0 && (t[2] == '_' || (t[2] >= '0' && t[2] <= '9')));
            CHECK(ts, !mangle_parse_global(a, t, &pm, &pn));
        }
        /* mangle_type ("t_" + identifier) is never used for user types: it
         * would meet t_A12 */
        CHECK(ts, strcmp(mangle_user_type(a, "", names[i]), mangle_field(a, names[i])) != 0);
    }
    CHECK(ts, collisions == 0);
    CHECK(ts, strcmp(mangle_type(a, "A12"), "t_A12") == 0); /* why mangle_type is not used for records */
}

/* M6 (decision (d)): whole-program module paths. Natural paths that
 * collide (two `util` modules, the root `main` and an imported `main`) are
 * disambiguated deterministically in load order with extra "/." components,
 * and the mangled C names of every (module, name) pair of a program are
 * pairwise distinct: injective across the whole program. */
static void test_module_paths(TestState *ts, Arena *a) {
    static const char *const natural[] = {
        "main", "util", "net/proto", "util", "std/libc/stdio", "main", "util", "../shared/util",
        "a/b", "a__b", "a_b", "a/b-c", "a/b_x2dc", "x", "x", "_",
    };
    static const char *const names[] = {"f", "util", "x", "main", "_", "a__b", "b", "x2e", "send_all"};
    enum { NP = sizeof natural / sizeof natural[0], NN = sizeof names / sizeof names[0] };
    const char *paths[NP];
    Map seen;
    size_t i, j;
    for (i = 0; i < NP; i++) paths[i] = natural[i];
    mangle_disambiguate_module_paths(a, paths, NP);
    /* first occurrences keep their natural path; later ones get k "/." */
    CHECK_STR(ts, paths[0], "main");
    CHECK_STR(ts, paths[1], "util");
    CHECK_STR(ts, paths[3], "util/.");
    CHECK_STR(ts, paths[5], "main/.");
    CHECK_STR(ts, paths[6], "util/./.");
    CHECK_STR(ts, paths[2], "net/proto");
    CHECK_STR(ts, paths[13], "x");
    CHECK_STR(ts, paths[14], "x/.");
    /* every path distinct */
    for (i = 0; i < NP; i++)
        for (j = i + 1; j < NP; j++) CHECK(ts, strcmp(paths[i], paths[j]) != 0);
    /* deterministic: the same input gives the same output */
    {
        const char *again[NP];
        for (i = 0; i < NP; i++) again[i] = natural[i];
        mangle_disambiguate_module_paths(a, again, NP);
        for (i = 0; i < NP; i++) CHECK_STR(ts, again[i], paths[i]);
    }
    /* injective C names over modules x names, globals and types */
    map_init(&seen, a);
    for (i = 0; i < NP; i++)
        for (j = 0; j < NN; j++) {
            const char *g = mangle_global(a, paths[i], names[j]);
            const char *v = mangle_global_var(a, paths[i], names[j]);
            const char *t = mangle_user_type(a, paths[i], names[j]);
            const char *mod = NULL, *nm = NULL;
            CHECK(ts, g && v && t && strcmp(g, v) != 0 && strcmp(g, t) != 0);
            /* round trip names the same module path and name */
            CHECK(ts, mangle_parse_global(a, g, &mod, &nm));
            CHECK(ts, mod && nm && strcmp(mod, paths[i]) == 0 && strcmp(nm, names[j]) == 0);
            {
                uint64_t h = hash_bytes(g, strlen(g));
                void *prev = NULL;
                /* collisions are checked by string, the hash only buckets */
                if (map_get_u64(&seen, h, &prev)) CHECK(ts, strcmp((const char *)prev, g) != 0);
                map_put_u64(&seen, h, (void *)g);
            }
        }
    /* a 10^4-module program: every path unique after disambiguation */
    {
        enum { BIG = 10000 };
        const char **big = (const char **)arena_alloc(a, sizeof(char *) * BIG);
        Map uniq;
        size_t dups = 0;
        for (i = 0; i < BIG; i++) big[i] = (i % 3 == 0) ? "util" : arena_printf(a, "m/%zu", i % 97);
        mangle_disambiguate_module_paths(a, big, BIG);
        map_init(&uniq, a);
        for (i = 0; i < BIG; i++) {
            uint64_t h = hash_bytes(big[i], strlen(big[i]));
            void *prev = NULL;
            if (map_get_u64(&uniq, h, &prev) && strcmp((const char *)prev, big[i]) == 0) dups++;
            map_put_u64(&uniq, h, (void *)big[i]);
        }
        CHECK(ts, dups == 0);
    }
}

/* M6 E0623: reasons for reserved extern / @export names; std modules are
 * exempt from the ar_ rule only. */
static void test_reserved_reasons(TestState *ts) {
    static const char *const bad[] = {"ar_x", "AR_EXPORT", "a_x", "v_x", "f_x", "t_x", "main", "int", "_Bool",
                                      "bool", "true", "NULL", "offsetof", "va_list", "va_start", "int32_t",
                                      "SIZE_MAX", "size_t", "ptrdiff_t", "wchar_t", "INT64_C", ""};
    static const char *const good[] = {"printf", "qsort", "sqrt", "strlen", "errno_get", "score", "arnold_score",
                                       "a", "v", "ar", "Main", "x_ar_"};
    size_t i;
    for (i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        CHECK(ts, mangle_reserved_c_name_reason(bad[i], false) != NULL);
        CHECK(ts, mangle_is_reserved_c_name(bad[i]));
    }
    for (i = 0; i < sizeof good / sizeof good[0]; i++) CHECK(ts, mangle_reserved_c_name_reason(good[i], false) == NULL);
    CHECK(ts, mangle_reserved_c_name_reason("ar_stdout", true) == NULL);
    CHECK(ts, mangle_reserved_c_name_reason("ar_errno_get", true) == NULL);
    CHECK(ts, mangle_reserved_c_name_reason("v_x", true) != NULL);
    CHECK(ts, mangle_reserved_c_name_reason("main", true) != NULL);
    CHECK(ts, mangle_reserved_c_name_reason("AR_EXPORT", true) != NULL);
    CHECK(ts, strstr(mangle_reserved_c_name_reason("ar_x", false), "ar_") != NULL);
    CHECK(ts, strstr(mangle_reserved_c_name_reason("main", false), "main") != NULL);
    CHECK(ts, strstr(mangle_reserved_c_name_reason("int32_t", false), "stdint") != NULL);
}

/* M6 E0623 (finding: C23 keywords): every C23 keyword (N3096 6.4.1, the
 * full list, independent of mangle.c's tables) is reserved as an extern and
 * an @export name, as are the names C23's <stddef.h> / <stdint.h> add; every
 * C++20 keyword is reserved as an @export name (the header is C++-clean),
 * but a C++-only keyword stays bindable as an extern (`new` is a fine C
 * symbol). */
static void test_reserved_c23_cxx(TestState *ts) {
    static const char *const c23_keywords[] = {
        "alignas", "alignof", "auto", "bool", "break", "case", "char", "const", "constexpr", "continue",
        "default", "do", "double", "else", "enum", "extern", "false", "float", "for", "goto", "if", "inline",
        "int", "long", "nullptr", "register", "restrict", "return", "short", "signed", "sizeof", "static",
        "static_assert", "struct", "switch", "thread_local", "true", "typedef", "typeof", "typeof_unqual",
        "union", "unsigned", "void", "volatile", "while", "_Alignas", "_Alignof", "_Atomic", "_BitInt", "_Bool",
        "_Complex", "_Decimal128", "_Decimal32", "_Decimal64", "_Generic", "_Imaginary", "_Noreturn",
        "_Static_assert", "_Thread_local",
        /* C23 header additions */
        "nullptr_t", "unreachable", "INT8_WIDTH", "UINT64_WIDTH", "INT_LEAST32_WIDTH", "UINT_FAST16_WIDTH",
        "INTPTR_WIDTH", "UINTMAX_WIDTH", "SIZE_WIDTH", "PTRDIFF_WIDTH", "WCHAR_WIDTH", "WINT_WIDTH",
        "SIG_ATOMIC_WIDTH",
    };
    static const char *const cxx_keywords[] = {
        "alignas", "alignof", "and", "and_eq", "asm", "auto", "bitand", "bitor", "bool", "break", "case", "catch",
        "char", "char8_t", "char16_t", "char32_t", "class", "compl", "concept", "const", "consteval", "constexpr",
        "constinit", "const_cast", "continue", "co_await", "co_return", "co_yield", "decltype", "default",
        "delete", "do", "double", "dynamic_cast", "else", "enum", "explicit", "export", "extern", "false", "float",
        "for", "friend", "goto", "if", "inline", "int", "long", "mutable", "namespace", "new", "noexcept", "not",
        "not_eq", "nullptr", "operator", "or", "or_eq", "private", "protected", "public", "register",
        "reinterpret_cast", "requires", "return", "short", "signed", "sizeof", "static", "static_assert",
        "static_cast", "struct", "switch", "template", "this", "thread_local", "throw", "true", "try", "typedef",
        "typeid", "typename", "union", "unsigned", "using", "virtual", "void", "volatile", "wchar_t", "while",
        "xor", "xor_eq",
    };
    size_t i, n;
    const char *const *v;
    for (i = 0; i < sizeof c23_keywords / sizeof c23_keywords[0]; i++) {
        if (!mangle_reserved_c_name_reason(c23_keywords[i], false) || !mangle_export_c_name_reason(c23_keywords[i]))
            fprintf(stderr, "C23 name not reserved: %s\n", c23_keywords[i]);
        CHECK(ts, mangle_reserved_c_name_reason(c23_keywords[i], false) != NULL);
        CHECK(ts, mangle_reserved_c_name_reason(c23_keywords[i], true) != NULL);
        CHECK(ts, mangle_export_c_name_reason(c23_keywords[i]) != NULL);
    }
    for (i = 0; i < sizeof cxx_keywords / sizeof cxx_keywords[0]; i++) {
        if (!mangle_export_c_name_reason(cxx_keywords[i])) fprintf(stderr, "C++ keyword exportable: %s\n", cxx_keywords[i]);
        CHECK(ts, mangle_export_c_name_reason(cxx_keywords[i]) != NULL);
    }
    CHECK(ts, strstr(mangle_reserved_c_name_reason("constexpr", false), "C23") != NULL);
    CHECK(ts, strstr(mangle_reserved_c_name_reason("unreachable", false), "C23") != NULL);
    CHECK(ts, strstr(mangle_export_c_name_reason("class"), "C++") != NULL);
    /* C++-only keywords are ordinary C symbols for externs */
    CHECK(ts, mangle_reserved_c_name_reason("new", false) == NULL);
    CHECK(ts, mangle_reserved_c_name_reason("class", false) == NULL);
    CHECK(ts, mangle_reserved_c_name_reason("delete", false) == NULL);
    /* the exposed tables are non-empty and every entry is reserved */
    v = mangle_c23_names(&n);
    CHECK(ts, n >= 40);
    for (i = 0; i < n; i++) CHECK(ts, mangle_reserved_c_name_reason(v[i], false) != NULL);
    v = mangle_cxx_keywords(&n);
    CHECK(ts, n >= 45);
    for (i = 0; i < n; i++) CHECK(ts, mangle_export_c_name_reason(v[i]) != NULL);
    /* the --emit-header header's own macros (guards, ARNOLDC_DEF_<type>,
     * ARNOLDC_H_*): the ARNOLDC_ prefix is reserved for @export names; an
     * extern may still bind a C symbol so named (it is not in the header) */
    CHECK(ts, mangle_export_c_name_reason("ARNOLDC_H_ASSERT_") != NULL);
    CHECK(ts, mangle_export_c_name_reason("ARNOLDC_H_ALIGNOF_") != NULL);
    CHECK(ts, mangle_export_c_name_reason("ARNOLDC_H_ANON_") != NULL);
    CHECK(ts, mangle_export_c_name_reason("ARNOLDC_H_NORETURN_") != NULL); /* M9 review */
    CHECK(ts, mangle_export_c_name_reason("ARNOLDC_DEF_ar_str") != NULL);
    CHECK(ts, mangle_export_c_name_reason("ARNOLDC_LIB_H_0123456789abcdef") != NULL);
    CHECK(ts, strstr(mangle_export_c_name_reason("ARNOLDC_H_ANON_"), "ARNOLDC_") != NULL);
    CHECK(ts, mangle_reserved_c_name_reason("ARNOLDC_H_ANON_", false) == NULL);
    CHECK(ts, mangle_export_c_name_reason("ARNOLDC") == NULL);
    CHECK(ts, mangle_export_c_name_reason("arnoldc_h") == NULL);
    /* still fine */
    CHECK(ts, mangle_export_c_name_reason("arnold_score") == NULL);
    CHECK(ts, mangle_export_c_name_reason("classify") == NULL);
    CHECK(ts, mangle_export_c_name_reason("newer") == NULL);
}

int main(void) {
    TestState ts = {0, 0};
    Arena a;
    arena_init(&a, 0);
    test_plan_examples(&ts, &a);
    test_round_trips(&ts, &a);
    test_injectivity(&ts, &a);
    test_parse_rejects(&ts, &a);
    test_prefixes(&ts, &a);
    test_reserved(&ts);
    test_user_types(&ts, &a);
    test_module_paths(&ts, &a);
    test_reserved_reasons(&ts);
    test_reserved_c23_cxx(&ts);
    arena_free(&a);
    printf("test_mangle: %d checks, %d failures\n", ts.checks, ts.failures);
    return ts.failures ? 1 : 0;
}
