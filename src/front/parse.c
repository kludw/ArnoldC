/* parse.c - recursive-descent parser: top level, blocks, statements.
 *
 * The M1 grammar and the lexical rules the parser applies are in parse.h,
 * the M2 statement and expression grammar in parse_expr.h; the 1.x-only
 * shapes (atoms, chains, calls, atom lists) live in parse_legacy.c, the
 * Pratt expression parser in parse_expr.c and types in parse_type.c. This
 * file holds:
 *   - the token helpers and recovery shared through parse_internal.h;
 *   - the top level (IT'S SHOWTIME, LISTEN TO ME VERY CAREFULLY with its
 *     multi-line legacy header);
 *   - the BlockStack {opener, span, expected closer} that yields the
 *     unclosed-block (E0103) and mismatched-closer (E0104) messages of §7;
 *   - statement dispatch and the statements: HEY CHRISTMAS TREE (typed,
 *     same-line, two-line), TALK TO THE HAND / WHISPER TO THE HAND /
 *     DILLON! YOU SON OF A BITCH, if / else-if / else, while, I'LL BE BACK,
 *     GET TO THE CHOPPER (dispatching on the token after the target:
 *     chain mode, one-line, compound, E0115), IT'S TURBO TIME / HE'LL LIVE,
 *     and `SHUT UP` comments;
 *   - single-name slots (parse_name) and phrase-typo recovery (E0110);
 *   - M3: typed and compact function headers and main's GIVE THESE PEOPLE
 *     AIR line, top-level globals and constants (parse_global, DECL_VAR in
 *     AstModule.globals), local ICE TO SEE YOU, STICK AROUND ... ONE MORE
 *     REP, TWO WEEKS (with the contextual-word header), COME ON DO IT ...
 *     DO IT AGAIN, GET OUT / DON'T DISTURB ..., LET'S PARTY loop labels, the
 *     switch and I WON'T BE BACK (grammar and decisions: parse_expr.h);
 *   - M5: record (struct / union) bodies with member lines and anonymous
 *     members, the opaque I'M A FRIEND OF SARAH CONNOR line, enum bodies
 *     with member words, typedefs (all into AstModule.types), and the
 *     @packed / @align attribute lines before records, members, globals
 *     and locals (parse_expr.h "M5 GRAMMAR" and "M5 PARSER NOTES").
 *
 * Dialects: under --std=t1 (Dialect.new_syntax false) every ArnoldC 2
 * form is E0109, reported once per construct, and legacy operand slots
 * take atoms only, so a 1.x program parses to exactly its M1 AST in both
 * dialects (a lone literal in a 1.x slot is marked int_lit.legacy).
 *
 * Recovery (§7): one error per broken construct. After an error the parser
 * skips the rest of the line and the continuation lines that cannot start
 * a construct; a closer that belongs to an enclosing block reports E0103
 * for the inner block and lets the outer one close; a phrase typo is
 * reported once and then parsed as the phrase it was close to.
 */
#include "front/parse.h"

#include <string.h>

#include "compiler.h"
#include "diag/suggest.h"
#include "front/parse_internal.h"
#include "util/vec.h"

/* ---- token helpers ------------------------------------------------------------ */

const Token *p_peek(Parser *p) { return lexer_peek(&p->lx, 0); }
const Token *p_peek_at(Parser *p, unsigned k) { return lexer_peek(&p->lx, k); }
TokenKind p_kind(Parser *p) { return lexer_peek(&p->lx, 0)->kind; }
Token p_advance(Parser *p) {
    Token t = lexer_next(&p->lx);
    if (t.kind != TK_NEWLINE && t.kind != TK_EOF) p->last_span = t.span;
    /* an error token (an unterminated string) that ran across line breaks
     * to the end of the file swallowed whatever closers followed it */
    if (already_reported_tok(&t) && t.span.file == p->src->id && t.span.hi >= p->src->len && t.span.hi > t.span.lo &&
        memchr(p->src->text + t.span.lo, '\n', t.span.hi - t.span.lo) != NULL)
        p->eof_swallowed = true;
    return t;
}
bool p_at_eol(Parser *p) { return p_kind_at_eol(p_kind(p)); }

void p_skip_line(Parser *p) {
    while (!p_at_eol(p)) p_advance(p);
    if (p_kind(p) == TK_NEWLINE) p_advance(p);
}

const Token *p_peek_bracket_recover(Parser *p) {
    const Token *t = p_peek(p);
    if (keyword_is_soft(t->kind) && (t->flags & TF_NL_BEFORE)) {
        lexer_break_line_before_peek(&p->lx);
        t = p_peek(p);
    }
    return t;
}

void p_skip_newlines(Parser *p) {
    for (;;) {
        const Token *t = p_peek(p);
        if (t->kind == TK_NEWLINE) {
            p_advance(p);
            continue;
        }
        if (t->kind == TK_SHUT_UP && (t->flags & TF_LINE_START)) {
            /* a whole-line comment (the lexer consumed its text) */
            Token c = p_advance(p);
            if (!p->dialect.new_syntax) p_t1_reject(p, c.span, "the `SHUT UP` comment (use `//`)");
            p_skip_line(p);
            continue;
        }
        return;
    }
}

Span p_after(Span s) { return span_make(s.file, s.hi, s.hi); }

LineCol p_line_col(Parser *p, Span s) {
    if (s.file != p->src->id) {
        LineCol none;
        none.line = 0;
        none.col = 0;
        return none;
    }
    return source_line_col(p->src, s.lo);
}

/* "End of file" as a location: just past the last character of the last
 * non-blank line, so the snippet shows real text rather than an empty line
 * after the final newline. */
static Span eof_span(Parser *p) {
    size_t end = p->src->len;
    while (end > 0 && (p->src->text[end - 1] == '\n' || p->src->text[end - 1] == ' ' ||
                       p->src->text[end - 1] == '\t' || p->src->text[end - 1] == '\r'))
        end--;
    return span_make(p->src->id, (uint32_t)end, (uint32_t)end);
}

const char *p_phrase(TokenKind k) {
    const KeywordInfo *ki = keyword_info(k);
    return ki ? ki->phrase : token_kind_name(k);
}

static KeywordClass kw_class(TokenKind k) {
    const KeywordInfo *ki = keyword_info(k);
    return ki ? ki->cls : KC_CLAUSE;
}

bool p_is_phrase(TokenKind k) { return tk_is_keyword(k) && !keyword_is_soft(k) && kw_class(k) != KC_ATLIT; }

bool p_is_operator(TokenKind k) { return op_infix(k) != NULL || op_prefix(k) != NULL; }

const char *p_describe(Parser *p, const Token *t) {
    Arena *a = &p->c->arena;
    switch (t->kind) {
    case TK_IDENT:
        return arena_printf(a, "identifier `%s`", t->v.s);
    case TK_INT:
        return arena_printf(a, "integer `%llu`", (unsigned long long)t->v.i);
    case TK_FLOAT:
        return arena_printf(a, "floating-point literal `%s`", p_span_str(p, t->span));
    case TK_STRING:
        return "a string literal";
    case TK_NEWLINE:
        return "end of line";
    case TK_EOF:
        return "end of file";
    default:
        if (tk_is_keyword(t->kind)) return arena_printf(a, "`%s`", p_phrase(t->kind));
        return token_kind_describe(t->kind);
    }
}

static bool already_reported(TokenKind k) { return k == TK_ERROR; }

Stmt *p_error_stmt(Parser *p, Span span) { return ast_new_stmt(&p->c->arena, STMT_ERROR, span); }
Expr *p_error_expr(Parser *p, Span span) { return ast_new_expr(&p->c->arena, EXPR_ERROR, span); }

#define MILESTONE_NOTE                                                                                      \
    "this milestone (M5) accepts ArnoldC 1.x plus expressions over typed integers, booleans and floats, typed " \
    "functions, globals and constants, the loop, jump, switch and exit statements, pointers, arrays, slices, " \
    "strings and the heap, and records, unions, enums, typedefs and function types; modules, C interop and "  \
    "the remaining statements arrive from M6"

void p_unsupported(Parser *p, Span span, const char *what, const char *milestone) {
    Diagnostic *d = diag_report(&p->c->diag, DIAG_E0199, span, "%s are not supported yet in this milestone", what);
    diag_primary_label(&p->c->diag, d, "not supported yet (planned for %s)", milestone);
    diag_note(&p->c->diag, d, span_none(), MILESTONE_NOTE);
}

void p_t1_reject(Parser *p, Span span, const char *what) {
    DiagEngine *e = &p->c->diag;
    Diagnostic *d = diag_report(e, DIAG_E0109, span, "%s is not part of ArnoldC 1.x (--std=t1)", what);
    diag_primary_label(e, d, "ArnoldC 2 syntax");
    diag_help(e, d, "compile without --std=t1 to use ArnoldC 2");
}

/* Tokens that continue a line as an expression (E0109 after a 1.x operand
 * under --std=t1). */
static bool continues_expression(TokenKind k) {
    return p_is_operator(k) || k == TK_LPAREN || k == TK_LBRACKET || k == TK_DOT || k == TK_IF_IT_BLEEDS ||
           k == TK_WE_CAN_KILL_IT || k == TK_IM_A_COP_YOU_IDIOT || k == TK_LBRACE /* M5: `T{` */;
}

bool p_expect_eol(Parser *p, const char *after) {
    const Token *t = p_peek(p);
    if (t->kind == TK_SHUT_UP) {
        /* a comment after a complete statement (the lexer consumed its text,
         * so the line ends right after it) */
        Token c = p_advance(p);
        if (!p->dialect.new_syntax) {
            p_t1_reject(p, c.span, "the `SHUT UP` comment (use `//`)");
            p_skip_line(p);
            return true;
        }
        t = p_peek(p);
    }
    if (p_kind_at_eol(t->kind)) {
        if (t->kind == TK_NEWLINE) p_advance(p);
        return true;
    }
    if (already_reported(t->kind)) {
        /* reported by the lexer */
    } else if (!p->dialect.new_syntax && continues_expression(t->kind)) {
        p_t1_reject(p, t->span, arena_printf(&p->c->arena, "an expression (%s after %s)", p_describe(p, t), after));
    } else {
        Diagnostic *d = diag_report(&p->c->diag, DIAG_E0102, t->span, "expected end of line after %s, found %s",
                                    after, p_describe(p, t));
        diag_primary_label(&p->c->diag, d, "unexpected here");
        diag_help(&p->c->diag, d, "ArnoldC allows one statement per line");
    }
    p_skip_line(p);
    return false;
}

/* ---- block structure ------------------------------------------------------------ */

static TokenKind closer_for(TokenKind opener) {
    switch (opener) {
    case TK_ITS_SHOWTIME: return TK_YOU_HAVE_BEEN_TERMINATED;
    case TK_LISTEN_TO_ME_VERY_CAREFULLY: return TK_HASTA_LA_VISTA_BABY;
    case TK_BECAUSE_IM_GOING_TO_SAY_PLEASE: return TK_YOU_HAVE_NO_RESPECT_FOR_LOGIC;
    case TK_STICK_AROUND: return TK_CHILL;
    case TK_GET_TO_THE_CHOPPER: return TK_ENOUGH_TALK;
    /* M3 */
    case TK_TWO_WEEKS: return TK_CHILL;
    case TK_COME_ON_DO_IT: return TK_DO_IT_AGAIN;
    case TK_WHO_IS_YOUR_DADDY_AND_WHAT_DOES_HE_DO: return TK_STOP_WHINING;
    /* M5 (record and enum bodies; never inside a function) */
    case TK_IM_A_CYBERNETIC_ORGANISM: return TK_LIVING_TISSUE_OVER_A_METAL_ENDOSKELETON;
    case TK_IM_CYBERNETIC_ORGANISM: return TK_LIVING_TISSUE_OVER_A_METAL_ENDOSKELETON;
    case TK_WERE_TWINS: return TK_SEPARATED_AT_BIRTH;
    case TK_CRUSH_YOUR_ENEMIES: return TK_HEAR_THE_LAMENTATION_OF_THEIR_WOMEN;
    default: return TK_NONE;
    }
}

/* Every opener of a block inside a function body (if, the loops, switch). */
static const TokenKind body_openers[] = {TK_BECAUSE_IM_GOING_TO_SAY_PLEASE, TK_STICK_AROUND, TK_TWO_WEEKS,
                                         TK_COME_ON_DO_IT, TK_WHO_IS_YOUR_DADDY_AND_WHAT_DOES_HE_DO};
#define N_BODY_OPENERS (sizeof body_openers / sizeof body_openers[0])

static bool is_body_opener(TokenKind k) {
    size_t i;
    for (i = 0; i < N_BODY_OPENERS; i++)
        if (body_openers[i] == k) return true;
    return false;
}

static bool is_toplevel_opener(TokenKind k) { return k == TK_ITS_SHOWTIME || k == TK_LISTEN_TO_ME_VERY_CAREFULLY; }
static bool is_function_closer(TokenKind k) { return k == TK_YOU_HAVE_BEEN_TERMINATED || k == TK_HASTA_LA_VISTA_BABY; }

static bool is_block_closer(TokenKind k) {
    return is_function_closer(k) || k == TK_YOU_HAVE_NO_RESPECT_FOR_LOGIC || k == TK_CHILL || k == TK_DO_IT_AGAIN ||
           k == TK_STOP_WHINING;
}

/* M3: the arm phrases of a switch (KC_MID of WHO IS YOUR DADDY ...). */
static bool is_arm_token(TokenKind k) { return k == TK_MY_DADDY_IS || k == TK_YOU_LACK_DISCIPLINE; }

bool p_starts_construct(TokenKind k) {
    KeywordClass cls;
    if (k == TK_EOF) return true;
    if (!tk_is_keyword(k)) return false;
    if (k == TK_ENOUGH_TALK ||
        k == TK_I_WANT_TO_ASK_YOU_A_BUNCH_OF_QUESTIONS_AND_I_WANT_TO_HAVE_THEM_ANSWERED_IMMEDIATELY)
        return false; /* continuation lines of a chain / a call */
    cls = kw_class(k);
    return cls == KC_OPEN || cls == KC_MID || cls == KC_CLOSE || cls == KC_STMT || cls == KC_BANNER;
}

void p_recover(Parser *p) {
    p_skip_line(p);
    p_skip_orphans(p);
}

/* A line the statement parser should see after an error rather than have
 * skipped as a continuation of the broken construct: continuation lines
 * (chain steps, ENOUGH TALK, YOU SET US UP, a read-int) begin with a
 * phrase, never with a word, a number or a lexer-rejected word. A word
 * there may be a misspelt phrase (`STICK AROUN a`, `IT'S SHOWTME`), which
 * the statement path reports with a suggestion and recovers (§7: a typo
 * must not hide the block it opens), or a stray line that gets its own
 * E0101. */
static bool starts_own_line(TokenKind k) { return k == TK_IDENT || k == TK_INT || k == TK_ERROR; }

bool p_is_attr_token(const Token *t) {
    return t->kind == TK_INTRINSIC && t->v.s && (strcmp(t->v.s, "packed") == 0 || strcmp(t->v.s, "align") == 0);
}

void p_skip_orphans(Parser *p) {
    for (;;) {
        TokenKind k;
        p_skip_newlines(p);
        k = p_kind(p);
        /* M5: an attribute line (`@align(16)`) starts its own declaration */
        if (p_starts_construct(k) || starts_own_line(k) || p_is_attr_token(p_peek(p))) return;
        p_skip_line(p);
    }
}

void p_skip_chain_rest(Parser *p) {
    for (;;) {
        TokenKind k;
        p_skip_newlines(p);
        k = p_kind(p);
        if (k == TK_ENOUGH_TALK) {
            p_skip_line(p);
            return;
        }
        if (p_starts_construct(k)) return;
        p_skip_line(p);
    }
}

void p_report_unclosed(Parser *p, TokenKind opener, Span open_span, TokenKind closer, const Token *at) {
    LineCol open_lc = p_line_col(p, open_span);
    DiagEngine *e = &p->c->diag;
    Diagnostic *d;
    if (!at || at->kind == TK_EOF) {
        /* One error per broken construct (§7): when an unterminated string
         * already swallowed the rest of the file, the closers are inside
         * it, so "never closed" would only repeat that error. */
        if (p->eof_swallowed) return;
        d = diag_report(e, DIAG_E0103, open_span,
                        "`%s` opened at %u:%u was never closed: expected `%s` before end of file", p_phrase(opener),
                        (unsigned)open_lc.line, (unsigned)open_lc.col, p_phrase(closer));
        diag_primary_label(e, d, "opened here");
        diag_label(e, d, eof_span(p), "expected `%s` before end of file", p_phrase(closer));
    } else {
        LineCol at_lc = p_line_col(p, at->span);
        d = diag_report(e, DIAG_E0103, open_span, "`%s` opened at %u:%u was never closed: expected `%s` before %s at %u:%u",
                        p_phrase(opener), (unsigned)open_lc.line, (unsigned)open_lc.col, p_phrase(closer),
                        p_describe(p, at), (unsigned)at_lc.line, (unsigned)at_lc.col);
        diag_primary_label(e, d, "opened here");
        diag_label(e, d, at->span, "expected `%s` before this", p_phrase(closer));
    }
    diag_help(e, d, "add `%s` to close the block", p_phrase(closer));
}

/* BULLSHIT, or the one-line else-if phrase: both end an if's then-part. */
static bool is_else_token(TokenKind k) { return k == TK_BULLSHIT || k == TK_BULLSHIT_BECAUSE_IM_GOING_TO_SAY_PLEASE; }

/* A token that ends a part of a block without closing it: else / else-if,
 * and (M3) the arms of a switch. */
static bool is_mid_token(TokenKind k) { return is_else_token(k) || is_arm_token(k); }

/* Does frame f take `k` as its middle phrase right now? */
static bool frame_takes_mid(const BlockFrame *f, TokenKind k) {
    return (f->mid == TK_BULLSHIT && is_else_token(k)) || (f->mid == TK_MY_DADDY_IS && is_arm_token(k));
}

/* Does a frame below the innermost one accept `k` (as its closer, as its
 * BULLSHIT / else-if / switch arm, or - for function frames - as any
 * function closer)? */
static bool enclosing_accepts(Parser *p, TokenKind k) {
    size_t n = vec_len(p->blocks), i;
    for (i = 0; i + 1 < n; i++) {
        const BlockFrame *f = &p->blocks[i];
        if (f->closer == k) return true;
        if (frame_takes_mid(f, k)) return true;
        if (is_function_closer(k) && is_function_closer(f->closer)) return true;
    }
    return false;
}

/* Does line [s, e) start (after blanks) with phrase, as whole words? Words
 * of the phrase may be separated by any run of blanks in the source. */
static bool line_starts_with_phrase(const char *s, const char *e, const char *phrase) {
    while (s < e && (*s == ' ' || *s == '\t')) s++;
    while (*phrase) {
        if (*phrase == ' ') {
            if (s >= e || (*s != ' ' && *s != '\t')) return false;
            while (s < e && (*s == ' ' || *s == '\t')) s++;
            phrase++;
            continue;
        }
        if (s >= e || *s != *phrase) return false;
        s++;
        phrase++;
    }
    return s == e || *s == ' ' || *s == '\t' || *s == '\r';
}

