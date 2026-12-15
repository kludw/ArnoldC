/* parse_type.c - the type grammar (§4.2; parse_expr.h "M2 GRAMMAR", "M4
 * GRAMMAR", "M5 GRAMMAR" and "M6 GRAMMAR").
 *
 *   type     := qualrun? ctor
 *   qualrun  := ( `const` | `volatile` | EVERYTHING FREEZES )+   TYPEX_QUAL
 *   ctor     := ( '*' | POINT BLANK ) type                       TYPEX_PTR
 *             | '[' ']' type                                     TYPEX_SLICE
 *             | '[' expr ']' type                                TYPEX_ARRAY
 *             | PHASED PLASMA RIFLE IN THE expr WATT RANGE type  TYPEX_ARRAY
 *             | base
 *   base     := IDENT                 i8 i16 i32 i64 isize u8 u16 u32 u64
 *                                     usize, int (= i32), bool, f32, f64,
 *                                     void (sema rejects it outside return
 *                                     types, E0307), str (M4), the C
 *                                     interop names c_char ... c_ptrdiff,
 *                                     c_float, c_double, c_va_list (M6);
 *                                     any other name is resolved by sema
 *                                     (E0305)
 *             | name '.' IDENT        M6: a qualified type name `q.T`
 *                                     (TYPEX_NAME with qualifier q; the `.`
 *                                     and T on the same line)
 *             | KC_TYPE phrase        MILK IS FOR BABIES (i8),
 *                                     YOU'RE ONE UGLY MOTHERFUCKER (i32),
 *                                     BIG MISTAKE (i64), TRUE LIES (bool),
 *                                     THE ICE AGE (f64)
 *             | THERE IS NO BATHROOM  void (four identifier words, not a
 *                                     keyword phrase: TypeExpr{name "void",
 *                                     alias TK_NONE})
 *             | `fn` '(' [type (',' type)*] ')' type     M5: TYPEX_FN (the
 *                                     lowercase IDENT fn followed by `(`;
 *                                     the result is mandatory, E0129, and is
 *                                     the chain child; M6: a final `...`
 *                                     after at least one parameter,
 *                                     fn.variadic (E0616 otherwise); a
 *                                     parameter name E0101; fn_head)
 *
 * An alias phrase becomes TypeExpr{name = its keywords.def doc ("i64"),
 * alias = the phrase token}, so keywords.def stays the only place that maps
 * an alias to its type. A constructor written as its phrase records the
 * phrase in TypeExpr.alias (TK_POINT_BLANK, TK_PHASED_PLASMA_RIFLE_IN_THE,
 * TK_EVERYTHING_FREEZES for a qualifier run containing it).
 *
 * ITERATIVE: the loop below links each constructor to the slot of the
 * previous one and ends at the base, so `[2][2]...[2]i32` or `**...*i32`
 * 10^4 deep never recurses (ast.h: a type chain is a list; M5: so does `fn()
 * fn() ... i32`, the result being the chain child, while each `fn(`
 * parameter list nests through this function and counts towards
 * MAX_EXPR_DEPTH like a `(`). The size of an
 * array is a full expression (parse_expr.c's Pratt parser: its nesting
 * counts towards MAX_EXPR_DEPTH and its height is reported to the caller
 * through `size_depth`, so a type inside a cast keeps the expression bound
 * of the enclosing expression).
 *
 * `const` / `volatile` are contextual words (§4.1): compared exactly, in
 * lowercase, only at the start of a type (after `:`, after a constructor,
 * in a cast or a type argument). A variable named const works everywhere
 * else. A word repeated in one run (`const const T`, `const EVERYTHING
 * FREEZES T`) is E0101; where qualifiers are allowed at all is sema's
 * (E0340).
 *
 * Errors: a missing `]` / WATT RANGE is E0122 (label at the opening token);
 * a constructor or qualifier run not followed by a type, or no type at all,
 * is E0114. (The M5 E0199 hooks for the C interop type names and
 * variadic fn types are gone: both are M6 types.) A misspelt alias or constructor phrase (`BIG MISTEAK`, `POINT BLNK`) gets
 * E0110 with a suggestion and is parsed as the phrase.
 */
#include <string.h>

#include "compiler.h"
#include "front/parse_internal.h"
#include "util/vec.h"

