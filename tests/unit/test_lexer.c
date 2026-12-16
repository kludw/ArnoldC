/* test_lexer.c - unit tests for src/front/trie.c, src/front/lexer.c and the
 * JSON diagnostic renderer (src/diag/json.c).
 *
 * Usage: test_lexer [DIR|FILE...]
 * With no arguments the legacy corpus under tests/legacy/ is lexed when it
 * exists (every .arnoldc there must lex without lexical errors unless it has a
 * .diag sidecar). Extra arguments name more files or directories to lex. */
#if !defined(_POSIX_C_SOURCE) || _POSIX_C_SOURCE < 200809L
#undef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif

#include <dirent.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "compiler.h"
#include "diag/diag.h"
#include "front/lexer.h"
#include "front/source.h"
#include "front/trie.h"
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

/* --------------------------------------------------------------- helpers -- */

static void new_compiler(Compiler *c) {
    Options o;
    options_init(&o);
    o.plain = true;
    o.color = COLOR_NEVER;
    o.error_limit = 0;
    compiler_init(c, &o);
}

static const SourceFile *add_src(Compiler *c, const char *text) {
    return source_add(&c->sources, "t.arnoldc", text, strlen(text));
}

static const SourceFile *add_src_n(Compiler *c, const char *text, size_t n) {
    return source_add(&c->sources, "t.arnoldc", text, n);
}

/* Lex everything (including the final EOF) into a vec. */
static Token *lex_all(Compiler *c, const SourceFile *f) {
    Lexer lx;
    Token *v = NULL;
    lexer_init(&lx, c, f);
    for (;;) {
        Token t = lexer_next(&lx);
        vec_push(&c->arena, v, t);
        if (t.kind == TK_EOF) break;
        if (vec_len(v) > 100000) break; /* safety */
    }
    return v;
}

static size_t count_code(const Compiler *c, DiagCode code) {
    size_t i, n = 0;
    for (i = 0; i < vec_len(c->diag.diags); i++)
        if (c->diag.diags[i]->code == code) n++;
    return n;
}

static const Diagnostic *find_diag(const Compiler *c, DiagCode code) {
    size_t i;
    for (i = 0; i < vec_len(c->diag.diags); i++)
        if (c->diag.diags[i]->code == code) return c->diag.diags[i];
    return NULL;
}

/* Kinds of a token vec as a space-separated string of token_kind_name. */
static const char *kinds(Compiler *c, const Token *v) {
    StrBuf sb;
    size_t i;
    strbuf_init(&sb, &c->arena);
    for (i = 0; i < vec_len(v); i++) {
        if (i) strbuf_push(&sb, ' ');
        strbuf_puts(&sb, token_kind_name(v[i].kind));
    }
    return strbuf_cstr(&sb);
}

static const char *lex_kinds(Compiler *c, const char *text) { return kinds(c, lex_all(c, add_src(c, text))); }

static const char *dump(Compiler *c, const char *text) {
    StrBuf sb;
    strbuf_init(&sb, &c->arena);
    lex_dump_tokens(c, add_src(c, text), &sb);
    return strbuf_cstr(&sb);
}

/* ------------------------------------------------------------- keywords -- */

static unsigned count_words(const char *p) {
    unsigned n = 1;
    for (; *p; p++)
        if (*p == ' ') n++;
    return n;
}

static unsigned count_edges(const char *p) {
    unsigned n = 0;
    while (*p) {
        if (*p == ' ') {
            p++;
            continue;
        }
        n++;
        if (*p == ',' || *p == '!') {
            p++;
            continue;
        }
        while (*p && *p != ' ' && *p != ',' && *p != '!') p++;
    }
    return n;
}

static void test_keyword_table(TestState *ts) {
    Compiler c;
    const Trie *t;
    int k;
    size_t n = 0, n_t1 = 0;
    new_compiler(&c);
    t = trie_get(&c);
    CHECK(ts, t == trie_get(&c)); /* built once */
    for (k = TK_KW_FIRST_ + 1; k < TK_KW_LAST_; k++) {
        const KeywordInfo *ki = keyword_info((TokenKind)k);
        CHECK(ts, ki != NULL);
        if (!ki) continue;
        n++;
        CHECK(ts, ki->kind == (TokenKind)k);
        CHECK(ts, ki->nwords == count_words(ki->phrase));
        if (ki->nwords != count_words(ki->phrase)) fprintf(stderr, "  nwords wrong for %s\n", ki->phrase);
        CHECK(ts, trie_lookup_phrase(t, ki->phrase) == (TokenKind)k);
        CHECK(ts, keyword_is_soft((TokenKind)k) == (ki->nwords == 1));
        CHECK(ts, strcmp(token_kind_name((TokenKind)k), ki->name) == 0);
        CHECK(ts, token_kind_describe((TokenKind)k)[0] == '`');
        /* the 32 legacy phrases and the banner come first, then ArnoldC 2's */
        CHECK(ts, ki->since == (k <= TK_WHAT_THE_FUCK_DID_I_DO_WRONG ? SINCE_T1 : SINCE_T2));
        if (ki->since == SINCE_T1) n_t1++;
    }
    CHECK(ts, n_t1 == 33);
    CHECK(ts, n == 94); /* M2: 24 new phrases; M3 contract: 14 more; M4 contract: 10 more;
                           M5 contract: 9 more; M6 contract: 1 more (COME WITH ME IF YOU
                           WANT TO LIVE); M7 contract: 4 more (TRUST ME, STAY HERE, SEE
                           YOU AT THE PARTY, REMEMBER WHEN I SAID I'D KILL YOU LAST); M9
                           quote audit: the M5 alias I'M CYBERNETIC ORGANISM removed */
    CHECK(ts, TK_KEYWORD_COUNT == 94);
    CHECK(ts, keyword_info(TK_IDENT) == NULL);
    CHECK(ts, keyword_is_soft(TK_BULLSHIT));
    CHECK(ts, keyword_is_soft(TK_CHILL));
    CHECK(ts, !keyword_is_soft(TK_GET_UP));
    CHECK(ts, !keyword_is_soft(TK_IDENT));
    CHECK_STR(ts, token_kind_name(TK_ITS_SHOWTIME), "ITS_SHOWTIME");
    CHECK_STR(ts, token_kind_describe(TK_HASTA_LA_VISTA_BABY), "`HASTA LA VISTA, BABY`");
    CHECK_STR(ts, token_kind_describe(TK_NEWLINE), "end of line");
    CHECK_STR(ts, token_kind_name(TK_MINUS), "MINUS");
    CHECK(ts, trie_lookup_phrase(t, "HASTA LA VISTA BABY") == TK_NONE);
    CHECK(ts, trie_lookup_phrase(t, "GET") == TK_NONE);
    CHECK(ts, trie_lookup_phrase(t, "GET TO THE") == TK_NONE);
    CHECK(ts, trie_lookup_phrase(t, "") == TK_NONE);
    CHECK(ts, trie_lookup_phrase(t, "get up") == TK_NONE);
    CHECK(ts, trie_starts_phrase(t, intern_cstr(&c.strs, "GET")));
    CHECK(ts, trie_starts_phrase(t, intern_cstr(&c.strs, "@NO")));
    CHECK(ts, !trie_starts_phrase(t, intern_cstr(&c.strs, "NO")));
    CHECK(ts, !trie_starts_phrase(t, intern_cstr(&c.strs, "VAR")));
    CHECK(ts, trie_step(t, TRIE_NONE, intern_cstr(&c.strs, "GET")) == TRIE_NONE);
    CHECK(ts, trie_terminal(t, TRIE_ROOT) == TK_NONE);
    compiler_free(&c);
}

/* Every phrase lexes as its own token, alone, followed by an identifier, and
 * inside a line; and the per-edge spans are right. */
static void test_every_phrase(TestState *ts) {
    int k;
    for (k = TK_KW_FIRST_ + 1; k < TK_KW_LAST_; k++) {
        Compiler c;
        const KeywordInfo *ki = keyword_info((TokenKind)k);
        char buf[256];
        const SourceFile *f;
        Token *v;
        new_compiler(&c);
        snprintf(buf, sizeof buf, "%s x\n", ki->phrase);
        f = add_src(&c, buf);
        v = lex_all(&c, f);
        if (k == TK_SHUT_UP) {
            /* the comment phrase takes the rest of the line as its text */
            CHECK_STR(ts, kinds(&c, v), "SHUT_UP NEWLINE EOF");
            CHECK(ts, v[0].nwords == 2 && v[0].span.hi == 7);
            CHECK_STR(ts, lex_comment_text_of(&c, &v[0]), "x");
            compiler_free(&c);
            continue;
        }
        CHECK(ts, vec_len(v) == 4);
        CHECK(ts, v[0].kind == (TokenKind)k);
        if (v[0].kind != (TokenKind)k) fprintf(stderr, "  phrase %s lexed as %s\n", ki->phrase, token_kind_name(v[0].kind));
        CHECK(ts, v[0].span.lo == 0 && v[0].span.hi == strlen(ki->phrase));
        CHECK(ts, v[0].nwords == count_edges(ki->phrase));
        CHECK(ts, v[0].word_spans != NULL);
        CHECK(ts, (v[0].flags & TF_MISSING_PUNCT) == 0);
        CHECK(ts, (v[0].flags & TF_LINE_START) && (v[0].flags & TF_SPACE_BEFORE));
        if (v[0].word_spans) {
            unsigned i;
            StrBuf sb;
            strbuf_init(&sb, &c.arena);
            /* re-joining the edges with spaces (no space before ',') gives the phrase */
            for (i = 0; i < v[0].nwords; i++) {
                size_t n;
                const char *s = span_text(f, v[0].word_spans[i], &n);
                if (i && !(n == 1 && (s[0] == ',' || s[0] == '!'))) strbuf_push(&sb, ' ');
                strbuf_append(&sb, s, n);
            }
            CHECK_STR(ts, strbuf_cstr(&sb), ki->phrase);
        }
        CHECK(ts, vec_len(v) == 4 && v[1].kind == TK_IDENT && strcmp(v[1].v.s, "x") == 0);
        CHECK(ts, vec_len(v) == 4 && v[2].kind == TK_NEWLINE && v[3].kind == TK_EOF);
        CHECK(ts, vec_len(c.diag.diags) == 0);
        compiler_free(&c);
    }
}

static void test_longest_match(TestState *ts) {
    Compiler c;
    new_compiler(&c);
    CHECK_STR(ts, lex_kinds(&c, "YOU HAVE BEEN TERMINATED"), "YOU_HAVE_BEEN_TERMINATED NEWLINE EOF");
    CHECK_STR(ts, lex_kinds(&c, "YOU HAVE NO RESPECT FOR LOGIC"), "YOU_HAVE_NO_RESPECT_FOR_LOGIC NEWLINE EOF");
    CHECK_STR(ts, lex_kinds(&c, "GET UP x"), "GET_UP IDENT NEWLINE EOF");
    CHECK_STR(ts, lex_kinds(&c, "GET DOWN x"), "GET_DOWN IDENT NEWLINE EOF");
    CHECK_STR(ts, lex_kinds(&c, "GET TO THE CHOPPER x"), "GET_TO_THE_CHOPPER IDENT NEWLINE EOF");
    CHECK_STR(ts, lex_kinds(&c, "GET YOUR ASS TO MARS x"), "GET_YOUR_ASS_TO_MARS IDENT NEWLINE EOF");
    CHECK_STR(ts, lex_kinds(&c, "GET UP UP"), "GET_UP IDENT NEWLINE EOF");
    CHECK_STR(ts, lex_kinds(&c, "I LET HIM GO 3"), "I_LET_HIM_GO INT NEWLINE EOF");
    CHECK_STR(ts, lex_kinds(&c, "I'LL BE BACK 3"), "ILL_BE_BACK INT NEWLINE EOF");
    /* partial phrases fall back to identifiers, then rescan */
    CHECK_STR(ts, lex_kinds(&c, "GET TO THE CHOP"), "IDENT IDENT IDENT IDENT NEWLINE EOF");
    CHECK_STR(ts, lex_kinds(&c, "YOU SET US"), "IDENT IDENT IDENT NEWLINE EOF");
    CHECK_STR(ts, lex_kinds(&c, "YOU ARE NOT YOU YOU SET US UP 1"),
              "IDENT IDENT IDENT IDENT YOU_SET_US_UP INT NEWLINE EOF");
    CHECK_STR(ts, lex_kinds(&c, "GET GET UP"), "IDENT GET_UP NEWLINE EOF");
    /* whole words only, case-sensitive */
    CHECK_STR(ts, lex_kinds(&c, "GET UPx"), "IDENT IDENT NEWLINE EOF");
    CHECK_STR(ts, lex_kinds(&c, "GETUP"), "IDENT NEWLINE EOF");
    CHECK_STR(ts, lex_kinds(&c, "get up"), "IDENT IDENT NEWLINE EOF");
    CHECK_STR(ts, lex_kinds(&c, "GET_UP"), "IDENT NEWLINE EOF");
    /* phrases do not span lines */
    CHECK_STR(ts, lex_kinds(&c, "GET\nUP"), "IDENT NEWLINE IDENT NEWLINE EOF");
    /* extra blanks between words are accepted */
    CHECK_STR(ts, lex_kinds(&c, "TALK  TO\tTHE HAND 1"), "TALK_TO_THE_HAND INT NEWLINE EOF");
    /* phrase immediately followed by a string */
    CHECK_STR(ts, lex_kinds(&c, "TALK TO THE HAND\"x\""), "TALK_TO_THE_HAND STRING NEWLINE EOF");
    CHECK(ts, vec_len(c.diag.diags) == 0);
    compiler_free(&c);
}

/* First edge of a phrase ("IT'S" for IT'S SHOWTIME, "DILLON" for DILLON!). */
static size_t first_edge_len(const char *p) {
    size_t n = 0;
    while (p[n] && p[n] != ' ' && p[n] != ',' && p[n] != '!') n++;
    return n;
}

/* Every pair of phrases that share their first word (§4.1 trie conflicts):
 * each lexes as itself next to the other, and every proper prefix of a
 * phrase that is not itself a phrase backs off without producing it. */
static void test_prefix_pairs(TestState *ts) {
    int a, b;
    unsigned npairs = 0;
    for (a = TK_KW_FIRST_ + 1; a < TK_KW_LAST_; a++) {
        const KeywordInfo *ka = keyword_info((TokenKind)a);
        size_t la = first_edge_len(ka->phrase);
        for (b = TK_KW_FIRST_ + 1; b < TK_KW_LAST_; b++) {
            const KeywordInfo *kb = keyword_info((TokenKind)b);
            Compiler c;
            char buf[512];
            Token *v;
            if (a == b || first_edge_len(kb->phrase) != la || strncmp(ka->phrase, kb->phrase, la) != 0) continue;
            if (a == TK_SHUT_UP) continue; /* swallows the rest of its line */
            npairs++;
            new_compiler(&c);
            snprintf(buf, sizeof buf, "%s %s 1\n", ka->phrase, kb->phrase);
            v = lex_all(&c, add_src(&c, buf));
            CHECK(ts, v[0].kind == (TokenKind)a && v[1].kind == (TokenKind)b);
            if (v[0].kind != (TokenKind)a || v[1].kind != (TokenKind)b)
                fprintf(stderr, "  pair `%s` / `%s`: %s\n", ka->phrase, kb->phrase, kinds(&c, v));
            if (b != TK_SHUT_UP) CHECK(ts, vec_len(v) == 5 && v[2].kind == TK_INT);
            CHECK(ts, !diag_has_errors(&c.diag) && count_code(&c, DIAG_W0002) == 0);
            compiler_free(&c);
        }
    }
    CHECK(ts, npairs >= 30);
    /* proper prefixes */
    for (a = TK_KW_FIRST_ + 1; a < TK_KW_LAST_; a++) {
        const KeywordInfo *ka = keyword_info((TokenKind)a);
        const char *p = ka->phrase;
        size_t i;
        for (i = 1; p[i]; i++) {
            Compiler c;
            char buf[512];
            Token *v;
            size_t k;
            bool bad = false;
            if (p[i] != ' ') continue;
            new_compiler(&c);
            snprintf(buf, sizeof buf, "%.*s 1\n", (int)i, p);
            v = lex_all(&c, add_src(&c, buf));
            for (k = 0; k < vec_len(v); k++)
                if (v[k].kind == (TokenKind)a) bad = true;
            CHECK(ts, !bad && vec_len(v) >= 3 && v[vec_len(v) - 3].kind == TK_INT);
            if (bad) fprintf(stderr, "  prefix `%.*s` lexed as %s\n", (int)i, p, kinds(&c, v));
            compiler_free(&c);
        }
    }
}