/* Mismatched-closer recovery: scanning the source lines after `t`, is the
 * innermost block f still closed by its own closer (nesting of f's opener
 * counted) before a closer of an enclosing block, a top-level opener or
 * the end of the file? A line-level scan of the source text, so it needs
 * no token lookahead and reports nothing.
 *
 * The answer is memoised in f: the lines between two stray closers of the
 * same block are either skipped or parsed as complete nested blocks, so a
 * later scan from a later stray closer stops at the same deciding line.
 * Each source line is therefore scanned at most once per frame, which
 * keeps a file of n stray closers linear under --error-limit=0. */
static bool own_closer_follows(Parser *p, BlockFrame *f, const Token *t) {
    const char *text = p->src->text, *end = text + p->src->len, *line;
    size_t n = vec_len(p->blocks), i;
    unsigned depth = 0;
    if (f->scan_until != 0 && t->span.hi < f->scan_until) return f->scan_answer;
    line = text + t->span.hi;
    while (line < end && *line != '\n') line++;
    while (line < end) {
        const char *le;
        int decided = -1; /* -1: keep scanning, 0/1: the answer */
        line++; /* past the '\n' */
        le = line;
        while (le < end && *le != '\n') le++;
        bool opens = false;
        for (i = 0; i < N_BODY_OPENERS && !opens; i++)
            if (closer_for(body_openers[i]) == f->closer && line_starts_with_phrase(line, le, p_phrase(body_openers[i])))
                opens = true;
        if (opens || line_starts_with_phrase(line, le, p_phrase(f->opener))) {
            depth++;
        } else if (line_starts_with_phrase(line, le, p_phrase(f->closer))) {
            if (depth == 0) decided = 1;
            else depth--;
        } else if (line_starts_with_phrase(line, le, p_phrase(TK_ITS_SHOWTIME)) ||
                   line_starts_with_phrase(line, le, p_phrase(TK_LISTEN_TO_ME_VERY_CAREFULLY))) {
            decided = 0;
        } else {
            for (i = 0; i + 1 < n && decided < 0; i++)
                if (line_starts_with_phrase(line, le, p_phrase(p->blocks[i].closer))) decided = 0;
        }
        if (decided >= 0) {
            f->scan_until = (uint32_t)(line - text);
            f->scan_answer = decided == 1;
            return f->scan_answer;
        }
        line = le;
    }
    f->scan_until = (uint32_t)p->src->len + 1;
    f->scan_answer = false;
    return false;
}

/* Deepest allowed nesting of if/loop/switch blocks inside a function (the
 * function's own block is not counted). Parsing, sema and lowering recurse
 * once per level, so this bounds their stack use (100,000 nested STICK
 * AROUND lines would otherwise overflow the stack); real programs stay far
 * below it. */
#define MAX_BLOCK_DEPTH 1000

/* The block opened by `kw` would be nested deeper than MAX_BLOCK_DEPTH:
 * E0111, then skip its lines without recursing, counting the if/while
 * openers and closers inside it, up to and including its own closer. Stops
 * without consuming at a function closer, a top-level opener or the end of
 * the file, which the enclosing blocks then handle. The opener line itself
 * has not been consumed past `kw`. */
static Stmt *skip_too_deep(Parser *p, const Token *kw) {
    DiagEngine *e = &p->c->diag;
    size_t depth = 0;
    Diagnostic *d = diag_report(e, DIAG_E0111, kw->span,
                                "blocks nested too deeply: more than %u nested `BECAUSE I'M GOING TO SAY PLEASE` / "
                                "loop / switch blocks",
                                (unsigned)MAX_BLOCK_DEPTH);
    diag_primary_label(e, d, "this block is not checked");
    diag_help(e, d, "move the inner part into a method (`LISTEN TO ME VERY CAREFULLY`)");
    p_skip_line(p);
    for (;;) {
        TokenKind k;
        p_skip_newlines(p);
        k = p_kind(p);
        if (k == TK_EOF || is_toplevel_opener(k) || is_function_closer(k)) break;
        if (is_body_opener(k)) {
            depth++;
        } else if (k == TK_YOU_HAVE_NO_RESPECT_FOR_LOGIC || k == TK_CHILL || k == TK_DO_IT_AGAIN ||
                   k == TK_STOP_WHINING) {
            if (depth == 0) {
                p_skip_line(p);
                break;
            }
            depth--;
        }
        p_skip_line(p);
    }
    return p_error_stmt(p, kw->span);
}

static void push_frame(Parser *p, TokenKind opener, Span span) {
    BlockFrame f;
    f.opener = opener;
    f.span = span;
    f.closer = closer_for(opener);
    f.mid = opener == TK_BECAUSE_IM_GOING_TO_SAY_PLEASE                ? TK_BULLSHIT
            : opener == TK_WHO_IS_YOUR_DADDY_AND_WHAT_DOES_HE_DO ? TK_MY_DADDY_IS
                                                                  : TK_NONE;
    f.scan_until = 0;
    f.scan_answer = false;
    vec_push(&p->c->arena, p->blocks, f);
}

static bool all_caps_word(const char *s, size_t n);

/* A line made of one ALL-CAPS word that is close to `CHILL` or `BULLSHIT`
 * (`CHIL`, `BULLSHT`) where an open block accepts that word: the
 * single-word phrases are not candidates of p_try_phrase_typo, and a lone
 * name is never a statement, so it is reported as E0110 with a fix-it and
 * replaced by the phrase, which then closes the loop or starts the else
 * branch (one typo, one error: the block is not also left unclosed). */
static bool soft_closer_typo(Parser *p) {
    static const TokenKind cands[] = {TK_CHILL, TK_BULLSHIT};
    const Token *t = p_peek(p);
    StrId word, sug, names[2];
    size_t len, i, n = 0, j;
    const char *text;
    Token tok, synth;
    Diagnostic *d;
    DiagEngine *e = &p->c->diag;
    if (t->kind != TK_IDENT || !p_kind_at_eol(p_peek_at(p, 1)->kind)) return false;
    text = span_text(p->src, t->span, &len);
    if (!all_caps_word(text, len)) return false;
    for (i = 0; i < 2; i++) {
        bool open = false;
        for (j = 0; j < vec_len(p->blocks); j++) {
            const BlockFrame *f = &p->blocks[j];
            if (f->closer == cands[i] || (cands[i] == TK_BULLSHIT && f->mid == TK_BULLSHIT)) open = true;
        }
        if (open) names[n++] = compiler_intern(p->c, p_phrase(cands[i]), strlen(p_phrase(cands[i])));
    }
    if (n == 0) return false;
    word = compiler_intern(p->c, text, len);
    sug = suggest_name(word, names, n);
    if (!sug) return false;
    tok = p_advance(p);
    d = diag_report(e, DIAG_E0110, tok.span, "unknown phrase `%s`", word);
    diag_primary_label(e, d, "did you mean `%s`?", sug);
    diag_help(e, d, "did you mean `%s`?", sug);
    diag_fixit(e, d, tok.span, sug);
    memset(&synth, 0, sizeof synth);
    synth.kind = strcmp(sug, p_phrase(TK_CHILL)) == 0 ? TK_CHILL : TK_BULLSHIT;
    synth.span = tok.span;
    synth.flags = (uint16_t)(tok.flags & (TF_SPACE_BEFORE | TF_LINE_START));
    synth.nwords = 1;
    synth.word_spans = NULL;
    lexer_push_front(&p->lx, &synth, 1);
    return true;
}

typedef enum BlockEnd {
    BE_CLOSER, /* the current token closes the block (not consumed) */
    BE_MID,    /* BULLSHIT for the innermost if, or (M3) MY DADDY IS / YOU
                  LACK DISCIPLINE for the innermost switch (not consumed) */
    BE_UNWIND  /* end of file, a top-level opener or an enclosing block's
                  closer: E0103 reported, nothing consumed */
} BlockEnd;

static Stmt *parse_stmt(Parser *p);

/* Parse statements of the innermost frame into b until its end. */
static BlockEnd parse_block_stmts(Parser *p, Block *b) {
    DiagEngine *e = &p->c->diag;
    for (;;) {
        BlockFrame *f;
        const Token *t;
        TokenKind k;
        p_skip_newlines(p);
        if (diag_should_stop(e)) return BE_UNWIND;
        f = &vec_last(p->blocks);
        t = p_peek(p);
        k = t->kind;
        if (k == f->closer) return BE_CLOSER;
        /* BULLSHIT, or the one-line else-if phrase, ends an if's then-part;
         * MY DADDY IS / YOU LACK DISCIPLINE end a switch arm (M3) */
        if (frame_takes_mid(f, k)) return BE_MID;
        if (k == TK_EOF || is_toplevel_opener(k)) {
            p_report_unclosed(p, f->opener, f->span, f->closer, t);
            return BE_UNWIND;
        }
        if (is_block_closer(k) || is_mid_token(k)) {
            LineCol lc = p_line_col(p, f->span);
            Diagnostic *d;
            if (enclosing_accepts(p, k)) {
                p_report_unclosed(p, f->opener, f->span, f->closer, t);
                return BE_UNWIND;
            }
            if (is_arm_token(k)) {
                d = diag_report(e, DIAG_E0101, t->span,
                                "unexpected `%s`: no `WHO IS YOUR DADDY AND WHAT DOES HE DO` is open", p_phrase(k));
                diag_primary_label(e, d, "case outside a switch");
                diag_help(e, d, "a switch is written `WHO IS YOUR DADDY AND WHAT DOES HE DO value`, then `MY DADDY IS "
                                "1, 2` / `YOU LACK DISCIPLINE` arms, then `STOP WHINING`");
                p_skip_line(p);
                continue;
            }
            if (is_else_token(k)) {
                const char *what = k == TK_BULLSHIT ? "a second `BULLSHIT`" : "an else-if after `BULLSHIT`";
                if (f->opener == TK_BECAUSE_IM_GOING_TO_SAY_PLEASE) {
                    d = diag_report(e, DIAG_E0101, t->span, "%s for the `%s` opened at %u:%u", what,
                                    p_phrase(f->opener), (unsigned)lc.line, (unsigned)lc.col);
                    diag_primary_label(e, d, "the else branch has already started");
                    diag_label(e, d, f->span, "this `%s`", p_phrase(f->opener));
                    if (k != TK_BULLSHIT)
                        diag_help(e, d, "every else-if comes before the final `BULLSHIT` of its chain");
                } else {
                    d = diag_report(e, DIAG_E0101, t->span,
                                    "unexpected `%s`: no `BECAUSE I'M GOING TO SAY PLEASE` is open", p_phrase(k));
                    diag_primary_label(e, d, "else without if");
                }
                p_skip_line(p);
                continue;
            }
            d = diag_report(e, DIAG_E0104, t->span, "`%s` cannot close `%s` (opened at %u:%u): expected `%s`",
                            p_phrase(k), p_phrase(f->opener), (unsigned)lc.line, (unsigned)lc.col,
                            p_phrase(f->closer));
            diag_primary_label(e, d, "mismatched closer");
            diag_label(e, d, f->span, "block opened here");
            if (f->closer == TK_DO_IT_AGAIN)
                /* no fix-it: the closer needs a condition nobody can guess */
                diag_help(e, d, "a do-while loop ends with its condition: `DO IT AGAIN <condition>`");
            else
                diag_fixit(e, d, t->span, p_phrase(f->closer));
            /* If the block's own closer still follows, this closer is a
             * stray line: skip it. Otherwise the user ended the block with
             * the wrong phrase: recover as if the fix-it had been applied,
             * so one mistake gives one error (the block is not also
             * reported unclosed). */
            if (own_closer_follows(p, f, t)) {
                p_skip_line(p);
                continue;
            }
            return BE_CLOSER;
        }
        if (k == TK_ENOUGH_TALK) {
            Diagnostic *d = diag_report(e, DIAG_E0104, t->span, "`ENOUGH TALK` does not close any open block");
            diag_primary_label(e, d, "no `GET TO THE CHOPPER` chain is open here");
            p_skip_line(p);
            continue;
        }
        if (soft_closer_typo(p)) continue;
        {
            Stmt *s = parse_stmt(p);
            if (s) vec_push(&p->c->arena, b->stmts, s);
        }
    }
}

/* Consume the closer at the end of a block body, if the block ended with
 * one. Returns its span (none otherwise). */
static Span finish_block(Parser *p, BlockEnd end) {
    Token close;
    if (end != BE_CLOSER) return span_none();
    close = p_advance(p);
    if (close.kind == TK_DO_IT_AGAIN) {
        /* a mismatched `DO IT AGAIN cond` (E0104 reported): its condition
         * belongs to no loop */
        p_skip_line(p);
        return close.span;
    }
    p_expect_eol(p, arena_printf(&p->c->arena, "`%s`", p_phrase(close.kind)));
    return close.span;
}

/* ---- names and typos ----------------------------------------------------------- */

bool p_parse_name(Parser *p, TokenKind after, Span after_span, Ident *out) {
    const Token *t = p_peek(p);
    DiagEngine *e = &p->c->diag;
    Diagnostic *d;
    if (t->kind == TK_IDENT) {
        Token tok = p_advance(p);
        out->name = tok.v.s;
        out->span = tok.span;
        return true;
    }
    if (keyword_is_soft(t->kind)) { /* BULLSHIT / CHILL are names here (§4.1) */
        Token tok = p_advance(p);
        size_t len;
        const char *text = span_text(p->src, tok.span, &len);
        out->name = compiler_intern(p->c, text, len);
        out->span = tok.span;
        return true;
    }
    if (already_reported(t->kind)) return false;
    if (p_kind_at_eol(t->kind)) {
        d = diag_report(e, DIAG_E0107, p_after(after_span), "expected a name after `%s`, found %s", p_phrase(after),
                        p_describe(p, t));
        diag_primary_label(e, d, "expected a name here");
        return false;
    }
    d = diag_report(e, DIAG_E0107, t->span, "expected a name after `%s`, found %s", p_phrase(after), p_describe(p, t));
    diag_primary_label(e, d, "not a name");
    if (p_is_phrase(t->kind))
        diag_note(e, d, span_none(), "`%s` is an Arnold phrase; a name here is a single word", p_phrase(t->kind));
    else if (t->kind == TK_INT)
        diag_help(e, d, "names start with a letter");
    return false;
}

static bool all_caps_word(const char *s, size_t n) {
    size_t i;
    if (n == 0) return false;
    for (i = 0; i < n; i++)
        if (s[i] < 'A' || s[i] > 'Z') return false;
    return true;
}

#define TYPO_MAX_WORDS 24

/* Consume the tokens of the current line (not its NEWLINE) into a vec. */
static Token *take_line(Parser *p) {
    Token *toks = NULL;
    while (!p_at_eol(p)) {
        Token t = p_advance(p);
        vec_push(&p->c->arena, toks, t);
    }
    return toks;
}

static bool line_has_lex_error(const Token *toks) {
    size_t i;
    for (i = 0; i < vec_len(toks); i++)
        if (already_reported(toks[i].kind)) return true;
    return false;
}

/* An apostrophe word the lexer rejected (`IT'S` in `IT'S SHOWTME`, E0006):
 * ALL-CAPS letters with apostrophes between them. */
static bool apostrophe_word_error(Parser *p, const Token *t) {
    size_t len, i;
    const char *text;
    bool apos = false;
    if (t->kind != TK_ERROR || t->span.file != p->src->id) return false;
    text = span_text(p->src, t->span, &len);
    if (len < 3 || text[0] < 'A' || text[0] > 'Z' || text[len - 1] < 'A' || text[len - 1] > 'Z') return false;
    for (i = 0; i < len; i++) {
        if (text[i] == '\'') {
            apos = true;
            continue;
        }
        if (text[i] < 'A' || text[i] > 'Z') return false;
    }
    return apos;
}

bool p_phrase_typo_if(Parser *p, bool (*accept)(TokenKind)) {
    Token *toks;
    SuggestWord words[TYPO_MAX_WORDS];
    size_t nwords = 0, i;
    PhraseSuggestion sug;
    Token synth;
    Span words_span;
    bool lexer_reported = false, other_error = false;
    DiagEngine *e = &p->c->diag;

    if (p_kind(p) != TK_IDENT && !apostrophe_word_error(p, p_peek(p))) return false;
    toks = take_line(p);
    for (i = 0; i < vec_len(toks) && nwords < TYPO_MAX_WORDS; i++) {
        size_t len;
        const char *text = span_text(p->src, toks[i].span, &len);
        if (apostrophe_word_error(p, &toks[i])) {
            lexer_reported = true;
        } else if (toks[i].kind != TK_IDENT || !all_caps_word(text, len)) {
            break;
        }
        words[nwords].text = text;
        words[nwords].len = len;
        nwords++;
    }
    for (; i < vec_len(toks); i++)
        if (already_reported(toks[i].kind)) other_error = true;
    if (nwords == 0 || other_error || !suggest_phrase(words, nwords, p->dialect.t1, &sug) || sug.words_used == 0 ||
        sug.words_used > nwords || (accept && !accept(sug.kind))) {
        lexer_push_front(&p->lx, toks, vec_len(toks)); /* untouched */
        return false;
    }
    /* the apostrophe words of a used prefix were reported by the lexer, but
     * one after the replaced prefix is still an error of its own */
    lexer_reported = false;
    for (i = 0; i < sug.words_used; i++)
        if (toks[i].kind == TK_ERROR) lexer_reported = true;
    for (i = sug.words_used; i < vec_len(toks); i++)
        if (already_reported(toks[i].kind)) {
            lexer_push_front(&p->lx, toks, vec_len(toks));
            return false;
        }
    words_span = span_join(toks[0].span, toks[sug.words_used - 1].span);
    if (!lexer_reported) {
        /* a lexer-rejected apostrophe word already has its error, with this
         * suggestion and fix-it (lexer.h): only recover */
        Diagnostic *d = diag_report(e, DIAG_E0110, words_span, "unknown phrase `%.*s`",
                                    (int)(words_span.hi - words_span.lo), p->src->text + words_span.lo);
        diag_primary_label(e, d, "did you mean `%s`?", p_phrase(sug.kind));
        diag_help(e, d, "did you mean `%s`?", p_phrase(sug.kind));
        diag_fixit(e, d, words_span, p_phrase(sug.kind));
    }

    memset(&synth, 0, sizeof synth);
    synth.kind = sug.kind;
    synth.span = words_span;
    synth.flags = (uint16_t)(toks[0].flags & (TF_SPACE_BEFORE | TF_LINE_START));
    synth.nwords = 1;
    synth.word_spans = NULL;
    lexer_push_front(&p->lx, toks + sug.words_used, vec_len(toks) - sug.words_used);
    lexer_push_front(&p->lx, &synth, 1);
    return true;
}

bool p_try_phrase_typo(Parser *p) { return p_phrase_typo_if(p, NULL); }