/* M6: no type name is reserved for a later milestone any more (the C
 * interop types c_* and c_va_list are universe types since M6, resolved by
 * sema like the other builtin names). Kept for parse.h's contract. */
const char *parse_type_name_is_later(const char *name) {
    (void)name;
    return NULL;
}

/* The number of identifier tokens from the cursor that spell `words`, or 0. */
static unsigned match_words(Parser *p, const char *const *words) {
    unsigned i;
    for (i = 0; words[i]; i++) {
        const Token *t = p_peek_at(p, i);
        if (t->kind != TK_IDENT || !t->v.s || strcmp(t->v.s, words[i]) != 0) return 0;
    }
    return i;
}

static bool accept_type_phrase(TokenKind k) {
    return tk_is_keyword(k) && (keyword_info(k)->cls == KC_TYPE ||
                                (keyword_info(k)->cls == KC_TYPEOP && k != TK_WATT_RANGE));
}
static bool accept_watt_range(TokenKind k) { return k == TK_WATT_RANGE; }

/* The qualifier a token spells at the start of a type, or TQ_NONE. */
static unsigned qual_of(const Token *t) {
    if (t->kind == TK_EVERYTHING_FREEZES) return TQ_CONST;
    if (p_ident_is(t, "const")) return TQ_CONST;
    if (p_ident_is(t, "volatile")) return TQ_VOLATILE;
    return TQ_NONE;
}

static TypeExpr *new_type(Parser *p, TypeExprKind kind, Span op_span, TokenKind alias) {
    TypeExpr *ty = ARENA_NEW(&p->c->arena, TypeExpr);
    ty->kind = kind;
    ty->span = op_span;
    ty->op_span = op_span;
    ty->alias = alias;
    return ty;
}

static TypeExpr *name_type(Parser *p, Span span, StrId name, TokenKind alias) {
    TypeExpr *ty = ARENA_NEW(&p->c->arena, TypeExpr);
    ty->kind = TYPEX_NAME;
    ty->span = span;
    ty->name.name = name;
    ty->name.span = span;
    ty->alias = alias;
    ty->op_span = span_none();
    return ty;
}

/* The child slot of a constructor node. */
static TypeExpr **child_slot(TypeExpr *t) {
    switch (t->kind) {
    case TYPEX_PTR: return &t->ptr.pointee;
    case TYPEX_ARRAY: return &t->array.elem;
    case TYPEX_SLICE: return &t->slice.elem;
    case TYPEX_QUAL: return &t->qual.base;
    case TYPEX_FN: return &t->fn.result; /* M5: the result is the chain child */
    case TYPEX_NAME: break;
    }
    return NULL;
}

/* How a constructor node was written, for "expected a type after ..." */
static const char *ctor_text(Parser *p, const TypeExpr *t) {
    switch (t->kind) {
    case TYPEX_PTR: return t->alias == TK_POINT_BLANK ? "`POINT BLANK`" : "`*`";
    case TYPEX_SLICE: return "`[]`";
    case TYPEX_ARRAY: return t->alias != TK_NONE ? "`WATT RANGE`" : "`]`";
    case TYPEX_QUAL: return arena_printf(&p->c->arena, "`%s`", p_span_str_short(p, t->op_span));
    case TYPEX_FN: return "the function type's `)`"; /* M5 */
    case TYPEX_NAME: break;
    }
    return "the type constructor";
}

/* E0114 at the current token; `prev` is the constructor / qualifier run
 * the type should follow (NULL at the start of a type). */
static TypeExpr *expected_type(Parser *p, const TypeExpr *prev) {
    const Token *t = p_peek(p);
    DiagEngine *de = &p->c->diag;
    Diagnostic *d;
    if (already_reported_tok(t)) return NULL;
    if (prev)
        d = diag_report(de, DIAG_E0114, p_kind_at_eol(t->kind) ? p_after(p->last_span) : t->span,
                        "expected a type after %s, found %s", ctor_text(p, prev), p_describe(p, t));
    else
        d = diag_report(de, DIAG_E0114, p_kind_at_eol(t->kind) ? p_after(p->last_span) : t->span,
                        "expected a type, found %s", p_describe(p, t));
    diag_primary_label(de, d, "expected a type here");
    if (prev && prev->kind == TYPEX_QUAL)
        diag_note(de, d, span_none(), "a qualifier applies to the type written after it: `const i32`, `*const u8`");
    diag_help(de, d,
              "the types are i8 i16 i32 i64 isize u8 u16 u32 u64 usize, int, bool, f32, f64, str, "
              "the C types (c_int, c_char, c_long, c_size, ...), the names of records, unions, enums and typedefs "
              "(`q.T` for one of an imported module), function types `fn(A, B) R`, (as a return type) "
              "void, and from them `*T`, `[N]T`, `[]T`, qualified by `const` / `volatile` (aliases: `MILK IS FOR "
              "BABIES`, `YOU'RE ONE UGLY MOTHERFUCKER`, `BIG MISTAKE`, `TRUE LIES`, `THE ICE AGE`, `THERE IS NO "
              "BATHROOM`, `POINT BLANK T`, `EVERYTHING FREEZES T`, `PHASED PLASMA RIFLE IN THE N WATT RANGE T`)");
    return NULL;
}