/* The M2 phrase conflicts named in keywords.def, spelled out. */
static void test_m2_phrases(TestState *ts) {
    Compiler c;
    Token *v;
    size_t n;
    const Diagnostic *d;
    const SourceFile *f;
    new_compiler(&c);
    /* BULLSHIT vs the one-token else-if */
    CHECK_STR(ts, lex_kinds(&c, "BULLSHIT\nBULLSHIT BECAUSE I'M GOING TO SAY PLEASE x\n"),
              "BULLSHIT NEWLINE BULLSHIT_BECAUSE_IM_GOING_TO_SAY_PLEASE IDENT NEWLINE EOF");
    CHECK_STR(ts, lex_kinds(&c, "BULLSHIT\nBECAUSE I'M GOING TO SAY PLEASE x\n"),
              "BULLSHIT NEWLINE BECAUSE_IM_GOING_TO_SAY_PLEASE IDENT NEWLINE EOF");
    CHECK_STR(ts, lex_kinds(&c, "a BULLSHIT b"), "IDENT BULLSHIT IDENT NEWLINE EOF");
    /* CHILL vs EVERYBODY CHILL */
    CHECK_STR(ts, lex_kinds(&c, "CHILL\nEVERYBODY\nCHILL\na EVERYBODY CHILL 2\n"),
              "CHILL NEWLINE IDENT NEWLINE CHILL NEWLINE IDENT EVERYBODY_CHILL INT NEWLINE EOF");
    /* IT'S ..., HE ... / HE'LL, I'M ..., YOU'RE ..., WHAT ... */
    CHECK_STR(ts, lex_kinds(&c, "IT'S SHOWTIME\nIT'S TURBO TIME i\na IT'S NOT A TUMOR b\n"),
              "ITS_SHOWTIME NEWLINE ITS_TURBO_TIME IDENT NEWLINE IDENT ITS_NOT_A_TUMOR IDENT NEWLINE EOF");
    CHECK_STR(ts, lex_kinds(&c, "HE'LL LIVE i\na HE HAD TO SPLIT b\n"),
              "HELL_LIVE IDENT NEWLINE IDENT HE_HAD_TO_SPLIT IDENT NEWLINE EOF");
    CHECK_STR(ts, lex_kinds(&c, "a I'M AN OBSOLETE DESIGN b I'M OLD NOT OBSOLETE c I'M A COP YOU IDIOT(i8, d)"),
              "IDENT IM_AN_OBSOLETE_DESIGN IDENT IM_OLD_NOT_OBSOLETE IDENT IM_A_COP_YOU_IDIOT LPAREN IDENT COMMA IDENT "
              "RPAREN NEWLINE EOF");
    CHECK_STR(ts, lex_kinds(&c, "a YOU'RE FIRED b: YOU'RE ONE UGLY MOTHERFUCKER"),
              "IDENT YOURE_FIRED IDENT COLON YOURE_ONE_UGLY_MOTHERFUCKER NEWLINE EOF");
    CHECK_STR(ts, lex_kinds(&c, "a WHAT A HOTHEAD 2\nWHAT THE FUCK DID I DO WRONG\n"),
              "IDENT WHAT_A_HOTHEAD INT NEWLINE WHAT_THE_FUCK_DID_I_DO_WRONG NEWLINE EOF");
    CHECK_STR(ts, lex_kinds(&c, "a YOU HIT LIKE A VEGETARIAN b YOU ARE NOT YOU YOU ARE ME c"),
              "IDENT YOU_HIT_LIKE_A_VEGETARIAN IDENT YOU_ARE_NOT_YOU_YOU_ARE_ME IDENT NEWLINE EOF");
    /* ternary, prefix operators, type aliases, declarations */
    CHECK_STR(ts, lex_kinds(&c, "IF IT BLEEDS c WE CAN KILL IT a BULLSHIT b GET UP 1"),
              "IF_IT_BLEEDS IDENT WE_CAN_KILL_IT IDENT BULLSHIT IDENT GET_UP INT NEWLINE EOF");
    CHECK_STR(ts, lex_kinds(&c, "NOT TO BE a TONIGHT HELL FREEZES OVER b GET DOWN c"),
              "NOT_TO_BE IDENT TONIGHT_HELL_FREEZES_OVER IDENT GET_DOWN IDENT NEWLINE EOF");
    CHECK_STR(ts, lex_kinds(&c, "HEY CHRISTMAS TREE y: BIG MISTAKE YOU SET US UP 5"),
              "HEY_CHRISTMAS_TREE IDENT COLON BIG_MISTAKE YOU_SET_US_UP INT NEWLINE EOF");
    CHECK_STR(ts, lex_kinds(&c, "HEY CHRISTMAS TREE b: TRUE LIES YOU SET US UP @NO PROBLEMO"),
              "HEY_CHRISTMAS_TREE IDENT COLON TRUE_LIES YOU_SET_US_UP AT_NO_PROBLEMO NEWLINE EOF");
    CHECK_STR(ts, lex_kinds(&c, "x: MILK IS FOR BABIES y: i64"), "IDENT COLON MILK_IS_FOR_BABIES IDENT COLON IDENT NEWLINE EOF");
    /* bitwise phrases */
    CHECK_STR(ts, lex_kinds(&c, "a THEY WERE ALL BAD b COOL PARTY c ONLY THEIR MOTHER CAN TELL THEM APART d"),
              "IDENT THEY_WERE_ALL_BAD IDENT COOL_PARTY IDENT ONLY_THEIR_MOTHER_CAN_TELL_THEM_APART IDENT NEWLINE EOF");
    /* partial M2 phrases are identifiers (legacy names keep working) */
    CHECK_STR(ts, lex_kinds(&c, "TRUE COOL BIG MILK IS FOR IF IT WE CAN KILL ONLY EVERYBODY TONIGHT"),
              "IDENT IDENT IDENT IDENT IDENT IDENT IDENT IDENT IDENT IDENT IDENT IDENT IDENT IDENT NEWLINE EOF");
    CHECK(ts, vec_len(c.diag.diags) == 0);
    /* M2 phrases re-split into identifiers (legacy atom lists) */
    {
        Token *r;
        v = lex_all(&c, add_src(&c, "DO IT NOW f TRUE LIES NOT TO BE\n"));
        CHECK_STR(ts, kinds(&c, v), "DO_IT_NOW IDENT TRUE_LIES NOT_TO_BE NEWLINE EOF");
        r = lex_resplit(&c, &v[2], &n);
        CHECK(ts, n == 2 && r[0].kind == TK_IDENT && r[1].kind == TK_IDENT && strcmp(r[1].v.s, "LIES") == 0);
        r = lex_resplit(&c, &v[3], &n);
        CHECK(ts, n == 3 && r[2].kind == TK_IDENT && strcmp(r[2].v.s, "BE") == 0);
        CHECK(ts, vec_len(c.diag.diags) == 0);
    }

    /* DILLON! YOU SON OF A BITCH: `!` is an in-phrase edge */
    f = add_src(&c, "DILLON! YOU SON OF A BITCH \"x\"\n");
    v = lex_all(&c, f);
    CHECK_STR(ts, kinds(&c, v), "DILLON_YOU_SON_OF_A_BITCH STRING NEWLINE EOF");
    CHECK(ts, v[0].nwords == 7 && v[0].word_spans[1].lo == 6 && v[0].word_spans[1].hi == 7);
    CHECK(ts, vec_len(c.diag.diags) == 0);
    CHECK_STR(ts, lex_kinds(&c, "DILLON ! YOU SON OF A BITCH 1"), "DILLON_YOU_SON_OF_A_BITCH INT NEWLINE EOF");
    /* back-off: DILLON!x, DILLON != x, DILLON!= x, a partial phrase */
    CHECK_STR(ts, lex_kinds(&c, "DILLON!x"), "IDENT BANG IDENT NEWLINE EOF");
    CHECK_STR(ts, lex_kinds(&c, "DILLON != x"), "IDENT NE IDENT NEWLINE EOF");
    CHECK_STR(ts, lex_kinds(&c, "DILLON!= x"), "IDENT NE IDENT NEWLINE EOF");
    CHECK_STR(ts, lex_kinds(&c, "DILLON! YOU SON x"), "IDENT BANG IDENT IDENT IDENT NEWLINE EOF");
    CHECK_STR(ts, lex_kinds(&c, "DILLON\n"), "IDENT NEWLINE EOF");
    CHECK(ts, vec_len(c.diag.diags) == 0);
    /* missing `!`: accepted with W0002 and a fix-it */
    f = add_src(&c, "DILLON YOU SON OF A BITCH 1\n");
    v = lex_all(&c, f);
    CHECK_STR(ts, kinds(&c, v), "DILLON_YOU_SON_OF_A_BITCH INT NEWLINE EOF");
    CHECK(ts, (v[0].flags & TF_MISSING_PUNCT) && v[0].nwords == 6);
    CHECK(ts, count_code(&c, DIAG_W0002) == 1);
    d = find_diag(&c, DIAG_W0002);
    CHECK(ts, d && d->span.lo == 0 && d->span.hi == 6 && vec_len(d->fixits) == 1);
    if (d && vec_len(d->fixits) == 1) {
        CHECK(ts, d->fixits[0].span.lo == 6 && d->fixits[0].span.hi == 6);
        CHECK_STR(ts, d->fixits[0].replacement, "!");
        CHECK(ts, strstr(d->msg, "`!`") != NULL);
    }
    /* re-split: DILLON, !, YOU, ... */
    {
        Token *r;
        v = lex_all(&c, add_src(&c, "DILLON! YOU SON OF A BITCH\n"));
        r = lex_resplit(&c, &v[0], &n);
        CHECK(ts, n == 7 && r[0].kind == TK_IDENT && r[1].kind == TK_BANG && r[2].kind == TK_IDENT);
    }
    CHECK(ts, !diag_has_errors(&c.diag));
    compiler_free(&c);
}

static void test_get_identifier(TestState *ts) {
    Compiler c;
    Token *v;
    new_compiler(&c);
    v = lex_all(&c, add_src(&c, "HEY CHRISTMAS TREE GET\nTALK TO THE HAND GET\n"));
    CHECK_STR(ts, kinds(&c, v), "HEY_CHRISTMAS_TREE IDENT NEWLINE TALK_TO_THE_HAND IDENT NEWLINE EOF");
    CHECK(ts, v[1].v.s == intern_cstr(&c.strs, "GET"));
    CHECK(ts, v[1].v.s == v[4].v.s);
    CHECK(ts, v[1].span.lo == 19 && v[1].span.hi == 22);
    CHECK(ts, v[1].word_spans == NULL && v[1].nwords == 1);
    CHECK(ts, vec_len(c.diag.diags) == 0);
    /* identifiers: [A-Za-z_][A-Za-z0-9_]* */
    v = lex_all(&c, add_src(&c, "_a1 var2 B_ x"));
    CHECK_STR(ts, kinds(&c, v), "IDENT IDENT IDENT IDENT NEWLINE EOF");
    CHECK_STR(ts, v[0].v.s, "_a1");
    CHECK_STR(ts, v[2].v.s, "B_");
    compiler_free(&c);
}

static void test_hasta_la_vista(TestState *ts) {
    Compiler c;
    Token *v;
    const Diagnostic *d;
    const SourceFile *f;
    new_compiler(&c);
    /* with the comma */
    f = add_src(&c, "HASTA LA VISTA, BABY\n");
    v = lex_all(&c, f);
    CHECK_STR(ts, kinds(&c, v), "HASTA_LA_VISTA_BABY NEWLINE EOF");
    CHECK(ts, v[0].nwords == 5);
    CHECK(ts, v[0].word_spans[3].lo == 14 && v[0].word_spans[3].hi == 15);
    CHECK(ts, v[0].word_spans[4].lo == 16 && v[0].word_spans[4].hi == 20);
    CHECK(ts, v[0].span.lo == 0 && v[0].span.hi == 20);
    CHECK(ts, count_code(&c, DIAG_W0002) == 0);
    /* no space after the comma */
    v = lex_all(&c, add_src(&c, "HASTA LA VISTA,BABY\n"));
    CHECK_STR(ts, kinds(&c, v), "HASTA_LA_VISTA_BABY NEWLINE EOF");
    CHECK(ts, count_code(&c, DIAG_W0002) == 0);
    /* without the comma: accepted with W0002 and a fix-it */
    f = add_src(&c, "HASTA LA VISTA BABY\n");
    v = lex_all(&c, f);
    CHECK_STR(ts, kinds(&c, v), "HASTA_LA_VISTA_BABY NEWLINE EOF");
    CHECK(ts, v[0].nwords == 4);
    CHECK(ts, v[0].flags & TF_MISSING_PUNCT);
    CHECK(ts, v[0].word_spans[3].lo == 15 && v[0].word_spans[3].hi == 19);
    CHECK(ts, count_code(&c, DIAG_W0002) == 1);
    d = find_diag(&c, DIAG_W0002);
    CHECK(ts, d && d->span.file == f->id && d->span.lo == 9 && d->span.hi == 14); /* VISTA */
    CHECK(ts, d && vec_len(d->fixits) == 1);
    if (d && vec_len(d->fixits) == 1) {
        CHECK(ts, d->fixits[0].span.lo == 14 && d->fixits[0].span.hi == 14);
        CHECK_STR(ts, d->fixits[0].replacement, ",");
    }
    CHECK(ts, !diag_has_errors(&c.diag));
    /* a comma not followed by the rest: back off to identifiers */
    v = lex_all(&c, add_src(&c, "HASTA LA VISTA, x\n"));
    CHECK_STR(ts, kinds(&c, v), "IDENT IDENT IDENT COMMA IDENT NEWLINE EOF");
    v = lex_all(&c, add_src(&c, "HASTA LA VISTA\n"));
    CHECK_STR(ts, kinds(&c, v), "IDENT IDENT IDENT NEWLINE EOF");
    CHECK(ts, count_code(&c, DIAG_W0002) == 1);
    /* -Wno-missing-comma silences the warning but keeps the token */
    compiler_free(&c);
    {
        Options o;
        const char *w[] = {"no-missing-comma"};
        options_init(&o);
        o.wflags = w;
        o.nwflags = 1;
        compiler_init(&c, &o);
        v = lex_all(&c, add_src(&c, "HASTA LA VISTA BABY\n"));
        CHECK_STR(ts, kinds(&c, v), "HASTA_LA_VISTA_BABY NEWLINE EOF");
        CHECK(ts, vec_len(c.diag.diags) == 0);
        compiler_free(&c);
    }
}

static void test_line_endings(TestState *ts) {
    Compiler c;
    Token *v;
    const SourceFile *f;
    LineCol lc;
    new_compiler(&c);
    /* CRLF */
    f = add_src(&c, "IT'S SHOWTIME\r\nTALK TO THE HAND \"hi\"\r\nYOU HAVE BEEN TERMINATED\r\n");
    v = lex_all(&c, f);
    CHECK_STR(ts, kinds(&c, v), "ITS_SHOWTIME NEWLINE TALK_TO_THE_HAND STRING NEWLINE YOU_HAVE_BEEN_TERMINATED NEWLINE EOF");
    CHECK_STR(ts, v[3].v.s, "hi");
    lc = source_line_col(f, v[5].span.lo);
    CHECK(ts, lc.line == 3 && lc.col == 1);
    /* lone CR is whitespace */
    CHECK_STR(ts, lex_kinds(&c, "a\rb\n"), "IDENT IDENT NEWLINE EOF");
    /* BOM */
    f = add_src(&c, "\xEF\xBB\xBFIT'S SHOWTIME\nYOU HAVE BEEN TERMINATED\n");
    v = lex_all(&c, f);
    CHECK_STR(ts, kinds(&c, v), "ITS_SHOWTIME NEWLINE YOU_HAVE_BEEN_TERMINATED NEWLINE EOF");
    CHECK(ts, v[0].span.lo == 0);
    CHECK(ts, count_code(&c, DIAG_E0003) == 0);
    /* no final newline: a NEWLINE is still produced before EOF */
    f = add_src(&c, "IT'S SHOWTIME\nYOU HAVE BEEN TERMINATED");
    v = lex_all(&c, f);
    CHECK_STR(ts, kinds(&c, v), "ITS_SHOWTIME NEWLINE YOU_HAVE_BEEN_TERMINATED NEWLINE EOF");
    CHECK(ts, v[3].span.lo == f->len && v[3].span.hi == f->len);
    /* blank lines collapse; leading blank lines produce nothing */
    CHECK_STR(ts, lex_kinds(&c, "\n\n  \n\ta\n\n\n \t\nb\n\n"), "IDENT NEWLINE IDENT NEWLINE EOF");
    CHECK_STR(ts, lex_kinds(&c, ""), "EOF");
    CHECK_STR(ts, lex_kinds(&c, "\n\n"), "EOF");
    CHECK_STR(ts, lex_kinds(&c, "// only a comment"), "EOF");
    /* comments */
    CHECK_STR(ts, lex_kinds(&c, "a // GET UP \"x\n// whole line\nb"), "IDENT NEWLINE IDENT NEWLINE EOF");
    CHECK_STR(ts, lex_kinds(&c, "a / b"), "IDENT SLASH IDENT NEWLINE EOF");
    /* NEWLINE suppressed inside ( [ { */
    CHECK_STR(ts, lex_kinds(&c, "f(\n1,\n2\n)\nx [\n] {\n}\n"),
              "IDENT LPAREN INT COMMA INT RPAREN NEWLINE IDENT LBRACKET RBRACKET LBRACE RBRACE NEWLINE EOF");
    CHECK_STR(ts, lex_kinds(&c, ")\n)\na\n"), "RPAREN NEWLINE RPAREN NEWLINE IDENT NEWLINE EOF");
    CHECK(ts, vec_len(c.diag.diags) == 0);
    compiler_free(&c);
}

static void test_word_spans(TestState *ts) {
    Compiler c;
    Token *v;
    const SourceFile *f;
    new_compiler(&c);
    f = add_src(&c, "x\n  TALK  TO THE\tHAND y\n");
    v = lex_all(&c, f);
    CHECK_STR(ts, kinds(&c, v), "IDENT NEWLINE TALK_TO_THE_HAND IDENT NEWLINE EOF");
    CHECK(ts, v[2].nwords == 4);
    CHECK(ts, v[2].word_spans[0].lo == 4 && v[2].word_spans[0].hi == 8);
    CHECK(ts, v[2].word_spans[1].lo == 10 && v[2].word_spans[1].hi == 12);
    CHECK(ts, v[2].word_spans[2].lo == 13 && v[2].word_spans[2].hi == 16);
    CHECK(ts, v[2].word_spans[3].lo == 17 && v[2].word_spans[3].hi == 21);
    CHECK(ts, v[2].span.lo == 4 && v[2].span.hi == 21);
    CHECK(ts, v[2].span.file == f->id && v[2].word_spans[3].file == f->id);
    CHECK(ts, v[2].flags & TF_LINE_START);
    CHECK(ts, !(v[3].flags & TF_LINE_START) && (v[3].flags & TF_SPACE_BEFORE));
    CHECK(ts, v[1].span.lo == 1 && v[1].span.hi == 2);
    compiler_free(&c);
}