/* The most recent error reported inside `line` (a lexer error), or NULL. */
static Diagnostic *lex_error_on_line(Parser *p, Span line) {
    size_t i = vec_len(p->c->diag.diags);
    while (i > 0) {
        Diagnostic *d = p->c->diag.diags[--i];
        if (d->span.file == line.file && d->span.lo >= line.lo && d->span.hi <= line.hi &&
            d->severity == SEV_ERROR)
            return d;
        if (d->span.file == line.file && d->span.hi < line.lo) break;
    }
    return NULL;
}

/* A line that is not valid where it appears (`expected` says what was):
 * report E0101 unless the lexer already reported an error on it, adding a
 * declaration hint when the next line is `YOU SET US UP`. Consumes the line
 * up to (not including) its NEWLINE. */
void p_unknown_line(Parser *p, const char *expected) {
    const Token *first = p_peek(p);
    Token first_tok = *first;
    Token *toks;
    Span line;
    Diagnostic *d;
    DiagEngine *e = &p->c->diag;
    bool lex_error;
    const char *decl_hint = NULL;

    if (p_kind_at_eol(first->kind)) return;
    toks = take_line(p);
    line = span_join(toks[0].span, vec_last(toks).span);
    lex_error = line_has_lex_error(toks);
    /* The legacy `RIGHT? WRONG! VAR` / `YOU SET US UP @I LIED` case: an
     * initialiser follows, so this line was meant to declare its last name. */
    if (p_kind(p) == TK_NEWLINE && p_peek_at(p, 1)->kind == TK_YOU_SET_US_UP && vec_last(toks).kind == TK_IDENT)
        decl_hint = vec_last(toks).v.s;

    if (lex_error) {
        d = lex_error_on_line(p, line);
    } else {
        d = diag_report(e, DIAG_E0101, first_tok.span, "expected %s, found %s", expected, p_describe(p, &first_tok));
        diag_primary_label(e, d, "not valid here");
        if (tk_is_keyword(first_tok.kind) && (kw_class(first_tok.kind) == KC_CLAUSE || kw_class(first_tok.kind) == KC_BINOP))
            diag_help(e, d, "`%s` is only valid as part of another statement", p_phrase(first_tok.kind));
    }
    if (decl_hint && d) {
        Span head = span_make(line.file, line.lo, vec_last(toks).span.lo);
        diag_help(e, d, "the next line is `YOU SET US UP`: did you mean `HEY CHRISTMAS TREE %s`?", decl_hint);
        diag_fixit(e, d, head, "HEY CHRISTMAS TREE ");
    }
}

/* ---- statements -------------------------------------------------------------------- */

/* The operand of a 1.x statement slot (parse_legacy_slot), or, for the
 * ArnoldC 2 forms, a full expression; NULL after reporting. */
static Expr *operand_or_null(Parser *p, const char *ctx, Span ctx_span, bool legacy) {
    Expr *v;
    if (legacy) return parse_legacy_slot(p, ctx, ctx_span);
    v = parse_expr(p, ctx);
    return v->kind == EXPR_ERROR ? NULL : v;
}

/* (HEY CHRISTMAS TREE | ICE TO SEE YOU) name [':' type]
 *   ( YOU SET US UP expr EOL | EOL [YOU SET US UP init EOL] )
 * The declaration after its keyword `kw` (consumed), into *v; *span gets the
 * statement's first-line span (the error placeholder's span on failure).
 * `top`: a top-level global or constant (M3), whose two-line initialiser is
 * never a 1.x slot. Returns false when nothing usable was parsed (reported,
 * line recovered); a declaration with a broken initialiser is kept with an
 * EXPR_ERROR init, as in M1/M2. Under --std=t1 the caller has already
 * rejected ICE TO SEE YOU and top-level declarations. */
static bool parse_var_decl(Parser *p, const Token *kw, bool top, VarDecl *v, Span *span) {
    const Token *t;
    DiagEngine *e = &p->c->diag;
    bool is_const = kw->kind == TK_ICE_TO_SEE_YOU;

    *span = kw->span;
    v->is_const = is_const;
    if (!p_parse_name(p, kw->kind, kw->span, &v->name)) {
        p_recover(p);
        return false;
    }
    *span = span_join(kw->span, v->name.span);
    t = p_peek(p);
    if (t->kind == TK_COLON) {
        Token colon;
        if (!p->dialect.new_syntax) {
            p_t1_reject(p, t->span, "a typed declaration (`HEY CHRISTMAS TREE x: i32`)");
            p_recover(p);
            return false;
        }
        colon = p_advance(p);
        v->colon_span = colon.span;
        v->type = parse_type(p);
        if (!v->type) {
            p_recover(p);
            return false;
        }
        *span = span_join(*span, v->type->span);
        t = p_peek(p);
    }
    if (t->kind == TK_YOU_SET_US_UP) {
        /* same-line initialiser (M2): an ArnoldC 2 form, so its literals
         * follow the untyped-constant rules, not the 1.x ones */
        Token init;
        Expr *x;
        if (!p->dialect.new_syntax) {
            p_t1_reject(p, t->span, "a same-line initialiser (`HEY CHRISTMAS TREE x YOU SET US UP 5`)");
            p_recover(p);
            return false;
        }
        init = p_advance(p);
        v->init_span = init.span;
        v->init_next_line = false;
        x = operand_or_null(p, "after `YOU SET US UP`", init.span, false);
        if (!x) {
            v->init = p_error_expr(p, init.span);
            p_skip_line(p);
            return true;
        }
        v->init = x;
        p_expect_eol(p, "the initial value");
        return true;
    }
    if (!p_kind_at_eol(t->kind) && t->kind != TK_SHUT_UP) {
        p_expect_eol(p, v->type ? "the type" : is_const ? "the constant's name" : "the variable name");
        p_skip_orphans(p);
        return false;
    }
    p_expect_eol(p, v->type ? "the type" : is_const ? "the constant's name" : "the variable name");
    p_skip_newlines(p); /* `SHUT UP` comment lines */
    p_try_phrase_typo(p);
    if (p_kind(p) == TK_YOU_SET_US_UP) {
        /* the legacy two-line form; a lone literal there keeps the 1.x
         * rules unless the declaration is typed (not a 1.x form), a
         * constant or a global (M3, not 1.x forms either) */
        Token init = p_advance(p);
        Expr *x;
        v->init_span = init.span;
        v->init_next_line = true;
        x = operand_or_null(p, "after `YOU SET US UP`", init.span, v->type == NULL && !top && !is_const);
        if (!x) {
            v->init = p_error_expr(p, init.span);
            p_skip_line(p);
            return true;
        }
        v->init = x;
        p_expect_eol(p, "the initial value");
        return true;
    }
    if (is_const) {
        Diagnostic *d = diag_report(e, DIAG_E0119, *span, "`ICE TO SEE YOU %s` needs a value", v->name.name);
        diag_primary_label(e, d, "no `YOU SET US UP`");
        diag_help(e, d, "a constant is written `ICE TO SEE YOU %s YOU SET US UP <constant expression>`", v->name.name);
        diag_fixit(e, d, p_after(*span), " YOU SET US UP 0");
        return false;
    }
    if (!p->dialect.decl_without_init) {
        Diagnostic *d = diag_report(e, DIAG_E0109, *span,
                                    "`HEY CHRISTMAS TREE %s` needs `YOU SET US UP <value>` on the next line in "
                                    "ArnoldC 1.x (--std=t1)",
                                    v->name.name);
        diag_primary_label(e, d, "no initial value");
        diag_help(e, d, "add `YOU SET US UP 0` on the next line");
        diag_fixit(e, d, p_after(v->name.span), "\nYOU SET US UP 0");
    }
    v->init = NULL;
    return true;
}

/* A declaration statement: HEY CHRISTMAS TREE, or (M3) a local constant
 * ICE TO SEE YOU. */
static Stmt *parse_decl(Parser *p) {
    Token kw = p_advance(p);
    Stmt *s = ast_new_stmt(&p->c->arena, STMT_DECL, kw.span);
    Span span = kw.span;
    if (kw.kind == TK_ICE_TO_SEE_YOU && !p->dialect.new_syntax) {
        p_t1_reject(p, kw.span, "the constant declaration `ICE TO SEE YOU`");
        p_recover(p);
        return p_error_stmt(p, kw.span);
    }
    if (!parse_var_decl(p, &kw, false, &s->decl, &span)) return p_error_stmt(p, span);
    s->span = span;
    return s;
}

/* --std=t1: TALK TO THE HAND (STRING | atom) EOL, exactly as in M1. */
static Stmt *parse_print_t1(Parser *p, const Token *kw, Stmt *s) {
    const Token *t = p_peek(p);
    Expr *e;
    if (t->kind == TK_STRING) {
        Token st = p_advance(p);
        size_t len;
        const char *raw = span_text(p->src, st.span, &len);
        const char *bs = memchr(raw, '\\', len);
        if (bs) {
            /* 1.x's String rule excluded the backslash: escapes are new */
            uint32_t at = st.span.lo + (uint32_t)(bs - raw);
            p_t1_reject(p, span_make(st.span.file, at, at + (at + 1 < st.span.hi ? 2u : 1u)),
                        "an escape sequence in a string literal");
            p_skip_line(p);
            return p_error_stmt(p, st.span);
        }
        e = ast_new_expr(&p->c->arena, EXPR_STRING, st.span);
        e->str_lit.bytes = st.v.s;
        e->str_lit.len = st.v.s ? intern_len(st.v.s) : 0;
    } else {
        e = parse_atom(p, "after `TALK TO THE HAND`", kw->span);
        if (!e) {
            p_recover(p);
            return p_error_stmt(p, kw->span);
        }
    }
    s->span = span_join(kw->span, e->span);
    vec_push(&p->c->arena, s->print.args, e);
    t = p_peek(p);
    if (t->kind == TK_STRING && e->kind == EXPR_STRING) {
        p_t1_reject(p, t->span, "adjacent string literal concatenation");
        p_skip_line(p);
        return p_error_stmt(p, s->span);
    }
    if (t->kind == TK_COMMA) {
        p_t1_reject(p, t->span, "printing several values with one `TALK TO THE HAND`");
        p_skip_line(p);
        return p_error_stmt(p, s->span);
    }
    if (!p_expect_eol(p, "the `TALK TO THE HAND` operand")) return p_error_stmt(p, s->span);
    return s;
}

/* (TALK TO THE HAND | WHISPER TO THE HAND | DILLON! YOU SON OF A BITCH)
 * arg (',' arg)* EOL; a single TALK TO THE HAND operand is a 1.x slot. */
static Stmt *parse_print(Parser *p) {
    Token kw = p_advance(p);
    Stmt *s = ast_new_stmt(&p->c->arena, STMT_PRINT, kw.span);
    const char *after = arena_printf(&p->c->arena, "after `%s`", p_phrase(kw.kind));
    s->print.kind = kw.kind == TK_TALK_TO_THE_HAND     ? PRINT_LINE
                    : kw.kind == TK_WHISPER_TO_THE_HAND ? PRINT_NO_NEWLINE
                                                        : PRINT_STDERR;
    if (!p->dialect.new_syntax) {
        if (s->print.kind != PRINT_LINE) {
            p_t1_reject(p, kw.span, arena_printf(&p->c->arena, "`%s`", p_phrase(kw.kind)));
            p_recover(p);
            return p_error_stmt(p, kw.span);
        }
        return parse_print_t1(p, &kw, s);
    }
    for (;;) {
        const Token *t = p_peek(p);
        Expr *a;
        if (vec_len(s->print.args) == 0 && s->print.kind == PRINT_LINE && t->kind != TK_STRING &&
            !p_can_start_expr(t->kind) && !op_infix(t->kind)) {
            a = parse_atom(p, after, kw.span); /* E0106, as in 1.x */
        } else {
            a = parse_expr(p, vec_len(s->print.args) == 0 ? after : "after `,`");
            if (a->kind == EXPR_ERROR) a = NULL;
        }
        if (!a) {
            p_recover(p);
            return p_error_stmt(p, s->span);
        }
        vec_push(&p->c->arena, s->print.args, a);
        s->span = span_join(s->span, p_outer_span(a));
        if (p_kind(p) != TK_COMMA) break;
        p_advance(p);
    }
    if (s->print.kind == PRINT_LINE && vec_len(s->print.args) == 1 && !p_finish_legacy_literal(p, s->print.args[0])) {
        p_recover(p);
        return p_error_stmt(p, s->span);
    }
    if (!p_expect_eol(p, vec_len(s->print.args) == 1 ? "the `TALK TO THE HAND` operand" : "the last value"))
        return p_error_stmt(p, s->span);
    return s;
}

static bool is_word_token(const Token *t) { return t->kind == TK_IDENT || t->kind == TK_ERROR; }
static bool is_if_opener(TokenKind k) { return k == TK_BECAUSE_IM_GOING_TO_SAY_PLEASE; }

/* The condition after `kw` (if, else-if, while): a 1.x slot. On error the
 * line is skipped and an EXPR_ERROR stands in (the body still follows). */
static Expr *parse_cond(Parser *p, Stmt *s, const Token *kw, const char *eol_after) {
    Expr *cond = parse_legacy_slot(p, arena_printf(&p->c->arena, "after `%s`", p_phrase(kw->kind)), kw->span);
    if (!cond) {
        p_skip_line(p);
        return p_error_expr(p, kw->span);
    }
    s->span = span_join(kw->span, p_outer_span(cond));
    p_expect_eol(p, eol_after);
    return cond;
}

/* BECAUSE I'M GOING TO SAY PLEASE cond EOL stmt*
 * (BULLSHIT BECAUSE I'M GOING TO SAY PLEASE cond EOL stmt*)*
 * [BULLSHIT EOL stmt*] YOU HAVE NO RESPECT FOR LOGIC EOL
 * Each else-if is an STMT_IF (is_else_if) alone in the else_block of the
 * previous one; the whole chain is one BlockFrame and every if of it gets
 * the closer's end_span. */
static Stmt *parse_if(Parser *p) {
    Token kw = p_advance(p);
    Stmt *s, *cur;
    Stmt **chain = NULL; /* the attached ifs of the chain, outermost first */
    BlockEnd end;
    Span cur_open, end_span;
    size_t i;
    if (vec_len(p->blocks) > MAX_BLOCK_DEPTH) return skip_too_deep(p, &kw);
    s = ast_new_stmt(&p->c->arena, STMT_IF, kw.span);
    s->if_.cond = parse_cond(p, s, &kw, "the condition");
    push_frame(p, kw.kind, kw.span);
    vec_push(&p->c->arena, chain, s);
    cur = s;
    cur_open = kw.span;
    end = parse_block_stmts(p, &cur->if_.then_block);
    while (end == BE_MID) {
        Token el = p_advance(p);
        if (el.kind == TK_BULLSHIT && is_word_token(p_peek(p))) {
            /* `BULLSHIT BECAUSE I'M GOING TO SAY PLEAZE c`: a misspelt
             * else-if (the typo is reported, as is any lexer error on it) */
            p_phrase_typo_if(p, is_if_opener);
            if (p_kind(p) == TK_BECAUSE_IM_GOING_TO_SAY_PLEASE) {
                Token rest = p_advance(p);
                el.kind = TK_BULLSHIT_BECAUSE_IM_GOING_TO_SAY_PLEASE;
                el.span = span_join(el.span, rest.span);
            }
        }
        cur->if_.has_else = true;
        cur->if_.else_span = el.span;
        cur->if_.then_block.span = span_join(cur_open, el.span);
        if (el.kind == TK_BULLSHIT_BECAUSE_IM_GOING_TO_SAY_PLEASE) {
            Stmt *arm = ast_new_stmt(&p->c->arena, STMT_IF, el.span);
            arm->if_.is_else_if = true;
            if (!p->dialect.new_syntax)
                p_t1_reject(p, el.span, "the one-line else-if `BULLSHIT BECAUSE I'M GOING TO SAY PLEASE`");
            arm->if_.cond = parse_cond(p, arm, &el, "the condition");
            /* every arm nests one level deeper in the AST, but the arms do not
             * nest in the source: every pass walks a chain iteratively, so
             * a chain of any length is fine and only real block nesting
             * counts towards E0111 */
            vec_push(&p->c->arena, cur->if_.else_block.stmts, arm);
            vec_push(&p->c->arena, chain, arm);
            cur = arm;
            cur_open = el.span;
            end = parse_block_stmts(p, &arm->if_.then_block);
            continue;
        }
        p_expect_eol(p, "`BULLSHIT`");
        vec_last(p->blocks).mid = TK_NONE;
        end = parse_block_stmts(p, &cur->if_.else_block);
        break;
    }
    end_span = finish_block(p, end);
    for (i = 0; i < vec_len(chain); i++) {
        Stmt *c = chain[i];
        Span open = i == 0 ? kw.span : c->span;
        c->if_.end_span = end_span;
        if (c->if_.has_else)
            c->if_.else_block.span = span_join(c->if_.else_span, end_span);
        else
            c->if_.then_block.span = span_join(open, end_span);
    }
    (void)vec_pop(p->blocks);
    return s;
}

/* I'LL BE BACK [expr] EOL */
static Stmt *parse_return(Parser *p) {
    Token kw = p_advance(p);
    Stmt *s = ast_new_stmt(&p->c->arena, STMT_RETURN, kw.span);
    Expr *v;
    if (p_at_eol(p) || p_kind(p) == TK_SHUT_UP) {
        p_expect_eol(p, "`I'LL BE BACK`");
        return s;
    }
    v = parse_legacy_slot(p, "after `I'LL BE BACK`", kw.span);
    if (!v) {
        p_recover(p);
        return p_error_stmt(p, kw.span);
    }
    /* 1.x returned a value only from a method with the multi-line header;
     * in main (with or without an exit status) and after a one-line header
     * a literal is an ArnoldC 2 literal (no W0005, sema.h). */
    if (v->kind == EXPR_INT && (!p->cur_func || p->cur_func->header != FUNC_HEADER_LEGACY))
        v->int_lit.legacy = false;
    s->ret.value = v;
    s->span = span_join(kw.span, p_outer_span(v));
    if (!p_expect_eol(p, "the return value")) return p_error_stmt(p, s->span);
    return s;
}

/* An assignment, increment, free or (parse_legacy.c) MARS target: the M4
 * lvalue grammar (parse_expr.h; parse_lvalue_expr: deref prefixes, a name
 * or a parenthesised expression, then postfix; under --std=t1 a single
 * name). Returns NULL after reporting (nothing skipped). */
static Expr *parse_lvalue(Parser *p, const Token *kw) {
    Expr *e = parse_lvalue_expr(p, kw->kind, kw->span);
    return e->kind == EXPR_ERROR ? NULL : e;
}

/* The source text of an assignment target, for messages and fix-its. */
static const char *target_text(Parser *p, const Expr *target) {
    if (target->kind == EXPR_NAME && target->parens == 0) return target->name.name;
    return p_span_str_short(p, p_outer_span(target));
}

/* Does `x op= (a rhs_op b)` differ from the chain reading `(x op a) rhs_op b`
 * when both operators have the same precedence? Only re-association of +/-
 * over + and of an operator with itself for * & | ^ is exact (two's
 * complement wrapping); - / % << >> on the left, and * over / or %, are not. */