/* A qualifier run at the cursor (qual_of(peek) != 0): one TYPEX_QUAL. */
static TypeExpr *qual_run(Parser *p) {
    DiagEngine *de = &p->c->diag;
    unsigned quals = 0;
    Span first = p_peek(p)->span, last = first;
    Span seen_const = span_none(), seen_volatile = span_none();
    TokenKind alias = TK_NONE;
    for (;;) {
        const Token *t = p_peek(p);
        unsigned q = qual_of(t);
        Token qt;
        if (!q) break;
        qt = p_advance(p);
        last = qt.span;
        if (qt.kind == TK_EVERYTHING_FREEZES) alias = TK_EVERYTHING_FREEZES;
        if (quals & q) {
            Diagnostic *d = diag_report(de, DIAG_E0101, qt.span, "`%s` repeated in one type",
                                        q == TQ_CONST ? "const" : "volatile");
            diag_primary_label(de, d, "repeated qualifier");
            diag_label(de, d, q == TQ_CONST ? seen_const : seen_volatile, "already qualified here");
            if (qt.kind == TK_EVERYTHING_FREEZES || p_ident_is(&qt, "const"))
                diag_note(de, d, span_none(), "`EVERYTHING FREEZES` is the Arnold spelling of `const`");
            diag_fixit(de, d, qt.span, "");
            continue;
        }
        quals |= q;
        if (q == TQ_CONST) seen_const = qt.span;
        else seen_volatile = qt.span;
    }
    {
        TypeExpr *ty = new_type(p, TYPEX_QUAL, span_join(first, last), alias);
        ty->qual.quals = (uint8_t)quals;
        return ty;
    }
}

/* E0122 for a missing `]` / WATT RANGE closing the size opened at `open`. */
static void missing_close(Parser *p, Token open, const char *want, const Expr *size) {
    DiagEngine *de = &p->c->diag;
    const Token *t = p_peek_bracket_recover(p);
    LineCol lc;
    Diagnostic *d;
    if (already_reported_tok(t)) return;
    lc = p_line_col(p, open.span);
    d = diag_report(de, DIAG_E0122, p_kind_at_eol(t->kind) ? p_after(p->last_span) : t->span,
                    "expected %s to close the array size opened at %u:%u, found %s", want, (unsigned)lc.line,
                    (unsigned)lc.col, p_describe(p, t));
    diag_primary_label(de, d, "expected %s", want);
    diag_label(de, d, open.span, "opened here");
    if (open.kind == TK_PHASED_PLASMA_RIFLE_IN_THE)
        diag_help(de, d, "an array type is written `PHASED PLASMA RIFLE IN THE N WATT RANGE T`, on one line");
    if (size) diag_fixit(de, d, p_after(p_outer_span(size)), open.kind == TK_LBRACKET ? "]" : " WATT RANGE");
}

/* M6: is the cursor at `q.T` - a name, `.`, then an identifier, the `.`
 * and the T on the same line (inside brackets, where the lexer suppresses
 * NEWLINE, a line break before them is TF_NL_BEFORE)? A type is never
 * followed by `.` otherwise, so this is unambiguous. */
static bool qualified_name_at(Parser *p) {
    const Token *dot = p_peek_at(p, 1), *n = p_peek_at(p, 2);
    return dot->kind == TK_DOT && !(dot->flags & TF_NL_BEFORE) && n->kind == TK_IDENT && !(n->flags & TF_NL_BEFORE);
}