static void test_resplit(TestState *ts) {
    Compiler c;
    Token *v, *r;
    size_t n;
    const SourceFile *f;
    new_compiler(&c);
    /* GET UP -> two identifiers */
    f = add_src(&c, "DO IT NOW f GET UP\n");
    v = lex_all(&c, f);
    CHECK_STR(ts, kinds(&c, v), "DO_IT_NOW IDENT GET_UP NEWLINE EOF");
    r = lex_resplit(&c, &v[2], &n);
    CHECK(ts, n == 2);
    CHECK(ts, r[0].kind == TK_IDENT && r[0].v.s == intern_cstr(&c.strs, "GET"));
    CHECK(ts, r[1].kind == TK_IDENT && r[1].v.s == intern_cstr(&c.strs, "UP"));
    CHECK(ts, (r[0].flags & TF_RESPLIT) && (r[1].flags & TF_RESPLIT));
    CHECK(ts, (r[0].flags & TF_SPACE_BEFORE) && (r[1].flags & TF_SPACE_BEFORE));
    CHECK(ts, r[0].span.lo == 12 && r[0].span.hi == 15 && r[1].span.lo == 16 && r[1].span.hi == 18);
    CHECK(ts, r[0].word_spans == NULL && r[0].nwords == 1);
    CHECK(ts, vec_len(c.diag.diags) == 0);
    /* a multi-word run like TRUE LIES: every word re-split */
    v = lex_all(&c, add_src(&c, "YOU ARE NOT YOU YOU ARE ME\n"));
    r = lex_resplit(&c, &v[0], &n);
    CHECK(ts, n == 7);
    CHECK(ts, n == 7 && r[6].kind == TK_IDENT && strcmp(r[6].v.s, "ME") == 0);
    /* HASTA LA VISTA, BABY -> 4 identifiers and a comma */
    v = lex_all(&c, add_src(&c, "HASTA LA VISTA, BABY\n"));
    r = lex_resplit(&c, &v[0], &n);
    CHECK(ts, n == 5);
    CHECK(ts, n == 5 && r[3].kind == TK_COMMA && r[4].kind == TK_IDENT);
    CHECK(ts, n == 5 && !(r[3].flags & TF_SPACE_BEFORE) && (r[4].flags & TF_SPACE_BEFORE));
    /* soft keywords become identifiers */
    v = lex_all(&c, add_src(&c, "TALK TO THE HAND CHILL\nBULLSHIT\n"));
    CHECK_STR(ts, kinds(&c, v), "TALK_TO_THE_HAND CHILL NEWLINE BULLSHIT NEWLINE EOF");
    CHECK(ts, keyword_is_soft(v[1].kind) && keyword_is_soft(v[3].kind));
    r = lex_resplit(&c, &v[1], &n);
    CHECK(ts, n == 1 && r[0].kind == TK_IDENT && strcmp(r[0].v.s, "CHILL") == 0);
    r = lex_resplit(&c, &v[3], &n);
    CHECK(ts, n == 1 && r[0].kind == TK_IDENT && strcmp(r[0].v.s, "BULLSHIT") == 0 && (r[0].flags & TF_LINE_START));
    CHECK(ts, vec_len(c.diag.diags) == 0);
    /* non-keyword tokens are returned unchanged */
    r = lex_resplit(&c, &v[2], &n);
    CHECK(ts, n == 1 && r[0].kind == TK_NEWLINE);
    /* YOU'RE FIRED cannot be re-split: E0011 once */
    v = lex_all(&c, add_src(&c, "YOU'RE FIRED\n"));
    CHECK_STR(ts, kinds(&c, v), "YOURE_FIRED NEWLINE EOF");
    r = lex_resplit(&c, &v[0], &n);
    CHECK(ts, n == 2 && r[0].kind == TK_ERROR && r[1].kind == TK_IDENT);
    CHECK(ts, count_code(&c, DIAG_E0011) == 1);
    /* @NO PROBLEMO and BECAUSE I'M ... likewise, one error per token */
    v = lex_all(&c, add_src(&c, "BECAUSE I'M GOING TO SAY PLEASE @NO PROBLEMO\n"));
    CHECK_STR(ts, kinds(&c, v), "BECAUSE_IM_GOING_TO_SAY_PLEASE AT_NO_PROBLEMO NEWLINE EOF");
    r = lex_resplit(&c, &v[0], &n);
    CHECK(ts, n == 6 && r[1].kind == TK_ERROR && r[0].kind == TK_IDENT);
    r = lex_resplit(&c, &v[1], &n);
    CHECK(ts, n == 2 && r[0].kind == TK_ERROR && r[1].kind == TK_IDENT);
    CHECK(ts, count_code(&c, DIAG_E0011) == 3);
    compiler_free(&c);
}

static void test_peek_push(TestState *ts) {
    Compiler c;
    Lexer lx;
    Token t, *r;
    const Token *p;
    size_t n;
    new_compiler(&c);
    lexer_init(&lx, &c, add_src(&c, "DO IT NOW f GET UP 1\n"));
    p = lexer_peek(&lx, 0);
    CHECK(ts, p->kind == TK_DO_IT_NOW);
    p = lexer_peek(&lx, 3);
    CHECK(ts, p->kind == TK_INT);
    p = lexer_peek(&lx, 2);
    CHECK(ts, p->kind == TK_GET_UP);
    t = lexer_next(&lx);
    CHECK(ts, t.kind == TK_DO_IT_NOW);
    t = lexer_next(&lx);
    CHECK(ts, t.kind == TK_IDENT);
    t = lexer_next(&lx);
    CHECK(ts, t.kind == TK_GET_UP);
    r = lex_resplit(&c, &t, &n);
    lexer_push_front(&lx, r, n);
    CHECK(ts, lexer_peek(&lx, 0)->kind == TK_IDENT && strcmp(lexer_peek(&lx, 0)->v.s, "GET") == 0);
    CHECK(ts, lexer_peek(&lx, 1)->kind == TK_IDENT && strcmp(lexer_peek(&lx, 1)->v.s, "UP") == 0);
    CHECK(ts, lexer_peek(&lx, 2)->kind == TK_INT);
    CHECK(ts, lexer_peek(&lx, 3)->kind == TK_NEWLINE);
    t = lexer_next(&lx);
    CHECK(ts, t.kind == TK_IDENT && strcmp(t.v.s, "GET") == 0);
    t = lexer_next(&lx);
    CHECK(ts, t.kind == TK_IDENT && strcmp(t.v.s, "UP") == 0);
    t = lexer_next(&lx);
    CHECK(ts, t.kind == TK_INT && t.v.i == 1);
    t = lexer_next(&lx);
    CHECK(ts, t.kind == TK_NEWLINE);
    t = lexer_next(&lx);
    CHECK(ts, t.kind == TK_EOF);
    t = lexer_next(&lx);
    CHECK(ts, t.kind == TK_EOF); /* forever */
    CHECK(ts, lexer_peek(&lx, 3)->kind == TK_EOF);
    compiler_free(&c);
}

static void test_minus(TestState *ts) {
    Compiler c;
    Token *v;
    new_compiler(&c);
    v = lex_all(&c, add_src(&c, "a -1"));
    CHECK_STR(ts, kinds(&c, v), "IDENT MINUS INT NEWLINE EOF");
    CHECK(ts, (v[1].flags & TF_SPACE_BEFORE) && (v[1].flags & TF_DIGIT_AFTER));
    CHECK(ts, v[2].v.i == 1 && !(v[2].flags & TF_SPACE_BEFORE));
    v = lex_all(&c, add_src(&c, "a - 1"));
    CHECK_STR(ts, kinds(&c, v), "IDENT MINUS INT NEWLINE EOF");
    CHECK(ts, (v[1].flags & TF_SPACE_BEFORE) && !(v[1].flags & TF_DIGIT_AFTER));
    v = lex_all(&c, add_src(&c, "a-1"));
    CHECK_STR(ts, kinds(&c, v), "IDENT MINUS INT NEWLINE EOF");
    CHECK(ts, !(v[1].flags & TF_SPACE_BEFORE) && (v[1].flags & TF_DIGIT_AFTER));
    v = lex_all(&c, add_src(&c, "TALK TO THE HAND -111"));
    CHECK_STR(ts, kinds(&c, v), "TALK_TO_THE_HAND MINUS INT NEWLINE EOF");
    CHECK(ts, (v[1].flags & TF_SPACE_BEFORE) && (v[1].flags & TF_DIGIT_AFTER) && v[2].v.i == 111);
    v = lex_all(&c, add_src(&c, "-2147483648"));
    CHECK(ts, v[0].kind == TK_MINUS && (v[0].flags & TF_LINE_START) && v[1].v.i == 2147483648u);
    CHECK(ts, (v[0].flags & TF_SPACE_BEFORE) && (v[0].flags & TF_DIGIT_AFTER));
    /* the legacy atom list: `a -1` is two atoms (the parser decides) */
    v = lex_all(&c, add_src(&c, "DO IT NOW f a -1"));
    CHECK_STR(ts, kinds(&c, v), "DO_IT_NOW IDENT IDENT MINUS INT NEWLINE EOF");
    CHECK(ts, (v[3].flags & TF_SPACE_BEFORE) && (v[3].flags & TF_DIGIT_AFTER) && v[4].v.i == 1);
    /* other neighbours */
    v = lex_all(&c, add_src(&c, "a -x (-1) - -1 --2 x-0x1 GET DOWN 1"));
    CHECK_STR(ts, kinds(&c, v), "IDENT MINUS IDENT LPAREN MINUS INT RPAREN MINUS MINUS INT MINUS MINUS INT IDENT MINUS INT "
                                "GET_DOWN INT NEWLINE EOF");
    CHECK(ts, (v[1].flags & TF_SPACE_BEFORE) && !(v[1].flags & TF_DIGIT_AFTER));
    CHECK(ts, !(v[4].flags & TF_SPACE_BEFORE) && (v[4].flags & TF_DIGIT_AFTER));
    CHECK(ts, (v[7].flags & TF_SPACE_BEFORE) && !(v[7].flags & TF_DIGIT_AFTER));
    CHECK(ts, (v[8].flags & TF_SPACE_BEFORE) && (v[8].flags & TF_DIGIT_AFTER));
    CHECK(ts, (v[10].flags & TF_SPACE_BEFORE) && !(v[10].flags & TF_DIGIT_AFTER));
    CHECK(ts, !(v[11].flags & TF_SPACE_BEFORE) && (v[11].flags & TF_DIGIT_AFTER));
    CHECK(ts, !(v[14].flags & TF_SPACE_BEFORE) && (v[14].flags & TF_DIGIT_AFTER) && v[15].radix == 16);
    /* after a tab, at line start after blanks, and after a comment line */
    v = lex_all(&c, add_src(&c, "a\t-1\n   -1\n"));
    CHECK(ts, (v[1].flags & TF_SPACE_BEFORE) && (v[4].flags & TF_SPACE_BEFORE) && (v[4].flags & TF_LINE_START));
    CHECK(ts, vec_len(c.diag.diags) == 0);
    compiler_free(&c);
}

static void test_symbols(TestState *ts) {
    Compiler c;
    new_compiler(&c);
    CHECK_STR(ts, lex_kinds(&c, "( ) [ ] { } , . : ... + - * / % & | ^ ~ ! == != < <= > >= << >> && ||"),
              "LPAREN RPAREN LBRACKET RBRACKET LBRACE RBRACE COMMA DOT COLON ELLIPSIS PLUS MINUS STAR SLASH PERCENT "
              "AMP PIPE CARET TILDE BANG EQEQ NE LT LE GT GE SHL SHR ANDAND OROR NEWLINE EOF");
    CHECK_STR(ts, lex_kinds(&c, "a..b"), "IDENT DOT DOT IDENT NEWLINE EOF");
    CHECK_STR(ts, lex_kinds(&c, "a<<=b"), "IDENT SHL ERROR IDENT NEWLINE EOF");
    CHECK(ts, count_code(&c, DIAG_E0006) == 1);
    /* maximal munch, no spaces */
    CHECK_STR(ts, lex_kinds(&c, "a<<b<=c<d>>e>=f>g==h!=i&&j&k||l|m^n~o!p%q/r*s+t-u"),
              "IDENT SHL IDENT LE IDENT LT IDENT SHR IDENT GE IDENT GT IDENT EQEQ IDENT NE IDENT ANDAND IDENT AMP IDENT "
              "OROR IDENT PIPE IDENT CARET IDENT TILDE IDENT BANG IDENT PERCENT IDENT SLASH IDENT STAR IDENT PLUS IDENT "
              "MINUS IDENT NEWLINE EOF");
    CHECK_STR(ts, lex_kinds(&c, "<<< >>> &&& ||| !!a !== <=> ....."),
              "SHL LT SHR GT ANDAND AMP OROR PIPE BANG BANG IDENT NE ERROR LE GT ELLIPSIS DOT DOT NEWLINE EOF");
    CHECK(ts, count_code(&c, DIAG_E0006) == 2);
    /* `=` alone is not an operator: E0006 with a hint */
    CHECK_STR(ts, lex_kinds(&c, "a = b"), "IDENT ERROR IDENT NEWLINE EOF");
    CHECK(ts, count_code(&c, DIAG_E0006) == 3);
    compiler_free(&c);
}

static void test_integers(TestState *ts) {
    Compiler c;
    Token *v;
    new_compiler(&c);
    v = lex_all(&c, add_src(&c, "0 123 007 18446744073709551615"));
    CHECK_STR(ts, kinds(&c, v), "INT INT INT INT NEWLINE EOF");
    CHECK(ts, v[0].v.i == 0 && v[1].v.i == 123 && v[2].v.i == 7 && v[3].v.i == UINT64_MAX);
    CHECK(ts, vec_len(c.diag.diags) == 0);
    v = lex_all(&c, add_src(&c, "18446744073709551616 x"));
    CHECK_STR(ts, kinds(&c, v), "ERROR IDENT NEWLINE EOF");
    CHECK(ts, count_code(&c, DIAG_E0008) == 1);
    v = lex_all(&c, add_src(&c, "HEY CHRISTMAS TREE 1VAR"));
    CHECK_STR(ts, kinds(&c, v), "HEY_CHRISTMAS_TREE ERROR NEWLINE EOF");
    CHECK(ts, v[1].span.lo == 19 && v[1].span.hi == 23);
    CHECK(ts, count_code(&c, DIAG_E0008) == 1 && count_code(&c, DIAG_E0012) == 1);
    /* M2: hex, binary and `_` separators are integers; M3: floats are TK_FLOAT */
    v = lex_all(&c, add_src(&c, "0x1F 0b101 1_000 1.5 2e9 3.25e-3 1_000.5"));
    CHECK_STR(ts, kinds(&c, v), "INT INT INT FLOAT FLOAT FLOAT FLOAT NEWLINE EOF");
    CHECK(ts, v[0].v.i == 31 && v[0].radix == 16 && v[1].v.i == 5 && v[1].radix == 2);
    CHECK(ts, v[2].v.i == 1000 && v[2].radix == 10);
    CHECK(ts, v[3].v.f == 1.5 && v[4].v.f == 2e9 && v[5].v.f == 3.25e-3 && v[6].v.f == 1000.5);
    CHECK(ts, (v[6].flags & TF_DIGIT_SEP) && !(v[5].flags & TF_DIGIT_SEP));
    CHECK(ts, count_code(&c, DIAG_E0199) == 0);
    CHECK(ts, count_code(&c, DIAG_E0008) == 1 && count_code(&c, DIAG_E0012) == 1);
    compiler_free(&c);
}

/* Lex `text` in a fresh compiler: the kinds, and how many diagnostics of
 * `code` it produced; *tok0 receives the first token. */
static const char *lex1(Compiler *c, const char *text, DiagCode code, size_t *ncode, Token *tok0) {
    size_t before = count_code(c, code);
    Token *v = lex_all(c, add_src(c, text));
    if (ncode) *ncode = count_code(c, code) - before;
    if (tok0) *tok0 = v[0];
    return kinds(c, v);
}

/* M3: float literals (lexer.h TK_FLOAT) and their errors. */
static void test_floats(TestState *ts) {
    Compiler c;
    Token *v, t;
    size_t n;
    const Diagnostic *d;
    new_compiler(&c);
    /* the grammar: digits '.' digits [exp] | digits exp; leading zeros */
    v = lex_all(&c, add_src(&c, "1.5 1e9 2.5e-3 1_000.5 1E+3 007.5 0.0 6.02e23 1e0_1"));
    CHECK_STR(ts, kinds(&c, v), "FLOAT FLOAT FLOAT FLOAT FLOAT FLOAT FLOAT FLOAT FLOAT NEWLINE EOF");
    CHECK(ts, v[0].v.f == 1.5 && v[1].v.f == 1e9 && v[2].v.f == 2.5e-3 && v[3].v.f == 1000.5);
    CHECK(ts, v[4].v.f == 1000.0 && v[5].v.f == 7.5 && v[6].v.f == 0.0 && v[7].v.f == 6.02e23 && v[8].v.f == 1e1);
    CHECK(ts, v[0].span.lo == 0 && v[0].span.hi == 3 && v[3].span.hi - v[3].span.lo == 7);
    CHECK(ts, (v[3].flags & TF_DIGIT_SEP) && (v[8].flags & TF_DIGIT_SEP) && !(v[0].flags & TF_DIGIT_SEP));
    CHECK(ts, vec_len(c.diag.diags) == 0);
    /* f32: rounded once from the text; +inf when only f32 overflows; a
     * subnormal or zero underflow is accepted silently */
    v = lex_all(&c, add_src(&c, "0.1 16777217.0 3.4028235e38 1e39 1e-400 4.9e-324"));
    CHECK_STR(ts, kinds(&c, v), "FLOAT FLOAT FLOAT FLOAT FLOAT FLOAT NEWLINE EOF");
    CHECK(ts, v[0].f32 == 0.1f && v[0].v.f == 0.1);
    CHECK(ts, v[1].f32 == 16777216.0f && v[1].v.f == 16777217.0);
    CHECK(ts, v[2].f32 == 3.4028235e38f);
    CHECK(ts, v[3].v.f == 1e39 && v[3].f32 > 3.4028235e38f);
    CHECK(ts, v[4].v.f == 0.0 && v[5].v.f > 0.0);
    CHECK(ts, vec_len(c.diag.diags) == 0);
    /* a minus is its own token, flagged digit-after */
    v = lex_all(&c, add_src(&c, "-1.5 a -2e3"));
    CHECK_STR(ts, kinds(&c, v), "MINUS FLOAT IDENT MINUS FLOAT NEWLINE EOF");
    CHECK(ts, (v[0].flags & TF_DIGIT_AFTER) && (v[3].flags & TF_DIGIT_AFTER) && (v[3].flags & TF_SPACE_BEFORE));
    /* E0014: `1.`, `.5`, an exponent without digits, misplaced `_`, overflow */
    CHECK_STR(ts, lex1(&c, "1. x", DIAG_E0014, &n, &t), "ERROR IDENT NEWLINE EOF");
    CHECK(ts, n == 1 && t.span.lo == 0 && t.span.hi == 2);
    d = c.diag.diags[vec_len(c.diag.diags) - 1];
    CHECK(ts, d->span.lo == 1 && vec_len(d->fixits) == 1 && strcmp(d->fixits[0].replacement, "0") == 0);
    CHECK_STR(ts, lex1(&c, "1.e5 7.x", DIAG_E0014, &n, NULL), "ERROR ERROR NEWLINE EOF");
    CHECK(ts, n == 2);
    CHECK_STR(ts, lex1(&c, ".5 + .25e1", DIAG_E0014, &n, &t), "ERROR PLUS ERROR NEWLINE EOF");
    CHECK(ts, n == 2 && t.span.lo == 0 && t.span.hi == 2);
    d = c.diag.diags[vec_len(c.diag.diags) - 1];
    CHECK(ts, vec_len(d->fixits) == 1 && d->fixits[0].span.lo == d->fixits[0].span.hi);
    CHECK_STR(ts, lex1(&c, "1e 1e+ 2E- x", DIAG_E0014, &n, NULL), "ERROR ERROR ERROR IDENT NEWLINE EOF");
    CHECK(ts, n == 3);
    CHECK_STR(ts, lex1(&c, "1_.5 1._5 1.5_ 1__0.5 1e_5", DIAG_E0014, &n, NULL), "ERROR ERROR ERROR ERROR ERROR NEWLINE EOF");
    CHECK(ts, n == 5);
    CHECK_STR(ts, lex1(&c, "1e400 1.7976931348623159e308 -1e999", DIAG_E0014, &n, NULL),
              "ERROR ERROR MINUS ERROR NEWLINE EOF");
    CHECK(ts, n == 3);
    CHECK_STR(ts, lex1(&c, "1.7976931348623157e308", DIAG_E0014, &n, &t), "FLOAT NEWLINE EOF");
    CHECK(ts, n == 0 && t.v.f > 1.7e308);
    /* a `.` after an operand is member access, not `.5` */
    CHECK_STR(ts, lex_kinds(&c, "a.5 (x).5 a[0].5 a._5"),
              "IDENT DOT INT LPAREN IDENT RPAREN DOT INT IDENT LBRACKET INT RBRACKET DOT INT IDENT DOT IDENT NEWLINE EOF");
    /* `...` stays an ellipsis */
    CHECK_STR(ts, lex_kinds(&c, "f(a, ...)"), "IDENT LPAREN IDENT COMMA ELLIPSIS RPAREN NEWLINE EOF");
    /* E0012: a float running into letters (no suffixes); `1Ex` is a name error */
    CHECK_STR(ts, lex1(&c, "1.5x 1e5f 2.0f32 1Ex", DIAG_E0012, &n, NULL), "ERROR ERROR ERROR ERROR NEWLINE EOF");
    CHECK(ts, n == 4);
    /* E0008: hexadecimal floats are not supported (with a note) */
    CHECK_STR(ts, lex1(&c, "0x1p3 0x1.8p+3 0X1P-2 0xFF", DIAG_E0008, &n, &t), "ERROR ERROR ERROR INT NEWLINE EOF");
    CHECK(ts, n == 3 && t.span.hi == 5);
    d = find_diag(&c, DIAG_E0008);
    CHECK(ts, d && strstr(d->msg, "hexadecimal floating-point") != NULL && vec_len(d->notes) == 1);
    CHECK(ts, count_code(&c, DIAG_E0199) == 0);
    compiler_free(&c);
    /* the token dump: %.17g and f32=%.9g */
    new_compiler(&c);
    CHECK_STR(ts, dump(&c, "0.1 1e39 -2.5"),
              "1:1-1:4 FLOAT 0.10000000000000001 f32=0.100000001\n"
              "1:5-1:9 FLOAT 9.9999999999999994e+38 f32=inf\n"
              "1:10-1:11 MINUS space-before digit-after\n"
              "1:11-1:14 FLOAT 2.5 f32=2.5\n"
              "1:14-1:14 NEWLINE\n"
              "1:14-1:14 EOF\n");
    compiler_free(&c);
}

