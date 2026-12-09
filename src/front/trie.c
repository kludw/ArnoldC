/* trie.c - word trie over keywords.def (§4.1).
 *
 * Each phrase is split into edges: a maximal run of word characters
 * (letters, digits, '_', an apostrophe, a leading '@') is one edge, and every
 * other non-space character (',' '!') is an edge of its own. So
 * "HASTA LA VISTA, BABY" has the edges HASTA, LA, VISTA, ",", BABY.
 * Edge labels are interned, so stepping compares pointers.
 */
#include "front/trie.h"

#include <string.h>

#include "compiler.h"
#include "util/vec.h"

static int trie_is_word_char(char ch) {
    return (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '_' ||
           ch == '\'' || ch == '@';
}

static TrieNodeId trie_new_node(Trie *t, Arena *arena, uint16_t depth) {
    TrieNode n;
    n.edges = NULL;
    n.terminal = TK_NONE;
    n.depth = depth;
    vec_push(arena, t->nodes, n);
    return (TrieNodeId)(vec_len(t->nodes) - 1);
}

static TrieNodeId trie_child_or_add(Trie *t, Arena *arena, TrieNodeId node, StrId word) {
    TrieNodeId child = trie_step(t, node, word);
    TrieEdge e;
    if (child != TRIE_NONE) return child;
    child = trie_new_node(t, arena, (uint16_t)(t->nodes[node].depth + 1));
    e.word = word;
    e.child = child;
    vec_push(arena, t->nodes[node].edges, e);
    return child;
}

/* Next edge of a phrase starting at *p (spaces skipped). Returns false at
 * the end; otherwise sets *edge and *len and advances *p past the edge. */
static bool trie_next_edge(const char **p, const char **edge, size_t *len) {
    const char *s = *p;
    size_t n = 0;
    while (*s == ' ') s++;
    if (!*s) return false;
    if (trie_is_word_char(s[0])) {
        while (s[n] && trie_is_word_char(s[n])) n++;
    } else {
        n = 1;
    }
    *edge = s;
    *len = n;
    *p = s + n;
    return true;
}

static void trie_add_phrase(Trie *t, Arena *arena, const char *phrase, TokenKind kind) {
    TrieNodeId node = TRIE_ROOT;
    const char *edge;
    size_t len;
    while (trie_next_edge(&phrase, &edge, &len)) node = trie_child_or_add(t, arena, node, intern(t->strs, edge, len));
    t->nodes[node].terminal = kind;
}

void trie_build(Trie *t, Arena *arena, Interner *strs) {
    t->nodes = NULL;
    t->strs = strs;
    (void)trie_new_node(t, arena, 0);
#define X(tok, phrase, cls, since, conf, doc) trie_add_phrase(t, arena, phrase, TK_##tok);
#include "front/keywords.def"
#undef X
}

const Trie *trie_get(struct Compiler *c) {
    if (!c->trie) {
        Trie *t = ARENA_NEW(&c->arena, Trie);
        trie_build(t, &c->arena, &c->strs);
        c->trie = t;
    }
    return c->trie;
}

TrieNodeId trie_step(const Trie *t, TrieNodeId node, StrId word) {
    const TrieNode *n;
    size_t i, len;
    if (node == TRIE_NONE || node >= vec_len(t->nodes)) return TRIE_NONE;
    n = &t->nodes[node];
    len = vec_len(n->edges);
    for (i = 0; i < len; i++)
        if (n->edges[i].word == word) return n->edges[i].child;
    return TRIE_NONE;
}

TokenKind trie_terminal(const Trie *t, TrieNodeId node) {
    if (node == TRIE_NONE || node >= vec_len(t->nodes)) return TK_NONE;
    return t->nodes[node].terminal;
}

TokenKind trie_lookup_phrase(const Trie *t, const char *phrase) {
    TrieNodeId node = TRIE_ROOT;
    const char *edge;
    size_t len;
    if (!phrase || !*phrase) return TK_NONE;
    /* Interning the words of an unknown phrase is harmless. */
    while (trie_next_edge(&phrase, &edge, &len)) {
        node = trie_step(t, node, intern(t->strs, edge, len));
        if (node == TRIE_NONE) return TK_NONE;
    }
    return trie_terminal(t, node);
}