/* M6: `q.T` at the cursor (qualified_name_at): a TYPEX_NAME with the
 * qualifier q and the name T, spanning both. */
static TypeExpr *qualified_type(Parser *p) {
    Token q = p_advance(p), n;
    TypeExpr *ty;
    p_advance(p); /* `.` */
    n = p_advance(p);
    ty = name_type(p, span_join(q.span, n.span), n.v.s, TK_NONE);
    ty->name.span = n.span;
    ty->qualifier = p_name_expr(p, &q)->name;
    return ty;
}

/* The base of a type at the cursor, or NULL after reporting. `prev`: the
 * constructor before it (messages). Sets *retry when a phrase typo was
 * rewritten into a constructor phrase (the caller loops again). */
static TypeExpr *parse_base(Parser *p, const TypeExpr *prev, bool *retry) {
    const Token *t = p_peek(p);
    *retry = false;
    if ((t->kind == TK_IDENT || keyword_is_soft(t->kind)) && qualified_name_at(p)) return qualified_type(p);
    if (t->kind == TK_IDENT) {
        static const char *const bathroom[] = {"THERE", "IS", "NO", "BATHROOM", NULL};
        unsigned nb = match_words(p, bathroom);
        if (nb) {
            /* THERE IS NO BATHROOM: the Arnold spelling of `void` */
            Span sp = span_join(t->span, p_peek_at(p, nb - 1)->span);
            while (nb--) p_advance(p);
            return name_type(p, sp, compiler_intern(p->c, "void", 4), TK_NONE);
        }
        /* `BIG MISTEAK`, `POINT BLNK`: a misspelt alias phrase (§7 phrase typos) */
        if (p_peek_at(p, 1)->kind == TK_IDENT && p_phrase_typo_if(p, accept_type_phrase)) {
            t = p_peek(p);
            if (t->kind != TK_IDENT && !(tk_is_keyword(t->kind) && keyword_info(t->kind)->cls == KC_TYPE)) {
                *retry = true;
                return NULL;
            }
            if (t->kind != TK_IDENT) return parse_base(p, prev, retry); /* a KC_TYPE phrase: depth 1 */
        }
        {
            Token nt = p_advance(p);
            return name_type(p, nt.span, nt.v.s, TK_NONE);
        }
    }
    if (tk_is_keyword(t->kind) && keyword_info(t->kind)->cls == KC_TYPE) {
        const KeywordInfo *ki = keyword_info(t->kind);
        Token at = p_advance(p);
        return name_type(p, at.span, compiler_intern(p->c, ki->doc, strlen(ki->doc)), at.kind);
    }
    return expected_type(p, prev);
}

/* Can `t` start a type (the mandatory result of a fn type)? A qualifier
 * word, a constructor, a name or an alias phrase. */
static bool can_start_type(const Token *t) {
    switch (t->kind) {
    case TK_IDENT:
    case TK_STAR:
    case TK_POINT_BLANK:
    case TK_LBRACKET:
    case TK_PHASED_PLASMA_RIFLE_IN_THE:
    case TK_EVERYTHING_FREEZES:
        return true;
    default:
        return tk_is_keyword(t->kind) && keyword_info(t->kind)->cls == KC_TYPE;
    }
}

/* M5: `fn` '(' [type (',' type)*] ')' at the cursor (`fn` directly followed
 * by `(`): a TYPEX_FN node whose result (the chain child) the caller's loop
 * parses next. Each `fn(` counts towards MAX_EXPR_DEPTH like a `(` (the
 * parameter types recurse through p_parse_type_in_expr; result chains are
 * loops), and *size_depth receives the deepest array size inside the
 * parameters plus one per fn nesting level (0 without array sizes). Errors:
 * `...` E0199 (variadics, M6); a parameter name E0101 (reported, then the
 * name and its `:` are skipped and the type is parsed); a missing `,` / `)`
 * E0113; no result type E0129 (fix-it ` void`); NULL after reporting. */