/* M3 phrases: the prefix conflicts named in keywords.def spelled out, and
 * the contextual words FROM / UNTIL / BY / IN are always identifiers. */
static void test_m3_phrases(TestState *ts) {
    Compiler c;
    new_compiler(&c);
    CHECK_STR(ts, lex_kinds(&c, "GET OUT GET UP GET DOWN GET"), "GET_OUT GET_UP GET_DOWN IDENT NEWLINE EOF");
    CHECK_STR(ts, lex_kinds(&c, "DO IT AGAIN x"), "DO_IT_AGAIN IDENT NEWLINE EOF");
    CHECK_STR(ts, lex_kinds(&c, "DO IT NOW\nDO IT"), "DO_IT_NOW NEWLINE IDENT IDENT NEWLINE EOF");
    CHECK_STR(ts, lex_kinds(&c, "I WON'T BE BACK 3"), "I_WONT_BE_BACK INT NEWLINE EOF");
    CHECK_STR(ts, lex_kinds(&c, "I'LL BE BACK I LET HIM GO"), "ILL_BE_BACK I_LET_HIM_GO NEWLINE EOF");
    CHECK_STR(ts, lex_kinds(&c, "YOU LACK DISCIPLINE YOU SET US UP"), "YOU_LACK_DISCIPLINE YOU_SET_US_UP NEWLINE EOF");
    CHECK_STR(ts, lex_kinds(&c, "LET'S PARTY a LET OFF SOME STEAM BENNET"), "LETS_PARTY IDENT LET_OFF_SOME_STEAM_BENNET NEWLINE EOF");
    CHECK_STR(ts, lex_kinds(&c, "COME ON DO IT NOW"), "COME_ON_DO_IT IDENT NEWLINE EOF");
    CHECK_STR(ts, lex_kinds(&c, "COME ON DO IT AGAIN"), "COME_ON_DO_IT IDENT NEWLINE EOF");
    CHECK_STR(ts, lex_kinds(&c, "x: THE ICE AGE"), "IDENT COLON THE_ICE_AGE NEWLINE EOF");
    CHECK_STR(ts, lex_kinds(&c, "THE ICE x ONE MORE x MY DAD x"), "IDENT IDENT IDENT IDENT IDENT IDENT IDENT IDENT IDENT NEWLINE EOF");
    CHECK_STR(ts, lex_kinds(&c, "STICK AROUND x ONE MORE REP x GET UP 1"),
              "STICK_AROUND IDENT ONE_MORE_REP IDENT GET_UP INT NEWLINE EOF");
    CHECK_STR(ts, lex_kinds(&c, "WHO IS YOUR DADDY AND WHAT DOES HE DO x\nMY DAD IS 1, 2\nSTOP WHINING"),
              "WHO_IS_YOUR_DADDY_AND_WHAT_DOES_HE_DO IDENT NEWLINE MY_DAD_IS INT COMMA INT NEWLINE STOP_WHINING "
              "NEWLINE EOF");
    CHECK_STR(ts, lex_kinds(&c, "DON'T DISTURB MY FRIEND HE'S DEAD TIRED outer"),
              "DONT_DISTURB_MY_FRIEND_HES_DEAD_TIRED IDENT NEWLINE EOF");
    CHECK(ts, !diag_has_errors(&c.diag));
    /* the contextual words are plain identifiers everywhere */
    {
        Token *v = lex_all(&c, add_src(&c, "TWO WEEKS IN FROM FROM UNTIL UNTIL BY BY"));
        size_t i;
        CHECK_STR(ts, kinds(&c, v), "TWO_WEEKS IDENT IDENT IDENT IDENT IDENT IDENT IDENT NEWLINE EOF");
        for (i = 1; i < 8 && i < vec_len(v); i++) CHECK(ts, v[i].v.s != NULL);
    }
    /* an apostrophe word that starts no complete M3 phrase is E0006 with the
     * phrase suggested */
    {
        Token *v = lex_all(&c, add_src(&c, "DON'T DISTURB MY FRIEND HE'S DEAD TIRD"));
        const Diagnostic *d = find_diag(&c, DIAG_E0006);
        CHECK(ts, v[0].kind == TK_ERROR && d != NULL);
        CHECK(ts, d && vec_len(d->fixits) == 1 &&
                      strcmp(d->fixits[0].replacement, "DON'T DISTURB MY FRIEND HE'S DEAD TIRED") == 0);
    }
    /* a statement phrase at a line start ends an unclosed bracket */
    CHECK_STR(ts, lex_kinds(&c, "f(1\nGET OUT\nx"), "IDENT LPAREN INT NEWLINE GET_OUT NEWLINE IDENT NEWLINE EOF");
    compiler_free(&c);
}

/* M4 phrases (keywords.def "M4 PHRASES"): whole phrases only, partial
 * matches fall back to identifiers, const / volatile stay identifiers,
 * punctuation `[ ] { } . :` and newline suppression inside `[ {`. */
static void test_m4_phrases(TestState *ts) {
    Compiler c;
    new_compiler(&c);
    CHECK_STR(ts, lex_kinds(&c, "x: POINT BLANK EVERYTHING FREEZES u8"),
              "IDENT COLON POINT_BLANK EVERYTHING_FREEZES IDENT NEWLINE EOF");
    CHECK_STR(ts, lex_kinds(&c, "PHASED PLASMA RIFLE IN THE 3 WATT RANGE i32"),
              "PHASED_PLASMA_RIFLE_IN_THE INT WATT_RANGE IDENT NEWLINE EOF");
    CHECK_STR(ts, lex_kinds(&c, "SARAH CONNOR x OPEN YOUR MIND p"), "SARAH_CONNOR IDENT OPEN_YOUR_MIND IDENT NEWLINE EOF");
    CHECK_STR(ts, lex_kinds(&c, "PUMPING IRON(str) REMEMBER IT FOR YOU WHOLESALE(u8, n)"),
              "PUMPING_IRON LPAREN IDENT RPAREN REMEMBER_IT_FOR_YOU_WHOLESALE LPAREN IDENT COMMA IDENT RPAREN NEWLINE EOF");
    CHECK_STR(ts, lex_kinds(&c, "YOU'VE JUST BEEN ERASED p"), "YOUVE_JUST_BEEN_ERASED IDENT NEWLINE EOF");
    CHECK_STR(ts, lex_kinds(&c, "p == @PLAIN ZERO"), "IDENT EQEQ AT_PLAIN_ZERO NEWLINE EOF");
    /* partial phrases are identifiers (legacy names keep working) */
    CHECK_STR(ts, lex_kinds(&c, "POINT SARAH OPEN YOUR PUMPING REMEMBER IT WATT PHASED PLASMA"),
              "IDENT IDENT IDENT IDENT IDENT IDENT IDENT IDENT IDENT IDENT NEWLINE EOF");
    /* const / volatile are identifiers; only parse_type.c reads them */
    CHECK_STR(ts, lex_kinds(&c, "*const u8 *volatile u32 const volatile"),
              "STAR IDENT IDENT STAR IDENT IDENT IDENT IDENT NEWLINE EOF");
    /* postfix and brace punctuation */
    CHECK_STR(ts, lex_kinds(&c, "a[1:2].len {1, 2,} &x **p"),
              "IDENT LBRACKET INT COLON INT RBRACKET DOT IDENT LBRACE INT COMMA INT COMMA RBRACE AMP IDENT STAR STAR "
              "IDENT NEWLINE EOF");
    /* NEWLINE is suppressed inside `[` and `{`; a statement phrase at the
     * start of a line still ends an unclosed one */
    CHECK_STR(ts, lex_kinds(&c, "{1,\n 2}\na[\n0]"), "LBRACE INT COMMA INT RBRACE NEWLINE IDENT LBRACKET INT RBRACKET NEWLINE EOF");
    CHECK_STR(ts, lex_kinds(&c, "{1,\nYOU'VE JUST BEEN ERASED p"),
              "LBRACE INT COMMA NEWLINE YOUVE_JUST_BEEN_ERASED IDENT NEWLINE EOF");
    CHECK(ts, !diag_has_errors(&c.diag));
    compiler_free(&c);
}

static void test_integer_forms(TestState *ts) {
    Compiler c;
    Token t;
    size_t n;
    const Diagnostic *d;
    Token *v;
    new_compiler(&c);
    /* valid forms */
    v = lex_all(&c, add_src(&c, "0 0x0 0X0 0b0 0B1 0xFFFFFFFFFFFFFFFF 0xffff_ffff_ffff_ffff 0xDeadBeef "
                                "0b1111_0000 1_000_000 007 0b1111111111111111111111111111111111111111111111111111111111111111"));
    CHECK_STR(ts, kinds(&c, v), "INT INT INT INT INT INT INT INT INT INT INT INT NEWLINE EOF");
    CHECK(ts, v[0].v.i == 0 && v[0].radix == 10);
    CHECK(ts, v[1].v.i == 0 && v[1].radix == 16 && v[2].radix == 16);
    CHECK(ts, v[3].v.i == 0 && v[3].radix == 2 && v[4].v.i == 1 && v[4].radix == 2);
    CHECK(ts, v[5].v.i == UINT64_MAX && v[6].v.i == UINT64_MAX);
    CHECK(ts, v[7].v.i == 0xDEADBEEFu);
    CHECK(ts, v[8].v.i == 0xF0 && v[9].v.i == 1000000 && v[10].v.i == 7 && v[10].radix == 10);
    CHECK(ts, v[11].v.i == UINT64_MAX && v[11].radix == 2);
    CHECK(ts, (v[6].flags & TF_DIGIT_SEP) && (v[8].flags & TF_DIGIT_SEP) && (v[9].flags & TF_DIGIT_SEP));
    CHECK(ts, !(v[5].flags & TF_DIGIT_SEP) && !(v[10].flags & TF_DIGIT_SEP) && !(v[0].flags & TF_DIGIT_SEP));
    CHECK(ts, v[5].span.lo == 18 && v[5].span.hi == 36);
    CHECK(ts, vec_len(c.diag.diags) == 0);
    /* out of range: E0008 in every base, one ERROR token */
    CHECK_STR(ts, lex1(&c, "18446744073709551616", DIAG_E0008, &n, &t), "ERROR NEWLINE EOF");
    CHECK(ts, n == 1 && t.span.lo == 0 && t.span.hi == 20);
    CHECK_STR(ts, lex1(&c, "0x1_0000_0000_0000_0000", DIAG_E0008, &n, NULL), "ERROR NEWLINE EOF");
    CHECK(ts, n == 1);
    CHECK_STR(ts, lex1(&c, "0b11111111111111111111111111111111111111111111111111111111111111111", DIAG_E0008, &n, NULL),
              "ERROR NEWLINE EOF");
    CHECK(ts, n == 1);
    CHECK_STR(ts, lex1(&c, "99999999999999999999999999 x", DIAG_E0008, &n, NULL), "ERROR IDENT NEWLINE EOF");
    CHECK(ts, n == 1);
    /* a prefix without digits */
    CHECK_STR(ts, lex1(&c, "0x", DIAG_E0008, &n, NULL), "ERROR NEWLINE EOF");
    CHECK(ts, n == 1);
    CHECK_STR(ts, lex1(&c, "0b + 1", DIAG_E0008, &n, NULL), "ERROR PLUS INT NEWLINE EOF");
    CHECK(ts, n == 1);
    CHECK_STR(ts, lex1(&c, "0X_", DIAG_E0008, &n, NULL), "ERROR NEWLINE EOF");
    CHECK(ts, n == 1);
    /* misplaced `_` */
    CHECK_STR(ts, lex1(&c, "1_ 1__0 0x_FF 0b1_ 0xF__F 1_000_", DIAG_E0008, &n, NULL),
              "ERROR ERROR ERROR ERROR ERROR ERROR NEWLINE EOF");
    CHECK(ts, n == 6);
    d = c.diag.diags[vec_len(c.diag.diags) - 1];
    CHECK(ts, d->code == DIAG_E0008 && d->span.hi - d->span.lo == 1); /* points at the `_` */
    /* digits outside the base: E0008 at the digit */
    CHECK_STR(ts, lex1(&c, "0b102 0xFG 0b1V 0b2", DIAG_E0008, &n, NULL), "ERROR ERROR ERROR ERROR NEWLINE EOF");
    CHECK(ts, n == 4);
    d = c.diag.diags[vec_len(c.diag.diags) - 1];
    CHECK(ts, d->code == DIAG_E0008 && d->span.lo == 18 && d->span.hi == 19);
    /* decimal digits running into letters stay E0012 (1VAR), also 0o17 */
    CHECK_STR(ts, lex1(&c, "1VAR 0o17 1_000x 9ex", DIAG_E0012, &n, NULL), "ERROR ERROR ERROR ERROR NEWLINE EOF");
    CHECK(ts, n == 4);
    /* a literal ends at a non-word character */
    CHECK_STR(ts, lex_kinds(&c, "0xFF)0b1,1_0("), "INT RPAREN INT COMMA INT LPAREN NEWLINE EOF");
    compiler_free(&c);
}

static void test_char_literals(TestState *ts) {
    Compiler c;
    Token t;
    size_t n;
    Token *v;
    const Diagnostic *d;
    new_compiler(&c);
    v = lex_all(&c, add_src(&c, "'A' '\\x41' '\\'' '\\\\' '\\0' '\\n' '\\t' '\\r' '\\377' '\\101' '\\u0041' '\"' ' ' '\\\"' '\\?' "
                                "'\\a' '\\b' '\\f' '\\v' '\\xff' '\\U0000007A'"));
    CHECK_STR(ts, kinds(&c, v),
              "CHAR CHAR CHAR CHAR CHAR CHAR CHAR CHAR CHAR CHAR CHAR CHAR CHAR CHAR CHAR CHAR CHAR CHAR CHAR CHAR CHAR "
              "NEWLINE EOF");
    if (vec_len(v) == 23) {
        static const unsigned want[] = {65, 65, 39, 92, 0, 10, 9, 13, 255, 65, 65, 34, 32, 34, 63, 7, 8, 12, 11, 255, 122};
        size_t i;
        for (i = 0; i < 21; i++) {
            CHECK(ts, v[i].v.i == want[i]);
            if (v[i].v.i != want[i]) fprintf(stderr, "  char %zu: got %llu want %u\n", i, (unsigned long long)v[i].v.i, want[i]);
        }
        CHECK(ts, v[0].span.lo == 0 && v[0].span.hi == 3);
        CHECK(ts, v[1].span.lo == 4 && v[1].span.hi == 10);
    }
    CHECK(ts, vec_len(c.diag.diags) == 0);
    /* not one byte: E0013, one ERROR token */
    CHECK_STR(ts, lex1(&c, "x '\xC3\xA4' y", DIAG_E0013, &n, NULL), "IDENT ERROR IDENT NEWLINE EOF");
    CHECK(ts, n == 1);
    CHECK_STR(ts, lex1(&c, "'\\u00e9' '\\U0001F600'", DIAG_E0013, &n, NULL), "ERROR ERROR NEWLINE EOF");
    CHECK(ts, n == 2);
    CHECK_STR(ts, lex1(&c, "'AB' 'hello world' '\\nA' 'A\xC3\xA4'", DIAG_E0013, &n, NULL),
              "ERROR ERROR ERROR ERROR NEWLINE EOF");
    CHECK(ts, n == 4);
    d = c.diag.diags[vec_len(c.diag.diags) - 3];
    CHECK(ts, d->code == DIAG_E0013 && d->span.lo == 5 && d->span.hi == 18);
    /* bad escapes: E0010 */
    CHECK_STR(ts, lex1(&c, "'\\q' '\\x' '\\x100' '\\400' '\\u12' '\\uD800' '\\8'", DIAG_E0010, &n, NULL),
              "ERROR ERROR ERROR ERROR ERROR ERROR ERROR NEWLINE EOF");
    CHECK(ts, n == 7);
    /* a Latin-1 byte: kept, W0004 */
    CHECK_STR(ts, lex1(&c, "'\xE9'", DIAG_W0004, &n, &t), "CHAR NEWLINE EOF");
    CHECK(ts, n == 1 && t.v.i == 0xE9);
    /* E0006: empty, lone, unterminated on its line */
    CHECK_STR(ts, lex1(&c, "''", DIAG_E0006, &n, NULL), "ERROR NEWLINE EOF");
    CHECK(ts, n == 1);
    CHECK_STR(ts, lex1(&c, "x'\n'A\n'\\'\n", DIAG_E0006, &n, NULL),
              "IDENT ERROR NEWLINE ERROR IDENT NEWLINE ERROR ERROR ERROR NEWLINE EOF");
    CHECK(ts, n == 5); /* `'\'` has no closing quote: three stray characters */
    /* never inside a string or a comment; apostrophes in phrases are words */
    CHECK_STR(ts, lex_kinds(&c, "\"'A'\" // 'x\nI'LL BE BACK 'x'"), "STRING NEWLINE ILL_BE_BACK CHAR NEWLINE EOF");
    /* a char literal does not swallow a following line */
    CHECK_STR(ts, lex_kinds(&c, "'A\n'"), "ERROR IDENT NEWLINE ERROR NEWLINE EOF");
    compiler_free(&c);
}

