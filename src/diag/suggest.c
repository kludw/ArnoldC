/* suggest.c - "did you mean" helpers (see suggest.h).
 *
 * Both functions use the optimal-string-alignment form of Damerau-
 * Levenshtein distance (insert, delete, substitute, swap two adjacent
 * elements):
 *   - suggest_name over the characters of two names;
 *   - suggest_phrase over the WORDS of a line and of each phrase in
 *     keywords.def, where two words count as equal when their own character
 *     distance is small (CHOPPA ~ CHOPPER, TUMOUR ~ TUMOR).
 *
 * Besides the thresholds documented in suggest.h, a phrase is suggested
 * only when at least two of its words match (distance <= nwords - 2), so a
 * single shared word (`GET x` vs `GET UP`) is never "close". Within one
 * phrase the shortest matching prefix of the input wins, which leaves the
 * remaining words (usually the operands) to the parser.
 *
 * Pure functions: fixed-size stack buffers, no allocation, no globals.
 */
#include "diag/suggest.h"

#include <string.h>

#define SUG_MAX_LEN 64    /* longer names/words are compared for equality only */
#define SUG_MAX_WORDS 24  /* words per phrase / input prefix considered */

static size_t min3(size_t a, size_t b, size_t c) {
    size_t m = a < b ? a : b;
    return m < c ? m : c;
}

/* Character OSA distance; SIZE_MAX-ish (limit + 1) when too long to compare. */
static size_t char_distance(const char *a, size_t na, const char *b, size_t nb, size_t limit) {
    size_t d[SUG_MAX_LEN + 1][SUG_MAX_LEN + 1];
    size_t i, j;
    if (na > SUG_MAX_LEN || nb > SUG_MAX_LEN) return (na == nb && memcmp(a, b, na) == 0) ? 0 : limit + 1;
    if ((na > nb ? na - nb : nb - na) > limit) return limit + 1;
    for (i = 0; i <= na; i++) d[i][0] = i;
    for (j = 0; j <= nb; j++) d[0][j] = j;
    for (i = 1; i <= na; i++) {
        for (j = 1; j <= nb; j++) {
            size_t cost = a[i - 1] == b[j - 1] ? 0 : 1;
            size_t v = min3(d[i - 1][j] + 1, d[i][j - 1] + 1, d[i - 1][j - 1] + cost);
            if (i > 1 && j > 1 && a[i - 1] == b[j - 2] && a[i - 2] == b[j - 1] && d[i - 2][j - 2] + 1 < v)
                v = d[i - 2][j - 2] + 1;
            d[i][j] = v;
        }
    }
    return d[na][nb];
}

/* Two words are "the same word" for phrase matching. */
static bool words_close(const SuggestWord *a, const SuggestWord *b) {
    size_t longest = a->len > b->len ? a->len : b->len;
    size_t limit = longest <= 4 ? 1 : 2;
    return char_distance(a->text, a->len, b->text, b->len, limit) <= limit;
}

/* Word-level OSA distances between every prefix in[0..m), m <= mmax,
 * and ph[0..n): d[m][n] afterwards. One pass (the rows of a prefix are
 * those of the longer input), and every word pair compared once: M8
 * (fuzzing) found phrase-typo recovery spending ~3 ms per call recomputing
 * them for each prefix length. */
static void word_distances(const SuggestWord *in, size_t mmax, const SuggestWord *ph, size_t n,
                           size_t d[SUG_MAX_WORDS + 1][SUG_MAX_WORDS + 1]) {
    bool eq[SUG_MAX_WORDS][SUG_MAX_WORDS];
    size_t i, j;
    for (i = 0; i < mmax; i++)
        for (j = 0; j < n; j++) eq[i][j] = words_close(&in[i], &ph[j]);
    for (i = 0; i <= mmax; i++) d[i][0] = i;
    for (j = 0; j <= n; j++) d[0][j] = j;
    for (i = 1; i <= mmax; i++) {
        for (j = 1; j <= n; j++) {
            size_t cost = eq[i - 1][j - 1] ? 0 : 1;
            size_t v = min3(d[i - 1][j] + 1, d[i][j - 1] + 1, d[i - 1][j - 1] + cost);
            if (i > 1 && j > 1 && eq[i - 1][j - 2] && eq[i - 2][j - 1] && d[i - 2][j - 2] + 1 < v)
                v = d[i - 2][j - 2] + 1;
            d[i][j] = v;
        }
    }
}

/* Split a keywords.def phrase into words; in-phrase punctuation (the ','
 * of `HASTA LA VISTA, BABY`) is dropped. Returns the word count (0 if the
 * phrase has too many words). */
static size_t phrase_words(const char *phrase, SuggestWord *out) {
    size_t n = 0;
    const char *s = phrase;
    while (*s) {
        const char *w;
        size_t len;
        while (*s == ' ') s++;
        if (!*s) break;
        w = s;
        while (*s && *s != ' ') s++;
        len = (size_t)(s - w);
        while (len > 0 && (w[len - 1] == ',' || w[len - 1] == '!')) len--;
        if (len == 0) continue;
        if (n == SUG_MAX_WORDS) return 0;
        out[n].text = w;
        out[n].len = len;
        n++;
    }
    return n;
}

bool suggest_phrase(const SuggestWord *words, size_t nwords, bool t1_only, PhraseSuggestion *out) {
    int k;
    bool found = false;
    size_t best_d = 0;
    if (!words || nwords == 0 || !out) return false;
    if (nwords > SUG_MAX_WORDS) nwords = SUG_MAX_WORDS;
    for (k = (int)TK_KW_FIRST_ + 1; k < (int)TK_KW_LAST_; k++) {
        const KeywordInfo *ki = keyword_info((TokenKind)k);
        SuggestWord ph[SUG_MAX_WORDS];
        size_t dist[SUG_MAX_WORDS + 1][SUG_MAX_WORDS + 1];
        size_t n, m, mmax, limit;
        if (!ki || ki->cls == KC_ATLIT) continue;
        if (t1_only && ki->since != SINCE_T1) continue;
        n = phrase_words(ki->phrase, ph);
        if (n < 2) continue;
        limit = n >= 5 ? 2 : 1;
        if (limit > n - 2) limit = n - 2; /* at least two words must match */
        /* a prefix cannot be closer than its length difference */
        mmax = n + limit < nwords ? n + limit : nwords;
        if (mmax + limit < n) continue;
        word_distances(words, mmax, ph, n, dist);
        for (m = 1; m <= mmax; m++) {
            size_t d;
            if ((m > n ? m - n : n - m) > limit) continue;
            d = dist[m][n];
            if (d <= limit && (!found || d < best_d)) {
                found = true;
                best_d = d;
                out->kind = (TokenKind)k;
                out->words_used = (unsigned)m;
                out->distance = (unsigned)d;
            }
        }
    }
    return found;
}

StrId suggest_name(StrId name, const StrId *candidates, size_t ncandidates) {
    size_t nlen, i, limit, best_d = 0;
    StrId best = NULL;
    if (!name || !candidates) return NULL;
    nlen = intern_len(name);
    limit = nlen <= 4 ? 1 : 2;
    for (i = 0; i < ncandidates; i++) {
        StrId c = candidates[i];
        size_t clen, d;
        if (!c || c == name) continue;
        clen = intern_len(c);
        if (clen == nlen && memcmp(c, name, nlen) == 0) continue;
        d = char_distance(name, nlen, c, clen, limit);
        if (d <= limit && (!best || d < best_d)) {
            best = c;
            best_d = d;
        }
    }
    return best;
}