static TypeExpr *fn_head(Parser *p, unsigned *size_depth) {
    DiagEngine *de = &p->c->diag;
    Token fnt = p_advance(p), lp = p_advance(p), rp;
    p_fmt_role(p, &lp, FR_CALL_PAREN);
    TypeExpr *node = new_type(p, TYPEX_FN, fnt.span, TK_NONE);
    const Token *t;
    Diagnostic *d;
    *size_depth = 0;
    if (p->expr_nesting >= MAX_EXPR_DEPTH) {
        p_type_too_deep(p, fnt.span);
        return NULL;
    }
    p->expr_nesting++;
    p->hdr_brackets++;
    if (p_kind(p) != TK_RPAREN) {
        for (;;) {
            TypeExpr *pt;
            unsigned dp = 0;
            t = p_peek(p);
            if (t->kind == TK_ELLIPSIS) {
                /* M6: `...` after at least one parameter type, last */
                Token el = p_advance(p);
                if (vec_len(node->fn.params) == 0) {
                    d = diag_report(de, DIAG_E0616, el.span, "`...` needs a parameter type before it");
                    diag_primary_label(de, d, "no parameter before `...`");
                    diag_note(de, d, span_none(), "a C variadic function has at least one named parameter");
                    diag_help(de, d, "write the fixed parameters first: `fn(*const c_char, ...) c_int`");
                } else if (p_kind(p) == TK_COMMA) {
                    d = diag_report(de, DIAG_E0616, el.span, "`...` must be the last parameter of a function type");
                    diag_primary_label(de, d, "more parameters follow");
                    diag_help(de, d, "move `...` to the end of the parameter list");
                } else {
                    node->fn.variadic = true;
                    node->fn.ellipsis_span = el.span;
                }
                if (p_kind(p) == TK_COMMA) {
                    p_advance(p);
                    continue;
                }
                if (p_kind(p) == TK_RPAREN) break;
                t = p_peek_bracket_recover(p);
                if (!already_reported_tok(t)) {
                    d = diag_report(de, DIAG_E0113, p_kind_at_eol(t->kind) ? p_after(el.span) : t->span,
                                    "expected `)` after `...` in the function type, found %s", p_describe(p, t));
                    diag_primary_label(de, d, "expected `)`");
                    diag_label(de, d, lp.span, "`(` opened here");
                }
                goto fail;
            }
            if ((t->kind == TK_IDENT || keyword_is_soft(t->kind)) && p_peek_at(p, 1)->kind == TK_COLON) {
                /* `fn(x: i32) void`: reported once, then read as `fn(i32)` */
                Token nt = p_advance(p), colon = p_advance(p);
                d = diag_report(de, DIAG_E0101, span_join(nt.span, colon.span),
                                "function types have no parameter names");
                diag_primary_label(de, d, "a parameter name");
                diag_help(de, d, "write only the parameter types: `fn(i32, i32) i32`");
                diag_fixit(de, d, span_make(nt.span.file, nt.span.lo, p_peek(p)->span.lo), "");
            }
            pt = p_parse_type_in_expr(p, &dp);
            if (!pt) goto fail;
            if (dp && dp + 1 > *size_depth) *size_depth = dp + 1;
            vec_push(&p->c->arena, node->fn.params, pt);
            t = p_peek(p);
            if (t->kind == TK_COMMA) {
                p_advance(p);
                continue;
            }
            if (t->kind == TK_RPAREN) break;
            t = p_peek_bracket_recover(p);
            if (!already_reported_tok(t)) {
                LineCol lc = p_line_col(p, lp.span);
                d = diag_report(de, DIAG_E0113, p_kind_at_eol(t->kind) ? p_after(p->last_span) : t->span,
                                "expected `,` or `)` in the parameter list of the function type (opened at %u:%u), "
                                "found %s",
                                (unsigned)lc.line, (unsigned)lc.col, p_describe(p, t));
                diag_primary_label(de, d, "expected `,` or `)`");
                diag_label(de, d, lp.span, "`(` opened here");
                if (p_kind_at_eol(t->kind) || (t->flags & TF_NL_BEFORE))
                    diag_fixit(de, d, p_after(pt->span), ")");
            }
            goto fail;
        }
    }
    rp = p_advance(p);
    p->expr_nesting--;
    p->hdr_brackets--;
    node->fn.params_span = span_join(lp.span, rp.span);
    node->op_span = span_join(fnt.span, rp.span);
    node->span = node->op_span;
    t = p_peek(p);
    if (!can_start_type(t)) {
        if (already_reported_tok(t)) return NULL;
        d = diag_report(de, DIAG_E0129, p_after(rp.span), "the function type `%s` has no result type",
                        p_span_str_short(p, node->op_span));
        diag_primary_label(de, d, "expected the result type here");
        if (!p_kind_at_eol(t->kind)) diag_label(de, d, t->span, "found %s", p_describe(p, t));
        diag_help(de, d, "a function type always spells its result: `fn(i32) i64`, or `fn(i32) void` when it "
                         "returns nothing");
        diag_fixit(de, d, p_after(rp.span), " void");
        return NULL;
    }
    return node;
fail:
    p->expr_nesting--;
    p->hdr_brackets--;
    return NULL;
}