static void test_intrinsics(TestState *ts) {
    Compiler c;
    Token *v;
    size_t n;
    new_compiler(&c);
    v = lex_all(&c, add_src(&c, "@min(i8) @max(u64) @va_arg @_x @align_of2"));
    CHECK_STR(ts, kinds(&c, v), "INTRINSIC LPAREN IDENT RPAREN INTRINSIC LPAREN IDENT RPAREN INTRINSIC INTRINSIC INTRINSIC NEWLINE EOF");
    CHECK_STR(ts, v[0].v.s, "min");
    CHECK(ts, v[0].span.lo == 0 && v[0].span.hi == 4);
    CHECK_STR(ts, v[4].v.s, "max");
    CHECK_STR(ts, v[8].v.s, "va_arg");
    CHECK_STR(ts, v[9].v.s, "_x");
    CHECK(ts, vec_len(c.diag.diags) == 0);
    /* lowercase only; @ + upper case is an @-literal phrase or E0009 */
    CHECK_STR(ts, lex1(&c, "@mIn @minX @ x @NO x @FOO @1", DIAG_E0009, &n, NULL),
              "ERROR ERROR ERROR IDENT ERROR IDENT ERROR ERROR NEWLINE EOF");
    CHECK(ts, n == 6);
    CHECK_STR(ts, lex_kinds(&c, "@NO PROBLEMO @I LIED"), "AT_NO_PROBLEMO AT_I_LIED NEWLINE EOF");
    compiler_free(&c);
}

static void test_strings(TestState *ts) {
    Compiler c;
    Token *v;
    const Diagnostic *d;
    const SourceFile *f;
    new_compiler(&c);
    /* bytes copied unchanged, including UTF-8 */
    v = lex_all(&c, add_src(&c, "TALK TO THE HAND \"\xC3\xA4\xC3\xB6\xC3\xA4 hello, world!\"\n"));
    CHECK_STR(ts, kinds(&c, v), "TALK_TO_THE_HAND STRING NEWLINE EOF");
    CHECK_STR(ts, v[1].v.s, "\xC3\xA4\xC3\xB6\xC3\xA4 hello, world!");
    CHECK(ts, intern_len(v[1].v.s) == 20);
    CHECK(ts, v[1].span.lo == 17 && v[1].span.hi == 39);
    CHECK(ts, vec_len(c.diag.diags) == 0);
    /* empty string */
    v = lex_all(&c, add_src(&c, "\"\""));
    CHECK(ts, v[0].kind == TK_STRING && intern_len(v[0].v.s) == 0);
    /* escapes */
    v = lex_all(&c, add_src(&c, "\"a\\nb\\t\\\"\\\\\\x41\\101\\0\\u00e4\\U0001F600\\?\\'\""));
    CHECK(ts, v[0].kind == TK_STRING);
    CHECK(ts, intern_len(v[0].v.s) == 17);
    CHECK(ts, memcmp(v[0].v.s, "a\nb\t\"\\AA\0\xC3\xA4\xF0\x9F\x98\x80?'", 17) == 0);
    CHECK(ts, vec_len(c.diag.diags) == 0);
    /* invalid escape: E0010, token still a string */
    v = lex_all(&c, add_src(&c, "\"a\\qb\" x"));
    CHECK_STR(ts, kinds(&c, v), "STRING IDENT NEWLINE EOF");
    CHECK(ts, count_code(&c, DIAG_E0010) == 1);
    d = find_diag(&c, DIAG_E0010);
    CHECK(ts, d && d->span.lo == 2 && d->span.hi == 4);
    v = lex_all(&c, add_src(&c, "\"\\x\" \"\\x100\" \"\\777\" \"\\u12\" \"\\uD800\""));
    CHECK_STR(ts, kinds(&c, v), "STRING STRING STRING STRING STRING NEWLINE EOF");
    CHECK(ts, count_code(&c, DIAG_E0010) == 6);
    /* unterminated at end of file */
    f = add_src(&c, "TALK TO THE HAND \"oops");
    v = lex_all(&c, f);
    CHECK_STR(ts, kinds(&c, v), "TALK_TO_THE_HAND ERROR NEWLINE EOF");
    CHECK(ts, count_code(&c, DIAG_E0007) == 1);
    d = find_diag(&c, DIAG_E0007);
    CHECK(ts, d && d->span.lo == 17 && d->span.hi == 18);
    CHECK(ts, d && vec_len(d->fixits) == 1 && d->fixits[0].span.lo == f->len);
    /* 1.x allowed raw newlines inside a string literal */
    v = lex_all(&c, add_src(&c, "TALK TO THE HAND \"two\nlines\"\nx\n"));
    CHECK_STR(ts, kinds(&c, v), "TALK_TO_THE_HAND STRING NEWLINE IDENT NEWLINE EOF");
    CHECK_STR(ts, v[1].v.s, "two\nlines");
    /* unterminated across lines: the fix-it goes to the end of the first line */
    f = add_src(&c, "TALK TO THE HAND \"oops\nYOU HAVE BEEN TERMINATED\n");
    v = lex_all(&c, f);
    CHECK_STR(ts, kinds(&c, v), "TALK_TO_THE_HAND ERROR NEWLINE EOF");
    CHECK(ts, count_code(&c, DIAG_E0007) == 2);
    d = c.diag.diags[vec_len(c.diag.diags) - 1];
    CHECK(ts, d->code == DIAG_E0007 && vec_len(d->labels) == 1 && vec_len(d->fixits) == 1 &&
                  d->fixits[0].span.lo == 22);
    /* backslash at end of file */
    v = lex_all(&c, add_src(&c, "\"abc\\"));
    CHECK(ts, v[0].kind == TK_ERROR);
    CHECK(ts, count_code(&c, DIAG_E0007) == 3);
    compiler_free(&c);
}

static void test_utf8(TestState *ts) {
    Compiler c;
    Token *v;
    const Diagnostic *d;
    new_compiler(&c);
    /* invalid UTF-8 (Latin-1) inside a literal: W0004, bytes pass through */
    v = lex_all(&c, add_src(&c, "TALK TO THE HAND \"caf\xE9\"\n"));
    CHECK_STR(ts, kinds(&c, v), "TALK_TO_THE_HAND STRING NEWLINE EOF");
    CHECK(ts, intern_len(v[1].v.s) == 4 && (unsigned char)v[1].v.s[3] == 0xE9);
    CHECK(ts, count_code(&c, DIAG_W0004) == 1);
    d = find_diag(&c, DIAG_W0004);
    CHECK(ts, d && d->span.lo == 21 && d->span.hi == 22);
    CHECK(ts, !diag_has_errors(&c.diag));
    /* ... and inside a comment */
    v = lex_all(&c, add_src(&c, "a // caf\xE9\nb\n"));
    CHECK_STR(ts, kinds(&c, v), "IDENT NEWLINE IDENT NEWLINE EOF");
    CHECK(ts, count_code(&c, DIAG_W0004) == 2);
    /* valid UTF-8 in a comment is fine */
    v = lex_all(&c, add_src(&c, "a // \xC3\xA4\xC3\xB6\xC3\xA4\n"));
    CHECK(ts, count_code(&c, DIAG_W0004) == 2);
    CHECK(ts, !diag_has_errors(&c.diag));
    /* non-ASCII outside literals: E0003, one per run */
    v = lex_all(&c, add_src(&c, "x \xC3\xA4\xC3\xB6\xC3\xA4 y\n"));
    CHECK_STR(ts, kinds(&c, v), "IDENT ERROR IDENT NEWLINE EOF");
    CHECK(ts, count_code(&c, DIAG_E0003) == 1);
    d = find_diag(&c, DIAG_E0003);
    CHECK(ts, d && d->span.lo == 2 && d->span.hi == 4);
    v = lex_all(&c, add_src(&c, "x\xE9y\n"));
    CHECK_STR(ts, kinds(&c, v), "IDENT ERROR IDENT NEWLINE EOF");
    CHECK(ts, count_code(&c, DIAG_E0003) == 2);
    compiler_free(&c);
}

static void test_errors(TestState *ts) {
    Compiler c;
    Token *v;
    new_compiler(&c);
    /* @-literals */
    v = lex_all(&c, add_src(&c, "@NO PROBLEMO @I LIED"));
    CHECK_STR(ts, kinds(&c, v), "AT_NO_PROBLEMO AT_I_LIED NEWLINE EOF");
    CHECK(ts, vec_len(c.diag.diags) == 0);
    v = lex_all(&c, add_src(&c, "@NO x @ @min @FOO NO PROBLEMO"));
    CHECK_STR(ts, kinds(&c, v), "ERROR IDENT ERROR INTRINSIC ERROR IDENT IDENT NEWLINE EOF");
    CHECK(ts, count_code(&c, DIAG_E0009) == 3);
    /* unexpected characters */
    v = lex_all(&c, add_src(&c, "a = b; # $ ` \x01"));
    CHECK_STR(ts, kinds(&c, v), "IDENT ERROR IDENT ERROR ERROR ERROR ERROR ERROR NEWLINE EOF");
    CHECK(ts, count_code(&c, DIAG_E0006) == 6);
    /* apostrophe words outside phrases */
    v = lex_all(&c, add_src(&c, "IT'S\nDON'T x\nx'\n"));
    CHECK_STR(ts, kinds(&c, v), "ERROR NEWLINE ERROR IDENT NEWLINE IDENT ERROR NEWLINE EOF");
    CHECK(ts, count_code(&c, DIAG_E0006) == 9);
    CHECK(ts, v[0].span.lo == 0 && v[0].span.hi == 4);
    /* char literals (M2); a lone `'` is E0006 */
    {
        size_t e0013 = count_code(&c, DIAG_E0013), e0006 = count_code(&c, DIAG_E0006);
        v = lex_all(&c, add_src(&c, "'A' '\\n' '\\x41' '\xC3\xA4'\n'AB'\n'"));
        CHECK_STR(ts, kinds(&c, v), "CHAR CHAR CHAR ERROR NEWLINE ERROR NEWLINE ERROR NEWLINE EOF");
        CHECK(ts, count_code(&c, DIAG_E0013) == e0013 + 2);
        CHECK(ts, count_code(&c, DIAG_E0006) == e0006 + 1);
        CHECK(ts, count_code(&c, DIAG_E0199) == 0);
    }
    /* NUL byte in the source */
    v = lex_all(&c, add_src_n(&c, "a\0b", 3));
    CHECK_STR(ts, kinds(&c, v), "IDENT ERROR IDENT NEWLINE EOF");
    CHECK(ts, count_code(&c, DIAG_E0006) == 11);
    compiler_free(&c);
}

/* An unclosed ( [ { suppresses newlines only until a line that starts with a
 * statement, block or banner phrase (finding: one stray `(` swallowed the
 * rest of the file and produced a bogus E0103). */
static void test_unbalanced_brackets(TestState *ts) {
    Compiler c;
    new_compiler(&c);
    CHECK_STR(ts, lex_kinds(&c, "TALK TO THE HAND (\nTALK TO THE HAND \"a\"\nYOU HAVE BEEN TERMINATED\n"),
              "TALK_TO_THE_HAND LPAREN NEWLINE TALK_TO_THE_HAND STRING NEWLINE YOU_HAVE_BEEN_TERMINATED NEWLINE EOF");
    /* ordinary wrapping inside brackets still joins lines */
    CHECK_STR(ts, lex_kinds(&c, "f(a,\n b,\n BULLSHIT)\n"),
              "IDENT LPAREN IDENT COMMA IDENT COMMA BULLSHIT RPAREN NEWLINE EOF");
    {
        Token *v = lex_all(&c, add_src(&c, "x [\n\nIT'S SHOWTIME\n"));
        CHECK_STR(ts, kinds(&c, v), "IDENT LBRACKET NEWLINE ITS_SHOWTIME NEWLINE EOF");
        CHECK(ts, vec_len(v) > 3 && (v[3].flags & TF_LINE_START) && v[2].span.lo == 3);
    }
    compiler_free(&c);
}

static void test_comments(TestState *ts) {
    Compiler c;
    Token *v;
    size_t n;
    Token t;
    const SourceFile *f;
    new_compiler(&c);
    /* `//` in every position */
    CHECK_STR(ts, lex_kinds(&c, "// first\nx // after\n   // indented\ny//tight\nz /// triple\n//"),
              "IDENT NEWLINE IDENT NEWLINE IDENT NEWLINE EOF");
    CHECK_STR(ts, lex_kinds(&c, "f(a, // one\n  b // two\n)\n"), "IDENT LPAREN IDENT COMMA IDENT RPAREN NEWLINE EOF");
    CHECK_STR(ts, lex_kinds(&c, "\"// not a comment\" x"), "STRING IDENT NEWLINE EOF");
    CHECK_STR(ts, lex_kinds(&c, "'/' / '/'"), "CHAR SLASH CHAR NEWLINE EOF");
    CHECK_STR(ts, lex_kinds(&c, "a // \"unterminated 'x\nb"), "IDENT NEWLINE IDENT NEWLINE EOF");
    CHECK(ts, vec_len(c.diag.diags) == 0);
    /* SHUT UP: a token carrying the rest of the line */
    f = add_src(&c, "SHUT UP   this is it's \"text\" // GET UP 'x  \nx SHUT UP\nSHUT UP\ty\n");
    v = lex_all(&c, f);
    CHECK_STR(ts, kinds(&c, v), "SHUT_UP NEWLINE IDENT SHUT_UP NEWLINE SHUT_UP NEWLINE EOF");
    CHECK_STR(ts, lex_comment_text_of(&c, &v[0]), "this is it's \"text\" // GET UP 'x");
    CHECK(ts, v[0].span.lo == 0 && v[0].span.hi == 7 && v[0].nwords == 2);
    CHECK(ts, v[0].word_spans[1].lo == 5 && v[0].word_spans[1].hi == 7);
    CHECK(ts, v[1].span.lo == 44); /* the NEWLINE is the line's own */
    CHECK(ts, intern_len(lex_comment_text_of(&c, &v[3])) == 0);
    CHECK(ts, (v[3].flags & TF_SPACE_BEFORE) && !(v[3].flags & TF_LINE_START));
    CHECK_STR(ts, lex_comment_text_of(&c, &v[5]), "y");
    CHECK(ts, vec_len(c.diag.diags) == 0);
    /* at end of file without a newline; inside brackets; in a statement */
    CHECK_STR(ts, lex1(&c, "SHUT UP the end", DIAG_W0004, &n, &t), "SHUT_UP NEWLINE EOF");
    CHECK_STR(ts, lex_comment_text_of(&c, &t), "the end");
    CHECK_STR(ts, lex_kinds(&c, "f(a, SHUT UP note )\n b)\n"),
              "IDENT LPAREN IDENT COMMA SHUT_UP IDENT RPAREN NEWLINE EOF");
    CHECK_STR(ts, lex_kinds(&c, "TALK TO THE HAND \"SHUT UP\" SHUT UP \"b\""),
              "TALK_TO_THE_HAND STRING SHUT_UP NEWLINE EOF");
    /* SHUT alone, SHUT UPx, lowercase: names */
    CHECK_STR(ts, lex_kinds(&c, "SHUT\nSHUT UPx\nshut up"), "IDENT NEWLINE IDENT IDENT NEWLINE IDENT IDENT NEWLINE EOF");
    /* CRLF: no CR in the text */
    v = lex_all(&c, add_src(&c, "SHUT UP crlf \r\nx // y\r\n"));
    CHECK_STR(ts, kinds(&c, v), "SHUT_UP NEWLINE IDENT NEWLINE EOF");
    CHECK_STR(ts, lex_comment_text_of(&c, &v[0]), "crlf");
    v = lex_all(&c, add_src(&c, "'A'\r\na -1\r\nb - 0x1F\r\n'\r'\r\n"));
    CHECK_STR(ts, kinds(&c, v), "CHAR NEWLINE IDENT MINUS INT NEWLINE IDENT MINUS INT NEWLINE CHAR NEWLINE EOF");
    CHECK(ts, (v[3].flags & TF_SPACE_BEFORE) && (v[3].flags & TF_DIGIT_AFTER) && v[8].v.i == 31 && v[10].v.i == 13);
    /* UTF-8 in comment text is fine; Latin-1 is W0004 (and kept) */
    CHECK_STR(ts, lex1(&c, "SHUT UP \xC3\xA4\xC3\xB6\n", DIAG_W0004, &n, &t), "SHUT_UP NEWLINE EOF");
    CHECK(ts, n == 0);
    CHECK_STR(ts, lex1(&c, "SHUT UP caf\xE9\n", DIAG_W0004, &n, &t), "SHUT_UP NEWLINE EOF");
    CHECK(ts, n == 1 && intern_len(lex_comment_text_of(&c, &t)) == 4 && (unsigned char)lex_comment_text_of(&c, &t)[3] == 0xE9);
    {
        const Diagnostic *d = c.diag.diags[vec_len(c.diag.diags) - 1];
        CHECK(ts, d->code == DIAG_W0004 && d->span.lo == 11 && d->span.hi == 12);
    }
    CHECK(ts, !diag_has_errors(&c.diag));
    compiler_free(&c);
}

/* lexer_rescan_from: the parser re-splits SHUT UP in a legacy atom list
 * (`DO IT NOW f SHUT UP x`) and lexes the rest of the line after all. */