static bool same_prec_regroups(BinOp op, BinOp rhs_op) {
    if (op == BIN_ADD) return rhs_op != BIN_ADD && rhs_op != BIN_SUB;
    if (op == BIN_MUL || op == BIN_BITAND || op == BIN_BITOR || op == BIN_BITXOR) return rhs_op != op;
    return true;
}

/* W0411: the right-hand side of a compound assignment is one expression, so
 * `x YOU'RE FIRED c GET UP 1` is x *= (c + 1), not the chain-style
 * (x * c) + 1. Fires for an unparenthesised operator of lower precedence
 * than the compound one (§4.4), and for one of equal precedence that does
 * not re-associate (`x GET DOWN 3 GET DOWN 1` is x - (3 - 1)), whose result
 * differs from the chain reading just the same. */
static void check_compound_rhs(Parser *p, const Stmt *s, const Token *op_tok, const OpInfo *op) {
    DiagEngine *e = &p->c->diag;
    const Expr *v = s->assign.value;
    const char *x = target_text(p, s->assign.target);
    const char *sym = p_spelling(op_tok->kind);
    Diagnostic *d;
    Span vs = p_outer_span(v);
    bool ternary = false;
    if (v->parens != 0) return;
    if (v->kind == EXPR_BINARY) {
        OpPrec vp = binop_prec(v->binary.op);
        if (vp > op->prec || (vp == op->prec && !same_prec_regroups(op->bin, v->binary.op))) return;
        d = diag_report(e, DIAG_W0411, v->binary.op_span,
                        "the right-hand side of a compound `%s` is one expression: this is `%s %s (%s)`", sym, x, sym,
                        p_span_str_short(p, vs));
        if (vp == op->prec)
            diag_primary_label(e, d, "same precedence as `%s`, but grouped first", sym);
        else
            diag_primary_label(e, d, "lower precedence than `%s`", sym);
    } else if (v->kind == EXPR_TERNARY) {
        ternary = true;
        d = diag_report(e, DIAG_W0411, v->ternary.if_span,
                        "the right-hand side of a compound `%s` is one expression: this is `%s %s (%s)`", sym, x, sym,
                        p_span_str_short(p, vs));
        diag_primary_label(e, d, "the whole ternary is the right-hand side");
    } else {
        return;
    }
    diag_label(e, d, op_tok->span, "applies to the whole right-hand side");
    if (ternary) {
        /* a ternary cannot follow `x OP` unparenthesised (E0408), so there is
         * no other one-line reading to offer */
        diag_help(e, d, "add parentheses to make this explicit");
    } else {
        diag_help(e, d,
                  "add parentheses to make this explicit; to apply C precedence to the whole line instead, use "
                  "the one-line form `GET TO THE CHOPPER %s HERE IS MY INVITATION %s %s %s`",
                  x, x, sym, p_span_str_short(p, vs));
    }
    diag_fixit(e, d, span_make(vs.file, vs.lo, vs.lo), "(");
    diag_fixit(e, d, span_make(vs.file, vs.hi, vs.hi), ")");
}

static bool accept_assign_op(TokenKind k) { return k == TK_HERE_IS_MY_INVITATION || op_infix(k) != NULL; }

/* After an error in an assignment: skip the rest of the line, and for a
 * statement the chain lines that may follow; a while step (M3, `step`) is
 * part of its STICK AROUND line, whose body follows. */
static void assign_recover(Parser *p, bool step) {
    p_skip_line(p);
    if (!step) p_skip_chain_rest(p);
}

/* The one-line form after the target: HERE IS MY INVITATION expr EOL (the
 * current token is HERE IS MY INVITATION). */
static Stmt *parse_assign_rest(Parser *p, Stmt *s, bool step) {
    const Token *t = p_peek(p);
    Token ot;
    Expr *v;
    if (!p->dialect.new_syntax) {
        p_t1_reject(p, t->span, "a one-line assignment (`GET TO THE CHOPPER x HERE IS MY INVITATION ...`)");
        assign_recover(p, step);
        return p_error_stmt(p, s->span);
    }
    ot = p_advance(p);
    v = parse_expr(p, "after `HERE IS MY INVITATION`");
    if (v->kind == EXPR_ERROR) {
        if (step) p_skip_line(p);
        else p_recover(p);
        return p_error_stmt(p, s->span);
    }
    s->assign.form = ASSIGN_ONE_LINE;
    s->assign.op_span = ot.span;
    s->assign.value = v;
    s->span = span_join(s->span, p_outer_span(v));
    if (!p_expect_eol(p, "the assigned value")) return p_error_stmt(p, s->span);
    return s;
}

/* GET TO THE CHOPPER lvalue
 *   ( EOL chain | HERE IS MY INVITATION expr EOL | cop expr EOL | badop: E0115 )
 * One token of lookahead after the target decides (§4.4, parse_expr.h).
 * `kw` (consumed) is GET TO THE CHOPPER, or (M3, `step`) the ONE MORE REP
 * of a while step: the same tail without the chain form, with Stmt.span the
 * tail alone. */
static Stmt *parse_assign_from(Parser *p, const Token *kw, bool step) {
    DiagEngine *e = &p->c->diag;
    Expr *target = parse_lvalue(p, kw), *v;
    Stmt *s;
    const Token *t;
    const OpInfo *op;
    Token ot;
    if (!target) {
        assign_recover(p, step);
        return p_error_stmt(p, kw->span);
    }
    s = ast_new_stmt(&p->c->arena, STMT_ASSIGN, step ? target->span : span_join(kw->span, target->span));
    s->assign.target = target;
    t = p_peek(p);
    if (!step && (p_kind_at_eol(t->kind) || t->kind == TK_SHUT_UP)) return parse_chain_body(p, kw, s);

    if (t->kind == TK_HERE_IS_MY_INVITATION) return parse_assign_rest(p, s, step);

    if (is_word_token(t)) {
        /* `GET TO THE CHOPPER a WHAT A HOTHED 2` (§7 phrase typos): reported,
         * then parsed as the phrase it was close to */
        bool fixed = p_phrase_typo_if(p, accept_assign_op);
        t = p_peek(p); /* the token buffer was rebuilt either way */
        if (fixed && t->kind == TK_HERE_IS_MY_INVITATION) return parse_assign_rest(p, s, step);
    }
    op = op_infix(t->kind);
    if (!op) {
        if (!p->dialect.new_syntax) {
            /* p_expect_eol consumes the line (E0109 for `[`, `.`, `(` ...
             * after the name): only a chain's remaining lines are left */
            p_expect_eol(p, "the variable name");
            if (!step) p_skip_chain_rest(p);
            return p_error_stmt(p, s->span);
        }
        if (!already_reported_tok(t)) {
            Diagnostic *d;
            if (step) {
                d = diag_report(e, DIAG_E0101, p_kind_at_eol(t->kind) ? p_after(target->span) : t->span,
                                "expected `HERE IS MY INVITATION` or a compound assignment operator after `ONE MORE "
                                "REP %s`, found %s",
                                target_text(p, target), p_describe(p, t));
                diag_primary_label(e, d, "the step is one assignment on this line");
                diag_help(e, d, "`ONE MORE REP i HERE IS MY INVITATION value` assigns; `ONE MORE REP i GET UP 1` adds; "
                                "`ONE MORE REP IT'S TURBO TIME i` increments");
            } else {
                d = diag_report(e, DIAG_E0101, t->span,
                                "expected end of line, `HERE IS MY INVITATION` or a compound assignment "
                                "operator after `GET TO THE CHOPPER %s`, found %s",
                                target_text(p, target), p_describe(p, t));
                diag_primary_label(e, d, "unexpected here");
                diag_help(e, d, "`GET TO THE CHOPPER x HERE IS MY INVITATION value` assigns; `GET TO THE CHOPPER x "
                                "GET UP value` adds; a chain starts with `GET TO THE CHOPPER x` alone on its line");
            }
        }
        assign_recover(p, step);
        return p_error_stmt(p, s->span);
    }
    if (!p->dialect.new_syntax) {
        p_t1_reject(p, t->span, "a compound assignment (`GET TO THE CHOPPER x GET UP 1`)");
        assign_recover(p, step);
        return p_error_stmt(p, s->span);
    }
    ot = p_advance(p);
    if (!binop_compound_ok(op->bin)) {
        const char *x = target_text(p, target);
        Diagnostic *d = diag_report(e, DIAG_E0115, ot.span, "`%s` cannot be used as a compound assignment",
                                    p_spelling(ot.kind));
        diag_primary_label(e, d, "a %s operator", binop_class(op->bin) == OPC_LOGICAL ? "logical" : "comparison");
        diag_note(e, d, span_none(),
                  "compound assignment exists only for the arithmetic, bitwise and shift operators");
        {
            /* the rest of the line, as written */
            const char *text = p->src->text;
            uint32_t end = ot.span.lo;
            while (end < p->src->len && text[end] != '\n') end++;
            while (end > ot.span.lo && (text[end - 1] == ' ' || text[end - 1] == '\t' || text[end - 1] == '\r')) end--;
            diag_help(e, d, "to assign the result, use the one-line form: `GET TO THE CHOPPER %s HERE IS MY INVITATION %s %s`",
                      x, x, p_span_str(p, span_make(ot.span.file, ot.span.lo, end)));
        }
        diag_fixit(e, d, span_make(ot.span.file, ot.span.lo, ot.span.lo),
                   arena_printf(&p->c->arena, "HERE IS MY INVITATION %s ", x));
        if (step) p_skip_line(p);
        else p_recover(p);
        return p_error_stmt(p, s->span);
    }
    p_symbol_warning(p, &ot, binop_phrase(op->bin));
    v = parse_expr(p, arena_printf(&p->c->arena, "after `%s`", p_spelling(ot.kind)));
    if (v->kind == EXPR_ERROR) {
        if (step) p_skip_line(p);
        else p_recover(p);
        return p_error_stmt(p, s->span);
    }
    s->assign.form = ASSIGN_COMPOUND;
    s->assign.op = op->bin;
    s->assign.op_span = ot.span;
    s->assign.value = v;
    s->span = span_join(s->span, p_outer_span(v));
    check_compound_rhs(p, s, &ot, op);
    if (!p_expect_eol(p, "the right-hand side")) return p_error_stmt(p, s->span);
    return s;
}

static Stmt *parse_assign(Parser *p) {
    Token kw = p_advance(p);
    return parse_assign_from(p, &kw, false);
}

/* IT'S TURBO TIME lvalue EOL / HE'LL LIVE lvalue EOL (`kw` consumed; M3
 * `step`: the tail of a ONE MORE REP, whose body follows) */
static Stmt *parse_incdec_from(Parser *p, const Token *kwp, bool step) {
    Token kw = *kwp;
    Expr *target;
    Stmt *s;
    if (!p->dialect.new_syntax) {
        p_t1_reject(p, kw.span, arena_printf(&p->c->arena, "`%s`", p_phrase(kw.kind)));
        p_recover(p);
        return p_error_stmt(p, kw.span);
    }
    target = parse_lvalue(p, &kw);
    if (!target) {
        if (step) p_skip_line(p);
        else p_recover(p);
        return p_error_stmt(p, kw.span);
    }
    s = ast_new_stmt(&p->c->arena, STMT_ASSIGN, span_join(kw.span, target->span));
    s->assign.form = kw.kind == TK_ITS_TURBO_TIME ? ASSIGN_INC : ASSIGN_DEC;
    s->assign.op = kw.kind == TK_ITS_TURBO_TIME ? BIN_ADD : BIN_SUB;
    s->assign.op_span = kw.span;
    s->assign.target = target;
    if (!p_expect_eol(p, "the variable name")) return p_error_stmt(p, s->span);
    return s;
}

static Stmt *parse_incdec(Parser *p) {
    Token kw = p_advance(p);
    return parse_incdec_from(p, &kw, false);
}

/* M4: YOU'VE JUST BEEN ERASED lvalue EOL (STMT_FREE; sema: an assignable
 * place of pointer or slice type). */
static Stmt *parse_free(Parser *p) {
    Token kw = p_advance(p);
    Expr *target;
    Stmt *s;
    if (!p->dialect.new_syntax) {
        p_t1_reject(p, kw.span, "freeing memory (`YOU'VE JUST BEEN ERASED`)");
        p_recover(p);
        return p_error_stmt(p, kw.span);
    }
    target = parse_lvalue(p, &kw);
    if (!target) {
        p_recover(p);
        return p_error_stmt(p, kw.span);
    }
    s = ast_new_stmt(&p->c->arena, STMT_FREE, span_join(kw.span, p_outer_span(target)));
    s->free_.target = target;
    if (!p_expect_eol(p, "the freed place")) return p_error_stmt(p, s->span);
    return s;
}

/* ---- M3 loops, jumps, switch, exit ------------------------------------------------- */

/* The body of a loop or switch opened by `kw` up to its closer; returns
 * the closer's span (none when the block was not closed). */
static Span loop_body(Parser *p, const Token *kw, Block *body) {
    BlockEnd end;
    Span close;
    push_frame(p, kw->kind, kw->span);
    end = parse_block_stmts(p, body);
    close = finish_block(p, end);
    body->span = span_join(kw->span, close);
    (void)vec_pop(p->blocks);
    return close;
}

/* ONE MORE REP <tail> (the cursor is at ONE MORE REP, after the condition):
 *   tail := lvalue HERE IS MY INVITATION expr | lvalue cop expr
 *         | (IT'S TURBO TIME | HE'LL LIVE) lvalue
 * exactly what follows the target of a one-line GET TO THE CHOPPER, plus
 * the increment statements (parse_expr.h). A `GET TO THE CHOPPER` written
 * after ONE MORE REP is reported (E0101, fix-it deleting it) and skipped,
 * so the rest still parses. Consumes the line. */
static void parse_while_step(Parser *p, Stmt *s) {
    Token rep = p_advance(p);
    DiagEngine *e = &p->c->diag;
    Stmt *st;
    s->while_.step_span = rep.span;
    if (!p->dialect.new_syntax) {
        p_t1_reject(p, rep.span, "the while step `ONE MORE REP`");
        p_skip_line(p);
        return;
    }
    if (p_kind(p) == TK_GET_TO_THE_CHOPPER) {
        Token g = p_advance(p);
        Diagnostic *d = diag_report(e, DIAG_E0101, g.span, "a `ONE MORE REP` step is written without `GET TO THE CHOPPER`");
        diag_primary_label(e, d, "not needed here");
        diag_help(e, d, "write the assignment's target right after `ONE MORE REP`: `ONE MORE REP i GET UP 1`");
        diag_fixit(e, d, span_make(g.span.file, g.span.lo, p_peek(p)->span.lo), "");
    }
    if (p_kind(p) == TK_ITS_TURBO_TIME || p_kind(p) == TK_HELL_LIVE) {
        Token k2 = p_advance(p);
        st = parse_incdec_from(p, &k2, true);
    } else {
        st = parse_assign_from(p, &rep, true);
    }
    if (st && st->kind == STMT_ASSIGN) {
        s->while_.step = st;
        s->span = span_join(s->span, st->span);
    }
}

static bool accept_one_more_rep(TokenKind k) { return k == TK_ONE_MORE_REP; }

/* [label] STICK AROUND cond [ONE MORE REP tail] EOL stmt* CHILL EOL */
static Stmt *parse_while(Parser *p, const LoopInfo *label) {
    Token kw = p_advance(p);
    Stmt *s;
    Expr *cond;
    if (vec_len(p->blocks) > MAX_BLOCK_DEPTH) return skip_too_deep(p, &kw);
    s = ast_new_stmt(&p->c->arena, STMT_WHILE, kw.span);
    if (label) s->while_.loop = *label;
    cond = parse_legacy_slot(p, "after `STICK AROUND`", kw.span);
    if (!cond) {
        p_skip_line(p);
        cond = p_error_expr(p, kw.span);
    } else {
        s->span = span_join(kw.span, p_outer_span(cond));
        /* a misspelt mid-line `ONE MORE REP` (§7: E0110, parsed as it) */
        if (p_kind(p) == TK_IDENT) p_phrase_typo_if(p, accept_one_more_rep);
        if (p_kind(p) == TK_ONE_MORE_REP) {
            /* a while-step loop is ArnoldC 2: its condition is no 1.x slot */
            if (cond->kind == EXPR_INT) cond->int_lit.legacy = false;
            parse_while_step(p, s);
        } else {
            p_expect_eol(p, "the loop condition");
        }
    }
    s->while_.cond = cond;
    s->while_.end_span = loop_body(p, &kw, &s->while_.body);
    return s;
}

/* An expression of the TWO WEEKS header: a header word after an operand
 * ends it; one in operand position outside brackets is a name, or E0117
 * when a value is missing in front of it (parse_expr.c). */
static Expr *for_header_expr(Parser *p, const char *ctx) {
    Expr *e;
    p->for_header = true;
    p->hdr_brackets = 0;
    e = parse_expr(p, ctx);
    p->for_header = false;
    p->hdr_brackets = 0;
    return e;
}

/* E0101 for a missing header word `want` at the current token. */
static void for_expected(Parser *p, const char *want, const char *after) {
    const Token *t = p_peek(p);
    DiagEngine *e = &p->c->diag;
    Diagnostic *d;
    if (already_reported(t->kind)) return;
    d = diag_report(e, DIAG_E0101, p_kind_at_eol(t->kind) ? p_after(p->last_span) : t->span,
                    "expected `%s` after %s, found %s", want, after, p_describe(p, t));
    diag_primary_label(e, d, "expected `%s` here", want);
    diag_help(e, d, "a counting loop is written `TWO WEEKS i FROM a UNTIL b` or `TWO WEEKS i FROM a UNTIL b BY s`");
}

/* The header after TWO WEEKS: name [':' type] FROM e UNTIL e [BY e] EOL.
 * Always leaves the cursor at the start of the next line. */
