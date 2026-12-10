/* parse_type.c - the type grammar (§4.2; parse_expr.h).
 *
 * M2 accepts scalar named types only (M3 adds f32, f64, void):
 *   type := IDENT                 i8 i16 i32 i64 isize u8 u16 u32 u64 usize,
 *                                 int (= i32), bool, f32, f64, void (any
 *                                 position: sema rejects void outside a
 *                                 return type, E0307); any other name is
 *                                 resolved by sema (E0305 if unknown)
 *         | KC_TYPE phrase        MILK IS FOR BABIES (i8),
 *                                 YOU'RE ONE UGLY MOTHERFUCKER (i32),
 *                                 BIG MISTAKE (i64), TRUE LIES (bool),
 *                                 THE ICE AGE (f64, M3)
 *         | THERE IS NO BATHROOM  void (M3; four identifier words, not a
 *                                 keyword phrase: TypeExpr{name "void",
 *                                 alias TK_NONE}; E0307 outside a return
 *                                 type, exactly like `void`)
 * An alias phrase becomes TypeExpr{name = its keywords.def doc ("i64"),
 * alias = the phrase token}, so keywords.def stays the only place that maps
 * an alias to its type.
 *
 * Hooks for later milestones report E0199: pointer types `*T` (M4), array
 * and slice types `[N]T` / `[]T` (M4), the qualifiers `const` / `volatile`
 * (M4), function types `fn(A) R` (M5), the reserved names of later scalar
 * types (str c_*) and the alias phrases of later types (POINT BLANK, so
 * also `POINT BLANK THERE IS NO BATHROOM` = `*void`, EVERYTHING FREEZES,
 * PHASED PLASMA RIFLE IN THE ...). A misspelt alias phrase (`BIG MISTEAK`) gets
 * E0110 with a suggestion and is parsed as the phrase. Anything else is
 * E0114.
 */
#include <string.h>

#include "compiler.h"
#include "front/parse_internal.h"

static TypeExpr *later_type(Parser *p, Span span, const char *what, const char *milestone) {
    p_unsupported(p, span, what, milestone);
    return NULL;
}

/* Type names of later milestones (§4.2): E0199 with their milestone rather
 * than E0305 "unknown type" with an edit-distance suggestion (`f64` is not
 * a misspelt `i64`). */
static const struct {
    const char *name;
    const char *what;
    const char *milestone;
} later_names[] = {
    {"str", "string types (`str`)", "M4"},
    {"c_char", "C interop types (`c_int`, `c_char`, ...)", "M6"},
    {"c_schar", "C interop types (`c_int`, `c_char`, ...)", "M6"},
    {"c_uchar", "C interop types (`c_int`, `c_char`, ...)", "M6"},
    {"c_short", "C interop types (`c_int`, `c_char`, ...)", "M6"},
    {"c_ushort", "C interop types (`c_int`, `c_char`, ...)", "M6"},
    {"c_int", "C interop types (`c_int`, `c_char`, ...)", "M6"},
    {"c_uint", "C interop types (`c_int`, `c_char`, ...)", "M6"},
    {"c_long", "C interop types (`c_int`, `c_char`, ...)", "M6"},
    {"c_ulong", "C interop types (`c_int`, `c_char`, ...)", "M6"},
    {"c_longlong", "C interop types (`c_int`, `c_char`, ...)", "M6"},
    {"c_ulonglong", "C interop types (`c_int`, `c_char`, ...)", "M6"},
    {"c_size", "C interop types (`c_int`, `c_char`, ...)", "M6"},
    {"c_ssize", "C interop types (`c_int`, `c_char`, ...)", "M6"},
    {"c_ptrdiff", "C interop types (`c_int`, `c_char`, ...)", "M6"},
    {"c_float", "C interop types (`c_int`, `c_char`, ...)", "M6"},
    {"c_double", "C interop types (`c_int`, `c_char`, ...)", "M6"},
    {"c_va_list", "variadic argument lists (`c_va_list`)", "M6"},
};

/* Arnold alias phrases of later types (§4.2, §5.2), which are not keywords
 * yet: matched word by word on identifier tokens. */
static const struct {
    const char *words[6];
    const char *what;
    const char *milestone;
} later_phrases[] = {
    {{"POINT", "BLANK", NULL}, "pointer types (`POINT BLANK T` is `*T`)", "M4"},
    {{"EVERYTHING", "FREEZES", NULL}, "`const` qualified types (`EVERYTHING FREEZES`)", "M4"},
    {{"PHASED", "PLASMA", "RIFLE", "IN", "THE", NULL}, "array types (`PHASED PLASMA RIFLE IN THE N WATT RANGE T`)",
     "M4"},
};