static void test_rescan(TestState *ts) {
    Compiler c;
    Lexer lx;
    Token t, *r;
    size_t n;
    new_compiler(&c);
    lexer_init(&lx, &c, add_src(&c, "DO IT NOW f SHUT UP x -1 GET UP\nTALK TO THE HAND 2\n"));
    CHECK(ts, lexer_next(&lx).kind == TK_DO_IT_NOW);
    CHECK(ts, lexer_next(&lx).kind == TK_IDENT);
    CHECK(ts, lexer_peek(&lx, 1)->kind == TK_NEWLINE); /* peeked past the comment */
    CHECK(ts, lexer_peek(&lx, 2)->kind == TK_TALK_TO_THE_HAND);
    t = lexer_next(&lx);
    CHECK(ts, t.kind == TK_SHUT_UP);
    CHECK_STR(ts, lex_comment_text_of(&c, &t), "x -1 GET UP");
    r = lex_resplit(&c, &t, &n);
    CHECK(ts, n == 2 && r[0].kind == TK_IDENT && r[1].kind == TK_IDENT);
    lexer_rescan_from(&lx, t.word_spans[1].hi);
    lexer_push_front(&lx, r, n);
    CHECK(ts, lexer_peek(&lx, 0)->kind == TK_IDENT && strcmp(lexer_peek(&lx, 0)->v.s, "SHUT") == 0);
    CHECK(ts, lexer_peek(&lx, 1)->kind == TK_IDENT && strcmp(lexer_peek(&lx, 1)->v.s, "UP") == 0);
    CHECK(ts, lexer_peek(&lx, 2)->kind == TK_IDENT && strcmp(lexer_peek(&lx, 2)->v.s, "x") == 0);
    (void)lexer_next(&lx);
    (void)lexer_next(&lx);
    (void)lexer_next(&lx);
    t = lexer_next(&lx);
    CHECK(ts, t.kind == TK_MINUS && (t.flags & TF_SPACE_BEFORE) && (t.flags & TF_DIGIT_AFTER) &&
                  !(t.flags & TF_LINE_START));
    CHECK(ts, lexer_next(&lx).kind == TK_INT);
    CHECK(ts, lexer_next(&lx).kind == TK_GET_UP);
    CHECK(ts, lexer_next(&lx).kind == TK_NEWLINE);
    t = lexer_next(&lx);
    CHECK(ts, t.kind == TK_TALK_TO_THE_HAND && (t.flags & TF_LINE_START));
    CHECK(ts, lexer_next(&lx).kind == TK_INT);
    CHECK(ts, lexer_next(&lx).kind == TK_NEWLINE);
    CHECK(ts, lexer_next(&lx).kind == TK_EOF);
    CHECK(ts, vec_len(c.diag.diags) == 0);
    /* review fix: re-lexing the rest of a line after every re-split SHUT
     * UP neither copies the comment text again nor repeats its W0004 */
    {
        size_t w0 = count_code(&c, DIAG_W0004), k;
        lexer_init(&lx, &c, add_src(&c, "SHUT UP SHUT UP SHUT UP caf\xE9  \nx\n"));
        for (k = 0; k < 3; k++) {
            t = lexer_next(&lx);
            CHECK(ts, t.kind == TK_SHUT_UP);
            CHECK(ts, t.v.text.hi == 28 && t.v.text.lo == 8u * (k + 1));
            lexer_rescan_from(&lx, t.word_spans[1].hi);
        }
        CHECK_STR(ts, lex_comment_text_of(&c, &t), "caf\xE9");
        CHECK(ts, count_code(&c, DIAG_W0004) == w0 + 1);
    }
    /* rescanning at end of file */
    lexer_init(&lx, &c, add_src(&c, "SHUT UP"));
    t = lexer_next(&lx);
    CHECK(ts, t.kind == TK_SHUT_UP && intern_len(lex_comment_text_of(&c, &t)) == 0);
    CHECK(ts, lexer_next(&lx).kind == TK_NEWLINE);
    CHECK(ts, lexer_next(&lx).kind == TK_EOF);
    lexer_rescan_from(&lx, t.word_spans[1].hi);
    CHECK(ts, lexer_next(&lx).kind == TK_NEWLINE);
    CHECK(ts, lexer_next(&lx).kind == TK_EOF);
    /* a `(` scanned as lookahead past the comment and then discarded must
     * not leave NEWLINE suppression on: the rescanned line still ends */
    lexer_init(&lx, &c, add_src(&c, "f SHUT UP x\n(1\n"));
    CHECK(ts, lexer_next(&lx).kind == TK_IDENT);
    CHECK(ts, lexer_peek(&lx, 2)->kind == TK_LPAREN);
    t = lexer_next(&lx);
    CHECK(ts, t.kind == TK_SHUT_UP);
    lexer_rescan_from(&lx, t.word_spans[1].hi);
    CHECK(ts, lexer_next(&lx).kind == TK_IDENT);
    CHECK(ts, lexer_next(&lx).kind == TK_NEWLINE);
    CHECK(ts, lexer_next(&lx).kind == TK_LPAREN);
    compiler_free(&c);
}

/* Bracket newline suppression with M2 statement phrases and comments. */
/* M5 phrases (keywords.def "M5 PHRASES"): whole phrases only (each alone
 * and followed by a word), partial matches fall back to identifiers, the
 * opaque record line is TWO phrase tokens and a name, SARAH CONNOR never
 * forms inside I'M A FRIEND OF SARAH CONNOR, `fn` and the intrinsics are
 * not phrases, `...` is one token, and the openers / closers / typedef /
 * extern phrases end an unclosed bracket at a line start. */
static void test_m5_phrases(TestState *ts) {
    static const struct {
        const char *src, *kinds;
    } cases[] = {
        {"I'M A CYBERNETIC ORGANISM Point", "IM_A_CYBERNETIC_ORGANISM IDENT NEWLINE EOF"},
        {"I'M A CYBERNETIC ORGANISM", "IM_A_CYBERNETIC_ORGANISM NEWLINE EOF"},
        {"LIVING TISSUE OVER A METAL ENDOSKELETON", "LIVING_TISSUE_OVER_A_METAL_ENDOSKELETON NEWLINE EOF"},
        {"WE'RE TWINS U", "WERE_TWINS IDENT NEWLINE EOF"},
        {"WE'RE BASICALLY THE SAME x", "WERE_BASICALLY_THE_SAME IDENT NEWLINE EOF"},
        {"CRUSH YOUR ENEMIES Mood: u8", "CRUSH_YOUR_ENEMIES IDENT COLON IDENT NEWLINE EOF"},
        {"HEAR THE LAMENTATION OF THEIR WOMEN", "HEAR_THE_LAMENTATION_OF_THEIR_WOMEN NEWLINE EOF"},
        {"IF I'M NOT ME THEN WHO THE HELL AM I Cb: fn(i32) void",
         "IF_IM_NOT_ME_THEN_WHO_THE_HELL_AM_I IDENT COLON IDENT LPAREN IDENT RPAREN IDENT NEWLINE EOF"},
        /* the opaque record line: two phrases and the name */
        {"I'M A FRIEND OF SARAH CONNOR I'M A CYBERNETIC ORGANISM FILE",
         "IM_A_FRIEND_OF_SARAH_CONNOR IM_A_CYBERNETIC_ORGANISM IDENT NEWLINE EOF"},
        {"I'M A FRIEND OF SARAH CONNOR WE'RE TWINS H", "IM_A_FRIEND_OF_SARAH_CONNOR WERE_TWINS IDENT NEWLINE EOF"},
        {"SARAH CONNOR x", "SARAH_CONNOR IDENT NEWLINE EOF"},
        /* shared first words stay disjoint */
        {"I'M A COP YOU IDIOT(T, T{1})",
         "IM_A_COP_YOU_IDIOT LPAREN IDENT COMMA IDENT LBRACE INT RBRACE RPAREN NEWLINE EOF"},
        {"a I'M AN OBSOLETE DESIGN b I'M OLD NOT OBSOLETE c", "IDENT IM_AN_OBSOLETE_DESIGN IDENT IM_OLD_NOT_OBSOLETE IDENT NEWLINE EOF"},
        {"IF IT BLEEDS c WE CAN KILL IT a BULLSHIT b", "IF_IT_BLEEDS IDENT WE_CAN_KILL_IT IDENT BULLSHIT IDENT NEWLINE EOF"},
        /* partial phrases are identifiers (legacy names keep working) */
        {"LIVING TISSUE MY DAD CRUSH YOUR HEAR THE IF fn ME",
         "IDENT IDENT IDENT IDENT IDENT IDENT IDENT IDENT IDENT IDENT IDENT NEWLINE EOF"},
        /* attributes and the M5 intrinsics are TK_INTRINSIC; `...` one token */
        {"@packed\n@align(8)\n@align_of(T) @offset_of(T, a.b)",
         "INTRINSIC NEWLINE INTRINSIC LPAREN INT RPAREN NEWLINE INTRINSIC LPAREN IDENT RPAREN INTRINSIC LPAREN IDENT "
         "COMMA IDENT DOT IDENT RPAREN NEWLINE EOF"},
        {"fn(i32, ...) void", "IDENT LPAREN IDENT COMMA ELLIPSIS RPAREN IDENT NEWLINE EOF"},
        {"Point{x: 1, y: 2}.x", "IDENT LBRACE IDENT COLON INT COMMA IDENT COLON INT RBRACE DOT IDENT NEWLINE EOF"},
        /* a type-declaration phrase at a line start ends an unclosed bracket */
        {"f(1\nI'M A CYBERNETIC ORGANISM P", "IDENT LPAREN INT NEWLINE IM_A_CYBERNETIC_ORGANISM IDENT NEWLINE EOF"},
        {"{1,\nLIVING TISSUE OVER A METAL ENDOSKELETON", "LBRACE INT COMMA NEWLINE LIVING_TISSUE_OVER_A_METAL_ENDOSKELETON NEWLINE EOF"},
        {"(a\nCRUSH YOUR ENEMIES E", "LPAREN IDENT NEWLINE CRUSH_YOUR_ENEMIES IDENT NEWLINE EOF"},
        {"[a\nIF I'M NOT ME THEN WHO THE HELL AM I T: u8", "LBRACKET IDENT NEWLINE IF_IM_NOT_ME_THEN_WHO_THE_HELL_AM_I IDENT COLON IDENT NEWLINE EOF"},
        {"(a\nI'M A FRIEND OF SARAH CONNOR WE'RE TWINS H", "LPAREN IDENT NEWLINE IM_A_FRIEND_OF_SARAH_CONNOR WERE_TWINS IDENT NEWLINE EOF"},
        /* enum member lines: CHILL and BULLSHIT are soft keywords */
        {"CHILL\nBULLSHIT YOU SET US UP 3\nGET\nKNOCK", "CHILL NEWLINE BULLSHIT YOU_SET_US_UP INT NEWLINE IDENT NEWLINE IDENT NEWLINE EOF"},
    };
    Compiler c;
    size_t i;
    new_compiler(&c);
    for (i = 0; i < sizeof cases / sizeof cases[0]; i++) CHECK_STR(ts, lex_kinds(&c, cases[i].src), cases[i].kinds);
    CHECK(ts, !diag_has_errors(&c.diag));
    /* word spans of the two-phrase line, for the parser's E0199 / name slot */
    {
        Token *v = lex_all(&c, add_src(&c, "I'M A FRIEND OF SARAH CONNOR I'M A CYBERNETIC ORGANISM FILE"));
        CHECK(ts, vec_len(v) >= 3 && v[0].nwords == 6 && v[1].nwords == 4 && v[2].kind == TK_IDENT);
        CHECK(ts, v[1].span.lo == 29 && v[1].span.hi == 54 && v[2].span.lo == 55);
    }
    /* a partial apostrophe phrase is E0006 with the M5 phrase suggested */
    {
        Token *v = lex_all(&c, add_src(&c, "WE'RE TWIN U"));
        const Diagnostic *d = find_diag(&c, DIAG_E0006);
        CHECK(ts, v[0].kind == TK_ERROR && d != NULL);
        CHECK(ts, d && vec_len(d->fixits) == 1 && strcmp(d->fixits[0].replacement, "WE'RE TWINS") == 0);
    }
    compiler_free(&c);
    /* re-split: the M5 phrases starting with an identifier word re-split
     * into identifiers (legacy atom lists); I'M / WE'RE are E0011 */
    new_compiler(&c);
    {
        Token *v = lex_all(&c, add_src(&c, "CRUSH YOUR ENEMIES"));
        size_t n = 0;
        Token *w = lex_resplit(&c, &v[0], &n);
        CHECK(ts, n == 3 && w[0].kind == TK_IDENT && w[2].kind == TK_IDENT && strcmp(w[2].v.s, "ENEMIES") == 0);
        CHECK(ts, !diag_has_errors(&c.diag));
        v = lex_all(&c, add_src(&c, "WE'RE TWINS"));
        w = lex_resplit(&c, &v[0], &n);
        CHECK(ts, n == 2 && w[0].kind == TK_ERROR && w[1].kind == TK_IDENT && find_diag(&c, DIAG_E0011) != NULL);
    }
    compiler_free(&c);
}

/* M6 (keywords.def "M6 PHRASES"): COME WITH ME IF YOU WANT TO LIVE is one
 * phrase only as a whole (alone, before a string, before AS), never a
 * prefix of COME ON DO IT or the reverse, and every partial run backs off
 * to identifiers; AS, the c_* type names, `fn` and the attribute words are
 * identifiers / intrinsics everywhere; `...` is one token; the import
 * phrase at a line start ends an unclosed bracket; in a legacy atom list it
 * re-splits into eight identifiers. */
static void test_m6_phrases(TestState *ts) {
    static const struct {
        const char *src, *kinds;
    } cases[] = {
        {"COME WITH ME IF YOU WANT TO LIVE \"std/libc/stdio\"", "COME_WITH_ME_IF_YOU_WANT_TO_LIVE STRING NEWLINE EOF"},
        {"COME WITH ME IF YOU WANT TO LIVE \"net/proto\" AS p",
         "COME_WITH_ME_IF_YOU_WANT_TO_LIVE STRING IDENT IDENT NEWLINE EOF"},
        {"COME WITH ME IF YOU WANT TO LIVE", "COME_WITH_ME_IF_YOU_WANT_TO_LIVE NEWLINE EOF"},
        {"COME WITH ME IF YOU WANT TO LIVE x", "COME_WITH_ME_IF_YOU_WANT_TO_LIVE IDENT NEWLINE EOF"},
        /* the shared first word COME: the phrases split at the second word */
        {"COME ON DO IT", "COME_ON_DO_IT NEWLINE EOF"},
        {"COME ON DO IT COME WITH ME IF YOU WANT TO LIVE",
         "COME_ON_DO_IT COME_WITH_ME_IF_YOU_WANT_TO_LIVE NEWLINE EOF"},
        /* partial runs are identifiers (legacy variables COME, WITH, ME ...) */
        {"COME WITH ME", "IDENT IDENT IDENT NEWLINE EOF"},
        {"COME WITH ME IF YOU WANT TO", "IDENT IDENT IDENT IDENT IDENT IDENT IDENT NEWLINE EOF"},
        {"COME WITH ME IF YOU WANT TO LIVES", "IDENT IDENT IDENT IDENT IDENT IDENT IDENT IDENT NEWLINE EOF"},
        {"COME WITH AS c_int", "IDENT IDENT IDENT IDENT NEWLINE EOF"},
        {"COME ON DO", "IDENT IDENT IDENT NEWLINE EOF"},
        {"WITH ME IF YOU WANT TO LIVE", "IDENT IDENT IDENT IDENT IDENT IDENT IDENT NEWLINE EOF"},
        {"come with me if you want to live", "IDENT IDENT IDENT IDENT IDENT IDENT IDENT IDENT NEWLINE EOF"},
        /* inner words never start another phrase inside it */
        {"COME WITH ME IF YOU WANT TO LIVE IF IT BLEEDS", "COME_WITH_ME_IF_YOU_WANT_TO_LIVE IF_IT_BLEEDS NEWLINE EOF"},
        /* AS and the C interop names are plain identifiers */
        {"HEY CHRISTMAS TREE AS: c_int YOU SET US UP c_long",
         "HEY_CHRISTMAS_TREE IDENT COLON IDENT YOU_SET_US_UP IDENT NEWLINE EOF"},
        {"c_char c_schar c_uchar c_short c_ushort c_uint c_ulong c_longlong c_ulonglong c_size c_ssize c_ptrdiff "
         "c_float c_double c_va_list",
         "IDENT IDENT IDENT IDENT IDENT IDENT IDENT IDENT IDENT IDENT IDENT IDENT IDENT IDENT IDENT NEWLINE EOF"},
        /* the extern line: the phrase, a name, `(`, `...` one token */
        {"I'M A FRIEND OF SARAH CONNOR printf(fmt: *const c_char, ...) GIVE THESE PEOPLE AIR c_int",
         "IM_A_FRIEND_OF_SARAH_CONNOR IDENT LPAREN IDENT COLON STAR IDENT IDENT COMMA ELLIPSIS RPAREN "
         "GIVE_THESE_PEOPLE_AIR IDENT NEWLINE EOF"},
        {"I'M A FRIEND OF SARAH CONNOR errno: c_int", "IM_A_FRIEND_OF_SARAH_CONNOR IDENT COLON IDENT NEWLINE EOF"},
        {"x..y ... .", "IDENT DOT DOT IDENT ELLIPSIS DOT NEWLINE EOF"},
        /* the M6 intrinsics and attributes */
        {"@export(\"c\")\n@link(\"m\")\n@va_arg(T) @va_rest() @os @arch @debug @flag(\"N\") @has_flag(\"N\")",
         "INTRINSIC LPAREN STRING RPAREN NEWLINE INTRINSIC LPAREN STRING RPAREN NEWLINE INTRINSIC LPAREN IDENT "
         "RPAREN INTRINSIC LPAREN RPAREN INTRINSIC INTRINSIC INTRINSIC INTRINSIC LPAREN STRING RPAREN INTRINSIC "
         "LPAREN STRING RPAREN NEWLINE EOF"},
        /* qualified names: identifiers around `.` */
        {"io.printf(q.T{x: 1})", "IDENT DOT IDENT LPAREN IDENT DOT IDENT LBRACE IDENT COLON INT RBRACE RPAREN NEWLINE EOF"},
        /* the import phrase at a line start ends an unclosed bracket */
        {"f(1\nCOME WITH ME IF YOU WANT TO LIVE \"m\"", "IDENT LPAREN INT NEWLINE COME_WITH_ME_IF_YOU_WANT_TO_LIVE STRING NEWLINE EOF"},
        /* the compile-time if is the ordinary if phrase */
        {"BECAUSE I'M GOING TO SAY PLEASE @os == \"macos\"",
         "BECAUSE_IM_GOING_TO_SAY_PLEASE INTRINSIC EQEQ STRING NEWLINE EOF"},
    };
    Compiler c;
    size_t i;
    new_compiler(&c);
    for (i = 0; i < sizeof cases / sizeof cases[0]; i++) CHECK_STR(ts, lex_kinds(&c, cases[i].src), cases[i].kinds);
    CHECK(ts, !diag_has_errors(&c.diag));
    {
        const KeywordInfo *ki = keyword_info(TK_COME_WITH_ME_IF_YOU_WANT_TO_LIVE);
        CHECK(ts, ki && ki->since == SINCE_T2 && ki->cls == KC_STMT && !keyword_is_soft(TK_COME_WITH_ME_IF_YOU_WANT_TO_LIVE));
    }
    /* word spans and intrinsic names */
    {
        Token *v = lex_all(&c, add_src(&c, "COME WITH ME IF YOU WANT TO LIVE \"a b\" AS q\n@has_flag"));
        CHECK(ts, vec_len(v) >= 6 && v[0].nwords == 8 && v[0].span.lo == 0 && v[0].span.hi == 32);
        CHECK(ts, vec_len(v) >= 6 && v[1].kind == TK_STRING && strcmp(v[1].v.s, "a b") == 0);
        CHECK(ts, vec_len(v) >= 6 && v[2].kind == TK_IDENT && strcmp(v[2].v.s, "AS") == 0);
        CHECK(ts, vec_len(v) >= 7 && v[5].kind == TK_INTRINSIC && strcmp(v[5].v.s, "has_flag") == 0);
    }
    compiler_free(&c);
    /* re-split (a legacy atom list): eight identifiers, no error */
    new_compiler(&c);
    {
        Token *v = lex_all(&c, add_src(&c, "COME WITH ME IF YOU WANT TO LIVE"));
        size_t n = 0;
        Token *w = lex_resplit(&c, &v[0], &n);
        CHECK(ts, n == 8 && w[0].kind == TK_IDENT && strcmp(w[0].v.s, "COME") == 0 && w[7].kind == TK_IDENT &&
                      strcmp(w[7].v.s, "LIVE") == 0);
        CHECK(ts, !diag_has_errors(&c.diag));
    }
    compiler_free(&c);
    /* under --std=t1 the phrase still lexes (the parser rejects it, E0109) */
    {
        Options o;
        Compiler t1;
        options_init(&o);
        o.std = STD_T1;
        compiler_init(&t1, &o);
        CHECK_STR(ts, lex_kinds(&t1, "COME WITH ME IF YOU WANT TO LIVE \"x\""),
                  "COME_WITH_ME_IF_YOU_WANT_TO_LIVE STRING NEWLINE EOF");
        /* M7: the defer phrase lexes under t1 as well (the parser rejects
         * it, E0109); its apostrophe word is no error inside the phrase */
        CHECK_STR(ts, lex_kinds(&t1, "REMEMBER WHEN I SAID I'D KILL YOU LAST x"),
                  "REMEMBER_WHEN_I_SAID_ID_KILL_YOU_LAST IDENT NEWLINE EOF");
        CHECK(ts, count_code(&t1, DIAG_E0006) == 0 && count_code(&t1, DIAG_E0199) == 0);
        compiler_free(&t1);
    }
    /* M7: the defer phrase is one token wherever it is complete (blanks
     * between its words as anywhere); incomplete, it backs off to
     * identifiers and I'D stays E0006 */
    new_compiler(&c);
    CHECK_STR(ts, lex_kinds(&c, "  REMEMBER WHEN  I SAID I'D KILL YOU LAST TALK TO THE HAND 1"),
              "REMEMBER_WHEN_I_SAID_ID_KILL_YOU_LAST TALK_TO_THE_HAND INT NEWLINE EOF");
    CHECK(ts, count_code(&c, DIAG_E0199) == 0 && count_code(&c, DIAG_E0006) == 0);
    CHECK_STR(ts, lex_kinds(&c, "x REMEMBER WHEN I SAID I'D KILL YOU LAST"),
              "IDENT REMEMBER_WHEN_I_SAID_ID_KILL_YOU_LAST NEWLINE EOF");
    (void)lex_kinds(&c, "REMEMBER WHEN I SAID I'D");
    (void)lex_kinds(&c, "REMEMBER WHEN I SAID I'D KILL YOU LASTING");
    CHECK(ts, count_code(&c, DIAG_E0199) == 0 && count_code(&c, DIAG_E0006) == 2);
    /* the other M7 phrases; a partial one backs off (SEE then YOU SET US UP) */
    CHECK_STR(ts, lex_kinds(&c, "TRUST ME x"), "TRUST_ME IDENT NEWLINE EOF");
    CHECK_STR(ts, lex_kinds(&c, "STAY HERE HEY CHRISTMAS TREE n"), "STAY_HERE HEY_CHRISTMAS_TREE IDENT NEWLINE EOF");
    CHECK_STR(ts, lex_kinds(&c, "SEE YOU AT THE PARTY top"), "SEE_YOU_AT_THE_PARTY IDENT NEWLINE EOF");
    CHECK_STR(ts, lex_kinds(&c, "SEE YOU SET US UP 5"), "IDENT YOU_SET_US_UP INT NEWLINE EOF");
    CHECK_STR(ts, lex_kinds(&c, "REMEMBER IT FOR YOU WHOLESALE"), "REMEMBER_IT_FOR_YOU_WHOLESALE NEWLINE EOF");
    compiler_free(&c);
}