static void parse_for_header(Parser *p, const Token *kw, Stmt *s) {
    const Token *t;
    Expr *x;
    if (!p_parse_name(p, kw->kind, kw->span, &s->for_.var)) {
        p_skip_line(p);
        return;
    }
    s->span = span_join(kw->span, s->for_.var.span);
    t = p_peek(p);
    if (t->kind == TK_COLON) {
        Token colon = p_advance(p);
        s->for_.colon_span = colon.span;
        t = p_peek(p);
        if (p_is_header_word(t) && !p_ident_is(p_peek_at(p, 1), "FROM")) {
            /* `TWO WEEKS i: FROM 0 UNTIL 3`: the type is missing (a type
             * named FROM would be followed by FROM); report it and go on
             * with the header word */
            Diagnostic *d = diag_report(&p->c->diag, DIAG_E0114, t->span,
                                        "expected a type after `:`, found the header word `%s`", t->v.s);
            diag_primary_label(&p->c->diag, d, "expected the loop variable's type here");
            diag_help(&p->c->diag, d, "write `TWO WEEKS %s: i32 FROM a UNTIL b`, or drop the `:` to infer the type",
                      s->for_.var.name);
        } else {
            s->for_.type = parse_type(p);
            if (!s->for_.type) {
                p_skip_line(p);
                return;
            }
            s->span = span_join(s->span, s->for_.type->span);
            t = p_peek(p);
        }
    }
    if (p_ident_is(t, "IN") || t->kind == TK_COMMA) {
        p_unsupported(p, t->span, "for-in loops (`TWO WEEKS x IN xs`)", "M7");
        p_skip_line(p);
        return;
    }
    if (!p_ident_is(t, "FROM")) {
        for_expected(p, "FROM", arena_printf(&p->c->arena, "the loop variable `%s`", s->for_.var.name));
        p_skip_line(p);
        return;
    }
    s->for_.from_span = p_advance(p).span;
    x = for_header_expr(p, "after `FROM`");
    if (x->kind == EXPR_ERROR) {
        p_skip_line(p);
        return;
    }
    s->for_.from = x;
    if (!p_ident_is(p_peek(p), "UNTIL")) {
        for_expected(p, "UNTIL", "the start value");
        p_skip_line(p);
        return;
    }
    s->for_.until_span = p_advance(p).span;
    x = for_header_expr(p, "after `UNTIL`");
    if (x->kind == EXPR_ERROR) {
        p_skip_line(p);
        return;
    }
    s->for_.until = x;
    s->span = span_join(s->span, p_outer_span(x));
    if (p_ident_is(p_peek(p), "BY")) {
        s->for_.by_span = p_advance(p).span;
        x = for_header_expr(p, "after `BY`");
        if (x->kind == EXPR_ERROR) {
            p_skip_line(p);
            return;
        }
        s->for_.by = x;
        s->span = span_join(s->span, p_outer_span(x));
    }
    p_expect_eol(p, s->for_.by ? "the step" : "the end value");
}

/* [label] TWO WEEKS name [':' type] FROM a UNTIL b [BY s] EOL stmt* CHILL EOL.
 * A broken header still parses the body, so its CHILL closes the loop. */
static Stmt *parse_for(Parser *p, const LoopInfo *label) {
    Token kw = p_advance(p);
    Stmt *s;
    if (vec_len(p->blocks) > MAX_BLOCK_DEPTH) return skip_too_deep(p, &kw);
    s = ast_new_stmt(&p->c->arena, STMT_FOR, kw.span);
    s->for_.from_span = s->for_.until_span = s->for_.by_span = span_none();
    s->for_.colon_span = span_none();
    if (label) s->for_.loop = *label;
    if (!p->dialect.new_syntax) p_t1_reject(p, kw.span, "the counting loop `TWO WEEKS`");
    parse_for_header(p, &kw, s);
    if (!s->for_.from) s->for_.from = p_error_expr(p, kw.span);
    if (!s->for_.until) s->for_.until = p_error_expr(p, kw.span);
    s->for_.end_span = loop_body(p, &kw, &s->for_.body);
    return s;
}

/* [label] COME ON DO IT EOL stmt* DO IT AGAIN cond EOL (DO IT AGAIN is the
 * block's closer and carries the condition). */
static Stmt *parse_do(Parser *p, const LoopInfo *label) {
    Token kw = p_advance(p);
    Stmt *s;
    BlockEnd end;
    if (vec_len(p->blocks) > MAX_BLOCK_DEPTH) return skip_too_deep(p, &kw);
    s = ast_new_stmt(&p->c->arena, STMT_DO_WHILE, kw.span);
    s->do_.cond_span = span_none();
    if (label) s->do_.loop = *label;
    if (!p->dialect.new_syntax) p_t1_reject(p, kw.span, "the do-while loop `COME ON DO IT`");
    p_expect_eol(p, "`COME ON DO IT`");
    push_frame(p, kw.kind, kw.span);
    end = parse_block_stmts(p, &s->do_.body);
    if (end == BE_CLOSER && p_kind(p) == TK_DO_IT_AGAIN) {
        Token close = p_advance(p);
        Expr *c = parse_expr(p, "after `DO IT AGAIN`");
        s->do_.cond_span = close.span;
        if (c->kind == EXPR_ERROR) {
            p_skip_line(p);
        } else {
            p_expect_eol(p, "the loop condition");
        }
        s->do_.cond = c;
    } else {
        s->do_.cond_span = finish_block(p, end); /* mismatched closer (E0104) or unclosed (E0103) */
        s->do_.cond = p_error_expr(p, kw.span);
    }
    s->do_.body.span = span_join(kw.span, s->do_.cond_span);
    (void)vec_pop(p->blocks);
    return s;
}

/* GET OUT [name] EOL / DON'T DISTURB MY FRIEND HE'S DEAD TIRED [name] EOL */
static Stmt *parse_jump(Parser *p) {
    Token kw = p_advance(p);
    Stmt *s = ast_new_stmt(&p->c->arena, kw.kind == TK_GET_OUT ? STMT_BREAK : STMT_CONTINUE, kw.span);
    if (!p->dialect.new_syntax) {
        p_t1_reject(p, kw.span, arena_printf(&p->c->arena, "`%s`", p_phrase(kw.kind)));
        p_recover(p);
        return p_error_stmt(p, kw.span);
    }
    if (!p_at_eol(p) && p_kind(p) != TK_SHUT_UP) {
        if (!p_parse_name(p, kw.kind, kw.span, &s->jump.label)) {
            p_recover(p);
            return p_error_stmt(p, kw.span);
        }
        s->span = span_join(kw.span, s->jump.label.span);
    }
    if (!p_expect_eol(p, s->jump.label.name ? "the loop label" : arena_printf(&p->c->arena, "`%s`", p_phrase(kw.kind))))
        return p_error_stmt(p, s->span);
    return s;
}

/* LET'S PARTY name EOL, then (after blank and comment lines only) the loop
 * it names. A label that is not followed by a loop is E0199 (goto targets
 * arrive with SEE YOU AT THE PARTY, M7); the statement that follows is then
 * parsed normally. Returns the loop, or NULL (nothing to record). */
static Stmt *parse_label(Parser *p) {
    Token kw = p_advance(p);
    LoopInfo li;
    TokenKind k;
    memset(&li, 0, sizeof li);
    if (!p->dialect.new_syntax) {
        p_t1_reject(p, kw.span, "the loop label `LET'S PARTY`");
        p_recover(p);
        return NULL;
    }
    if (!p_parse_name(p, kw.kind, kw.span, &li.label)) {
        p_recover(p);
        return NULL;
    }
    li.label_span = span_join(kw.span, li.label.span);
    p_expect_eol(p, "the label name");
    p_skip_newlines(p);
    p_try_phrase_typo(p); /* `STIK AROUND` */
    k = p_kind(p);
    if (k == TK_STICK_AROUND) return parse_while(p, &li);
    if (k == TK_TWO_WEEKS) return parse_for(p, &li);
    if (k == TK_COME_ON_DO_IT) return parse_do(p, &li);
    {
        DiagEngine *e = &p->c->diag;
        Diagnostic *d = diag_report(e, DIAG_E0199, li.label_span,
                                    "labels that do not name a loop are not supported yet in this milestone");
        diag_primary_label(e, d, "not followed by a loop");
        diag_note(e, d, span_none(),
                  "in this milestone `LET'S PARTY name` only names the loop on the next line (`STICK AROUND`, `TWO "
                  "WEEKS` or `COME ON DO IT`) for `GET OUT name` / `DON'T DISTURB MY FRIEND HE'S DEAD TIRED name`; "
                  "labels as `SEE YOU AT THE PARTY` goto targets arrive in M7");
    }
    return NULL;
}

/* WHO IS YOUR DADDY AND WHAT DOES HE DO expr EOL arm* STOP WHINING EOL
 *   arm := MY DADDY IS expr (',' expr)* EOL stmt* | YOU LACK DISCIPLINE EOL stmt*
 * A statement before the first arm is E0118 (parsed, then dropped); a
 * second YOU LACK DISCIPLINE is E0416 and still kept in cases. */
static Stmt *parse_switch(Parser *p) {
    Token kw = p_advance(p);
    DiagEngine *e = &p->c->diag;
    Stmt *s;
    Expr *v;
    Block pre;
    BlockEnd end;
    Span end_span, first_default = span_none();
    size_t i, n;
    if (vec_len(p->blocks) > MAX_BLOCK_DEPTH) return skip_too_deep(p, &kw);
    s = ast_new_stmt(&p->c->arena, STMT_SWITCH, kw.span);
    s->switch_.default_index = -1;
    if (!p->dialect.new_syntax) p_t1_reject(p, kw.span, "the switch `WHO IS YOUR DADDY AND WHAT DOES HE DO`");
    v = parse_expr(p, "after `WHO IS YOUR DADDY AND WHAT DOES HE DO`");
    if (v->kind == EXPR_ERROR) {
        p_skip_line(p);
    } else {
        s->span = span_join(kw.span, p_outer_span(v));
        p_expect_eol(p, "the switch value");
    }
    s->switch_.value = v;
    push_frame(p, kw.kind, kw.span);
    memset(&pre, 0, sizeof pre);
    end = parse_block_stmts(p, &pre);
    if (vec_len(pre.stmts) > 0) {
        Diagnostic *d = diag_report(e, DIAG_E0118, pre.stmts[0]->span,
                                    "statement before the first `MY DADDY IS` of the switch");
        diag_primary_label(e, d, "not inside any case");
        diag_label(e, d, kw.span, "the switch starts here");
        diag_help(e, d, "start a case with `MY DADDY IS <value>` (or `YOU LACK DISCIPLINE` for the default) "
                        "before its statements");
    }
    while (end == BE_MID) {
        Token arm = p_advance(p);
        SwitchCase c;
        memset(&c, 0, sizeof c);
        c.span = arm.span;
        if (arm.kind == TK_MY_DADDY_IS) {
            for (;;) {
                Expr *cv = parse_expr(p, vec_len(c.values) == 0 ? "after `MY DADDY IS`" : "after `,`");
                if (cv->kind == EXPR_ERROR) {
                    p_skip_line(p);
                    break;
                }
                vec_push(&p->c->arena, c.values, cv);
                c.span = span_join(c.span, p_outer_span(cv));
                if (p_kind(p) == TK_COMMA) {
                    p_advance(p);
                    continue;
                }
                p_expect_eol(p, "the case values");
                break;
            }
        } else {
            c.is_default = true;
            if (s->switch_.default_index >= 0) {
                Diagnostic *d = diag_report(e, DIAG_E0416, arm.span, "more than one `YOU LACK DISCIPLINE` in this switch");
                diag_primary_label(e, d, "second default case");
                diag_note(e, d, first_default, "the first `YOU LACK DISCIPLINE` is here");
            } else {
                s->switch_.default_index = (int)vec_len(s->switch_.cases);
                first_default = arm.span;
            }
            p_expect_eol(p, "`YOU LACK DISCIPLINE`");
        }
        end = parse_block_stmts(p, &c.body);
        vec_push(&p->c->arena, s->switch_.cases, c);
    }
    end_span = finish_block(p, end);
    s->switch_.end_span = end_span;
    n = vec_len(s->switch_.cases);
    for (i = 0; i < n; i++) {
        SwitchCase *c = &s->switch_.cases[i];
        c->body.span = span_join(c->span, i + 1 < n ? s->switch_.cases[i + 1].span : end_span);
    }
    (void)vec_pop(p->blocks);
    return s;
}

/* I WON'T BE BACK [expr] EOL */
static Stmt *parse_exit(Parser *p) {
    Token kw = p_advance(p);
    Stmt *s = ast_new_stmt(&p->c->arena, STMT_EXIT, kw.span);
    Expr *v;
    if (!p->dialect.new_syntax) {
        p_t1_reject(p, kw.span, "`I WON'T BE BACK`");
        p_recover(p);
        return p_error_stmt(p, kw.span);
    }
    if (p_at_eol(p) || p_kind(p) == TK_SHUT_UP) {
        p_expect_eol(p, "`I WON'T BE BACK`");
        return s;
    }
    v = parse_expr(p, "after `I WON'T BE BACK`");
    if (v->kind == EXPR_ERROR) {
        p_recover(p);
        return p_error_stmt(p, kw.span);
    }
    s->exit_.code = v;
    s->span = span_join(kw.span, p_outer_span(v));
    if (!p_expect_eol(p, "the exit status")) return p_error_stmt(p, s->span);
    return s;
}


/* M3: `GIVE THESE PEOPLE AIR` inside IT'S SHOWTIME, not on the line right
 * after it: E0101 with a fix-it moving the line there (or naming the first
 * one, when main already has an exit status). The caller skips the line. */
static void misplaced_exit_status(Parser *p, const Token *t) {
    DiagEngine *e = &p->c->diag;
    const FuncDecl *f = p->cur_func;
    const char *text = p->src->text;
    uint32_t len = (uint32_t)p->src->len, lo = t->span.lo, hi = t->span.hi, ins = f->open_span.hi;
    Diagnostic *d;
    if (f->returns_value) {
        d = diag_report(e, DIAG_E0101, t->span, "a second `GIVE THESE PEOPLE AIR`");
        diag_primary_label(e, d, "repeated");
        diag_label(e, d, f->returns_span, "first one here");
        return;
    }
    d = diag_report(e, DIAG_E0101, t->span,
                    "the exit status line `GIVE THESE PEOPLE AIR` must come directly after `IT'S SHOWTIME`");
    diag_primary_label(e, d, "too late: statements of `IT'S SHOWTIME` come before it");
    diag_label(e, d, f->open_span, "`IT'S SHOWTIME` is here");
    diag_help(e, d, "move this line up: `IT'S SHOWTIME`, then `GIVE THESE PEOPLE AIR i32`, then the statements");
    /* the fix-it: delete the whole line, insert it after IT'S SHOWTIME's */
    while (lo > 0 && text[lo - 1] != '\n') lo--;
    while (hi < len && text[hi] != '\n') hi++;
    while (ins < len && text[ins] != '\n') ins++;
    if (hi >= len || ins >= len) return; /* no line break to anchor the edit on */
    diag_fixit(e, d, span_make(t->span.file, ins + 1, ins + 1),
               arena_printf(&p->c->arena, "%.*s\n", (int)(hi - lo), text + lo));
    diag_fixit(e, d, span_make(t->span.file, lo, hi + 1), "");
}

/* M4: main's `I NEED YOUR CLOTHES ... args: []str` line inside IT'S
 * SHOWTIME, not in its header (directly after IT'S SHOWTIME): E0101. The
 * caller skips the line. */
static void misplaced_main_args(Parser *p, const Token *t) {
    DiagEngine *e = &p->c->diag;
    const FuncDecl *f = p->cur_func;
    Diagnostic *d;
    if (vec_len(f->params) > 0) {
        d = diag_report(e, DIAG_E0101, t->span, "a second argument line for `IT'S SHOWTIME`");
        diag_primary_label(e, d, "repeated");
        diag_label(e, d, f->params[0].span, "first one here");
        return;
    }
    d = diag_report(e, DIAG_E0101, t->span,
                    "the argument line `I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE` must come directly after "
                    "`IT'S SHOWTIME`");
    diag_primary_label(e, d, "too late: statements of `IT'S SHOWTIME` come before it");
    diag_label(e, d, f->open_span, "`IT'S SHOWTIME` is here");
    diag_help(e, d, "move this line up: `IT'S SHOWTIME`, then `I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE "
                    "args: []str`, then the statements");
}

/* ---- M5: layout attributes and type declarations ----------------------------------- */

static bool is_record_opener(TokenKind k) {
    return k == TK_IM_A_CYBERNETIC_ORGANISM || k == TK_IM_CYBERNETIC_ORGANISM || k == TK_WERE_TWINS;
}
static bool is_record_closer(TokenKind k) {
    return k == TK_LIVING_TISSUE_OVER_A_METAL_ENDOSKELETON || k == TK_SEPARATED_AT_BIRTH;
}
/* The first phrase of a top-level type declaration: a record (struct or
 * union), an enum, a typedef or the I'M A FRIEND OF SARAH CONNOR line. */
static bool is_type_decl_start(TokenKind k) {
    return is_record_opener(k) || k == TK_CRUSH_YOUR_ENEMIES || k == TK_IF_IM_NOT_ME_THEN_WHO_THE_HELL_AM_I ||
           k == TK_IM_A_FRIEND_OF_SARAH_CONNOR;
}
static bool is_type_closer(TokenKind k) { return is_record_closer(k) || k == TK_HEAR_THE_LAMENTATION_OF_THEIR_WOMEN; }

/* What a type declaration is called in messages. */
static const char *type_decl_what(TokenKind k) {
    switch (k) {
    case TK_WERE_TWINS: return "a union declaration (`WE'RE TWINS`)";
    case TK_CRUSH_YOUR_ENEMIES: return "an enum declaration (`CRUSH YOUR ENEMIES`)";
    case TK_IF_IM_NOT_ME_THEN_WHO_THE_HELL_AM_I: return "a typedef (`IF I'M NOT ME THEN WHO THE HELL AM I`)";
    case TK_IM_A_FRIEND_OF_SARAH_CONNOR: return "an opaque record (`I'M A FRIEND OF SARAH CONNOR`)";
    default: return "a struct declaration (`I'M A CYBERNETIC ORGANISM`)";
    }
}

/* Is the cursor at an attribute line (`@packed` / `@align(...)` first on
 * its line)? */
static bool at_attr_line(Parser *p) {
    const Token *t = p_peek(p);
    return p_is_attr_token(t) && (t->flags & TF_LINE_START);
}

static void attrs_init(LayoutAttrs *a) {
    memset(a, 0, sizeof *a);
    a->packed_span = span_none();
    a->align_span = span_none();
}

static bool attrs_any(const LayoutAttrs *a) { return a->packed || a->align != NULL; }

/* E0127 for an attribute written twice (`what`: the attribute). */
static void attr_twice(Parser *p, Span second, Span first, const char *what) {
    DiagEngine *e = &p->c->diag;
    Diagnostic *d = diag_report(e, DIAG_E0127, second, "`%s` written twice before one declaration", what);
    diag_primary_label(e, d, "repeated");
    diag_label(e, d, first, "first one here");
    diag_fixit(e, d, second, "");
}

/* attrs := attr+ (parse_expr.h "M5 GRAMMAR"): every attribute line at the
 * cursor, with the blank and comment lines between them, into *a (which is
 * initialised first). Under --std=t1 each line is E0109 and skipped. A
 * duplicate is E0127 (the first one is kept); `@align` without `(n)` E0101;
 * after this the cursor is at the line the attributes apply to. */
