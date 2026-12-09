/* trie.h - word trie over keywords.def (§4.1).
 *
 * Edges are whole words ("GET", "I'LL", "@NO") or single punctuation
 * characters that appear inside a phrase ("," in HASTA LA VISTA, BABY), all
 * interned so edges compare by pointer. A node with terminal != TK_NONE ends a
 * phrase. The lexer does the longest match: it walks words while trie_step
 * succeeds, remembers the last terminal node, and backs off to identifiers
 * after it. A missing ',' is handled by the lexer: if the next word fails but
 * trie_step(node, ",") then trie_step(that, word) succeeds, it accepts with
 * W0002 + fix-it.
 *
 * The trie is built once per Compiler (no globals) and reached through
 * trie_get(c), which builds it lazily in c->arena.
 */
#ifndef ARNOLDC_FRONT_TRIE_H
#define ARNOLDC_FRONT_TRIE_H

#include <stdbool.h>
#include <stdint.h>

#include "front/lexer.h"
#include "util/arena.h"
#include "util/intern.h"

struct Compiler;

typedef uint32_t TrieNodeId;
#define TRIE_ROOT ((TrieNodeId)0)
#define TRIE_NONE ((TrieNodeId)UINT32_MAX)

typedef struct TrieEdge {
    StrId word;        /* interned edge label */
    TrieNodeId child;
} TrieEdge;

typedef struct TrieNode {
    TrieEdge *edges;   /* vec */
    TokenKind terminal; /* TK_NONE if no phrase ends here */
    uint16_t depth;    /* number of edges from the root */
} TrieNode;

typedef struct Trie {
    TrieNode *nodes;   /* vec; nodes[0] is the root */
    Interner *strs;
} Trie;

/* Build from keywords.def. */
void trie_build(Trie *t, Arena *arena, Interner *strs);
/* Lazily built per-compiler trie (stored in c->trie). */
const Trie *trie_get(struct Compiler *c);

/* Child of `node` along `word` (interned), or TRIE_NONE. */
TrieNodeId trie_step(const Trie *t, TrieNodeId node, StrId word);
/* Phrase ending at node, or TK_NONE. */
TokenKind trie_terminal(const Trie *t, TrieNodeId node);
/* True if any phrase starts with `word` (fast reject for identifiers). */
static inline bool trie_starts_phrase(const Trie *t, StrId word) {
    return trie_step(t, TRIE_ROOT, word) != TRIE_NONE;
}
/* Exact lookup of a whole phrase string such as "HASTA LA VISTA, BABY"
 * (spelled as in keywords.def). TK_NONE if not a phrase. For tests/tools. */
TokenKind trie_lookup_phrase(const Trie *t, const char *phrase);

#endif