/* M7 (keywords.def "M7 PHRASES"): the four statement phrases, their
 * conflicts with the earlier phrases and legacy identifier words, line
 * starts, word spans, re-splitting and both dialects. */
static void test_m7_phrases(TestState *ts) {
    static const struct {
        const char *src;
        const char *kinds;
    } cases[] = {
        /* every phrase alone and followed by a word */
        {"TRUST ME", "TRUST_ME NEWLINE EOF"},
        {"TRUST ME x > 0, \"m\"", "TRUST_ME IDENT GT INT COMMA STRING NEWLINE EOF"},
        {"STAY HERE", "STAY_HERE NEWLINE EOF"},
        {"STAY HERE HEY CHRISTMAS TREE n: i32", "STAY_HERE HEY_CHRISTMAS_TREE IDENT COLON IDENT NEWLINE EOF"},
        {"SEE YOU AT THE PARTY", "SEE_YOU_AT_THE_PARTY NEWLINE EOF"},
        {"SEE YOU AT THE PARTY top", "SEE_YOU_AT_THE_PARTY IDENT NEWLINE EOF"},
        {"REMEMBER WHEN I SAID I'D KILL YOU LAST", "REMEMBER_WHEN_I_SAID_ID_KILL_YOU_LAST NEWLINE EOF"},
        {"REMEMBER WHEN I SAID I'D KILL YOU LAST DO IT NOW f()",
         "REMEMBER_WHEN_I_SAID_ID_KILL_YOU_LAST DO_IT_NOW IDENT LPAREN RPAREN NEWLINE EOF"},
        /* the first words alone and partial phrases are identifiers */
        {"TRUST STAY SEE HERE ME", "IDENT IDENT IDENT IDENT IDENT NEWLINE EOF"},
        {"TRUST YOU", "IDENT IDENT NEWLINE EOF"},
        {"STAY THERE", "IDENT IDENT NEWLINE EOF"},
        {"SEE YOU AT THE", "IDENT IDENT IDENT IDENT NEWLINE EOF"},
        {"SEE YOU AT THE PARTYING", "IDENT IDENT IDENT IDENT IDENT NEWLINE EOF"},
        {"TRUST MEN", "IDENT IDENT NEWLINE EOF"},
        {"trust me stay here", "IDENT IDENT IDENT IDENT NEWLINE EOF"},
        /* SEE before YOU ...: the trie backs off at the third word, so the
         * YOU phrases still form (`HEY CHRISTMAS TREE SEE YOU SET US UP 5`) */
        {"HEY CHRISTMAS TREE SEE YOU SET US UP 5", "HEY_CHRISTMAS_TREE IDENT YOU_SET_US_UP INT NEWLINE EOF"},
        {"x YOU ARE NOT YOU YOU ARE ME SEE", "IDENT YOU_ARE_NOT_YOU_YOU_ARE_ME IDENT NEWLINE EOF"},
        {"SEE YOU HAVE BEEN TERMINATED", "IDENT YOU_HAVE_BEEN_TERMINATED NEWLINE EOF"},
        /* STAY HERE vs HERE IS MY INVITATION: the longer match at STAY wins
         * (the parser re-lexes from HERE in an assignment target slot) */
        {"GET TO THE CHOPPER STAY HERE IS MY INVITATION 5",
         "GET_TO_THE_CHOPPER STAY_HERE IDENT IDENT IDENT INT NEWLINE EOF"},
        {"GET TO THE CHOPPER STAY\nHERE IS MY INVITATION 5",
         "GET_TO_THE_CHOPPER IDENT NEWLINE HERE_IS_MY_INVITATION INT NEWLINE EOF"},
        {"HERE IS MY INVITATION STAY", "HERE_IS_MY_INVITATION IDENT NEWLINE EOF"},
        /* REMEMBER WHEN vs REMEMBER IT FOR YOU WHOLESALE: split at word 2 */
        {"REMEMBER IT FOR YOU WHOLESALE(i32)", "REMEMBER_IT_FOR_YOU_WHOLESALE LPAREN IDENT RPAREN NEWLINE EOF"},
        {"REMEMBER WHEN", "IDENT IDENT NEWLINE EOF"},
        {"REMEMBER IT", "IDENT IDENT NEWLINE EOF"},
        /* ME / YOU inside the M7 phrases start nothing (the trie is entered at
         * a phrase's first word only) */
        {"TRUST ME YOU SET US UP", "TRUST_ME YOU_SET_US_UP NEWLINE EOF"},
        {"SEE YOU AT THE PARTY YOU SET US UP", "SEE_YOU_AT_THE_PARTY YOU_SET_US_UP NEWLINE EOF"},
        /* blanks between the words, as for every phrase */
        {"TRUST   ME\tx", "TRUST_ME IDENT NEWLINE EOF"},
        {"SEE  YOU  AT  THE  PARTY x", "SEE_YOU_AT_THE_PARTY IDENT NEWLINE EOF"},
        /* the contextual IN of the for-in header is an identifier */
        {"TWO WEEKS i, &x IN xs", "TWO_WEEKS IDENT COMMA AMP IDENT IDENT IDENT NEWLINE EOF"},
        {"TWO WEEKS SARAH CONNOR x: *u8 IN s", "TWO_WEEKS SARAH_CONNOR IDENT COLON STAR IDENT IDENT IDENT NEWLINE EOF"},
        /* the panic statement is the banner phrase */
        {"WHAT THE FUCK DID I DO WRONG \"x\"", "WHAT_THE_FUCK_DID_I_DO_WRONG STRING NEWLINE EOF"},
        /* each phrase at a line start ends an unclosed bracket (KC_STMT) */
        {"f(1\nTRUST ME x", "IDENT LPAREN INT NEWLINE TRUST_ME IDENT NEWLINE EOF"},
        {"f(1\nSTAY HERE HEY CHRISTMAS TREE y", "IDENT LPAREN INT NEWLINE STAY_HERE HEY_CHRISTMAS_TREE IDENT NEWLINE EOF"},
        {"f(1\nSEE YOU AT THE PARTY l", "IDENT LPAREN INT NEWLINE SEE_YOU_AT_THE_PARTY IDENT NEWLINE EOF"},
        {"f(1\nREMEMBER WHEN I SAID I'D KILL YOU LAST x",
         "IDENT LPAREN INT NEWLINE REMEMBER_WHEN_I_SAID_ID_KILL_YOU_LAST IDENT NEWLINE EOF"},
    };
    static const struct {
        TokenKind k;
        unsigned nwords;
        const char *first, *last;
    } phrases[] = {
        {TK_TRUST_ME, 2, "TRUST", "ME"},
        {TK_STAY_HERE, 2, "STAY", "HERE"},
        {TK_SEE_YOU_AT_THE_PARTY, 5, "SEE", "PARTY"},
    };
    Compiler c;
    size_t i;
    new_compiler(&c);
    for (i = 0; i < sizeof cases / sizeof cases[0]; i++) CHECK_STR(ts, lex_kinds(&c, cases[i].src), cases[i].kinds);
    CHECK(ts, !diag_has_errors(&c.diag));
    for (i = 0; i < sizeof phrases / sizeof phrases[0]; i++) {
        const KeywordInfo *ki = keyword_info(phrases[i].k);
        CHECK(ts, ki && ki->since == SINCE_T2 && ki->cls == KC_STMT && !keyword_is_soft(phrases[i].k));
    }
    {
        const KeywordInfo *ki = keyword_info(TK_REMEMBER_WHEN_I_SAID_ID_KILL_YOU_LAST);
        CHECK(ts, ki && ki->since == SINCE_T2 && ki->cls == KC_STMT && strcmp(ki->phrase, "REMEMBER WHEN I SAID I'D KILL YOU LAST") == 0);
        ki = keyword_info(TK_WHAT_THE_FUCK_DID_I_DO_WRONG);
        CHECK(ts, ki && ki->since == SINCE_T1 && ki->cls == KC_BANNER);
    }
    /* word spans; re-splitting gives identifiers without errors (a legacy
     * atom list: the parser adds W0001) */
    for (i = 0; i < sizeof phrases / sizeof phrases[0]; i++) {
        const char *ph = keyword_info(phrases[i].k)->phrase;
        Token *v = lex_all(&c, add_src(&c, ph));
        size_t n = 0;
        Token *w;
        CHECK(ts, vec_len(v) >= 1 && v[0].kind == phrases[i].k && v[0].nwords == phrases[i].nwords);
        w = lex_resplit(&c, &v[0], &n);
        CHECK(ts, n == phrases[i].nwords && w[0].kind == TK_IDENT && strcmp(w[0].v.s, phrases[i].first) == 0 &&
                      w[n - 1].kind == TK_IDENT && strcmp(w[n - 1].v.s, phrases[i].last) == 0);
    }
    CHECK(ts, !diag_has_errors(&c.diag));
    compiler_free(&c);
    /* the defer phrase re-split: I'D is no identifier (E0011, as the
     * apostrophe word was an error in 1.x) */
    new_compiler(&c);
    {
        Token *v = lex_all(&c, add_src(&c, "REMEMBER WHEN I SAID I'D KILL YOU LAST"));
        size_t n = 0;
        CHECK(ts, vec_len(v) >= 1 && v[0].nwords == 8 && v[0].span.lo == 0 && v[0].span.hi == 38);
        (void)lex_resplit(&c, &v[0], &n);
        CHECK(ts, count_code(&c, DIAG_E0011) == 1);
    }
    compiler_free(&c);
    /* under --std=t1 the phrases lex the same (the parser rejects the
     * statements with E0109) */
    {
        Options o;
        Compiler t1;
        options_init(&o);
        o.std = STD_T1;
        compiler_init(&t1, &o);
        for (i = 0; i < sizeof cases / sizeof cases[0]; i++) CHECK_STR(ts, lex_kinds(&t1, cases[i].src), cases[i].kinds);
        CHECK(ts, !diag_has_errors(&t1.diag));
        compiler_free(&t1);
    }
}

static void test_brackets_m2(TestState *ts) {
    Compiler c;
    new_compiler(&c);
    /* a statement phrase on the next line ends an unclosed bracket */
    CHECK_STR(ts, lex_kinds(&c, "x (a\nIT'S TURBO TIME i\n"), "IDENT LPAREN IDENT NEWLINE ITS_TURBO_TIME IDENT NEWLINE EOF");
    CHECK_STR(ts, lex_kinds(&c, "x (a\nBULLSHIT BECAUSE I'M GOING TO SAY PLEASE b\n"),
              "IDENT LPAREN IDENT NEWLINE BULLSHIT_BECAUSE_IM_GOING_TO_SAY_PLEASE IDENT NEWLINE EOF");
    CHECK_STR(ts, lex_kinds(&c, "x (a\nDILLON! YOU SON OF A BITCH b\n"),
              "IDENT LPAREN IDENT NEWLINE DILLON_YOU_SON_OF_A_BITCH IDENT NEWLINE EOF");
    CHECK_STR(ts, lex_kinds(&c, "x [a\nWHISPER TO THE HAND b\n"),
              "IDENT LBRACKET IDENT NEWLINE WHISPER_TO_THE_HAND IDENT NEWLINE EOF");
    /* operators, ternary parts, casts and comments continue the expression */
    CHECK_STR(ts, lex_kinds(&c, "(a\nGET UP b\nIF IT BLEEDS c\nWE CAN KILL IT d\nBULLSHIT e\nSHUT UP note\n"
                                "I'M A COP YOU IDIOT(u8, f)\nNOT TO BE g)\ny\n"),
              "LPAREN IDENT GET_UP IDENT IF_IT_BLEEDS IDENT WE_CAN_KILL_IT IDENT BULLSHIT IDENT SHUT_UP "
              "IM_A_COP_YOU_IDIOT LPAREN IDENT COMMA IDENT RPAREN NOT_TO_BE IDENT RPAREN NEWLINE IDENT NEWLINE EOF");
    CHECK(ts, vec_len(c.diag.diags) == 0);
    /* a soft keyword on the next line continues the expression in the
     * lexer (it may be a name or the ternary separator), flagged
     * TF_NL_BEFORE; lexer_break_line_before_peek lets the parser end the
     * line there when the bracket turns out to be unclosed (audit p24) */
    {
        Lexer lx;
        Token t;
        lexer_init(&lx, &c, add_src(&c, "x (2  // c\n  CHILL\nCHILL\n"));
        CHECK(ts, lexer_next(&lx).kind == TK_IDENT);
        CHECK(ts, lexer_next(&lx).kind == TK_LPAREN);
        t = lexer_next(&lx);
        CHECK(ts, t.kind == TK_INT && !(t.flags & TF_NL_BEFORE));
        CHECK(ts, lexer_peek(&lx, 0)->kind == TK_CHILL && (lexer_peek(&lx, 0)->flags & TF_NL_BEFORE) &&
                      !(lexer_peek(&lx, 0)->flags & TF_LINE_START));
        CHECK(ts, lexer_break_line_before_peek(&lx));
        t = lexer_next(&lx);
        CHECK(ts, t.kind == TK_NEWLINE && t.span.lo == 10);
        t = lexer_next(&lx);
        CHECK(ts, t.kind == TK_CHILL && (t.flags & TF_LINE_START) && !(t.flags & TF_NL_BEFORE));
        /* the bracket is gone: the next line break ends the line */
        CHECK(ts, lexer_next(&lx).kind == TK_NEWLINE);
        CHECK(ts, lexer_next(&lx).kind == TK_CHILL);
        CHECK(ts, lexer_next(&lx).kind == TK_NEWLINE);
        CHECK(ts, lexer_next(&lx).kind == TK_EOF);
        /* nothing to do when the next token does not start a line, or when
         * more than it was scanned ahead */
        lexer_init(&lx, &c, add_src(&c, "(a CHILL\nb\n"));
        (void)lexer_next(&lx);
        (void)lexer_next(&lx);
        CHECK(ts, lexer_peek(&lx, 0)->kind == TK_CHILL && !lexer_break_line_before_peek(&lx));
        lexer_init(&lx, &c, add_src(&c, "(a\nCHILL b\n"));
        (void)lexer_next(&lx);
        (void)lexer_next(&lx);
        CHECK(ts, lexer_peek(&lx, 1)->kind == TK_IDENT && !lexer_break_line_before_peek(&lx));
        CHECK(ts, lexer_next(&lx).kind == TK_CHILL && lexer_next(&lx).kind == TK_IDENT);
    }
    CHECK(ts, vec_len(c.diag.diags) == 0);
    compiler_free(&c);
}