static void parse_attr_lines(Parser *p, LayoutAttrs *a) {
    DiagEngine *e = &p->c->diag;
    attrs_init(a);
    while (at_attr_line(p)) {
        Token at = p_advance(p);
        bool packed = strcmp(at.v.s, "packed") == 0;
        if (!p->dialect.new_syntax) {
            p_t1_reject(p, at.span, packed ? "the layout attribute `@packed`" : "the layout attribute `@align(n)`");
            p_skip_line(p);
        } else if (packed) {
            if (a->packed) {
                attr_twice(p, at.span, a->packed_span, "@packed");
            } else {
                a->packed = true;
                a->packed_span = at.span;
            }
            p_expect_eol(p, "`@packed`");
        } else if (p_kind(p) != TK_LPAREN) {
            const Token *t = p_peek(p);
            if (!already_reported(t->kind)) {
                Diagnostic *d = diag_report(e, DIAG_E0101, p_kind_at_eol(t->kind) ? p_after(at.span) : t->span,
                                            "expected `(` after `@align`, found %s", p_describe(p, t));
                diag_primary_label(e, d, "expected `(n)` here");
                diag_help(e, d, "an alignment attribute is written `@align(16)` (a power of two from 1 to 4096) "
                                "on its own line before the declaration");
            }
            p_skip_line(p);
        } else {
            Token lp = p_advance(p);
            Expr *n = parse_expr(p, "inside `@align(`");
            if (n->kind == EXPR_ERROR) {
                p_skip_line(p);
            } else if (p_kind(p) != TK_RPAREN) {
                const Token *t = p_peek_bracket_recover(p);
                if (!already_reported(t->kind)) {
                    Diagnostic *d = diag_report(e, DIAG_E0113, p_kind_at_eol(t->kind) ? p_after(p->last_span) : t->span,
                                                "expected `)` to close `@align(`, found %s", p_describe(p, t));
                    diag_primary_label(e, d, "expected `)`");
                    diag_label(e, d, lp.span, "`(` opened here");
                    diag_fixit(e, d, p_after(p_outer_span(n)), ")");
                }
                p_skip_line(p);
            } else {
                Token rp = p_advance(p);
                Span sp = span_join(at.span, rp.span);
                if (a->align) {
                    attr_twice(p, sp, a->align_span, "@align");
                } else {
                    a->align = n;
                    a->align_span = sp;
                }
                p_expect_eol(p, "`@align(...)`");
            }
        }
        p_skip_newlines(p);
    }
}

/* E0127 for the attributes in *a that do not apply to the line at the
 * cursor (packed_ok / align_ok: whether they do); those are cleared, so the
 * declaration that follows is parsed (and stored) without them. */
static void check_attrs(Parser *p, LayoutAttrs *a, bool packed_ok, bool align_ok) {
    DiagEngine *e = &p->c->diag;
    const Token *t = p_peek(p);
    const char *found = p_describe(p, t);
    if (a->packed && !packed_ok) {
        Diagnostic *d = diag_report(e, DIAG_E0127, a->packed_span,
                                    "`@packed` must be directly before a record declaration, not %s", found);
        diag_primary_label(e, d, "not followed by a record");
        if (!p_kind_at_eol(t->kind)) diag_label(e, d, t->span, "this is what follows");
        diag_help(e, d, "`@packed` goes on the line before `I'M A CYBERNETIC ORGANISM Name` or `WE'RE TWINS Name`");
        a->packed = false;
        a->packed_span = span_none();
    }
    if (a->align && !align_ok) {
        Diagnostic *d = diag_report(e, DIAG_E0127, a->align_span,
                                    "`@align(n)` must be directly before a record, a record member or a "
                                    "`HEY CHRISTMAS TREE` variable, not %s",
                                    found);
        diag_primary_label(e, d, "applies to nothing here");
        if (!p_kind_at_eol(t->kind)) diag_label(e, d, t->span, "this is what follows");
        if (t->kind == TK_ICE_TO_SEE_YOU)
            diag_note(e, d, span_none(), "a constant has no storage of its own to align");
        a->align = NULL;
        a->align_span = span_none();
    }
}

/* Skip the lines of a record or enum declaration whose opener token is at
 * (or was just before) the cursor, its own line included, counting nested
 * record openers, up to and including its closer; stops without consuming
 * at the end of the file, a top-level opener, a function closer or another
 * top-level declaration (its closer is then missing). Iterative. */
static void skip_type_body(Parser *p, TokenKind opener) {
    bool rec = is_record_opener(opener);
    size_t depth = 0;
    p_skip_line(p);
    for (;;) {
        TokenKind k;
        p_skip_newlines(p);
        k = p_kind(p);
        if (k == TK_EOF || is_toplevel_opener(k) || is_function_closer(k) || k == TK_CRUSH_YOUR_ENEMIES ||
            k == TK_IF_IM_NOT_ME_THEN_WHO_THE_HELL_AM_I || k == TK_IM_A_FRIEND_OF_SARAH_CONNOR)
            return;
        if (rec && is_record_opener(k)) {
            depth++;
        } else if (rec ? is_record_closer(k) : k == TK_HEAR_THE_LAMENTATION_OF_THEIR_WOMEN) {
            if (depth == 0) {
                p_skip_line(p);
                return;
            }
            depth--;
        } else if (!rec && is_record_opener(k)) {
            return;
        }
        p_skip_line(p);
    }
}

/* A type declaration inside a function body (or any type declaration under
 * --std=t1, `top`): E0126 (E0109) once, then its whole declaration is
 * skipped - a record or enum with its body and closer - so the code around
 * it goes on parsing. */
static void reject_type_decl(Parser *p, bool top) {
    const Token *t = p_peek(p);
    TokenKind k = t->kind;
    DiagEngine *e = &p->c->diag;
    if (!p->dialect.new_syntax) {
        p_t1_reject(p, t->span, type_decl_what(k));
    } else if (!top) {
        Diagnostic *d = diag_report(e, DIAG_E0126, t->span, "%s inside a function", type_decl_what(k));
        diag_primary_label(e, d, "not allowed here");
        if (is_record_opener(k) && p_kind_at_eol(p_peek_at(p, 1)->kind))
            diag_note(e, d, span_none(), "a nameless `%s` is an anonymous member only inside a record body",
                      p_phrase(k));
        diag_help(e, d, "records, enums and typedefs are declared at the top level: move it before `IT'S "
                        "SHOWTIME` or between two functions");
    }
    if (is_record_opener(k) || k == TK_CRUSH_YOUR_ENEMIES) skip_type_body(p, k);
    else p_skip_line(p);
}

/* M5 E0104: `close` ends the record / enum body of frame f, but is not its
 * closer (and no enclosing frame takes it): reported with a fix-it, and
 * recovered as if the fix-it had been applied (the body ends here). */
static void wrong_type_closer(Parser *p, const BlockFrame *f, const Token *close) {
    DiagEngine *e = &p->c->diag;
    LineCol lc = p_line_col(p, f->span);
    Diagnostic *d = diag_report(e, DIAG_E0104, close->span, "`%s` cannot close `%s` (opened at %u:%u): expected `%s`",
                                p_phrase(close->kind), p_phrase(f->opener), (unsigned)lc.line, (unsigned)lc.col,
                                p_phrase(f->closer));
    diag_primary_label(e, d, "mismatched closer");
    diag_label(e, d, f->span, "opened here");
    diag_fixit(e, d, close->span, p_phrase(f->closer));
}

static void parse_record_body(Parser *p, RecordDecl *r, const Token *open);

/* An anonymous member: a nameless record opener inside a record body (the
 * cursor at the opener). A named one is E0126 and parsed as anonymous, so
 * the closers still match; deeper than MAX_ANON_DEPTH is E0111 and the
 * whole member is skipped with its closers. `fa`: the attributes before it
 * (E0127: attributes do not apply to anonymous members). */
static void parse_anon_member(Parser *p, RecordDecl *outer, const LayoutAttrs *fa) {
    DiagEngine *e = &p->c->diag;
    Token open;
    RecordDecl *ar;
    FieldDecl f;
    TokenKind after = p_peek_at(p, 1)->kind;
    /* a named opener is E0126 below, which covers its attributes too */
    if (attrs_any(fa) && after != TK_IDENT && !keyword_is_soft(after)) {
        Span at = fa->packed ? fa->packed_span : fa->align_span;
        Diagnostic *d = diag_report(e, DIAG_E0127, at, "attributes do not apply to an anonymous member");
        diag_primary_label(e, d, "followed by the anonymous `%s`", p_phrase(p_kind(p)));
        diag_help(e, d, "align one of its members instead (`@align(n)` before a member line), or make it a "
                        "named record");
    }
    if (outer->depth + 1 > MAX_ANON_DEPTH) {
        Token t = *p_peek(p);
        Diagnostic *d = diag_report(e, DIAG_E0111, t.span,
                                    "anonymous members nested too deeply (more than %u levels)",
                                    (unsigned)MAX_ANON_DEPTH);
        diag_primary_label(e, d, "this member is not checked");
        diag_help(e, d, "declare the inner part as a named record and use it as a member type");
        skip_type_body(p, t.kind);
        return;
    }
    open = p_advance(p);
    ar = ARENA_NEW(&p->c->arena, RecordDecl);
    ar->is_union = open.kind == TK_WERE_TWINS;
    ar->opener = open.kind;
    ar->open_span = open.span;
    ar->extern_span = span_none();
    ar->close_span = span_none();
    ar->depth = outer->depth + 1;
    attrs_init(&ar->attrs);
    memset(&f, 0, sizeof f);
    f.span = open.span;
    f.colon_span = span_none();
    attrs_init(&f.attrs);
    if (p_kind(p) == TK_IDENT || keyword_is_soft(p_kind(p))) {
        Ident name;
        Diagnostic *d;
        (void)p_parse_name(p, open.kind, open.span, &name);
        d = diag_report(e, DIAG_E0126, span_join(open.span, name.span),
                        "a record declaration inside a record body (`%s %s`)", p_phrase(open.kind), name.name);
        diag_primary_label(e, d, "records are declared at the top level only");
        diag_help(e, d, "drop the name for an anonymous member, or declare `%s` at the top level and add a member "
                        "`HEY CHRISTMAS TREE x: %s`",
                  name.name, name.name);
        diag_fixit(e, d, span_make(open.span.file, open.span.hi, name.span.hi), "");
    }
    p_expect_eol(p, arena_printf(&p->c->arena, "`%s`", p_phrase(open.kind)));
    parse_record_body(p, ar, &open);
    f.anon = ar;
    vec_push(&p->c->arena, outer->fields, f);
}

/* member := HEY CHRISTMAS TREE name ':' type EOL (the cursor at HEY
 * CHRISTMAS TREE). No `: type` is E0123 (the line is dropped); a same-line
 * initialiser E0123 (parsed and dropped, the typed member kept). Returns
 * true when the line got an error of its own (so a two-line initialiser
 * after it is not reported again). */
static bool parse_member_line(Parser *p, RecordDecl *r, const LayoutAttrs *fa) {
    DiagEngine *e = &p->c->diag;
    Token kw = p_advance(p);
    FieldDecl f;
    const Token *t;
    Diagnostic *d;
    memset(&f, 0, sizeof f);
    f.attrs = *fa;
    f.colon_span = span_none();
    if (!p_parse_name(p, kw.kind, kw.span, &f.name)) {
        p_skip_line(p);
        return true;
    }
    f.span = span_join(kw.span, f.name.span);
    t = p_peek(p);
    if (t->kind != TK_COLON) {
        if (already_reported(t->kind)) {
            p_skip_line(p);
            return true;
        }
        d = diag_report(e, DIAG_E0123, p_kind_at_eol(t->kind) ? p_after(f.name.span) : t->span,
                        "the record member `%s` needs a type", f.name.name);
        diag_primary_label(e, d, "expected `: T` here");
        if (t->kind == TK_YOU_SET_US_UP)
            diag_note(e, d, span_none(), "record members have no initialiser: every field starts as the zero value "
                                         "unless a composite literal (`Point{x: 1}`) sets it");
        diag_help(e, d, "a member is written `HEY CHRISTMAS TREE %s: T`, with any value type T (`i32`, `*Node`, "
                        "`[4]u8`, ...)",
                  f.name.name);
        p_skip_line(p);
        return true;
    }
    f.colon_span = p_advance(p).span;
    f.type = parse_type(p);
    if (!f.type) {
        p_skip_line(p);
        return true;
    }
    f.span = span_join(f.span, f.type->span);
    vec_push(&p->c->arena, r->fields, f);
    t = p_peek(p);
    if (t->kind == TK_YOU_SET_US_UP) {
        Token set = p_advance(p);
        Expr *x;
        d = diag_report(e, DIAG_E0123, set.span, "the record member `%s` cannot have an initialiser", f.name.name);
        diag_primary_label(e, d, "record members have no initialiser");
        diag_note(e, d, span_none(), "every field starts as the zero value of its type");
        diag_help(e, d, "set the value where a record is made: `%s{%s: ...}`, or assign it afterwards",
                  r->name.name ? r->name.name : "T", f.name.name);
        x = parse_expr(p, "after `YOU SET US UP`");
        if (x->kind == EXPR_ERROR) p_skip_line(p);
        else p_expect_eol(p, "the initial value");
        return true;
    }
    p_expect_eol(p, "the member's type");
    return false;
}

/* E0124 for a line that is not a member line inside a record body; a block
 * opener there (an if, a loop, a switch) is skipped with its whole block, so
 * the record's own closer still matches. */
static void not_a_member_line(Parser *p, const RecordDecl *r) {
    DiagEngine *e = &p->c->diag;
    const Token *t = p_peek(p);
    TokenKind k = t->kind;
    if (!already_reported(k)) {
        Diagnostic *d = diag_report(e, DIAG_E0124, t->span, "expected a member line in the body of `%s`, found %s",
                                    r->name.name ? r->name.name : p_phrase(r->opener), p_describe(p, t));
        diag_primary_label(e, d, "not a member");
        if (k == TK_ICE_TO_SEE_YOU)
            diag_note(e, d, span_none(), "records have no constants; declare `ICE TO SEE YOU` at the top level");
        diag_help(e, d, "a record body holds member lines `HEY CHRISTMAS TREE name: T`, anonymous `WE'RE TWINS` / "
                        "`I'M A CYBERNETIC ORGANISM` members and `@align(n)` lines before members");
    }
    if (is_body_opener(k)) {
        size_t depth = 0;
        p_skip_line(p);
        for (;;) {
            TokenKind c;
            p_skip_newlines(p);
            c = p_kind(p);
            if (c == TK_EOF || is_toplevel_opener(c) || is_type_decl_start(c) || is_type_closer(c) ||
                is_function_closer(c))
                return;
            if (is_body_opener(c)) {
                depth++;
            } else if (c == TK_YOU_HAVE_NO_RESPECT_FOR_LOGIC || c == TK_CHILL || c == TK_DO_IT_AGAIN ||
                       c == TK_STOP_WHINING) {
                if (depth == 0) {
                    p_skip_line(p);
                    return;
                }
                depth--;
            }
            p_skip_line(p);
        }
    }
    p_skip_line(p);
}

/* body := (member | anon | fattr member | EOL)* closer, for the record r
 * opened by `open` (its opener line already consumed). The body's
 * BlockFrame expects the record's own closer: a closer of an enclosing
 * record frame ends this one with E0103 (unwinding, not consumed), the other
 * record or enum closer is E0104 and recovered as this one's; the end of the
 * file, a top-level opener or another top-level declaration is E0103.
 * Recursion only through anonymous members (MAX_ANON_DEPTH). */
static void parse_record_body(Parser *p, RecordDecl *r, const Token *open) {
    DiagEngine *e = &p->c->diag;
    bool prev_reported = false;
    push_frame(p, open->kind, open->span);
    for (;;) {
        BlockFrame *f;
        const Token *t;
        TokenKind k;
        LayoutAttrs fa;
        p_skip_newlines(p);
        if (diag_should_stop(e)) break;
        f = &vec_last(p->blocks);
        t = p_peek(p);
        k = t->kind;
        if (k == f->closer) {
            Token close = p_advance(p);
            r->close_span = close.span;
            p_expect_eol(p, arena_printf(&p->c->arena, "`%s`", p_phrase(close.kind)));
            break;
        }
        if ((k == TK_CRUSH_YOUR_ENEMIES || k == TK_IF_IM_NOT_ME_THEN_WHO_THE_HELL_AM_I ||
             k == TK_IM_A_FRIEND_OF_SARAH_CONNOR) &&
            p_line_col(p, t->span).col > 1) {
            /* an INDENTED enum, typedef or opaque record line inside the
             * body: declared in the wrong place (E0126, like a named record
             * opener here), skipped with its body; the record goes on (at
             * column 1 it is the next top-level declaration, and this
             * body's closer is missing: E0103 below) */
            Diagnostic *d = diag_report(e, DIAG_E0126, t->span, "%s inside a record body", type_decl_what(k));
            diag_primary_label(e, d, "records hold member lines only");
            diag_help(e, d, "records, enums and typedefs are declared at the top level: move it before or after "
                            "the record");
            if (k == TK_CRUSH_YOUR_ENEMIES) skip_type_body(p, k);
            else p_skip_line(p);
            prev_reported = false;
            continue;
        }
        if (k == TK_EOF || is_toplevel_opener(k) || k == TK_CRUSH_YOUR_ENEMIES ||
            k == TK_IF_IM_NOT_ME_THEN_WHO_THE_HELL_AM_I || k == TK_IM_A_FRIEND_OF_SARAH_CONNOR) {
            p_report_unclosed(p, f->opener, f->span, f->closer, t);
            break;
        }
        if (is_type_closer(k)) {
            Token close;
            if (enclosing_accepts(p, k)) {
                p_report_unclosed(p, f->opener, f->span, f->closer, t);
                break;
            }
            wrong_type_closer(p, f, t);
            close = p_advance(p);
            r->close_span = close.span;
            p_skip_line(p);
            break;
        }
        attrs_init(&fa);
        if (at_attr_line(p)) {
            parse_attr_lines(p, &fa);
            if (diag_should_stop(e)) break;
            k = p_kind(p);
            /* only `@align` before a member line; @packed never applies to a
             * member, and an anonymous member reports its own E0127 (an
             * indented type declaration its own E0126, below) */
            if ((k == TK_CRUSH_YOUR_ENEMIES || k == TK_IF_IM_NOT_ME_THEN_WHO_THE_HELL_AM_I ||
                 k == TK_IM_A_FRIEND_OF_SARAH_CONNOR) &&
                p_line_col(p, p_peek(p)->span).col > 1)
                continue;
            if (!is_record_opener(k)) {
                check_attrs(p, &fa, false, k == TK_HEY_CHRISTMAS_TREE);
                if (k != TK_HEY_CHRISTMAS_TREE) continue; /* the line is handled on its own */
            }
        }
        if (k == TK_HEY_CHRISTMAS_TREE) {
            prev_reported = parse_member_line(p, r, &fa);
            continue;
        }
        if (is_record_opener(k)) {
            parse_anon_member(p, r, &fa);
            prev_reported = false;
            continue;
        }
        if (k == TK_YOU_SET_US_UP) {
            /* a two-line initialiser after a member line */
            Token set = p_advance(p);
            if (!prev_reported) {
                const FieldDecl *last = vec_len(r->fields) ? &vec_last(r->fields) : NULL;
                const char *fname = last && last->name.name ? last->name.name : "x";
                Diagnostic *d = diag_report(e, DIAG_E0123, set.span, "record members cannot have an initialiser");
                diag_primary_label(e, d, "no initialiser in a record body");
                diag_note(e, d, span_none(), "every field starts as the zero value of its type");
                diag_help(e, d, "set the value where a record is made (`%s{%s: ...}`), or assign it afterwards",
                          r->name.name ? r->name.name : "T", fname);
            }
            if (!p_at_eol(p)) {
                Expr *x = parse_expr(p, "after `YOU SET US UP`");
                if (x->kind != EXPR_ERROR) {
                    p_expect_eol(p, "the initial value");
                    prev_reported = true;
                    continue;
                }
            }
            p_skip_line(p);
            prev_reported = true;
            continue;
        }
        prev_reported = false;
        if ((k == TK_IDENT || k == TK_ERROR) && p_try_phrase_typo(p)) continue;
        not_a_member_line(p, r);
    }
    (void)vec_pop(p->blocks);
}