/* The number of identifier tokens from the cursor that spell `words`, or 0. */
static unsigned match_words(Parser *p, const char *const *words) {
    unsigned i;
    for (i = 0; words[i]; i++) {
        const Token *t = p_peek_at(p, i);
        if (t->kind != TK_IDENT || !t->v.s || strcmp(t->v.s, words[i]) != 0) return 0;
    }
    return i;
}

static bool accept_type_phrase(TokenKind k) { return tk_is_keyword(k) && keyword_info(k)->cls == KC_TYPE; }

TypeExpr *parse_type(Parser *p) {
    const Token *t = p_peek(p);
    DiagEngine *de = &p->c->diag;
    TypeExpr *ty;
    Diagnostic *d;

    if (t->kind == TK_IDENT) {
        static const char *const bathroom[] = {"THERE", "IS", "NO", "BATHROOM", NULL};
        const char *name = t->v.s;
        size_t i;
        unsigned nb = match_words(p, bathroom);
        if (nb) {
            /* THERE IS NO BATHROOM: the Arnold spelling of `void` */
            Span sp = span_join(t->span, p_peek_at(p, nb - 1)->span);
            while (nb--) p_advance(p);
            ty = ARENA_NEW(&p->c->arena, TypeExpr);
            ty->kind = TYPEX_NAME;
            ty->span = sp;
            ty->name.name = compiler_intern(p->c, "void", 4);
            ty->name.span = sp;
            ty->alias = TK_NONE;
            return ty;
        }
        for (i = 0; i < sizeof later_phrases / sizeof later_phrases[0]; i++) {
            unsigned n = match_words(p, later_phrases[i].words);
            if (n) {
                Span sp = span_join(t->span, p_peek_at(p, n - 1)->span);
                return later_type(p, sp, later_phrases[i].what, later_phrases[i].milestone);
            }
        }
        for (i = 0; i < sizeof later_names / sizeof later_names[0]; i++)
            if (strcmp(name, later_names[i].name) == 0)
                return later_type(p, t->span, later_names[i].what, later_names[i].milestone);
        /* `BIG MISTEAK`: a misspelt alias phrase (§7 phrase typos) */
        if (p_peek_at(p, 1)->kind == TK_IDENT && p_phrase_typo_if(p, accept_type_phrase)) return parse_type(p);
        t = p_peek(p);
        name = t->v.s;
        if (strcmp(name, "fn") == 0) return later_type(p, t->span, "function types (`fn(A, B) R`)", "M5");
        if (strcmp(name, "const") == 0 || strcmp(name, "volatile") == 0)
            return later_type(p, t->span, arena_printf(&p->c->arena, "`%s` qualified types", name), "M4");
        {
            Token nt = p_advance(p);
            ty = ARENA_NEW(&p->c->arena, TypeExpr);
            ty->kind = TYPEX_NAME;
            ty->span = nt.span;
            ty->name.name = nt.v.s;
            ty->name.span = nt.span;
            ty->alias = TK_NONE;
            return ty;
        }
    }
    if (tk_is_keyword(t->kind) && keyword_info(t->kind)->cls == KC_TYPE) {
        const KeywordInfo *ki = keyword_info(t->kind);
        Token at = p_advance(p);
        ty = ARENA_NEW(&p->c->arena, TypeExpr);
        ty->kind = TYPEX_NAME;
        ty->span = at.span;
        ty->name.name = compiler_intern(p->c, ki->doc, strlen(ki->doc));
        ty->name.span = at.span;
        ty->alias = at.kind;
        return ty;
    }
    if (t->kind == TK_STAR) return later_type(p, t->span, "pointer types (`*T`)", "M4");
    if (t->kind == TK_LBRACKET) return later_type(p, t->span, "array and slice types (`[N]T`, `[]T`)", "M4");
    if (already_reported_tok(t)) return NULL;
    d = diag_report(de, DIAG_E0114, p_kind_at_eol(t->kind) ? p_after(p->last_span) : t->span,
                    "expected a type, found %s", p_describe(p, t));
    diag_primary_label(de, d, "expected a type here");
    diag_help(de, d,
              "the types of this milestone are i8 i16 i32 i64 isize u8 u16 u32 u64 usize, int, bool, f32, f64 "
              "and (as a return type) void (aliases: `MILK IS FOR BABIES`, `YOU'RE ONE UGLY MOTHERFUCKER`, "
              "`BIG MISTAKE`, `TRUE LIES`, `THE ICE AGE`, `THERE IS NO BATHROOM`)");
    return NULL;
}