TypeExpr *p_parse_type_in_expr(Parser *p, unsigned *size_depth) {
    TypeExpr *head = NULL, *prev = NULL, *base = NULL;
    TypeExpr **slot = &head;
    *size_depth = 0;
    for (;;) {
        const Token *t = p_peek(p);
        TypeExpr *node = NULL;
        if (qual_of(t) && !(prev && prev->kind == TYPEX_QUAL)) {
            node = qual_run(p);
        } else if (t->kind == TK_STAR || t->kind == TK_POINT_BLANK) {
            Token st = p_advance(p);
            p_fmt_role(p, &st, FR_TYPE_STAR);
            node = new_type(p, TYPEX_PTR, st.span, st.kind == TK_POINT_BLANK ? TK_POINT_BLANK : TK_NONE);
        } else if (t->kind == TK_LBRACKET && p_peek_at(p, 1)->kind == TK_RBRACKET) {
            Token lb = p_advance(p), rb = p_advance(p);
            p_fmt_role(p, &lb, FR_TYPE_BRACKET);
            p_fmt_role(p, &rb, FR_TYPE_BRACKET);
            node = new_type(p, TYPEX_SLICE, span_join(lb.span, rb.span), TK_NONE);
        } else if (t->kind == TK_LBRACKET || t->kind == TK_PHASED_PLASMA_RIFLE_IN_THE) {
            Token open = p_advance(p), close;
            bool bracket = open.kind == TK_LBRACKET;
            p_fmt_role(p, &open, FR_TYPE_BRACKET);
            unsigned d = 0;
            Expr *size;
            if (bracket) p->hdr_brackets++;
            size = p_parse_subexpr(p, bracket ? "as the array length inside `[`"
                                              : "as the array length after `PHASED PLASMA RIFLE IN THE`",
                                   &d);
            if (bracket) p->hdr_brackets--;
            if (size->kind == EXPR_ERROR) return NULL;
            if (d > *size_depth) *size_depth = d;
            t = p_peek(p);
            if (!bracket && t->kind != TK_WATT_RANGE && t->kind == TK_IDENT &&
                p_peek_at(p, 1)->kind == TK_IDENT) {
                /* `WATT RANG`: a misspelt closer (§7 phrase typos) */
                p_phrase_typo_if(p, accept_watt_range);
                t = p_peek(p);
            }
            if (t->kind != (bracket ? TK_RBRACKET : TK_WATT_RANGE)) {
                missing_close(p, open, bracket ? "`]`" : "`WATT RANGE`", size);
                return NULL;
            }
            close = p_advance(p);
            p_fmt_role(p, &close, FR_TYPE_BRACKET);
            node = new_type(p, TYPEX_ARRAY, span_join(open.span, close.span),
                            bracket ? TK_NONE : TK_PHASED_PLASMA_RIFLE_IN_THE);
            node->array.size = size;
            node->array.close_span = close.span;
        } else if (p_ident_is(t, "fn") && p_peek_at(p, 1)->kind == TK_LPAREN) {
            /* M5: `fn(A, B) R`; the result is the chain child, parsed by
             * the next round of this loop */
            unsigned d = 0;
            node = fn_head(p, &d);
            if (!node) return NULL;
            if (d > *size_depth) *size_depth = d;
        } else {
            bool retry = false;
            base = parse_base(p, prev, &retry);
            if (retry) continue;
            if (!base) return NULL;
            *slot = base;
            break;
        }
        *slot = node;
        slot = child_slot(node);
        prev = node;
    }
    /* every constructor spans from its own token(s) to the end of the base */
    {
        TypeExpr *t = head;
        while (t && t != base) {
            t->span = span_join(t->op_span, base->span);
            t = *child_slot(t);
        }
    }
    return head;
}

TypeExpr *parse_type(Parser *p) {
    unsigned depth;
    p->expr_too_deep = false;
    return p_parse_type_in_expr(p, &depth);
}
