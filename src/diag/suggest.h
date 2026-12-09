/* suggest.h - "did you mean" helpers (§7 "Phrase typos"). suggest.c.
 *
 * Owner: diagnostics/tools (M1). Callers: the parser (phrase typos, E0110)
 * and sema (similar names for E0202 / E0206). Pure functions over the
 * keyword table and caller-supplied candidates; no diagnostics are reported
 * here and nothing is allocated except from `a`.
 */
#ifndef ARNOLDC_DIAG_SUGGEST_H
#define ARNOLDC_DIAG_SUGGEST_H

#include <stdbool.h>
#include <stddef.h>

#include "front/lexer.h"
#include "util/arena.h"
#include "util/intern.h"

/* One word of source text (not NUL-terminated), e.g. from span_text(). */
typedef struct SuggestWord {
    const char *text;
    size_t len;
} SuggestWord;

typedef struct PhraseSuggestion {
    TokenKind kind;      /* the keyword phrase suggested (keyword_info(kind)->phrase) */
    unsigned words_used; /* how many of the input words it replaces (a prefix) */
    unsigned distance;   /* word-level Damerau-Levenshtein distance */
} PhraseSuggestion;

/* Best phrase from keywords.def for a prefix of `words` (the ALL-CAPS words
 * at the start of a line that did not lex as a phrase), by word-level
 * Damerau-Levenshtein distance, where two words also count as equal when
 * their own character edit distance is <= 1 for words of <= 4 letters and
 * <= 2 otherwise (CHOPPA ~ CHOPPER, TUMOUR ~ TUMOR). Only phrases with
 * >= 2 words are candidates, and a match needs distance <= 1 (<= 2 for
 * phrases of >= 5 words). With `t1_only`, SINCE_T2 phrases are skipped.
 * Returns false when nothing is close enough. Deterministic: ties go to
 * the phrase listed first in keywords.def.
 *   GET TO THE CHOPPA        -> GET TO THE CHOPPER
 *   IT'S NOT A TUMOUR        -> IT'S NOT A TUMOR (M2 phrase; not with t1_only)
 *   HASTA LA VISTA BABY      -> lexed with W0002 already, never asked here */
bool suggest_phrase(const SuggestWord *words, size_t nwords, bool t1_only, PhraseSuggestion *out);

/* Closest of `candidates` to `name` by character Damerau-Levenshtein
 * distance (case-sensitive, ties: first candidate), if the distance is
 * <= 1 for names of <= 4 bytes, else <= 2, and the candidate differs from
 * `name`. NULL if none. */
StrId suggest_name(StrId name, const StrId *candidates, size_t ncandidates);

#endif