/* E0006 on an apostrophe word that starts no phrase names the closest
 * phrase for the whole line and offers a fix-it (gap (c): IT'S SHOWTME). */
static void test_typo_help(TestState *ts) {
    static const struct {
        const char *src;
        const char *want;
        unsigned fix_hi;
        unsigned fix_lo;
    } cases[] = {
        {"IT'S SHOWTME\nTALK TO THE HAND 1\n", "IT'S SHOWTIME", 12, 0},
        {"IT'S SHOWTIME TIME\n", NULL, 0, 0}, /* complete phrase: no error at all */
        {"IT'S TURBO TIEM i\n", "IT'S TURBO TIME", 15, 0},
        {"I'LL BE BAK 1\n", "I'LL BE BACK", 11, 0},
        {"a I'M A COP YOU IDOT(u8, b)\n", "I'M A COP YOU IDIOT", 20, 2},
        {"BECAUSE I'M GOING TO SAY PLEAZE x\n", "BECAUSE I'M GOING TO SAY PLEASE", 31, 0},
        {"x GET UP 1 IT'S NOT A TUMOUR 2\n", "IT'S NOT A TUMOR", 28, 11},
        {"IT'S\n", "IT'S SHOWTIME", 0, 0}, /* nothing close: the first IT'S phrase */
    };
    size_t i, k;
    for (i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        Compiler c;
        const Diagnostic *d;
        bool found = false;
        new_compiler(&c);
        lex_all(&c, add_src(&c, cases[i].src));
        d = find_diag(&c, DIAG_E0006);
        if (!cases[i].want) {
            CHECK(ts, d == NULL);
            compiler_free(&c);
            continue;
        }
        CHECK(ts, d != NULL);
        if (!d) {
            compiler_free(&c);
            continue;
        }
        for (k = 0; k < vec_len(d->notes); k++) {
            char want[128];
            snprintf(want, sizeof want, "did you mean `%s`?", cases[i].want);
            if (d->notes[k].kind == NOTE_HELP && strcmp(d->notes[k].msg, want) == 0) found = true;
        }
        CHECK(ts, found);
        if (!found) fprintf(stderr, "  no help `%s` for %s", cases[i].want, cases[i].src);
        if (cases[i].fix_hi) {
            CHECK(ts, vec_len(d->fixits) == 1);
            if (vec_len(d->fixits) == 1) {
                CHECK(ts, d->fixits[0].span.hi == cases[i].fix_hi && d->fixits[0].span.lo == cases[i].fix_lo);
                CHECK_STR(ts, d->fixits[0].replacement, cases[i].want);
            }
        } else {
            CHECK(ts, vec_len(d->fixits) == 0);
        }
        compiler_free(&c);
    }
}

static void test_dump(TestState *ts) {
    Compiler c;
    new_compiler(&c);
    CHECK_STR(ts, dump(&c, "IT'S SHOWTIME\nTALK TO THE HAND \"hello world\"\nTALK TO THE HAND -42\n"
                           "HASTA LA VISTA BABY\nYOU HAVE BEEN TERMINATED"),
              "1:1-1:14 ITS_SHOWTIME \"IT'S SHOWTIME\" words=1:1,1:6\n"
              "1:14-2:1 NEWLINE\n"
              "2:1-2:17 TALK_TO_THE_HAND \"TALK TO THE HAND\" words=2:1,2:6,2:9,2:13\n"
              "2:18-2:31 STRING \"hello world\"\n"
              "2:31-3:1 NEWLINE\n"
              "3:1-3:17 TALK_TO_THE_HAND \"TALK TO THE HAND\" words=3:1,3:6,3:9,3:13\n"
              "3:18-3:19 MINUS space-before digit-after\n"
              "3:19-3:21 INT 42\n"
              "3:21-4:1 NEWLINE\n"
              "4:1-4:20 HASTA_LA_VISTA_BABY \"HASTA LA VISTA, BABY\" words=4:1,4:7,4:10,4:16 missing-punct\n"
              "4:20-5:1 NEWLINE\n"
              "5:1-5:25 YOU_HAVE_BEEN_TERMINATED \"YOU HAVE BEEN TERMINATED\" words=5:1,5:5,5:10,5:15\n"
              "5:25-5:25 NEWLINE\n"
              "5:25-5:25 EOF\n");
    CHECK_STR(ts, dump(&c, "x \"a\\n\xC3\xA4\" GET 7 @ ("),
              "1:1-1:2 IDENT x\n"
              "1:3-1:9 STRING \"a\\n\xC3\xA4\"\n"
              "1:10-1:13 IDENT GET\n"
              "1:14-1:15 INT 7\n"
              "1:16-1:17 ERROR\n"
              "1:18-1:19 LPAREN\n"
              "1:19-1:19 NEWLINE\n"
              "1:19-1:19 EOF\n");
    /* M2 payloads: radix, char value, intrinsic, comment text */
    CHECK_STR(ts, dump(&c, "0xFF 0b10 1_0 'A' @max SHUT UP it's \"q\"\nDILLON YOU SON OF A BITCH"),
              "1:1-1:5 INT 255 hex\n"
              "1:6-1:10 INT 2 bin\n"
              "1:11-1:14 INT 10\n"
              "1:15-1:18 CHAR 65\n"
              "1:19-1:23 INTRINSIC @max\n"
              "1:24-1:31 SHUT_UP \"SHUT UP\" words=1:24,1:29 text=\"it's \\\"q\\\"\"\n"
              "1:40-2:1 NEWLINE\n"
              "2:1-2:26 DILLON_YOU_SON_OF_A_BITCH \"DILLON! YOU SON OF A BITCH\" words=2:1,2:8,2:12,2:16,2:19,2:21 "
              "missing-punct\n"
              "2:26-2:26 NEWLINE\n"
              "2:26-2:26 EOF\n");
    /* the token goldens of the M2 exit criterion: a -1 / a - 1 / a-1 / -2147483648 */
    CHECK_STR(ts, dump(&c, "a -1\na - 1\na-1\n-2147483648\n"),
              "1:1-1:2 IDENT a\n"
              "1:3-1:4 MINUS space-before digit-after\n"
              "1:4-1:5 INT 1\n"
              "1:5-2:1 NEWLINE\n"
              "2:1-2:2 IDENT a\n"
              "2:3-2:4 MINUS space-before\n"
              "2:5-2:6 INT 1\n"
              "2:6-3:1 NEWLINE\n"
              "3:1-3:2 IDENT a\n"
              "3:2-3:3 MINUS digit-after\n"
              "3:3-3:4 INT 1\n"
              "3:4-4:1 NEWLINE\n"
              "4:1-4:2 MINUS space-before digit-after\n"
              "4:2-4:12 INT 2147483648\n"
              "4:12-5:1 NEWLINE\n"
              "5:1-5:1 EOF\n");
    compiler_free(&c);
}

static void test_json(TestState *ts) {
    Compiler c;
    StrBuf sb;
    const Diagnostic *d;
    const char *s;
    new_compiler(&c);
    lex_all(&c, add_src(&c, "IT'S SHOWTIME\nHASTA LA VISTA BABY\n"));
    d = find_diag(&c, DIAG_W0002);
    CHECK(ts, d != NULL);
    if (!d) {
        compiler_free(&c);
        return;
    }
    strbuf_init(&sb, &c.arena);
    diag_render_json(&c.diag, d, &sb);
    s = strbuf_cstr(&sb);
    CHECK(ts, strncmp(s, "{\"code\":\"W0002\",\"severity\":\"warning\",\"file\":\"t.arnoldc\",\"line\":2,\"col\":10,"
                         "\"end\":{\"line\":2,\"col\":15},\"message\":\"`HASTA LA VISTA, BABY` is missing its `,`\"",
                  138) == 0);
    CHECK(ts, strstr(s, "\"notes\":[{\"kind\":\"help\",\"message\":\"write it as `HASTA LA VISTA, BABY`\","
                        "\"file\":null,\"line\":0,\"col\":0}]") != NULL);
    CHECK(ts, strstr(s, "\"fixits\":[{\"file\":\"t.arnoldc\",\"line\":2,\"col\":15,\"end\":{\"line\":2,\"col\":15},"
                        "\"replacement\":\",\"}]}\n") != NULL);
    CHECK(ts, strstr(s, "\"labels\":[{") != NULL);
    CHECK(ts, strchr(s, '\n') == s + strlen(s) - 1); /* exactly one line */
    if (ts->failures) fprintf(stderr, "json: %s", s);
    /* escaping and a span-less diagnostic */
    {
        Diagnostic *d2 = diag_report(&c.diag, DIAG_E0630, span_none(), "cannot read \"a\\b\"\n\x01");
        strbuf_clear(&sb);
        diag_render_json(&c.diag, d2, &sb);
        CHECK_STR(ts, strbuf_cstr(&sb),
                  "{\"code\":\"E0630\",\"severity\":\"error\",\"file\":null,\"line\":0,\"col\":0,\"end\":null,"
                  "\"message\":\"cannot read \\\"a\\\\b\\\"\\n\\u0001\",\"labels\":[],\"notes\":[],\"fixits\":[]}\n");
    }
    /* -Werror promotes the severity */
    compiler_free(&c);
    {
        Options o;
        const char *w[] = {"error"};
        options_init(&o);
        o.wflags = w;
        o.nwflags = 1;
        compiler_init(&c, &o);
        lex_all(&c, add_src(&c, "HASTA LA VISTA BABY\n"));
        d = find_diag(&c, DIAG_W0002);
        strbuf_init(&sb, &c.arena);
        if (d) diag_render_json(&c.diag, d, &sb);
        CHECK(ts, d && strncmp(strbuf_cstr(&sb), "{\"code\":\"W0002\",\"severity\":\"error\",", 35) == 0);
        CHECK(ts, diag_has_errors(&c.diag));
    }
    compiler_free(&c);
}

/* Human rendering of a lexer diagnostic, end to end (smoke test). */
static void test_human_render(TestState *ts) {
    Compiler c;
    StrBuf sb;
    const Diagnostic *d;
    new_compiler(&c);
    lex_all(&c, add_src(&c, "HASTA LA VISTA BABY\n"));
    d = find_diag(&c, DIAG_W0002);
    strbuf_init(&sb, &c.arena);
    if (d) diag_render_human(&c.diag, d, &sb, false);
    CHECK(ts, strstr(strbuf_cstr(&sb), "t.arnoldc:1:10: warning[W0002]: `HASTA LA VISTA, BABY` is missing its `,`") != NULL);
    CHECK(ts, strstr(strbuf_cstr(&sb), "HASTA LA VISTA BABY") != NULL);
    /* A message quoting raw bytes cannot send control sequences to the
     * terminal; JSON output stays valid UTF-8. */
    {
        const char *src = "TALK TO THE HAND \"a\\\xff b\\\x1b[31mX\"\n";
        size_t i;
        lex_all(&c, add_src(&c, src));
        CHECK(ts, count_code(&c, DIAG_E0010) == 2);
        for (i = 0; i < vec_len(c.diag.diags); i++) {
            const Diagnostic *e = c.diag.diags[i];
            const char *out;
            if (e->code != DIAG_E0010) continue;
            strbuf_clear(&sb);
            diag_render_human(&c.diag, e, &sb, false);
            out = strbuf_cstr(&sb);
            CHECK(ts, strchr(e->msg, '\x1b') == NULL && strchr(e->msg, '\xff') == NULL);
            CHECK(ts, strstr(out, "followed by byte 0x") != NULL);
            strbuf_clear(&sb);
            diag_render_json(&c.diag, e, &sb);
            CHECK(ts, utf8_valid(sb.data, sb.len, NULL));
        }
        strbuf_clear(&sb);
        {
            Diagnostic *e = diag_report(&c.diag, DIAG_E0630, span_none(), "raw \x1b[31m \xff \xc3\xa4");
            diag_render_human(&c.diag, e, &sb, false);
            CHECK(ts, strstr(strbuf_cstr(&sb), "raw \\x1B[31m \\xFF \xc3\xa4") != NULL);
        }
    }
    compiler_free(&c);
}

/* Robustness: lex every byte value and random byte soup without crashing,
 * always ending in EOF. */
static void test_soup(TestState *ts) {
    Compiler c;
    char buf[512];
    uint32_t seed = 12345;
    int iter;
    new_compiler(&c);
    for (iter = 0; iter < 2000; iter++) {
        size_t n = (size_t)(seed % sizeof buf), i;
        const char *alphabet = (iter & 2)
                                   ? "GET UP TALK TO THE HAND HASTA LA VISTA, BABY @NO PROBLEMO I'LL \"\\\n()-1x//\xC3\xA4\xE9"
                                   : "SHUT UP DILLON! YOU '\\x0b_1F' @min 0x 0b1_ 'A'\n\r(\"\\u00e9\")<<=!-_IT'S\xE9\xC3";
        size_t alen = strlen(alphabet);
        Token *v;
        for (i = 0; i < n; i++) {
            seed = seed * 1103515245u + 12345u;
            buf[i] = (iter & 1) ? (char)(seed >> 16) : alphabet[(seed >> 16) % alen];
        }
        v = lex_all(&c, add_src_n(&c, buf, n));
        CHECK(ts, vec_len(v) > 0 && vec_last(v).kind == TK_EOF);
        if (vec_len(v) > 1) CHECK(ts, v[vec_len(v) - 2].kind == TK_NEWLINE);
        seed = seed * 1103515245u + 12345u;
    }
    compiler_free(&c);
}

/* ------------------------------------------------------- legacy corpus -- */

static bool has_suffix(const char *s, const char *suf) {
    size_t a = strlen(s), b = strlen(suf);
    return a >= b && strcmp(s + a - b, suf) == 0;
}

/* The only legacy files with lexical errors (`1VAR`: E0012, `RIGHT?`:
 * E0006). Every other legacy file, .diag cases included, must lex cleanly. */
static const char *const LEX_ERROR_CASES[] = {
    "arithmetic/detect_faulty_variable_names.arnoldc",
    "logical/detect_faulty_logical_operations.arnoldc",
};
#define LEGACY_COUNT 89

static bool is_lex_error_case(const char *path) {
    size_t i, n = strlen(path);
    for (i = 0; i < sizeof LEX_ERROR_CASES / sizeof LEX_ERROR_CASES[0]; i++) {
        size_t k = strlen(LEX_ERROR_CASES[i]);
        if (n >= k && strcmp(path + n - k, LEX_ERROR_CASES[i]) == 0 && (n == k || path[n - k - 1] == '/'))
            return true;
    }
    return false;
}

static void lex_corpus_file(TestState *ts, const char *path, int *nfiles) {
    Compiler c;
    int err = 0;
    const SourceFile *f;
    Token *v;
    bool expect_errors;
    size_t i;
    new_compiler(&c);
    f = source_load(&c.sources, path, &err);
    CHECK(ts, f != NULL);
    if (!f) {
        compiler_free(&c);
        return;
    }
    (*nfiles)++;
    expect_errors = is_lex_error_case(path) || strstr(path, "_err") != NULL;
    v = lex_all(&c, f);
    CHECK(ts, vec_len(v) > 0 && vec_last(v).kind == TK_EOF);
    if (expect_errors) {
        /* ... and they really are lexical errors (no crash, no silence). */
        CHECK(ts, diag_has_errors(&c.diag));
    } else {
        bool ok = vec_len(c.diag.diags) == 0;
        for (i = 0; i < vec_len(v); i++)
            if (v[i].kind == TK_ERROR) ok = false;
        CHECK(ts, ok);
        if (!ok) {
            fprintf(stderr, "  lexical diagnostics in %s:\n", path);
            c.diag.render.plain = true;
            diag_flush(&c.diag, stderr);
        }
    }
    compiler_free(&c);
}

static void lex_corpus(TestState *ts, const char *path, int *nfiles) {
    struct stat st;
    DIR *dir;
    struct dirent *de;
    if (stat(path, &st) != 0) return;
    if (!S_ISDIR(st.st_mode)) {
        if (has_suffix(path, ".arnoldc")) lex_corpus_file(ts, path, nfiles);
        return;
    }
    dir = opendir(path);
    if (!dir) return;
    while ((de = readdir(dir)) != NULL) {
        char sub[4096];
        if (de->d_name[0] == '.') continue;
        snprintf(sub, sizeof sub, "%s/%s", path, de->d_name);
        lex_corpus(ts, sub, nfiles);
    }
    closedir(dir);
}

int main(int argc, char **argv) {
    TestState ts = {0, 0};
    int nfiles = 0, i;
    test_keyword_table(&ts);
    test_every_phrase(&ts);
    test_longest_match(&ts);
    test_prefix_pairs(&ts);
    test_m2_phrases(&ts);
    test_get_identifier(&ts);
    test_hasta_la_vista(&ts);
    test_line_endings(&ts);
    test_word_spans(&ts);
    test_resplit(&ts);
    test_peek_push(&ts);
    test_minus(&ts);
    test_symbols(&ts);
    test_integers(&ts);
    test_integer_forms(&ts);
    test_floats(&ts);
    test_m3_phrases(&ts);
    test_m4_phrases(&ts);
    test_m5_phrases(&ts);
    test_m6_phrases(&ts);
    test_m7_phrases(&ts);
    test_char_literals(&ts);
    test_intrinsics(&ts);
    test_strings(&ts);
    test_utf8(&ts);
    test_errors(&ts);
    test_unbalanced_brackets(&ts);
    test_comments(&ts);
    test_rescan(&ts);
    test_brackets_m2(&ts);
    test_typo_help(&ts);
    test_dump(&ts);
    test_json(&ts);
    test_human_render(&ts);
    test_soup(&ts);
    if (argc > 1) {
        for (i = 1; i < argc; i++) lex_corpus(&ts, argv[i], &nfiles);
    } else {
        /* Run from the repository root (make unit does). A missing corpus
         * must fail, not pass with 0 files. */
        lex_corpus(&ts, "tests/legacy", &nfiles);
        CHECK(&ts, nfiles == LEGACY_COUNT);
        if (nfiles != LEGACY_COUNT)
            fprintf(stderr, "  expected %d legacy files under tests/legacy, lexed %d\n", LEGACY_COUNT, nfiles);
    }
    printf("test_lexer: %d checks, %d failures (%d corpus files lexed)\n", ts.checks, ts.failures, nfiles);
    return ts.failures ? 1 : 0;
}