/* record := (I'M A CYBERNETIC ORGANISM | I'M CYBERNETIC ORGANISM | WE'RE
 * TWINS) name EOL body closer EOL at the top level: a DECL_RECORD in
 * AstModule.types (not stored when the name is missing: E0107, the body is
 * still parsed so its closer matches). */
static void parse_record_decl(Parser *p, const LayoutAttrs *attrs) {
    Token open = p_advance(p);
    Decl *d = ast_new_decl(&p->c->arena, DECL_RECORD, open.span);
    RecordDecl *r = &d->record;
    bool named;
    r->is_union = open.kind == TK_WERE_TWINS;
    r->opener = open.kind;
    r->open_span = open.span;
    r->extern_span = span_none();
    r->close_span = span_none();
    r->attrs = *attrs;
    named = p_parse_name(p, open.kind, open.span, &r->name);
    if (named) {
        d->span = span_join(open.span, r->name.span);
        p_expect_eol(p, r->is_union ? "the union's name" : "the struct's name");
    } else {
        r->name.name = NULL;
        p_skip_line(p);
    }
    parse_record_body(p, r, &open);
    if (named) vec_push(&p->c->arena, p->m->types, d);
}

static void parse_enum_decl(Parser *p);
static void parse_typedef_decl(Parser *p);

/* opaque := I'M A FRIEND OF SARAH CONNOR (I'M A CYBERNETIC ORGANISM | I'M
 * CYBERNETIC ORGANISM | WE'RE TWINS) name EOL: one line, no body, no closer.
 * An enum or typedef after the extern phrase is E0130 (only records are
 * opaque; the declaration is still read); every other form is E0199 (M6)
 * and skips the line. */

static void parse_opaque_decl(Parser *p) {
    Token ex = p_advance(p), open;
    Decl *d;
    RecordDecl *r;
    if (p_kind(p) == TK_CRUSH_YOUR_ENEMIES || p_kind(p) == TK_IF_IM_NOT_ME_THEN_WHO_THE_HELL_AM_I) {
        /* M5: not an extern (M6) and never planned: only records are opaque */
        TokenKind k = p_kind(p);
        DiagEngine *e = &p->c->diag;
        Diagnostic *dg = diag_report(e, DIAG_E0130, span_join(ex.span, p_peek(p)->span), "%s cannot be opaque",
                                     k == TK_CRUSH_YOUR_ENEMIES ? "an enum" : "a typedef");
        diag_primary_label(e, dg, "only a record or a union can be declared without a body");
        if (k == TK_CRUSH_YOUR_ENEMIES)
            diag_help(e, dg, "declare the enum with its members, or use an opaque record: `I'M A FRIEND OF SARAH "
                             "CONNOR I'M A CYBERNETIC ORGANISM Name`");
        else
            diag_help(e, dg, "drop `I'M A FRIEND OF SARAH CONNOR`: a typedef is just another name for its type, and "
                             "may name an opaque record");
        diag_fixit(e, dg, span_make(ex.span.file, ex.span.lo, p_peek(p)->span.lo), "");
        /* the declaration itself is still read, so its body is consumed */
        if (k == TK_CRUSH_YOUR_ENEMIES) parse_enum_decl(p);
        else parse_typedef_decl(p);
        return;
    }
    if (!is_record_opener(p_kind(p))) {
        Span at = p_at_eol(p) ? ex.span : span_join(ex.span, p_peek(p)->span);
        p_unsupported(p, at, "extern functions and variables (`I'M A FRIEND OF SARAH CONNOR` before anything but a "
                             "record opener)",
                      "M6");
        p_skip_line(p);
        return;
    }
    open = p_advance(p);
    d = ast_new_decl(&p->c->arena, DECL_RECORD, span_join(ex.span, open.span));
    r = &d->record;
    r->is_union = open.kind == TK_WERE_TWINS;
    r->opaque = true;
    r->opener = open.kind;
    r->open_span = open.span;
    r->extern_span = ex.span;
    r->close_span = span_none();
    attrs_init(&r->attrs);
    if (!p_parse_name(p, open.kind, open.span, &r->name)) {
        p_skip_line(p);
        return;
    }
    d->span = span_join(ex.span, r->name.span);
    p_expect_eol(p, "the opaque record's name");
    vec_push(&p->c->arena, p->m->types, d);
}

static bool accept_enum_closer(TokenKind k) { return k == TK_HEAR_THE_LAMENTATION_OF_THEIR_WOMEN; }

/* emember := mname [YOU SET US UP expr] EOL (the cursor at the line's first
 * token, which is not a closer): mname is a member word (p_member_word: an
 * identifier, CHILL / BULLSHIT, or the first word of a phrase). Anything
 * else is E0125. */
static void parse_enum_member(Parser *p, EnumDecl *en) {
    DiagEngine *e = &p->c->diag;
    const Token *t = p_peek(p);
    EnumMember m;
    Diagnostic *d;
    memset(&m, 0, sizeof m);
    m.set_span = span_none();
    if (!p_member_word(p, &m.name)) {
        if (!already_reported(t->kind)) {
            d = diag_report(e, DIAG_E0125, t->span, "expected an enum member name, found %s", p_describe(p, t));
            diag_primary_label(e, d, "not a member name");
            if (p_is_phrase(t->kind))
                diag_note(e, d, span_none(), "`%s` is an Arnold phrase; a member name is a single word",
                          p_phrase(t->kind));
            diag_help(e, d, "an enum body has one member per line: `NAME` or `NAME YOU SET US UP value`");
        }
        p_skip_line(p);
        return;
    }
    m.span = m.name.span;
    t = p_peek(p);
    if (t->kind == TK_YOU_SET_US_UP) {
        Token set = p_advance(p);
        m.set_span = set.span;
        m.value = parse_expr(p, "after `YOU SET US UP`");
        if (m.value->kind == EXPR_ERROR) {
            p_skip_line(p);
        } else {
            m.span = span_join(m.span, p_outer_span(m.value));
            p_expect_eol(p, "the member's value");
        }
        vec_push(&p->c->arena, en->members, m);
        return;
    }
    vec_push(&p->c->arena, en->members, m);
    if (p_kind_at_eol(t->kind) || t->kind == TK_SHUT_UP) {
        p_expect_eol(p, "the member name");
        return;
    }
    if (!already_reported(t->kind)) {
        d = diag_report(e, DIAG_E0125, t->span,
                        "expected end of line or `YOU SET US UP` after the enum member `%s`, found %s", m.name.name,
                        p_describe(p, t));
        diag_primary_label(e, d, "unexpected here");
        diag_help(e, d, "an enum body has one member per line: `NAME` or `NAME YOU SET US UP value`");
    }
    p_skip_line(p);
}

/* enum := CRUSH YOUR ENEMIES name [':' type] EOL emember*
 *         HEAR THE LAMENTATION OF THEIR WOMEN EOL
 * A DECL_ENUM in AstModule.types (not stored without a name). */
static void parse_enum_decl(Parser *p) {
    DiagEngine *e = &p->c->diag;
    Token open = p_advance(p);
    Decl *d = ast_new_decl(&p->c->arena, DECL_ENUM, open.span);
    EnumDecl *en = &d->enum_;
    bool named;
    en->open_span = open.span;
    en->close_span = span_none();
    en->colon_span = span_none();
    named = p_parse_name(p, open.kind, open.span, &en->name);
    if (!named) {
        p_skip_line(p);
    } else {
        d->span = span_join(open.span, en->name.span);
        if (p_kind(p) == TK_COLON) {
            en->colon_span = p_advance(p).span;
            en->base = parse_type(p);
            if (!en->base) p_skip_line(p);
            else {
                d->span = span_join(d->span, en->base->span);
                p_expect_eol(p, "the enum's base type");
            }
        } else {
            p_expect_eol(p, "the enum's name");
        }
    }
    push_frame(p, open.kind, open.span);
    for (;;) {
        const Token *t;
        TokenKind k;
        BlockFrame *f;
        p_skip_newlines(p);
        if (diag_should_stop(e)) break;
        f = &vec_last(p->blocks);
        t = p_peek(p);
        k = t->kind;
        if (k == f->closer) {
            Token close = p_advance(p);
            en->close_span = close.span;
            p_expect_eol(p, "`HEAR THE LAMENTATION OF THEIR WOMEN`");
            break;
        }
        if (k == TK_EOF || is_toplevel_opener(k) || is_type_decl_start(k)) {
            p_report_unclosed(p, f->opener, f->span, f->closer, t);
            break;
        }
        if (is_record_closer(k)) {
            wrong_type_closer(p, f, t);
            en->close_span = p_advance(p).span;
            p_skip_line(p);
            break;
        }
        if (at_attr_line(p)) {
            LayoutAttrs a;
            parse_attr_lines(p, &a);
            check_attrs(p, &a, false, false);
            continue;
        }
        /* `HEAR THE LAMENTATION OF THEIR WOMAN`: a misspelt closer (one
         * member per line, so a line of several words is never a member) */
        if ((k == TK_IDENT || k == TK_ERROR) && (p_peek_at(p, 1)->kind == TK_IDENT || p_peek_at(p, 1)->kind == TK_ERROR) &&
            p_phrase_typo_if(p, accept_enum_closer))
            continue;
        parse_enum_member(p, en);
    }
    (void)vec_pop(p->blocks);
    if (named) vec_push(&p->c->arena, p->m->types, d);
}

/* typedef := IF I'M NOT ME THEN WHO THE HELL AM I name ':' type EOL
 * (no `: type`: E0114). A DECL_TYPEDEF in AstModule.types. */
static void parse_typedef_decl(Parser *p) {
    DiagEngine *e = &p->c->diag;
    Token kw = p_advance(p);
    Decl *d = ast_new_decl(&p->c->arena, DECL_TYPEDEF, kw.span);
    TypedefDecl *td = &d->typedef_;
    const Token *t;
    td->kw_span = kw.span;
    td->colon_span = span_none();
    if (!p_parse_name(p, kw.kind, kw.span, &td->name)) {
        p_skip_line(p);
        return;
    }
    d->span = span_join(kw.span, td->name.span);
    t = p_peek(p);
    if (t->kind != TK_COLON) {
        if (!already_reported(t->kind)) {
            Diagnostic *dg = diag_report(e, DIAG_E0114, p_kind_at_eol(t->kind) ? p_after(td->name.span) : t->span,
                                         "expected `:` and the aliased type after `IF I'M NOT ME THEN WHO THE HELL "
                                         "AM I %s`, found %s",
                                         td->name.name, p_describe(p, t));
            diag_primary_label(e, dg, "expected `: T` here");
            diag_help(e, dg, "a typedef is written `IF I'M NOT ME THEN WHO THE HELL AM I %s: <type>`, e.g. `%s: "
                             "*Node` or `%s: fn(i32) void`",
                      td->name.name, td->name.name, td->name.name);
        }
        p_skip_line(p);
        return;
    }
    td->colon_span = p_advance(p).span;
    td->target = parse_type(p);
    if (!td->target) {
        p_skip_line(p);
        return;
    }
    d->span = span_join(d->span, td->target->span);
    p_expect_eol(p, "the aliased type");
    vec_push(&p->c->arena, p->m->types, d);
}

/* A top-level type declaration at the cursor (is_type_decl_start), with the
 * attribute lines before it (already checked by check_attrs: only a record
 * keeps any). */
static void parse_type_decl(Parser *p, const LayoutAttrs *attrs) {
    TokenKind k = p_kind(p);
    if (!p->dialect.new_syntax) {
        reject_type_decl(p, true);
        return;
    }
    if (is_record_opener(k)) parse_record_decl(p, attrs);
    else if (k == TK_CRUSH_YOUR_ENEMIES) parse_enum_decl(p);
    else if (k == TK_IF_IM_NOT_ME_THEN_WHO_THE_HELL_AM_I) parse_typedef_decl(p);
    else parse_opaque_decl(p);
}

/* M5: attribute lines inside a function body (the cursor at the first):
 * `@align(n)` applies to a local HEY CHRISTMAS TREE (VarDecl.attrs);
 * anything else after them is E0127, and the line itself is parsed by the
 * block loop as usual. Returns the declaration, or NULL. */
static Stmt *parse_local_attrs(Parser *p) {
    LayoutAttrs a;
    TokenKind k;
    parse_attr_lines(p, &a);
    k = p_kind(p);
    /* before a type declaration, which is E0126 here itself: the
     * attributes go with it (one cause, one error) */
    if (!is_type_decl_start(k)) check_attrs(p, &a, false, k == TK_HEY_CHRISTMAS_TREE);
    if (k == TK_HEY_CHRISTMAS_TREE) {
        Stmt *s = parse_decl(p);
        if (s->kind == STMT_DECL) s->decl.attrs = a;
        return s;
    }
    return NULL;
}

/* One statement inside a block; the current token is not a closer of this
 * or an enclosing block. Returns the statement, or NULL when nothing is to
 * be recorded (a phrase typo was rewritten, or a comment was skipped: the
 * caller re-dispatches). */
static Stmt *parse_stmt(Parser *p) {
    const Token *t = p_peek(p);
    Span span = t->span;
    DiagEngine *e = &p->c->diag;
    Diagnostic *d;
    switch (t->kind) {
    case TK_HEY_CHRISTMAS_TREE:
        return parse_decl(p);
    case TK_TALK_TO_THE_HAND:
    case TK_WHISPER_TO_THE_HAND:
    case TK_DILLON_YOU_SON_OF_A_BITCH:
        return parse_print(p);
    case TK_GET_TO_THE_CHOPPER:
        return parse_assign(p);
    case TK_ITS_TURBO_TIME:
    case TK_HELL_LIVE:
        return parse_incdec(p);
    case TK_BECAUSE_IM_GOING_TO_SAY_PLEASE:
        return parse_if(p);
    case TK_STICK_AROUND:
        return parse_while(p, NULL);
    /* M3 */
    case TK_ICE_TO_SEE_YOU:
        return parse_decl(p);
    case TK_TWO_WEEKS:
        return parse_for(p, NULL);
    case TK_COME_ON_DO_IT:
        return parse_do(p, NULL);
    case TK_GET_OUT:
    case TK_DONT_DISTURB_MY_FRIEND_HES_DEAD_TIRED:
        return parse_jump(p);
    case TK_LETS_PARTY:
        return parse_label(p);
    case TK_WHO_IS_YOUR_DADDY_AND_WHAT_DOES_HE_DO:
        return parse_switch(p);
    case TK_I_WONT_BE_BACK:
        return parse_exit(p);
    case TK_ONE_MORE_REP:
        d = diag_report(e, DIAG_E0101, span, "`ONE MORE REP` must follow the condition on a `STICK AROUND` line");
        diag_primary_label(e, d, "not a statement on its own");
        diag_help(e, d, "write `STICK AROUND cond ONE MORE REP i GET UP 1` on one line");
        break;
    case TK_DO_IT_NOW:
    case TK_GET_YOUR_ASS_TO_MARS:
        return parse_call_stmt(p);
    case TK_ILL_BE_BACK:
        return parse_return(p);
    case TK_SHUT_UP: {
        /* a comment line (normally skipped by p_skip_newlines already) */
        Token c = p_advance(p);
        if (!p->dialect.new_syntax) p_t1_reject(p, c.span, "the `SHUT UP` comment (use `//`)");
        p_skip_line(p);
        return NULL;
    }
    case TK_WHAT_THE_FUCK_DID_I_DO_WRONG:
        p_unsupported(p, span, "panic statements (`WHAT THE FUCK DID I DO WRONG`)", "M7");
        break;
    case TK_YOUVE_JUST_BEEN_ERASED: /* M4 */
        return parse_free(p);
    /* M5: type declarations are top-level only (E0126; t1: E0109) */
    case TK_IM_A_CYBERNETIC_ORGANISM:
    case TK_IM_CYBERNETIC_ORGANISM:
    case TK_WERE_TWINS:
    case TK_CRUSH_YOUR_ENEMIES:
    case TK_IF_IM_NOT_ME_THEN_WHO_THE_HELL_AM_I:
    case TK_IM_A_FRIEND_OF_SARAH_CONNOR:
        reject_type_decl(p, false);
        return NULL;
    case TK_LIVING_TISSUE_OVER_A_METAL_ENDOSKELETON:
    case TK_SEPARATED_AT_BIRTH:
    case TK_HEAR_THE_LAMENTATION_OF_THEIR_WOMEN:
        d = diag_report(e, DIAG_E0104, span, "`%s` does not close any open block", p_phrase(t->kind));
        diag_primary_label(e, d, "no %s is open here",
                           t->kind == TK_HEAR_THE_LAMENTATION_OF_THEIR_WOMEN ? "enum" : "record");
        break;
    case TK_INTRINSIC:
        if (p_is_attr_token(t) && (t->flags & TF_LINE_START)) return parse_local_attrs(p); /* M5 */
        if (p_try_phrase_typo(p)) return NULL;
        p_unknown_line(p, "a statement");
        break;
    case TK_I_WANT_TO_ASK_YOU_A_BUNCH_OF_QUESTIONS_AND_I_WANT_TO_HAVE_THEM_ANSWERED_IMMEDIATELY:
        d = diag_report(e, DIAG_E0101, span, "reading a number needs `DO IT NOW` on the line before");
        diag_primary_label(e, d, "not a statement on its own");
        diag_help(e, d, "write `GET YOUR ASS TO MARS <variable>`, then `DO IT NOW`, then this line");
        break;
    case TK_YOU_SET_US_UP:
        d = diag_report(e, DIAG_E0101, span, "`YOU SET US UP` must be on the line right after `HEY CHRISTMAS TREE <name>`");
        diag_primary_label(e, d, "no declaration to initialise");
        break;
    case TK_GIVE_THESE_PEOPLE_AIR:
        if (p->dialect.new_syntax && p->cur_func && p->cur_func->header == FUNC_HEADER_MAIN) {
            misplaced_exit_status(p, t);
            break;
        }
        /* fall through */
    case TK_I_NEED_YOUR_CLOTHES_YOUR_BOOTS_AND_YOUR_MOTORCYCLE:
        if (t->kind == TK_I_NEED_YOUR_CLOTHES_YOUR_BOOTS_AND_YOUR_MOTORCYCLE && p->dialect.new_syntax && p->cur_func &&
            p->cur_func->header == FUNC_HEADER_MAIN) {
            misplaced_main_args(p, t);
            break;
        }
        d = diag_report(e, DIAG_E0101, span,
                        "`%s` is only valid in a method header, right after `LISTEN TO ME VERY CAREFULLY <name>`",
                        p_phrase(t->kind));
        diag_primary_label(e, d, "not a statement");
        break;
    case TK_ERROR:
        /* reported by the lexer; a rejected apostrophe word may still be a
         * phrase typo to recover from (`I'LL BE BAK x`) */
        if (p_try_phrase_typo(p)) return NULL;
        break;
    default:
        if (tk_is_keyword(t->kind) && (kw_class(t->kind) == KC_BINOP || t->kind == TK_HERE_IS_MY_INVITATION)) {
            d = diag_report(e, DIAG_E0101, span, "`%s` is only valid inside a `GET TO THE CHOPPER` chain",
                            p_phrase(t->kind));
            diag_primary_label(e, d, "no chain is open here");
            break;
        }
        if (p_try_phrase_typo(p)) return NULL;
        p_unknown_line(p, "a statement");
        break;
    }
    p_recover(p);
    return p_error_stmt(p, span);
}

/* ---- top level -------------------------------------------------------------------- */

/* The rest of a GIVE THESE PEOPLE AIR (consumed, `rt`) up to the end of its
 * line: nothing (int; main: int too), or a type (M3; E0109 under t1). */
static void parse_return_type(Parser *p, FuncDecl *f, const Token *rt) {
    TypeExpr *ty;
    if (p_at_eol(p) || p_kind(p) == TK_SHUT_UP || already_reported(p_kind(p))) {
        p_expect_eol(p, "`GIVE THESE PEOPLE AIR`");
        return;
    }
    if (!p->dialect.new_syntax) {
        p_t1_reject(p, p_peek(p)->span, "a return type (`GIVE THESE PEOPLE AIR i64`)");
        p_skip_line(p);
        return;
    }
    ty = parse_type(p);
    if (!ty) {
        p_skip_line(p);
        return;
    }
    f->ret_type = ty;
    f->returns_span = span_join(rt->span, ty->span);
    p_expect_eol(p, "the return type");
}

/* A second GIVE THESE PEOPLE AIR in one header. */
static void second_give(Parser *p, const FuncDecl *f, const Token *rt) {
    DiagEngine *e = &p->c->diag;
    Diagnostic *d = diag_report(e, DIAG_E0101, rt->span, "a second `GIVE THESE PEOPLE AIR`");
    diag_primary_label(e, d, "repeated");
    diag_label(e, d, f->returns_span, "first one here");
}

/* The rest of an `I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE` line
 * (consumed, `pt`): name [':' type] EOL, into `prm` (typed parameters are
 * M3, E0109 under --std=t1). Returns false when the name is missing (the
 * line is skipped, no parameter). */
static bool parse_param_line(Parser *p, const Token *pt, Param *prm) {
    memset(prm, 0, sizeof *prm);
    prm->span = pt->span;
    if (!p_parse_name(p, pt->kind, pt->span, &prm->name)) {
        p_skip_line(p);
        return false;
    }
    prm->span = span_join(pt->span, prm->name.span);
    if (p_kind(p) == TK_COLON) {
        /* M3: a typed parameter line */
        if (!p->dialect.new_syntax) {
            p_t1_reject(p, p_peek(p)->span, "a typed parameter (`I NEED YOUR CLOTHES ... x: i32`)");
            p_skip_line(p);
        } else {
            p_advance(p);
            prm->type = parse_type(p);
            if (!prm->type) {
                p_skip_line(p);
            } else {
                prm->span = span_join(prm->span, prm->type->span);
                p_expect_eol(p, "the parameter type");
            }
        }
    } else {
        p_expect_eol(p, "the parameter name");
    }
    return true;
}

/* IT'S SHOWTIME EOL hdr* stmt* YOU HAVE BEEN TERMINATED, hdr := GIVE THESE
 * PEOPLE AIR [type] EOL (M3: an exit status; sema: i32 only, E0309) | I NEED
 * YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE name [':' type] EOL (M4: the
 * program arguments; sema: `[]str`, E0339), at most one of each, in either
 * order (decision (l)). */
static void parse_main(Parser *p) {
    Token open = p_advance(p);
    Decl *decl = ast_new_decl(&p->c->arena, DECL_MAIN, open.span);
    FuncDecl *f = &decl->func;
    BlockEnd end;

    f->name.name = NULL;
    f->name.span = open.span;
    f->open_span = open.span;
    f->header = FUNC_HEADER_MAIN;
    vec_push(&p->c->arena, p->m->decls, decl);
    p_expect_eol(p, "`IT'S SHOWTIME`");
    {
        for (;;) {
            TokenKind k;
            p_skip_newlines(p);
            k = p_kind(p);
            if (k == TK_I_NEED_YOUR_CLOTHES_YOUR_BOOTS_AND_YOUR_MOTORCYCLE) {
                Token pt = p_advance(p);
                Param prm;
                if (!p->dialect.new_syntax) {
                    p_t1_reject(p, pt.span,
                                "program arguments for `IT'S SHOWTIME` (`I NEED YOUR CLOTHES YOUR BOOTS AND YOUR "
                                "MOTORCYCLE args: []str`)");
                    p_skip_line(p);
                    continue;
                }
                if (vec_len(f->params) > 0) {
                    Diagnostic *d = diag_report(&p->c->diag, DIAG_E0101, pt.span,
                                                "a second argument line for `IT'S SHOWTIME`");
                    diag_primary_label(&p->c->diag, d, "repeated");
                    diag_label(&p->c->diag, d, f->params[0].span, "first one here");
                    diag_help(&p->c->diag, d, "the program's arguments are one `[]str`: `args[0]` is the program "
                                              "path, `args[1]` the first argument");
                    p_skip_line(p);
                    continue;
                }
                if (parse_param_line(p, &pt, &prm)) vec_push(&p->c->arena, f->params, prm);
                continue;
            }
            if (k == TK_GIVE_THESE_PEOPLE_AIR) {
                Token rt = p_advance(p);
                if (f->returns_value) {
                    second_give(p, f, &rt);
                    p_skip_line(p);
                    continue;
                }
                if (!p->dialect.new_syntax) {
                    p_t1_reject(p, rt.span, "an exit status for `IT'S SHOWTIME` (`GIVE THESE PEOPLE AIR i32`)");
                    p_skip_line(p);
                    continue;
                }
                f->returns_value = true;
                f->returns_span = rt.span;
                parse_return_type(p, f, &rt);
                continue;
            }
            break;
        }
    }
    push_frame(p, TK_ITS_SHOWTIME, open.span);
    p->cur_func = f;
    end = parse_block_stmts(p, &f->body);
    p->cur_func = NULL;
    f->close_span = finish_block(p, end);
    (void)vec_pop(p->blocks);
    f->body.span = span_join(open.span, f->close_span);
    decl->span = f->body.span;
}

/* The compact header after the name (M3; the cursor is at '('):
 *   '(' [param (',' param)*] ')' [GIVE THESE PEOPLE AIR [type]] EOL
 *   param := name [':' type]
 * Consumes the line. */
static void parse_compact_header(Parser *p, const Token *open, FuncDecl *f) {
    Token lp = p_advance(p), rp;
    DiagEngine *e = &p->c->diag;
    Diagnostic *d;
    f->header = FUNC_HEADER_COMPACT;
    f->legacy_header = false;
    if (p_kind(p) != TK_RPAREN) {
        for (;;) {
            Param prm;
            const Token *t = p_peek(p);
            memset(&prm, 0, sizeof prm);
            if (t->kind != TK_IDENT && !keyword_is_soft(t->kind)) {
                t = p_peek_bracket_recover(p);
                if (!already_reported(t->kind)) {
                    d = diag_report(e, DIAG_E0107, p_kind_at_eol(t->kind) ? p_after(p->last_span) : t->span,
                                    "expected a parameter name, found %s", p_describe(p, t));
                    diag_primary_label(e, d, "expected a name here");
                    diag_help(e, d, "a one-line header is written `LISTEN TO ME VERY CAREFULLY f(a: i64, b: i64) GIVE "
                                    "THESE PEOPLE AIR i64`");
                    if (p_is_phrase(t->kind))
                        diag_note(e, d, span_none(), "`%s` is an Arnold phrase; a name here is a single word",
                                  p_phrase(t->kind));
                }
                p_skip_line(p);
                return;
            }
            (void)p_parse_name(p, open->kind, open->span, &prm.name);
            prm.span = prm.name.span;
            if (p_kind(p) == TK_COLON) {
                p_advance(p);
                prm.type = parse_type(p);
                if (!prm.type) {
                    p_skip_line(p);
                    return;
                }
                prm.span = span_join(prm.span, prm.type->span);
            }
            vec_push(&p->c->arena, f->params, prm);
            t = p_peek(p);
            if (t->kind == TK_COMMA) {
                p_advance(p);
                continue;
            }
            if (t->kind == TK_RPAREN) break;
            t = p_peek_bracket_recover(p);
            if (!already_reported(t->kind)) {
                LineCol lc = p_line_col(p, lp.span);
                d = diag_report(e, DIAG_E0113, p_kind_at_eol(t->kind) ? p_after(p->last_span) : t->span,
                                "expected `,` or `)` in the parameter list (opened at %u:%u), found %s",
                                (unsigned)lc.line, (unsigned)lc.col, p_describe(p, t));
                diag_primary_label(e, d, "expected `,` or `)`");
                diag_label(e, d, lp.span, "`(` opened here");
            }
            p_skip_line(p);
            return;
        }
    }
    rp = p_advance(p);
    f->params_span = span_join(lp.span, rp.span);
    if (p_kind(p) == TK_GIVE_THESE_PEOPLE_AIR) {
        Token rt = p_advance(p);
        f->returns_value = true;
        f->returns_span = rt.span;
        parse_return_type(p, f, &rt);
        return;
    }
    p_expect_eol(p, "the parameter list");
}

/* LISTEN TO ME VERY CAREFULLY name EOL
 * (I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE name [':' type] EOL)*
 * [GIVE THESE PEOPLE AIR [type] EOL] stmt* HASTA LA VISTA, BABY
 * or (M3) the compact header LISTEN TO ME VERY CAREFULLY name(a: T, b)
 * [GIVE THESE PEOPLE AIR [type]] on one line (parse_compact_header). The
 * parameter and return types are M3 (E0109 under t1). */
static void parse_method(Parser *p) {
    Token open = p_advance(p);
    Decl *decl = ast_new_decl(&p->c->arena, DECL_FUNC, open.span);
    FuncDecl *f = &decl->func;
    DiagEngine *e = &p->c->diag;
    BlockEnd end;

    f->open_span = open.span;
    f->legacy_header = true;
    f->header = FUNC_HEADER_LEGACY;
    vec_push(&p->c->arena, p->m->decls, decl);

    if (!p_parse_name(p, open.kind, open.span, &f->name)) {
        f->name.name = NULL;
        f->name.span = open.span;
        p_skip_line(p);
    } else if (p_kind(p) == TK_LPAREN) {
        if (!p->dialect.new_syntax) {
            p_t1_reject(p, p_peek(p)->span, "a one-line function header (a parameter list in parentheses after the name)");
            p_skip_line(p);
        } else {
            parse_compact_header(p, &open, f);
        }
    } else {
        p_expect_eol(p, "the method name");
    }

    /* header lines: parameters, then GIVE THESE PEOPLE AIR */
    for (;;) {
        TokenKind k;
        p_skip_newlines(p);
        if (diag_should_stop(e)) break;
        if (p_kind(p) == TK_IDENT) p_try_phrase_typo(p);
        k = p_kind(p);
        if (f->header == FUNC_HEADER_COMPACT &&
            (k == TK_I_NEED_YOUR_CLOTHES_YOUR_BOOTS_AND_YOUR_MOTORCYCLE || k == TK_GIVE_THESE_PEOPLE_AIR)) {
            Token bad = p_advance(p);
            Diagnostic *d;
            if (k == TK_GIVE_THESE_PEOPLE_AIR)
                d = diag_report(e, DIAG_E0101, bad.span,
                                "the return type of a one-line header goes on the header line");
            else
                d = diag_report(e, DIAG_E0101, bad.span,
                                "the parameters of a one-line header go inside its parentheses");
            diag_primary_label(e, d, "not part of the one-line header");
            diag_label(e, d, f->params_span, "the header's parameter list");
            diag_help(e, d, "write `LISTEN TO ME VERY CAREFULLY %s(a: i64, b: i64) GIVE THESE PEOPLE AIR i64`, or "
                            "use the multi-line header (no parentheses)",
                      f->name.name ? f->name.name : "f");
            p_skip_line(p);
            continue;
        }
        if (k == TK_I_NEED_YOUR_CLOTHES_YOUR_BOOTS_AND_YOUR_MOTORCYCLE) {
            Token pt = p_advance(p);
            Param prm;
            memset(&prm, 0, sizeof prm);
            prm.span = pt.span;
            if (f->returns_value) {
                Diagnostic *d = diag_report(e, DIAG_E0101, pt.span,
                                            "parameters must come before `GIVE THESE PEOPLE AIR`");
                diag_primary_label(e, d, "parameter after the return marker");
                diag_label(e, d, f->returns_span, "`GIVE THESE PEOPLE AIR` is here");
            }
            if (!parse_param_line(p, &pt, &prm)) continue;
            vec_push(&p->c->arena, f->params, prm);
            continue;
        }
        if (k == TK_GIVE_THESE_PEOPLE_AIR) {
            Token rt = p_advance(p);
            if (f->returns_value) {
                second_give(p, f, &rt);
                p_skip_line(p);
                continue;
            }
            f->returns_value = true;
            f->returns_span = rt.span;
            parse_return_type(p, f, &rt);
            continue;
        }
        break;
    }

    push_frame(p, TK_LISTEN_TO_ME_VERY_CAREFULLY, open.span);
    p->cur_func = f;
    end = parse_block_stmts(p, &f->body);
    p->cur_func = NULL;
    f->close_span = finish_block(p, end);
    (void)vec_pop(p->blocks);
    f->body.span = span_join(open.span, f->close_span);
    decl->span = f->body.span;
}

/* A top-level opener for phrase-typo recovery, even in the body of an
 * unrecognised block: a function, main, or (M5) a type declaration. */
static bool is_toplevel_opener_kind(TokenKind k) { return is_toplevel_opener(k) || is_type_decl_start(k); }

/* M3: a top-level HEY CHRISTMAS TREE (global) or ICE TO SEE YOU (constant):
 * a DECL_VAR in AstModule.globals. E0109 under --std=t1. M5: `attrs` are
 * the attribute lines before it (checked: only `@align` of a global). */
static void parse_global(Parser *p, const LayoutAttrs *attrs) {
    Token kw = p_advance(p);
    VarDecl v;
    Span span;
    Decl *d;
    if (!p->dialect.new_syntax) {
        p_t1_reject(p, kw.span,
                    kw.kind == TK_ICE_TO_SEE_YOU ? "a constant (`ICE TO SEE YOU`)"
                                                 : "a global variable (`HEY CHRISTMAS TREE` outside a method)");
        p_recover(p);
        return;
    }
    memset(&v, 0, sizeof v);
    if (!parse_var_decl(p, &kw, true, &v, &span)) return;
    v.attrs = *attrs;
    d = ast_new_decl(&p->c->arena, DECL_VAR, span);
    d->var = v;
    vec_push(&p->c->arena, p->m->globals, d);
}

AstModule *parse_module(Compiler *c, const SourceFile *src) {
    Parser p;
    bool saw_anything = false;
    bool lost = false; /* skipping the body of an unrecognised top-level block */
    DiagEngine *e = &c->diag;
    memset(&p, 0, sizeof p);
    p.c = c;
    p.src = src;
    p.dialect = compiler_dialect(c);
    p.m = ARENA_NEW(&c->arena, AstModule);
    p.m->src = src;
    lexer_init(&p.lx, c, src);

    for (;;) {
        const Token *t;
        TokenKind k;
        Diagnostic *d;
        LayoutAttrs attrs;
        p_skip_newlines(&p);
        if (diag_should_stop(e)) break;
        t = p_peek(&p);
        k = t->kind;
        attrs_init(&attrs);
        if (!lost && at_attr_line(&p)) {
            /* M5: attribute lines apply to the declaration after them */
            saw_anything = true;
            parse_attr_lines(&p, &attrs);
            if (diag_should_stop(e)) break;
            if (attrs_any(&attrs)) (void)p_phrase_typo_if(&p, is_toplevel_opener_kind);
            t = p_peek(&p);
            k = t->kind;
            check_attrs(&p, &attrs, is_record_opener(k), is_record_opener(k) || k == TK_HEY_CHRISTMAS_TREE);
        }
        if (k == TK_EOF) break;
        saw_anything = true;
        if (k == TK_ITS_SHOWTIME) {
            lost = false;
            parse_main(&p);
            continue;
        }
        if (k == TK_LISTEN_TO_ME_VERY_CAREFULLY) {
            lost = false;
            parse_method(&p);
            continue;
        }
        /* a misspelt top-level opener, even one the lexer broke (`IT'S
         * SHOWTME`) or inside a body being skipped, is recovered so the
         * block that follows is parsed rather than skipped */
        if (p_phrase_typo_if(&p, is_toplevel_opener_kind)) continue;
        t = p_peek(&p); /* the token buffer may have been rebuilt */
        if (is_type_decl_start(k)) {
            /* M5: a record, enum, typedef or opaque record (also ends the
             * skipping of an unrecognised block: these are top-level only) */
            lost = false;
            parse_type_decl(&p, &attrs);
            continue;
        }
        if (lost) {
            if (is_function_closer(k)) lost = false;
            p_skip_line(&p);
            continue;
        }
        if (already_reported(k)) {
            p_skip_line(&p);
            lost = true;
            continue;
        }
        if (k == TK_HEY_CHRISTMAS_TREE || k == TK_ICE_TO_SEE_YOU) {
            parse_global(&p, &attrs); /* M3; M5 attributes */
            continue;
        }
        if (is_block_closer(k) || k == TK_ENOUGH_TALK || is_mid_token(k) || is_type_closer(k)) {
            d = diag_report(e, DIAG_E0104, t->span, "`%s` does not close any open block", p_phrase(k));
            diag_primary_label(e, d, "no matching opener");
            p_skip_line(&p);
            continue;
        }
        if (p_try_phrase_typo(&p)) continue;
        if (tk_is_keyword(k) && kw_class(k) != KC_ATLIT) {
            d = diag_report(e, DIAG_E0105, t->span, "`%s` outside of `IT'S SHOWTIME` or a method", p_phrase(k));
            diag_primary_label(e, d, "statement outside of a block");
            diag_help(e, d, "statements go between `IT'S SHOWTIME` and `YOU HAVE BEEN TERMINATED`");
        } else {
            p_unknown_line(&p, "`IT'S SHOWTIME` or `LISTEN TO ME VERY CAREFULLY`");
        }
        p_skip_line(&p);
        lost = true;
    }

    if (!saw_anything && !diag_has_errors(e)) {
        Diagnostic *d = diag_report(e, DIAG_E0108, eof_span(&p),
                                    "empty program: expected `IT'S SHOWTIME` or `LISTEN TO ME VERY CAREFULLY`");
        diag_help(e, d, "a minimal program is `IT'S SHOWTIME` followed by `YOU HAVE BEEN TERMINATED`");
    }
    return p.m;
}
