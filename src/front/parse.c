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
 *     AstModule.globals), local IT CAN'T BE BARGAINED WITH, STICK AROUND ... ONE MORE
 *     REP, TWO WEEKS (with the contextual-word header), COME ON DO IT ...
 *     DO IT AGAIN, GET OUT / DON'T DISTURB ..., LET'S PARTY loop labels, the
 *     switch and I WON'T BE BACK (grammar and decisions: parse_expr.h);
 *   - M5: record (struct / union) bodies with member lines and anonymous
 *     members, the opaque I'M A FRIEND OF SARAH CONNOR line, enum bodies
 *     with member words, typedefs (all into AstModule.types), and the
 *     @packed / @align attribute lines before records, members, globals
 *     and locals (parse_expr.h "M5 GRAMMAR" and "M5 PARSER NOTES");
 *   - M6: imports (COME WITH ME IF YOU WANT TO LIVE "path" [AS name]),
 *     extern functions and variables after I'M A FRIEND OF SARAH CONNOR
 *     (next to the M5 opaque record line), `...` in compact headers, the
 *     @export / @link attribute lines (collected with the layout ones), and
 *     top-level compile-time ifs, parsed by the same top-level loop with an
 *     explicit stack of open ones (Parser.ctifs: no recursion however deep
 *     they nest; E0111 past MAX_BLOCK_DEPTH). Every declaration goes
 *     through add_top_decl, which sets Decl.module and routes it to the
 *     current compile-time-if arm or to the module vec of its kind
 *     (parse_expr.h "M6 GRAMMAR" / "M6 PARSER NOTES");
 *   - M7: the defer statement REMEMBER WHEN I SAID I'D KILL YOU LAST with
 *     its one same-line statement (parse_defer: parsed by parse_stmt, then
 *     checked against the deferrable kinds, E0131 / E0510), TRUST ME in a
 *     body (STMT_ASSERT) and at the top level (DECL_STATIC_ASSERT, also in a
 *     compile-time if arm), the panic statement WHAT THE FUCK DID I DO
 *     WRONG [msg], STAY HERE static locals (E0132, E0515 at the top level),
 *     the for-in header of TWO WEEKS (parse_for decides FROM / IN without
 *     backtracking), SEE YOU AT THE PARTY gotos and LET'S PARTY labels
 *     before any statement or at the end of a block (parse_expr.h "M7
 *     GRAMMAR" / "M7 PARSER NOTES").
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
static void fmt_note_line(Parser *p, const Token *t);

Token p_advance(Parser *p) {
    Token t = lexer_next(&p->lx);
    if (t.kind != TK_NEWLINE && t.kind != TK_EOF) p->last_span = t.span;
    if (p->trace) fmt_note_line(p, &t);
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
    /* (M6: an attribute line too: `@export("a"` then `@link("m")`) */
    if ((keyword_is_soft(t->kind) || p_is_attr_token(t)) && (t->flags & TF_NL_BEFORE)) {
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

#define MILESTONE_NOTE                                                                                     \
    "this milestone (M9, " ARNOLDC_VERSION ") accepts ArnoldC 1.x plus expressions over typed integers, "   \
    "booleans and floats, typed functions, globals and constants, the loop, jump, switch and exit "         \
    "statements, pointers, arrays, slices, strings and the heap, records, unions, enums, typedefs and "     \
    "function types, modules, C interop (externs, c_* types, variadics, @export, @link), compile-time ifs, " \
    "defer, assertions, panics, static locals, for-in loops, goto and the standard library, with the alias " \
    "types, the `PHASED PLASMA RIFLE` array syntax and the function attributes @inline and @noreturn"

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
    case TK_WERE_TWINS: return TK_WERE_BASICALLY_THE_SAME;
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
static bool is_arm_token(TokenKind k) { return k == TK_MY_DAD_IS || k == TK_YOU_LACK_DISCIPLINE; }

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

/* The attribute intrinsics (keywords.def role IR_ATTR): the M5 layout
 * attributes, the M6 FFI ones, and the M9 function attributes @inline /
 * @noreturn. */
static const char *const attr_names[] = {"packed", "align", "export", "link", "inline", "noreturn"};

bool p_is_attr_token(const Token *t) {
    size_t i;
    if (t->kind != TK_INTRINSIC || !t->v.s) return false;
    for (i = 0; i < sizeof attr_names / sizeof attr_names[0]; i++)
        if (strcmp(t->v.s, attr_names[i]) == 0) return true;
    return false;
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
    return (f->mid == TK_BULLSHIT && is_else_token(k)) || (f->mid == TK_MY_DAD_IS && is_arm_token(k));
}

/* ---- M8: the fmt trace (fmt_trace.h) ---------------------------------------------- */

void p_fmt_role(Parser *p, const Token *t, FmtRole role) {
    FmtTok ft;
    if (!p->trace || t->span.file != p->src->id) return;
    ft.lo = t->span.lo;
    ft.role = (uint8_t)role;
    ft.phrase = TK_NONE;
    vec_push(&p->c->arena, p->trace->toks, ft);
}

/* The fmt depth weight of a frame: a switch counts twice (its arms are one
 * level in, the arms' statements two). */
static unsigned fmt_frame_weight(const BlockFrame *f) {
    return f->opener == TK_WHO_IS_YOUR_DADDY_AND_WHAT_DOES_HE_DO ? 2u : 1u;
}

/* A token starting a physical line was consumed: its logical line's block
 * depth (fmt_trace.h (3)) is the weight of the open frames plus fmt_bias,
 * less the innermost frame's weight for its own closer and one level for
 * its middle phrase (BULLSHIT, a switch arm). */
static void fmt_note_line(Parser *p, const Token *t) {
    size_t n = vec_len(p->blocks), i;
    unsigned d = p->fmt_bias;
    FmtLine ln;
    if (!(t->flags & TF_LINE_START) || t->kind == TK_NEWLINE || t->kind == TK_EOF || t->span.file != p->src->id)
        return;
    for (i = 0; i < n; i++) d += fmt_frame_weight(&p->blocks[i]);
    if (n > 0) {
        const BlockFrame *f = &p->blocks[n - 1];
        if (t->kind == f->closer) d -= fmt_frame_weight(f);
        else if (frame_takes_mid(f, t->kind)) d -= 1;
    }
    ln.lo = t->span.lo;
    ln.depth = (uint16_t)(d > 0xFFFFu ? 0xFFFFu : d);
    vec_push(&p->c->arena, p->trace->lines, ln);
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
    size_t n = vec_len(p->blocks), i, nouter = 0;
    unsigned depth = 0;
    /* The DISTINCT closers of the enclosing frames, collected once: a
     * handful of phrases, however deep the nesting (M8 fuzz finding: the
     * scan tested every enclosing frame's closer on every line, so 1000
     * nested blocks with stray closers took O(frames x lines x depth),
     * 25 s under ASan for a 2.8 MB input). */
    TokenKind outer[16];
    if (f->scan_until != 0 && t->span.hi < f->scan_until) return f->scan_answer;
    for (i = 0; i + 1 < n; i++) {
        size_t j = 0;
        while (j < nouter && outer[j] != p->blocks[i].closer) j++;
        if (j == nouter && nouter < sizeof outer / sizeof outer[0]) outer[nouter++] = p->blocks[i].closer;
    }
    line = text + t->span.hi;
    while (line < end && *line != '\n') line++;
    while (line < end) {
        const char *le;
        int decided = -1; /* -1: keep scanning, 0/1: the answer */
        line++; /* past the '\n' */
        le = line;
        while (le < end && *le != '\n') le++;
        while (line < le && (*line == ' ' || *line == '\t')) line++; /* blanks once, not per phrase */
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
            for (i = 0; i < nouter && decided < 0; i++)
                if (line_starts_with_phrase(line, le, p_phrase(outer[i]))) decided = 0;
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
/* Skip the rest of a block opener's line and its lines, up to and
 * including its closer (counting nested openers and closers; iterative).
 * Stops without consuming at a function closer, a top-level opener or the
 * end of the file. */
static void skip_block_lines(Parser *p) {
    size_t depth = 0;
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
}

static Stmt *skip_too_deep(Parser *p, const Token *kw) {
    DiagEngine *e = &p->c->diag;
    Diagnostic *d = diag_report(e, DIAG_E0111, kw->span,
                                "blocks nested too deeply: more than %u nested `BECAUSE I'M GOING TO SAY PLEASE` / "
                                "loop / switch blocks",
                                (unsigned)MAX_BLOCK_DEPTH);
    diag_primary_label(e, d, "this block is not checked");
    diag_help(e, d, "move the inner part into a method (`LISTEN TO ME VERY CAREFULLY`)");
    skip_block_lines(p);
    return p_error_stmt(p, kw->span);
}

static void push_frame(Parser *p, TokenKind opener, Span span) {
    BlockFrame f;
    f.opener = opener;
    f.span = span;
    f.closer = closer_for(opener);
    f.mid = opener == TK_BECAUSE_IM_GOING_TO_SAY_PLEASE                ? TK_BULLSHIT
            : opener == TK_WHO_IS_YOUR_DADDY_AND_WHAT_DOES_HE_DO ? TK_MY_DAD_IS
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
    BE_MID,    /* BULLSHIT for the innermost if, or (M3) MY DAD IS / YOU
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
         * MY DAD IS / YOU LACK DISCIPLINE end a switch arm (M3) */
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
                diag_help(e, d, "a switch is written `WHO IS YOUR DADDY AND WHAT DOES HE DO value`, then `MY DAD IS "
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

/* Does the rest of the current line, from the next token on, hold a token
 * the lexer already reported? Each line is scanned (consumed and pushed
 * back) at most once: the answer for any later position on it comes from
 * Parser.typo_*, so typo recovery stays linear however often it is tried
 * on one long line. */
static bool rest_of_line_has_lex_error(Parser *p) {
    const Token *t = p_peek(p);
    uint32_t file = t->span.file, lo = t->span.lo;
    Span saved = p->last_span;
    Token *toks = NULL;
    size_t i, n;
    if (p_kind_at_eol(t->kind)) return false;
    if (p->typo_scan_file == file && lo >= p->typo_scan_lo && lo < p->typo_scan_hi)
        return p->typo_has_err && p->typo_err_lo >= lo;
    if (p->typo_scan_file == file && lo < p->typo_scan_lo && p->typo_scan_lo > 0) {
        /* an earlier position of the line already scanned (tokens pushed
         * back are met again): scan only the part before it */
        while (!p_at_eol(p) && p_peek(p)->span.lo < p->typo_scan_lo) {
            Token tk = p_advance(p);
            vec_push(&p->c->arena, toks, tk);
        }
        if (p_at_eol(p) || p_peek(p)->span.lo != p->typo_scan_lo) {
            /* not the same line after all: start over below */
            lexer_push_front(&p->lx, toks, vec_len(toks));
            toks = NULL;
        } else {
            n = vec_len(toks);
            if (!p->typo_has_err) /* else the last error is still the cached one */
                for (i = 0; i < n; i++)
                    if (already_reported(toks[i].kind)) {
                        p->typo_has_err = true;
                        p->typo_err_lo = toks[i].span.lo;
                    }
            lexer_push_front(&p->lx, toks, n);
            p->typo_scan_lo = lo;
            p->last_span = saved;
            return p->typo_has_err && p->typo_err_lo >= lo;
        }
    }
    toks = take_line(p);
    n = vec_len(toks);
    p->typo_scan_file = file;
    p->typo_scan_lo = lo;
    p->typo_scan_hi = n ? toks[n - 1].span.hi : lo;
    if (p->typo_scan_hi <= lo) p->typo_scan_hi = lo + 1;
    p->typo_has_err = false;
    for (i = 0; i < n; i++)
        if (already_reported(toks[i].kind)) {
            p->typo_has_err = true;
            p->typo_err_lo = toks[i].span.lo;
        }
    lexer_push_front(&p->lx, toks, n);
    p->last_span = saved;
    return p->typo_has_err && p->typo_err_lo >= lo;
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

/* Phrase-typo recovery. Only the leading ALL-CAPS words of the line (at
 * most TYPO_MAX_WORDS) and the token after them are consumed to look for a
 * suggestion; the rest of the line is looked at (once per line) only when
 * a suggestion is accepted. (M8: it used to consume and push back the whole
 * rest of the line on every call, quadratic in time and arena memory on a
 * long line of operands followed by words - found by fuzzing.) */
bool p_phrase_typo_if(Parser *p, bool (*accept)(TokenKind)) {
    Token toks[TYPO_MAX_WORDS + 1];
    SuggestWord words[TYPO_MAX_WORDS];
    size_t ntoks = 0, nwords = 0, i;
    PhraseSuggestion sug;
    Token synth;
    Span words_span, saved_last;
    bool lexer_reported = false, other_error = false;
    DiagEngine *e = &p->c->diag;

    if (p_kind(p) != TK_IDENT && !apostrophe_word_error(p, p_peek(p))) return false;
    saved_last = p->last_span;
    /* the words, and the token that ends them (if it is on this line) */
    while (ntoks < TYPO_MAX_WORDS + 1 && !p_at_eol(p)) {
        size_t len;
        const char *text;
        toks[ntoks++] = p_advance(p);
        if (ntoks > TYPO_MAX_WORDS) break;
        text = span_text(p->src, toks[ntoks - 1].span, &len);
        if (apostrophe_word_error(p, &toks[ntoks - 1])) {
            lexer_reported = true;
        } else if (toks[ntoks - 1].kind != TK_IDENT || !all_caps_word(text, len)) {
            break;
        }
        words[nwords].text = text;
        words[nwords].len = len;
        nwords++;
    }
    for (i = nwords; i < ntoks; i++)
        if (already_reported(toks[i].kind)) other_error = true;
    if (nwords == 0 || other_error || !suggest_phrase(words, nwords, p->dialect.t1, &sug) || sug.words_used == 0 ||
        sug.words_used > nwords || (accept && !accept(sug.kind)) || rest_of_line_has_lex_error(p)) {
        lexer_push_front(&p->lx, toks, ntoks); /* untouched */
        p->last_span = saved_last;
        return false;
    }
    /* the apostrophe words of a used prefix were reported by the lexer, but
     * one after the replaced prefix is still an error of its own */
    lexer_reported = false;
    for (i = 0; i < sug.words_used; i++)
        if (toks[i].kind == TK_ERROR) lexer_reported = true;
    for (i = sug.words_used; i < ntoks; i++)
        if (already_reported(toks[i].kind)) {
            lexer_push_front(&p->lx, toks, ntoks);
            p->last_span = saved_last;
            return false;
        }
    p->last_span = saved_last;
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
    lexer_push_front(&p->lx, toks + sug.words_used, ntoks - sug.words_used);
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
        else if (first_tok.kind == TK_IDENT && vec_len(toks) >= 2 && toks[1].kind == TK_LPAREN &&
                 toks[1].span.lo == first_tok.span.hi && strcmp(expected, "a statement") == 0) {
            /* M8 review: a C-style call statement `f(1)` */
            diag_help(e, d, "to call `%s` as a statement, write `DO IT NOW %s(...)`", first_tok.v.s, first_tok.v.s);
            diag_fixit(e, d, span_make(first_tok.span.file, first_tok.span.lo, first_tok.span.lo), "DO IT NOW ");
        }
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

/* (HEY CHRISTMAS TREE | IT CAN'T BE BARGAINED WITH) name [':' type]
 *   ( YOU SET US UP expr EOL | EOL [YOU SET US UP init EOL] )
 * The declaration after its keyword `kw` (consumed), into *v; *span gets the
 * statement's first-line span (the error placeholder's span on failure).
 * `top`: a top-level global or constant (M3), or (M7) a STAY HERE static,
 * whose two-line initialiser is never a 1.x slot. Returns false when nothing usable was parsed (reported,
 * line recovered); a declaration with a broken initialiser is kept with an
 * EXPR_ERROR init, as in M1/M2. Under --std=t1 the caller has already
 * rejected IT CAN'T BE BARGAINED WITH and top-level declarations. */
static bool parse_var_decl(Parser *p, const Token *kw, bool top, VarDecl *v, Span *span) {
    const Token *t;
    DiagEngine *e = &p->c->diag;
    bool is_const = kw->kind == TK_IT_CANT_BE_BARGAINED_WITH;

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
        Diagnostic *d = diag_report(e, DIAG_E0119, *span, "`IT CAN'T BE BARGAINED WITH %s` needs a value", v->name.name);
        diag_primary_label(e, d, "no `YOU SET US UP`");
        diag_help(e, d, "a constant is written `IT CAN'T BE BARGAINED WITH %s YOU SET US UP <constant expression>`", v->name.name);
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
 * IT CAN'T BE BARGAINED WITH. */
static Stmt *parse_decl(Parser *p) {
    Token kw = p_advance(p);
    Stmt *s = ast_new_stmt(&p->c->arena, STMT_DECL, kw.span);
    Span span = kw.span;
    if (kw.kind == TK_IT_CANT_BE_BARGAINED_WITH && !p->dialect.new_syntax) {
        p_t1_reject(p, kw.span, "the constant declaration `IT CAN'T BE BARGAINED WITH`");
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
    p_fmt_role(p, &ot, FR_COMPOUND_OP);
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

/* E0101 for a missing header word `want` at the current token. `for_in`:
 * the header already is a for-in one (an index or `&` was written), so the
 * help shows that form. */
static void for_expected(Parser *p, const char *want, const char *after, bool for_in) {
    const Token *t = p_peek(p);
    DiagEngine *e = &p->c->diag;
    Diagnostic *d;
    if (already_reported(t->kind)) return;
    d = diag_report(e, DIAG_E0101, p_kind_at_eol(t->kind) ? p_after(p->last_span) : t->span,
                    "expected `%s` after %s, found %s", want, after, p_describe(p, t));
    diag_primary_label(e, d, "expected `%s` here", want);
    if (for_in)
        diag_help(e, d, "a for-in loop is written `TWO WEEKS x IN xs`, `TWO WEEKS i, x IN xs` or `TWO WEEKS &x IN xs`");
    else if (strchr(want, ' '))
        diag_help(e, d, "a counting loop is written `TWO WEEKS i FROM a UNTIL b [BY s]`; a for-in loop `TWO WEEKS x IN "
                        "xs` or `TWO WEEKS i, x IN xs`");
    else
        diag_help(e, d, "a counting loop is written `TWO WEEKS i FROM a UNTIL b` or `TWO WEEKS i FROM a UNTIL b BY s`");
}

/* The rest of a counting loop's header, from FROM (the cursor is at it):
 * FROM e UNTIL e [BY e] EOL. Always leaves the cursor at the start of the
 * next line. */
static void parse_for_range(Parser *p, Stmt *s) {
    Expr *x;
    s->for_.from_span = p_advance(p).span;
    x = for_header_expr(p, "after `FROM`");
    if (x->kind == EXPR_ERROR) {
        p_skip_line(p);
        return;
    }
    s->for_.from = x;
    if (!p_ident_is(p_peek(p), "UNTIL")) {
        for_expected(p, "UNTIL", "the start value", false);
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

/* M7: the `&` / SARAH CONNOR that binds a for-in element by pointer. */
static bool is_for_ptr(TokenKind k) { return k == TK_AMP || k == TK_SARAH_CONNOR; }

/* M7: a for-in variable name (single-name slot) after `after` (a `,`, `&`
 * or SARAH CONNOR, described for the message); E0107 otherwise. */
static bool for_in_name(Parser *p, const Token *kw, const char *after, Ident *out) {
    const Token *t = p_peek(p);
    DiagEngine *e = &p->c->diag;
    Diagnostic *d;
    if (t->kind == TK_IDENT || keyword_is_soft(t->kind)) return p_parse_name(p, kw->kind, kw->span, out);
    if (already_reported(t->kind)) return false;
    d = diag_report(e, DIAG_E0107, p_kind_at_eol(t->kind) ? p_after(p->last_span) : t->span,
                    "expected the element variable's name after %s, found %s", after, p_describe(p, t));
    diag_primary_label(e, d, p_kind_at_eol(t->kind) ? "expected a name here" : "not a name");
    if (p_is_phrase(t->kind))
        diag_note(e, d, span_none(), "`%s` is an Arnold phrase; a name here is a single word", p_phrase(t->kind));
    diag_help(e, d, "a for-in loop is written `TWO WEEKS x IN xs`, `TWO WEEKS i, x IN xs` or `TWO WEEKS &x IN xs`");
    return false;
}

/* M7: is the TWO WEEKS header at the cursor a for-in one? Only used for the
 * --std=t1 message, so a bounded look at the line is enough: `&` / SARAH
 * CONNOR first, or `,` / IN after the name, or IN within the next few
 * tokens after `name :`. */
static bool for_header_is_in(Parser *p) {
    const Token *t1 = p_peek_at(p, 1);
    unsigned k;
    if (is_for_ptr(p_kind(p))) return true;
    if (t1->kind == TK_COMMA || p_ident_is(t1, "IN")) return true;
    if (t1->kind != TK_COLON) return false;
    for (k = 2; k < 8; k++) {
        const Token *t = p_peek_at(p, k);
        if (p_kind_at_eol(t->kind) || p_ident_is(t, "FROM")) return false;
        if (p_ident_is(t, "IN")) return true;
    }
    return false;
}

/* The words of a TWO WEEKS header before FROM / IN (parse_for). */
typedef struct ForHead {
    Ident index;      /* `i,` (name NULL: none) */
    Ident var;        /* the loop / element variable (name NULL: missing) */
    bool by_ptr;      /* `&x` / SARAH CONNOR x */
    Span ptr_span;
    TokenKind ptr_kind; /* TK_AMP or TK_SARAH_CONNOR */
    TypeExpr *type;
    Span colon_span;
    bool broken;      /* reported; the line was skipped */
} ForHead;

/* `: type` after the loop variable (the cursor at the `:`). The type may be
 * missing before a header word (`TWO WEEKS i: FROM 0 UNTIL 3`): E0114, and
 * the header goes on with the word. Returns false after reporting and
 * skipping the line. */
static bool for_head_type(Parser *p, ForHead *h) {
    Token colon = p_advance(p);
    const Token *t = p_peek(p);
    h->colon_span = colon.span;
    if (p_is_header_word(t) && !p_ident_is(p_peek_at(p, 1), "FROM") && !p_ident_is(p_peek_at(p, 1), "IN")) {
        /* a type named FROM / IN would be followed by the header word */
        bool in = p_ident_is(t, "IN");
        Diagnostic *d = diag_report(&p->c->diag, DIAG_E0114, t->span,
                                    "expected a type after `:`, found the header word `%s`", t->v.s);
        diag_primary_label(&p->c->diag, d, "expected the loop variable's type here");
        if (in)
            diag_help(&p->c->diag, d, "write `TWO WEEKS %s: u8 IN xs`, or drop the `:` to infer the element type",
                      h->var.name);
        else
            diag_help(&p->c->diag, d, "write `TWO WEEKS %s: i32 FROM a UNTIL b`, or drop the `:` to infer the type",
                      h->var.name);
        return true;
    }
    h->type = parse_type(p);
    if (!h->type) {
        p_skip_line(p);
        return false;
    }
    return true;
}

/* M7: IN source EOL of a for-in (the cursor at IN); the rest of the line is
 * the source, a full expression (FROM / UNTIL / BY are plain names there).
 * Always leaves the cursor at the start of the next line. */
static void parse_for_in_source(Parser *p, Stmt *s) {
    Expr *x;
    s->for_in.in_span = p_advance(p).span;
    x = parse_expr(p, "after `IN`");
    if (x->kind == EXPR_ERROR) {
        p_skip_line(p);
        s->for_in.source = x;
        return;
    }
    s->for_in.source = x;
    s->span = span_join(s->span, p_outer_span(x));
    p_expect_eol(p, "the iterated value");
}

/* [label] TWO WEEKS name [':' type] FROM a UNTIL b [BY s] EOL stmt* CHILL EOL
 * (M3), or (M7) the for-in loop
 *   [label] TWO WEEKS [name ','] [('&' | SARAH CONNOR)] name [':' type] IN
 *           source EOL stmt* CHILL EOL
 * decided without backtracking (parse_expr.h "M7 GRAMMAR"): `&` / SARAH
 * CONNOR first, or `,` after the first name, is a for-in; otherwise the
 * header word after the name (and its type) picks FROM or IN. A broken
 * header still parses the body, so its CHILL closes the loop. */
static Stmt *parse_for(Parser *p, const LoopInfo *label) {
    Token kw = p_advance(p);
    DiagEngine *e = &p->c->diag;
    Stmt *s;
    ForHead h;
    const Token *t;
    bool in_form = false; /* an index or `&` was written: only IN may follow */
    if (vec_len(p->blocks) > MAX_BLOCK_DEPTH) return skip_too_deep(p, &kw);
    memset(&h, 0, sizeof h);
    if (!p->dialect.new_syntax)
        p_t1_reject(p, kw.span, for_header_is_in(p) ? "the for-in loop `TWO WEEKS x IN xs`" : "the counting loop `TWO WEEKS`");
    t = p_peek(p);
    if (is_for_ptr(t->kind)) {
        Token amp = p_advance(p);
        p_fmt_role(p, &amp, FR_PREFIX);
        h.by_ptr = true;
        h.ptr_span = amp.span;
        h.ptr_kind = amp.kind;
        in_form = true;
        if (!for_in_name(p, &kw, amp.kind == TK_AMP ? "`&`" : "`SARAH CONNOR`", &h.var)) {
            p_skip_line(p);
            h.broken = true;
        }
    } else if (!p_parse_name(p, kw.kind, kw.span, &h.var)) {
        p_skip_line(p);
        h.broken = true;
    }
    if (!h.broken && p_kind(p) == TK_COMMA) {
        Token comma = p_advance(p);
        if (h.by_ptr) {
            /* `TWO WEEKS &i, x IN xs` */
            Diagnostic *d = diag_report(e, DIAG_E0101, h.ptr_span, "the index of a for-in loop cannot be bound by pointer");
            diag_primary_label(e, d, "the index `%s` is a `usize` counting from 0", h.var.name);
            diag_label(e, d, comma.span, "the element variable comes after this `,`");
            diag_help(e, d, "bind the element by pointer instead: `TWO WEEKS %s, &x IN xs`", h.var.name);
            p_skip_line(p);
            h.broken = true;
        } else {
            in_form = true;
            h.index = h.var;
            memset(&h.var, 0, sizeof h.var);
            if (is_for_ptr(p_kind(p))) {
                Token amp = p_advance(p);
                p_fmt_role(p, &amp, FR_PREFIX);
                h.by_ptr = true;
                h.ptr_span = amp.span;
                h.ptr_kind = amp.kind;
            }
            if (!for_in_name(p, &kw, !h.by_ptr ? "`,`" : h.ptr_kind == TK_AMP ? "`&`" : "`SARAH CONNOR`", &h.var)) {
                p_skip_line(p);
                h.broken = true;
            }
        }
    }
    if (!h.broken && p_kind(p) == TK_COLON) {
        if (!for_head_type(p, &h)) h.broken = true;
        if (!h.broken && p_kind(p) == TK_COMMA && !h.index.name) {
            /* `TWO WEEKS i: usize, x IN xs` */
            Diagnostic *d = diag_report(e, DIAG_E0101, h.colon_span, "the index of a for-in loop takes no type");
            diag_primary_label(e, d, "the index `%s` is always a `usize`", h.var.name);
            diag_help(e, d, "drop the type: `TWO WEEKS %s, x IN xs`", h.var.name);
            p_skip_line(p);
            h.broken = true;
            in_form = true;
            h.index = h.var;
            memset(&h.var, 0, sizeof h.var);
        }
    }
    t = p_peek(p);
    if (!h.broken && (in_form || p_ident_is(t, "IN"))) {
        s = ast_new_stmt(&p->c->arena, STMT_FOR_IN, kw.span);
        if (label) s->for_in.loop = *label;
        s->for_in.index = h.index;
        s->for_in.elem = h.var;
        s->for_in.by_ptr = h.by_ptr;
        s->for_in.ptr_span = h.ptr_span;
        s->for_in.type = h.type;
        s->for_in.colon_span = h.colon_span;
        s->span = span_join(kw.span, h.type ? h.type->span : h.var.span);
        if (p_ident_is(t, "IN")) {
            parse_for_in_source(p, s);
        } else {
            for_expected(p, "IN", arena_printf(&p->c->arena, "the element variable `%s`", h.var.name), true);
            p_skip_line(p);
        }
        if (!s->for_in.source) s->for_in.source = p_error_expr(p, kw.span);
        s->for_in.end_span = loop_body(p, &kw, &s->for_in.body);
        return s;
    }
    if (h.broken && in_form) {
        /* a for-in header that broke before IN: still a for-in, so the body
         * is checked as one */
        s = ast_new_stmt(&p->c->arena, STMT_FOR_IN, kw.span);
        if (label) s->for_in.loop = *label;
        s->for_in.index = h.index;
        s->for_in.elem = h.var;
        s->for_in.by_ptr = h.by_ptr;
        s->for_in.source = p_error_expr(p, kw.span);
        s->for_in.end_span = loop_body(p, &kw, &s->for_in.body);
        return s;
    }
    s = ast_new_stmt(&p->c->arena, STMT_FOR, kw.span);
    s->for_.from_span = s->for_.until_span = s->for_.by_span = span_none();
    s->for_.colon_span = h.colon_span;
    if (label) s->for_.loop = *label;
    if (!h.broken) {
        s->for_.var = h.var;
        s->for_.type = h.type;
        s->span = span_join(kw.span, h.type ? h.type->span : h.var.span);
        if (p_ident_is(t, "FROM")) {
            parse_for_range(p, s);
        } else {
            for_expected(p, "FROM` or `IN", arena_printf(&p->c->arena, "the loop variable `%s`", h.var.name), false);
            p_skip_line(p);
        }
    }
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

/* LET'S PARTY name EOL. When the next statement line (after blank and
 * comment lines only) opens a loop, the label names that loop (M3:
 * LoopInfo.label, no node) and the loop is returned. Otherwise (M7) it is a
 * goto target standing before any other statement or at the end of its
 * block: a STMT_LABEL, and the statement that follows is parsed normally by
 * the block loop. Returns NULL after an error (nothing to record). */
static Stmt *parse_label(Parser *p) {
    Token kw = p_advance(p);
    LoopInfo li;
    TokenKind k;
    Stmt *s;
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
    s = ast_new_stmt(&p->c->arena, STMT_LABEL, li.label_span);
    s->label.name = li.label;
    s->label.kw_span = kw.span;
    return s;
}

/* M7: SEE YOU AT THE PARTY name EOL (STMT_GOTO; the name is a single-name
 * slot, E0107 when missing). */
static Stmt *parse_goto(Parser *p) {
    Token kw = p_advance(p);
    Stmt *s = ast_new_stmt(&p->c->arena, STMT_GOTO, kw.span);
    s->goto_.kw_span = kw.span;
    if (!p->dialect.new_syntax) {
        p_t1_reject(p, kw.span, "the goto statement `SEE YOU AT THE PARTY`");
        p_recover(p);
        return p_error_stmt(p, kw.span);
    }
    if (!p_parse_name(p, kw.kind, kw.span, &s->goto_.label)) {
        p_recover(p);
        return p_error_stmt(p, kw.span);
    }
    s->span = span_join(kw.span, s->goto_.label.span);
    if (!p_expect_eol(p, "the label name")) return p_error_stmt(p, s->span);
    return s;
}

/* WHO IS YOUR DADDY AND WHAT DOES HE DO expr EOL arm* STOP WHINING EOL
 *   arm := MY DAD IS expr (',' expr)* EOL stmt* | YOU LACK DISCIPLINE EOL stmt*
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
                                    "statement before the first `MY DAD IS` of the switch");
        diag_primary_label(e, d, "not inside any case");
        diag_label(e, d, kw.span, "the switch starts here");
        diag_help(e, d, "start a case with `MY DAD IS <value>` (or `YOU LACK DISCIPLINE` for the default) "
                        "before its statements");
    }
    while (end == BE_MID) {
        Token arm = p_advance(p);
        SwitchCase c;
        memset(&c, 0, sizeof c);
        c.span = arm.span;
        if (arm.kind == TK_MY_DAD_IS) {
            for (;;) {
                Expr *cv = parse_expr(p, vec_len(c.values) == 0 ? "after `MY DAD IS`" : "after `,`");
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


/* ---- M7: assertions, panics, statics, defer ---------------------------------------- */

static bool is_word_byte(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
}

/* AssertInfo.cond_text (ast.h): the source text of the condition span `s`
 * with every run of blanks, line breaks and `//` comments between two
 * tokens replaced by one space, and string and character literals copied
 * as written. A linear scan of the bytes (the span holds exactly the
 * condition's tokens, so it neither starts nor ends with a blank). */
static StrId cond_source_text(Parser *p, Span s) {
    const char *t = p->src->text;
    uint32_t i = s.lo, hi = s.hi;
    char *buf;
    size_t n = 0;
    bool space = false;
    if (s.file != p->src->id || hi < i) return compiler_intern(p->c, "", 0);
    buf = arena_alloc(&p->c->arena, (size_t)(hi - i) + 1);
    while (i < hi) {
        char c = t[i];
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f' || c == '\v') {
            space = n > 0;
            i++;
            continue;
        }
        if (c == '/' && i + 1 < hi && t[i + 1] == '/') {
            while (i < hi && t[i] != '\n') i++;
            space = n > 0;
            continue;
        }
        if (space) {
            buf[n++] = ' ';
            space = false;
        }
        if (c == '"' || (c == '\'' && (i == s.lo || !is_word_byte(t[i - 1])))) {
            /* a string (raw line breaks allowed) or a character literal (one
             * line), copied up to its closing quote */
            char q = c;
            buf[n++] = t[i++];
            while (i < hi) {
                char d = t[i];
                if (q == '\'' && d == '\n') break;
                buf[n++] = t[i++];
                if (d == '\\' && i < hi) {
                    buf[n++] = t[i++];
                    continue;
                }
                if (d == q) break;
            }
            continue;
        }
        buf[n++] = c;
        i++;
    }
    return compiler_intern(p->c, buf, n);
}

/* TRUST ME cond [',' msg] after the phrase `kw` (consumed), into *a; *span
 * gets the phrase through the last expression. Returns false after
 * reporting (the line recovered). The end of the line is the caller's. */
static bool parse_assert_info(Parser *p, const Token *kw, AssertInfo *a, Span *span) {
    Expr *c;
    a->kw_span = kw->span;
    c = parse_expr(p, "after `TRUST ME`");
    if (c->kind == EXPR_ERROR) {
        p_recover(p);
        return false;
    }
    a->cond = c;
    a->cond_span = p_outer_span(c);
    a->cond_text = cond_source_text(p, a->cond_span);
    if (p->trace && a->cond_span.file == p->src->id) { /* M8: fmt keeps this text as written */
        FmtSpan vs;
        vs.lo = a->cond_span.lo;
        vs.hi = a->cond_span.hi;
        vec_push(&p->c->arena, p->trace->verbatim, vs);
    }
    *span = span_join(kw->span, a->cond_span);
    if (p_kind(p) == TK_COMMA) {
        Token comma = p_advance(p);
        Expr *m = parse_expr(p, "after `,`");
        a->comma_span = comma.span;
        if (m->kind == EXPR_ERROR) {
            p_recover(p);
            return false;
        }
        a->msg = m;
        *span = span_join(*span, p_outer_span(m));
    }
    return true;
}

/* TRUST ME cond [, msg] EOL in a function body: STMT_ASSERT. */
static Stmt *parse_assert(Parser *p) {
    Token kw = p_advance(p);
    Stmt *s = ast_new_stmt(&p->c->arena, STMT_ASSERT, kw.span);
    Span span = kw.span;
    if (!p->dialect.new_syntax) {
        p_t1_reject(p, kw.span, "the assertion `TRUST ME`");
        p_recover(p);
        return p_error_stmt(p, kw.span);
    }
    if (!parse_assert_info(p, &kw, &s->assert_, &span)) return p_error_stmt(p, span);
    s->span = span;
    if (!p_expect_eol(p, s->assert_.msg ? "the message" : "the condition")) return p_error_stmt(p, s->span);
    return s;
}

/* WHAT THE FUCK DID I DO WRONG [msg] EOL in a function body: STMT_PANIC. */
static Stmt *parse_panic(Parser *p) {
    Token kw = p_advance(p);
    Stmt *s = ast_new_stmt(&p->c->arena, STMT_PANIC, kw.span);
    Expr *m;
    s->panic.kw_span = kw.span;
    if (!p->dialect.new_syntax) {
        p_t1_reject(p, kw.span, "the panic statement `WHAT THE FUCK DID I DO WRONG`");
        p_recover(p);
        return p_error_stmt(p, kw.span);
    }
    if (p_at_eol(p) || p_kind(p) == TK_SHUT_UP) {
        p_expect_eol(p, "`WHAT THE FUCK DID I DO WRONG`");
        return s;
    }
    m = parse_expr(p, "after `WHAT THE FUCK DID I DO WRONG`");
    if (m->kind == EXPR_ERROR) {
        p_recover(p);
        return p_error_stmt(p, kw.span);
    }
    s->panic.msg = m;
    s->span = span_join(kw.span, p_outer_span(m));
    if (!p_expect_eol(p, "the panic message")) return p_error_stmt(p, s->span);
    return s;
}

static bool accept_var_kw(TokenKind k) { return k == TK_HEY_CHRISTMAS_TREE || k == TK_IT_CANT_BE_BARGAINED_WITH; }

/* STAY HERE (consumed: `st`) not followed by HEY CHRISTMAS TREE: E0132 at the
 * token that follows (after the phrase at the end of the line). */
static void stay_here_without_decl(Parser *p, const Token *st) {
    DiagEngine *e = &p->c->diag;
    const Token *t = p_peek(p);
    Diagnostic *d;
    if (already_reported(t->kind)) return;
    d = diag_report(e, DIAG_E0132, p_kind_at_eol(t->kind) ? p_after(st->span) : t->span,
                    "expected `HEY CHRISTMAS TREE` after `STAY HERE`, found %s", p_describe(p, t));
    diag_primary_label(e, d, "expected `HEY CHRISTMAS TREE` here");
    diag_label(e, d, st->span, "a static local starts here");
    diag_help(e, d, "a static local is written `STAY HERE HEY CHRISTMAS TREE name[: T] [YOU SET US UP value]`");
}

/* [@align(n)] STAY HERE HEY CHRISTMAS TREE ... in a function body: a
 * STMT_DECL with decl.is_static (the declaration is the M2/M3 form, its
 * two-line initialiser never a 1.x slot). `attrs`: the attribute lines
 * before it, or NULL. Before IT CAN'T BE BARGAINED WITH: E0132, then the constant is
 * parsed as usual; before anything else: E0132, the line skipped. */
static Stmt *parse_static_local(Parser *p, const LayoutAttrs *attrs) {
    Token st = p_advance(p);
    DiagEngine *e = &p->c->diag;
    const Token *t;
    Token kw;
    Stmt *s;
    Span span;
    if (!p->dialect.new_syntax) {
        p_t1_reject(p, st.span, "the static local `STAY HERE`");
        p_recover(p);
        return p_error_stmt(p, st.span);
    }
    if (p_kind(p) == TK_IDENT) p_phrase_typo_if(p, accept_var_kw); /* `STAY HERE HEY CHRISTMAS TRE x` */
    t = p_peek(p);
    if (t->kind == TK_IT_CANT_BE_BARGAINED_WITH) {
        Diagnostic *d = diag_report(e, DIAG_E0132, st.span, "`STAY HERE` before `IT CAN'T BE BARGAINED WITH`: constants are already static");
        diag_primary_label(e, d, "not needed");
        diag_label(e, d, t->span, "a constant");
        diag_help(e, d, "drop `STAY HERE`: a constant is computed at compile time and never changes");
        diag_fixit(e, d, span_make(st.span.file, st.span.lo, t->span.lo), "");
        return parse_decl(p);
    }
    if (t->kind != TK_HEY_CHRISTMAS_TREE) {
        stay_here_without_decl(p, &st);
        p_recover(p);
        return p_error_stmt(p, st.span);
    }
    kw = p_advance(p);
    s = ast_new_stmt(&p->c->arena, STMT_DECL, kw.span);
    /* `true`: the initialiser follows the global rules, never a 1.x slot */
    if (!parse_var_decl(p, &kw, true, &s->decl, &span)) return p_error_stmt(p, span_join(st.span, span));
    s->decl.is_static = true;
    s->decl.static_span = st.span;
    if (attrs) s->decl.attrs = *attrs;
    s->span = span_join(st.span, span);
    return s;
}

/* May the statement `s` (parsed after a defer phrase) be deferred? One
 * simple statement (parse_expr.h "M7 GRAMMAR"): never a block, a
 * declaration, a jump or a multi-line form. */
static bool deferrable(const Stmt *s) {
    switch (s->kind) {
    case STMT_CALL: return !s->call.target && s->call.call && s->call.call->kind != EXPR_READ_INT;
    case STMT_ASSIGN: return s->assign.form != ASSIGN_CHAIN;
    case STMT_PRINT:
    case STMT_FREE:
    case STMT_ASSERT:
    case STMT_PANIC:
    case STMT_EXIT: return true;
    default: return false;
    }
}

/* E0510 at the phrase of a statement that cannot be deferred. */
static void not_deferrable(Parser *p, const Token *first, const Stmt *s, Span defer_kw) {
    DiagEngine *e = &p->c->diag;
    Diagnostic *d;
    const char *what = tk_is_keyword(first->kind) ? arena_printf(&p->c->arena, "`%s`", p_phrase(first->kind))
                                                  : p_describe(p, first);
    if (s && s->kind == STMT_ASSIGN && s->assign.form == ASSIGN_CHAIN)
        what = "a `GET TO THE CHOPPER` chain";
    else if (s && s->kind == STMT_DECL && s->decl.is_static)
        what = "a static local (`STAY HERE`)";
    else if (s && s->kind == STMT_DECL)
        what = s->decl.is_const ? "a constant declaration" : "a variable declaration";
    d = diag_report(e, DIAG_E0510, first->span, "%s cannot be deferred", what);
    diag_primary_label(e, d, "cannot be deferred");
    diag_label(e, d, defer_kw, "deferred here");
    if (s && s->kind == STMT_ASSIGN && s->assign.form == ASSIGN_CHAIN)
        diag_note(e, d, span_none(), "a chain spans several lines; a deferred assignment is one line: `GET TO THE CHOPPER x "
                                     "HERE IS MY INVITATION value`");
    else
        diag_note(e, d, span_none(), "a defer takes one simple statement on its line: a call, an assignment, a print, "
                                     "`YOU'VE JUST BEEN ERASED`, `TRUST ME`, a panic or `I WON'T BE BACK`");
    diag_help(e, d, "move it into a function and defer the call: `REMEMBER WHEN I SAID I'D KILL YOU LAST DO IT NOW "
                    "cleanup()`");
}

/* REMEMBER WHEN I SAID I'D KILL YOU LAST <stmt> (STMT_DEFER): the statement
 * is the rest of the SAME line, parsed by the ordinary statement parser and
 * then checked (deferrable); a block opener there still consumes its block,
 * so a wrong statement is one E0510. Nothing after the phrase is E0131. A
 * nested defer phrase and a label are E0510 before parsing them (the defer
 * never recurses into itself, so a line of 10^5 defer phrases is flat). */
static Stmt *parse_defer(Parser *p) {
    Token kw = p_advance(p);
    DiagEngine *e = &p->c->diag;
    const Token *t = p_peek(p);
    Token first;
    Stmt *body = NULL, *s;
    int tries;
    uint32_t errors;
    if (!p->dialect.new_syntax) {
        p_t1_reject(p, kw.span, "the defer statement `REMEMBER WHEN I SAID I'D KILL YOU LAST`");
        /* one cause, one error: a block opened on the line goes with it
         * (as the default dialect's E0510 consumes it) */
        if (is_body_opener(t->kind))
            skip_block_lines(p);
        else
            p_recover(p);
        return p_error_stmt(p, kw.span);
    }
    if (p_kind_at_eol(t->kind) || t->kind == TK_SHUT_UP) {
        Diagnostic *d = diag_report(e, DIAG_E0131, kw.span, "nothing to defer after `REMEMBER WHEN I SAID I'D KILL YOU LAST`");
        diag_primary_label(e, d, "expected a statement after this, on the same line");
        diag_help(e, d, "write the statement on the same line: `REMEMBER WHEN I SAID I'D KILL YOU LAST DO IT NOW cleanup()`");
        p_expect_eol(p, "`REMEMBER WHEN I SAID I'D KILL YOU LAST`");
        p_skip_newlines(p);
        t = p_peek(p);
        if (tk_is_keyword(t->kind) && !is_block_closer(t->kind) && !is_mid_token(t->kind) &&
            (kw_class(t->kind) == KC_STMT || kw_class(t->kind) == KC_OPEN || kw_class(t->kind) == KC_BANNER))
            diag_note(e, d, t->span, "this statement on the next line is not deferred: it runs right away");
        return p_error_stmt(p, kw.span);
    }
    if (t->kind == TK_REMEMBER_WHEN_I_SAID_ID_KILL_YOU_LAST || t->kind == TK_LETS_PARTY) {
        first = *t;
        not_deferrable(p, &first, NULL, kw.span);
        p_recover(p);
        return p_error_stmt(p, kw.span);
    }
    errors = e->error_count;
    for (tries = 0; tries < 2 && !body; tries++) {
        /* a second try only after a phrase-typo rewrite of this line's next
         * words (parse_stmt returned NULL without leaving the line) */
        t = p_peek(p);
        if (tries > 0 && ((t->flags & TF_LINE_START) || p_kind_at_eol(t->kind))) break;
        first = *t;
        body = parse_stmt(p);
    }
    if (!body) return p_error_stmt(p, kw.span); /* reported (a type declaration, an import, ...) */
    if (body->kind == STMT_ERROR) return p_error_stmt(p, span_join(kw.span, body->span));
    if (!deferrable(body)) {
        /* one cause, one error: a statement that already has an error of
         * its own (`HEY CHRISTMAS TREE x YOU SET US UP (`) gets no E0510;
         * a phrase typo's E0110 does not count (the statement is fine) */
        if (e->error_count == errors || (tries > 1 && e->error_count == errors + 1))
            not_deferrable(p, &first, body, kw.span);
        return p_error_stmt(p, span_join(kw.span, body->span));
    }
    s = ast_new_stmt(&p->c->arena, STMT_DEFER, span_join(kw.span, body->span));
    s->defer.body = body;
    s->defer.kw_span = kw.span;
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

/* ---- M6: where a top-level declaration goes ------------------------------------------ */

/* Every top-level declaration the parser creates (functions, main, globals,
 * constants, types, imports, externs, compile-time ifs): Decl.module is set,
 * and it goes into the current arm of the innermost open compile-time if
 * (Parser.ctifs), or else into the module vec of its kind (ast.h). */
static void add_top_decl(Parser *p, Decl *d) {
    Arena *a = &p->c->arena;
    d->module = p->m;
    if (vec_len(p->ctifs) > 0) {
        Decl *ct = vec_last(p->ctifs);
        ComptimeArm *arm = &vec_last(ct->comptime_if.arms);
        vec_push(a, arm->items, d);
        return;
    }
    switch (d->kind) {
    case DECL_MAIN:
    case DECL_FUNC: vec_push(a, p->m->decls, d); break;
    case DECL_VAR: vec_push(a, p->m->globals, d); break;
    case DECL_RECORD:
    case DECL_ENUM:
    case DECL_TYPEDEF: vec_push(a, p->m->types, d); break;
    case DECL_IMPORT: vec_push(a, p->m->imports, d); break;
    case DECL_EXTERN_FUNC:
    case DECL_EXTERN_VAR: vec_push(a, p->m->externs, d); break;
    case DECL_COMPTIME_IF: vec_push(a, p->m->comptime_ifs, d); break;
    case DECL_STATIC_ASSERT: vec_push(a, p->m->static_asserts, d); break; /* M7 */
    }
}

/* ---- M5: layout attributes and type declarations ----------------------------------- */

static bool is_record_opener(TokenKind k) {
    return k == TK_IM_A_CYBERNETIC_ORGANISM || k == TK_WERE_TWINS;
}
static bool is_record_closer(TokenKind k) {
    return k == TK_LIVING_TISSUE_OVER_A_METAL_ENDOSKELETON || k == TK_WERE_BASICALLY_THE_SAME;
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
    case TK_COME_WITH_ME_IF_YOU_WANT_TO_LIVE: return "an import (`COME WITH ME IF YOU WANT TO LIVE`)";
    default: return "a struct declaration (`I'M A CYBERNETIC ORGANISM`)";
    }
}

/* M6: a line that only the top level holds and that also ends an unclosed
 * record or enum body at column 1: an enum, a typedef, the extern phrase
 * (opaque records, extern functions and variables) or an import. */
static bool is_top_only_line(TokenKind k) {
    return k == TK_CRUSH_YOUR_ENEMIES || k == TK_IF_IM_NOT_ME_THEN_WHO_THE_HELL_AM_I ||
           k == TK_IM_A_FRIEND_OF_SARAH_CONNOR || k == TK_COME_WITH_ME_IF_YOU_WANT_TO_LIVE;
}

/* What the line at the cursor (starting with `k`) declares, for messages:
 * type_decl_what, except that the extern phrase is an opaque record only
 * before a record opener (M6: an extern function or variable otherwise). */
static const char *decl_line_what(Parser *p, TokenKind k) {
    if (k == TK_IM_A_FRIEND_OF_SARAH_CONNOR && p_kind(p) == k && !is_record_opener(p_peek_at(p, 1)->kind))
        return "an extern declaration (`I'M A FRIEND OF SARAH CONNOR`)";
    return type_decl_what(k);
}

/* M6: E0605 for an import line inside a function or record body (the cursor
 * at the phrase; `where` names the body); under --std=t1 E0109. The line is
 * consumed. */
static void import_in_body(Parser *p, const char *where) {
    DiagEngine *e = &p->c->diag;
    Token kw = p_advance(p);
    Diagnostic *d;
    uint32_t end = kw.span.hi;
    const char *text = p->src->text;
    if (!p->dialect.new_syntax) {
        p_t1_reject(p, kw.span, "an import (`COME WITH ME IF YOU WANT TO LIVE`)");
        p_skip_line(p);
        return;
    }
    while (end < p->src->len && text[end] != '\n') end++;
    while (end > kw.span.hi && (text[end - 1] == ' ' || text[end - 1] == '\t' || text[end - 1] == '\r')) end--;
    d = diag_report(e, DIAG_E0605, kw.span, "an import inside %s", where);
    diag_primary_label(e, d, "imports are top-level lines");
    diag_help(e, d, "move the line `%s` to the top level of the file, outside every function and record",
              p_span_str_short(p, span_make(kw.span.file, kw.span.lo, end)));
    diag_note(e, d, span_none(), "the names a module declares are used through its qualifier everywhere in the "
                                 "file, so the import itself is never local");
    p_skip_line(p);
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

/* ---- M6: the FFI attribute lines (@export, @link) ---------------------------------- */

static void ffi_init(FfiAttrs *f) {
    memset(f, 0, sizeof *f);
    f->export_span = span_none();
    f->export_name_span = span_none();
    f->inline_span = span_none();
    f->noreturn_span = span_none();
}

static bool ffi_any(const FfiAttrs *f) { return f->export_ || vec_len(f->links) > 0 || f->inline_ || f->noreturn; }

/* STRING+ at the cursor (adjacent literals concatenated, as everywhere):
 * the interned bytes, their length and the span of all of them. The cursor
 * must be at a TK_STRING. */
static StrId string_run(Parser *p, size_t *len, Span *span) {
    Token first = p_advance(p);
    StrBuf sb;
    *span = first.span;
    if (p_kind(p) != TK_STRING) {
        *len = first.v.s ? intern_len(first.v.s) : 0;
        return first.v.s ? first.v.s : compiler_intern(p->c, "", 0);
    }
    strbuf_init(&sb, &p->c->arena);
    if (first.v.s) strbuf_append(&sb, first.v.s, intern_len(first.v.s));
    while (p_kind(p) == TK_STRING) {
        Token next = p_advance(p);
        if (next.v.s) strbuf_append(&sb, next.v.s, intern_len(next.v.s));
        *span = span_join(*span, next.span);
    }
    *len = sb.len;
    return compiler_intern(p->c, sb.data ? sb.data : "", sb.len);
}

/* The `( STRING )` argument of @export / @link (the cursor at `(`), into
 * *out / *out_span. Reports `code` (E0618 / E0624) for anything but one
 * non-empty string, E0113 for a missing `)`. Returns false after reporting
 * (nothing is skipped). */
static bool attr_string_arg(Parser *p, const Token *at, DiagCode code, const char *usage, StrId *out, Span *out_span) {
    DiagEngine *e = &p->c->diag;
    Token lp = p_advance(p);
    const Token *t = p_peek(p);
    size_t len;
    Diagnostic *d;
    if (t->kind != TK_STRING) {
        if (!already_reported(t->kind)) {
            d = diag_report(e, code, p_kind_at_eol(t->kind) ? p_after(lp.span) : t->span,
                            "expected a string after `@%s(`, found %s", at->v.s, p_describe(p, t));
            diag_primary_label(e, d, "expected a string literal here");
            diag_help(e, d, "%s", usage);
        }
        return false;
    }
    *out = string_run(p, &len, out_span);
    if (len == 0 || memchr(*out, '\0', len) != NULL) {
        d = diag_report(e, code, *out_span, len == 0 ? "the string of `@%s(...)` is empty" : "the string of `@%s(...)` contains a NUL byte",
                        at->v.s);
        diag_primary_label(e, d, len == 0 ? "empty" : "not a valid name");
        diag_help(e, d, "%s", usage);
        return false;
    }
    t = p_peek(p);
    if (t->kind != TK_RPAREN) {
        t = p_peek_bracket_recover(p);
        if (!already_reported(t->kind)) {
            d = diag_report(e, DIAG_E0113, p_kind_at_eol(t->kind) ? p_after(p->last_span) : t->span,
                            "expected `)` to close `@%s(`, found %s", at->v.s, p_describe(p, t));
            diag_primary_label(e, d, "expected `)`");
            diag_label(e, d, lp.span, "`(` opened here");
            diag_fixit(e, d, p_after(*out_span), ")");
        }
        return false;
    }
    p_advance(p);
    return true;
}

#define EXPORT_USAGE                                                                                         \
    "write `@export` (the C symbol is the function's own name) or `@export(\"c_name\")` on its own line, " \
    "directly before `LISTEN TO ME VERY CAREFULLY`"
#define LINK_USAGE                                                                                         \
    "write `@link(\"m\")` on its own line directly before the extern that needs the library (`-lm` is then " \
    "added to the link)"

/* One @export / @link line (the attribute `at` consumed) into *f. */
static void parse_ffi_attr_line(Parser *p, const Token *at, FfiAttrs *f) {
    DiagEngine *e = &p->c->diag;
    Diagnostic *d;
    if (strcmp(at->v.s, "export") == 0) {
        StrId name = NULL;
        Span name_span = span_none(), sp = at->span;
        if (p_kind(p) == TK_LPAREN) {
            if (!attr_string_arg(p, at, DIAG_E0618, EXPORT_USAGE, &name, &name_span)) {
                p_skip_line(p);
                return;
            }
            sp = span_join(at->span, p->last_span);
        }
        if (f->export_) {
            d = diag_report(e, DIAG_E0618, sp, "`@export` written twice before one declaration");
            diag_primary_label(e, d, "repeated");
            diag_label(e, d, f->export_span, "first one here");
            diag_fixit(e, d, sp, "");
        } else {
            f->export_ = true;
            f->export_span = sp;
            f->export_name = name;
            f->export_name_span = name_span;
        }
        p_expect_eol(p, arena_printf(&p->c->arena, "`%s`", p_span_str(p, sp)));
        return;
    }
    /* @link */
    if (p_kind(p) != TK_LPAREN) {
        const Token *t = p_peek(p);
        if (!already_reported(t->kind)) {
            d = diag_report(e, DIAG_E0624, p_kind_at_eol(t->kind) ? at->span : t->span,
                            "`@link` needs the library to link: `@link(\"name\")`");
            diag_primary_label(e, d, "no library named");
            diag_help(e, d, "%s", LINK_USAGE);
        }
        p_skip_line(p);
        return;
    }
    {
        StrId lib;
        Span lib_span;
        if (!attr_string_arg(p, at, DIAG_E0624, LINK_USAGE, &lib, &lib_span)) {
            p_skip_line(p);
            return;
        }
        vec_push(&p->c->arena, f->links, lib);
        vec_push(&p->c->arena, f->link_spans, span_join(at->span, p->last_span));
        p_expect_eol(p, "`@link(...)`");
    }
}

/* M9: one @inline / @noreturn line (the attribute `at` consumed) into *f.
 * Written twice: E0133 / E0134 (the first one is kept, a fix-it deletes
 * the second), like E0618 for a doubled @export. Takes no arguments: the
 * rest of the line is E0102 (p_expect_eol). */
static void parse_fn_attr_line(Parser *p, const Token *at, FfiAttrs *f) {
    DiagEngine *e = &p->c->diag;
    bool inl = strcmp(at->v.s, "inline") == 0;
    bool *flag = inl ? &f->inline_ : &f->noreturn;
    Span *first = inl ? &f->inline_span : &f->noreturn_span;
    if (*flag) {
        Diagnostic *d = diag_report(e, inl ? DIAG_E0133 : DIAG_E0134, at->span,
                                    "`@%s` written twice before one declaration", at->v.s);
        diag_primary_label(e, d, "repeated");
        diag_label(e, d, *first, "first one here");
        diag_fixit(e, d, at->span, "");
    } else {
        *flag = true;
        *first = at->span;
    }
    p_expect_eol(p, arena_printf(&p->c->arena, "`@%s`", at->v.s));
}

/* attrs := (attr | ffiattr | fnattr)+ (parse_expr.h "M5 GRAMMAR", "M6
 * GRAMMAR", "M9 GRAMMAR"): every attribute line at the cursor, with the
 * blank and comment lines between them, into *a and (M6) *f (both
 * initialised first). Under --std=t1 each line is E0109 and skipped. A
 * duplicate @packed / @align is E0127, a duplicate @export E0618, a
 * duplicate @inline E0133, a duplicate @noreturn E0134 (the first one is
 * kept); `@align` without `(n)` E0101. After this the cursor is at the
 * line the attributes apply to. */
static void parse_attr_lines(Parser *p, LayoutAttrs *a, FfiAttrs *f) {
    DiagEngine *e = &p->c->diag;
    attrs_init(a);
    ffi_init(f);
    while (at_attr_line(p)) {
        Token at = p_advance(p);
        bool packed = strcmp(at.v.s, "packed") == 0;
        bool layout = packed || strcmp(at.v.s, "align") == 0;
        if (!p->dialect.new_syntax) {
            p_t1_reject(p, at.span,
                        packed   ? "the layout attribute `@packed`"
                        : layout ? "the layout attribute `@align(n)`"
                                 : arena_printf(&p->c->arena, "the attribute `@%s`", at.v.s));
            p_skip_line(p);
        } else if (!layout && (strcmp(at.v.s, "inline") == 0 || strcmp(at.v.s, "noreturn") == 0)) {
            parse_fn_attr_line(p, &at, f); /* M9 */
        } else if (!layout) {
            parse_ffi_attr_line(p, &at, f);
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
        if (t->kind == TK_IT_CANT_BE_BARGAINED_WITH)
            diag_note(e, d, span_none(), "a constant has no storage of its own to align");
        a->align = NULL;
        a->align_span = span_none();
    }
}

/* M9: E0133 / E0134 for @inline / @noreturn in *f that do not apply to
 * the line at the cursor (inline_ok: a LISTEN TO ME VERY CAREFULLY header
 * follows; noreturn_ok: that or an extern function line); those are
 * cleared, like check_ffi's. */
static void check_fn_attrs(Parser *p, FfiAttrs *f, bool inline_ok, bool noreturn_ok) {
    DiagEngine *e = &p->c->diag;
    const Token *t = p_peek(p);
    const char *found = p_describe(p, t);
    if (f->inline_ && !inline_ok) {
        Diagnostic *d = diag_report(e, DIAG_E0133, f->inline_span,
                                    "`@inline` must be directly before a function (`LISTEN TO ME VERY CAREFULLY`), "
                                    "not %s",
                                    found);
        diag_primary_label(e, d, "not followed by a function");
        if (!p_kind_at_eol(t->kind)) diag_label(e, d, t->span, "this is what follows");
        if (t->kind == TK_ITS_SHOWTIME)
            diag_note(e, d, span_none(), "`IT'S SHOWTIME` is the program's entry point, called once by the C "
                                         "runtime: there is no call to inline");
        else if (t->kind == TK_IM_A_FRIEND_OF_SARAH_CONNOR)
            diag_note(e, d, span_none(), "an extern is defined in C, so its body is not part of this program");
        diag_help(e, d, "write `@inline` on its own line directly before `LISTEN TO ME VERY CAREFULLY` (it is "
                        "only a hint: the C compiler inlines small functions at -O1 and -O2 anyway)");
        f->inline_ = false;
        f->inline_span = span_none();
    }
    if (f->noreturn && !noreturn_ok) {
        Diagnostic *d = diag_report(e, DIAG_E0134, f->noreturn_span,
                                    "`@noreturn` must be directly before a function (`LISTEN TO ME VERY "
                                    "CAREFULLY`) or an extern function, not %s",
                                    found);
        diag_primary_label(e, d, "not followed by a function");
        if (!p_kind_at_eol(t->kind)) diag_label(e, d, t->span, "this is what follows");
        if (t->kind == TK_ITS_SHOWTIME)
            diag_note(e, d, span_none(), "`IT'S SHOWTIME` returns the program's exit status; to stop the program "
                                         "anywhere, use `I WON'T BE BACK code`");
        else if (t->kind == TK_IM_A_FRIEND_OF_SARAH_CONNOR)
            diag_note(e, d, span_none(), "only an extern FUNCTION (`I'M A FRIEND OF SARAH CONNOR name(...)`) can "
                                         "be `@noreturn`");
        diag_help(e, d, "write `@noreturn` on its own line directly before `LISTEN TO ME VERY CAREFULLY` or "
                        "`I'M A FRIEND OF SARAH CONNOR name(...)`");
        f->noreturn = false;
        f->noreturn_span = span_none();
    }
}

/* M6: E0618 / E0624 for the FFI attributes in *f that do not apply to the
 * line at the cursor (export_ok: a function header follows; link_ok: an
 * extern function or variable line follows); those are cleared, so the
 * declaration that follows is parsed (and stored) without them. M9: also
 * @inline (where @export is allowed) and @noreturn (there, or before an
 * extern function: link_ok and `name(` after the extern phrase). */
static void check_ffi(Parser *p, FfiAttrs *f, bool export_ok, bool link_ok) {
    DiagEngine *e = &p->c->diag;
    const Token *t;
    const char *found;
    size_t i;
    bool extern_fn = link_ok && p_kind(p) == TK_IM_A_FRIEND_OF_SARAH_CONNOR &&
                     (p_peek_at(p, 1)->kind == TK_IDENT || keyword_is_soft(p_peek_at(p, 1)->kind)) &&
                     p_peek_at(p, 2)->kind == TK_LPAREN;
    check_fn_attrs(p, f, export_ok, export_ok || extern_fn);
    t = p_peek(p);
    found = p_describe(p, t);
    if (f->export_ && !export_ok) {
        Diagnostic *d = diag_report(e, DIAG_E0618, f->export_span,
                                    "`@export` must be directly before a function (`LISTEN TO ME VERY CAREFULLY`), "
                                    "not %s",
                                    found);
        diag_primary_label(e, d, "not followed by a function");
        if (!p_kind_at_eol(t->kind)) diag_label(e, d, t->span, "this is what follows");
        if (t->kind == TK_ITS_SHOWTIME)
            diag_note(e, d, span_none(), "`IT'S SHOWTIME` is the program's entry point; to call it from C, export a "
                                         "function that does the work");
        else if (t->kind == TK_IM_A_FRIEND_OF_SARAH_CONNOR)
            diag_note(e, d, span_none(), "an extern is defined in C; `@export` makes an ArnoldC function callable "
                                         "from C");
        else if (t->kind == TK_HEY_CHRISTMAS_TREE || t->kind == TK_IT_CANT_BE_BARGAINED_WITH)
            diag_note(e, d, span_none(), "only functions can be exported in this milestone");
        diag_help(e, d, "%s", EXPORT_USAGE);
        f->export_ = false;
        f->export_span = span_none();
        f->export_name = NULL;
        f->export_name_span = span_none();
    }
    if (vec_len(f->links) > 0 && !link_ok) {
        for (i = 0; i < vec_len(f->links); i++) {
            Diagnostic *d = diag_report(e, DIAG_E0624, f->link_spans[i],
                                        "`@link` must be directly before an extern function or variable (`I'M A "
                                        "FRIEND OF SARAH CONNOR`), not %s",
                                        found);
            diag_primary_label(e, d, "not followed by an extern");
            if (!p_kind_at_eol(t->kind)) diag_label(e, d, t->span, "this is what follows");
            diag_help(e, d, "%s", LINK_USAGE);
        }
        vec_clear(f->links);
        vec_clear(f->link_spans);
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
        p_t1_reject(p, t->span, decl_line_what(p, k));
    } else if (!top) {
        Diagnostic *d = diag_report(e, DIAG_E0126, t->span, "%s inside a function", decl_line_what(p, k));
        diag_primary_label(e, d, "not allowed here");
        if (is_record_opener(k) && p_kind_at_eol(p_peek_at(p, 1)->kind))
            diag_note(e, d, span_none(), "a nameless `%s` is an anonymous member only inside a record body",
                      p_phrase(k));
        diag_help(e, d, "records, enums, typedefs and externs are declared at the top level: move it before `IT'S "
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
        if (k == TK_IT_CANT_BE_BARGAINED_WITH)
            diag_note(e, d, span_none(), "records have no constants; declare `IT CAN'T BE BARGAINED WITH` at the top level");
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
        if (is_top_only_line(k) && p_line_col(p, t->span).col > 1) {
            /* an INDENTED enum, typedef, opaque record or extern (M6: or
             * import) line inside the body: declared in the wrong place
             * (E0126 / E0605, like a named record opener here), skipped
             * with its body; the record goes on (at column 1 it is the next
             * top-level declaration, and this body's closer is missing:
             * E0103 below) */
            if (k == TK_COME_WITH_ME_IF_YOU_WANT_TO_LIVE) {
                import_in_body(p, "a record body");
            } else {
                Diagnostic *d = diag_report(e, DIAG_E0126, t->span, "%s inside a record body", decl_line_what(p, k));
                diag_primary_label(e, d, "records hold member lines only");
                diag_help(e, d, "records, enums, typedefs and externs are declared at the top level: move it before "
                                "or after the record");
                if (k == TK_CRUSH_YOUR_ENEMIES) skip_type_body(p, k);
                else p_skip_line(p);
            }
            prev_reported = false;
            continue;
        }
        if (k == TK_EOF || is_toplevel_opener(k) || is_top_only_line(k) ||
            ((k == TK_YOU_HAVE_NO_RESPECT_FOR_LOGIC || k == TK_BULLSHIT_BECAUSE_IM_GOING_TO_SAY_PLEASE ||
              k == TK_BULLSHIT) &&
             enclosing_accepts(p, k))) {
            /* M6: the closer or else of an enclosing compile-time if ends
             * the body too */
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
            FfiAttrs ffi;
            parse_attr_lines(p, &fa, &ffi);
            if (diag_should_stop(e)) break;
            k = p_kind(p);
            check_ffi(p, &ffi, false, false); /* M6: nothing in a body is exported or linked */
            /* only `@align` before a member line; @packed never applies to a
             * member, and an anonymous member reports its own E0127 (an
             * indented type declaration its own E0126, below) */
            if (is_top_only_line(k) && p_line_col(p, p_peek(p)->span).col > 1) continue;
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

/* record := (I'M A CYBERNETIC ORGANISM | WE'RE TWINS) name EOL body closer EOL at the top level: a DECL_RECORD in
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
    if (named) add_top_decl(p, d);
}

static void parse_enum_decl(Parser *p);
static void parse_typedef_decl(Parser *p);

static void parse_compact_header(Parser *p, const Token *open, FuncDecl *f, bool is_extern);

/* M6: header lines after a one-line extern (`GIVE THESE PEOPLE AIR` / `I
 * NEED YOUR CLOTHES ...` on the following lines, as in a multi-line
 * function header): E0101 each, skipped. */
static void extern_header_lines(Parser *p, const FuncDecl *f) {
    DiagEngine *e = &p->c->diag;
    for (;;) {
        TokenKind k;
        Token bad;
        Diagnostic *d;
        p_skip_newlines(p);
        k = p_kind(p);
        if (k != TK_GIVE_THESE_PEOPLE_AIR && k != TK_I_NEED_YOUR_CLOTHES_YOUR_BOOTS_AND_YOUR_MOTORCYCLE) return;
        bad = p_advance(p);
        d = diag_report(e, DIAG_E0101, bad.span,
                        k == TK_GIVE_THESE_PEOPLE_AIR ? "the result type of an extern goes on its line"
                                                      : "the parameters of an extern go inside its parentheses");
        diag_primary_label(e, d, "not part of the extern");
        if (!span_is_none(f->params_span)) diag_label(e, d, f->params_span, "the extern's parameter list");
        diag_help(e, d, "an extern is one line: `I'M A FRIEND OF SARAH CONNOR %s(a: c_int) GIVE THESE PEOPLE AIR "
                        "c_int`",
                  f->name.name ? f->name.name : "f");
        p_skip_line(p);
    }
}

/* extern_fn := I'M A FRIEND OF SARAH CONNOR name '(' [eparams] ')' [GIVE
 * THESE PEOPLE AIR type] EOL (`ex` consumed; the cursor at the name, which
 * is followed by `(`): a DECL_EXTERN_FUNC in AstModule.externs. */
static void parse_extern_func(Parser *p, const Token *ex, const FfiAttrs *ffi) {
    Decl *d = ast_new_decl(&p->c->arena, DECL_EXTERN_FUNC, ex->span);
    FuncDecl *f = &d->func;
    f->open_span = ex->span;
    f->close_span = span_none();
    f->returns_span = span_none();
    f->ellipsis_span = span_none();
    f->params_span = span_none();
    d->ext.kw_span = ex->span;
    d->ffi = *ffi;
    (void)p_parse_name(p, ex->kind, ex->span, &f->name);
    d->span = span_join(ex->span, f->name.span);
    parse_compact_header(p, ex, f, true);
    if (!span_is_none(f->returns_span)) d->span = span_join(d->span, f->returns_span);
    else if (!span_is_none(f->params_span)) d->span = span_join(d->span, f->params_span);
    f->body.span = d->span;
    add_top_decl(p, d);
    extern_header_lines(p, f);
}

/* extern_var := I'M A FRIEND OF SARAH CONNOR name ':' type EOL (`ex`
 * consumed; the cursor at the name, followed by `:`): a DECL_EXTERN_VAR. No
 * initialiser (E0101, same line or the two-line form). */
static void parse_extern_var(Parser *p, const Token *ex, const FfiAttrs *ffi) {
    DiagEngine *e = &p->c->diag;
    Decl *d = ast_new_decl(&p->c->arena, DECL_EXTERN_VAR, ex->span);
    VarDecl *v = &d->var;
    const Token *t;
    Diagnostic *dg;
    d->ext.kw_span = ex->span;
    d->ffi = *ffi;
    (void)p_parse_name(p, ex->kind, ex->span, &v->name);
    v->colon_span = p_advance(p).span;
    v->init_span = span_none();
    v->type = parse_type(p);
    if (!v->type) {
        p_skip_line(p);
        return;
    }
    d->span = span_join(ex->span, v->type->span);
    attrs_init(&v->attrs);
    add_top_decl(p, d);
    t = p_peek(p);
    if (t->kind != TK_YOU_SET_US_UP) {
        if (!p_expect_eol(p, "the extern variable's type")) return;
        p_skip_newlines(p);
        if (p_kind(p) != TK_YOU_SET_US_UP) return;
        t = p_peek(p); /* the two-line form */
    }
    dg = diag_report(e, DIAG_E0101, t->span, "the extern variable `%s` cannot have an initialiser", v->name.name);
    diag_primary_label(e, dg, "an extern variable is defined in C");
    diag_help(e, dg, "set it in the C code that defines `%s`, or declare an ordinary global `HEY CHRISTMAS TREE %s: "
                     "...` instead",
              v->name.name, v->name.name);
    p_skip_line(p);
}

/* opaque := I'M A FRIEND OF SARAH CONNOR (I'M A CYBERNETIC ORGANISM | I'M
 * CYBERNETIC ORGANISM | WE'RE TWINS) name EOL: one line, no body, no closer.
 * An enum or typedef after the extern phrase is E0130 (only records are
 * opaque; the declaration is still read). M6: after the extern phrase ONE
 * token pair decides: a record opener -> opaque, a name followed by `(` ->
 * extern_fn, a name followed by `:` -> extern_var; anything else is E0101
 * and skips the line. `ffi`: the attribute lines before it (@link only
 * survives check_ffi, and only for an extern function or variable). */
static void parse_extern_decl(Parser *p, const FfiAttrs *ffi) {
    Token ex = p_advance(p), open;
    Decl *d;
    RecordDecl *r;
    const Token *t = p_peek(p);
    if ((t->kind == TK_IDENT || keyword_is_soft(t->kind)) &&
        (p_peek_at(p, 1)->kind == TK_LPAREN || p_peek_at(p, 1)->kind == TK_COLON)) {
        /* M6: an extern function or variable */
        if (p_peek_at(p, 1)->kind == TK_LPAREN) parse_extern_func(p, &ex, ffi);
        else parse_extern_var(p, &ex, ffi);
        return;
    }
    if (p_kind(p) == TK_CRUSH_YOUR_ENEMIES || p_kind(p) == TK_IF_IM_NOT_ME_THEN_WHO_THE_HELL_AM_I) {
        /* M5: not an extern and never planned: only records are opaque */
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
        /* M6: anything else after the extern phrase */
        DiagEngine *e = &p->c->diag;
        t = p_peek(p);
        if (!already_reported(t->kind)) {
            Diagnostic *dg = diag_report(e, DIAG_E0101, p_kind_at_eol(t->kind) ? p_after(ex.span) : t->span,
                                         "expected an extern function `name(...)`, an extern variable `name: T` or "
                                         "a record opener after `I'M A FRIEND OF SARAH CONNOR`, found %s",
                                         p_describe(p, t));
            diag_primary_label(e, dg, p_kind_at_eol(t->kind) ? "expected a declaration here" : "not valid here");
            if (t->kind == TK_IDENT || keyword_is_soft(t->kind))
                diag_note(e, dg, span_none(), "a name here is followed by its parameter list `(` or by `:` and "
                                              "its type");
            else if (t->kind == TK_HEY_CHRISTMAS_TREE || t->kind == TK_LISTEN_TO_ME_VERY_CAREFULLY)
                diag_note(e, dg, span_none(), "an extern is written without `%s`: the name follows the phrase "
                                              "directly",
                          p_phrase(t->kind));
            diag_help(e, dg, "a C function: `I'M A FRIEND OF SARAH CONNOR puts(s: *const c_char) GIVE THESE PEOPLE "
                             "AIR c_int`; a C variable: `I'M A FRIEND OF SARAH CONNOR count: c_int`; an opaque C "
                             "type: `I'M A FRIEND OF SARAH CONNOR I'M A CYBERNETIC ORGANISM FILE`");
        }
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
    add_top_decl(p, d);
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
        if (k == TK_COME_WITH_ME_IF_YOU_WANT_TO_LIVE && p_line_col(p, t->span).col > 1) {
            /* M6: an indented import inside the body (at column 1 it is the
             * next top-level line, and this closer is missing: below) */
            import_in_body(p, "an enum body");
            continue;
        }
        if (k == TK_EOF || is_toplevel_opener(k) || is_type_decl_start(k) || k == TK_COME_WITH_ME_IF_YOU_WANT_TO_LIVE ||
            ((k == TK_YOU_HAVE_NO_RESPECT_FOR_LOGIC || k == TK_BULLSHIT_BECAUSE_IM_GOING_TO_SAY_PLEASE) &&
             enclosing_accepts(p, k))) {
            /* (M6: the closer of an enclosing compile-time if ends the body
             * too; BULLSHIT alone is a member name here) */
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
            FfiAttrs ffi;
            parse_attr_lines(p, &a, &ffi);
            check_attrs(p, &a, false, false);
            check_ffi(p, &ffi, false, false);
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
    if (named) add_top_decl(p, d);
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
    add_top_decl(p, d);
}

/* A top-level type declaration at the cursor (is_type_decl_start), with the
 * attribute lines before it (already checked by check_attrs / check_ffi:
 * only a record keeps layout ones, only an extern function or variable
 * @link ones). */
static void parse_type_decl(Parser *p, const LayoutAttrs *attrs, const FfiAttrs *ffi) {
    TokenKind k = p_kind(p);
    if (!p->dialect.new_syntax) {
        reject_type_decl(p, true);
        return;
    }
    if (is_record_opener(k)) parse_record_decl(p, attrs);
    else if (k == TK_CRUSH_YOUR_ENEMIES) parse_enum_decl(p);
    else if (k == TK_IF_IM_NOT_ME_THEN_WHO_THE_HELL_AM_I) parse_typedef_decl(p);
    else parse_extern_decl(p, ffi);
}

/* M5: attribute lines inside a function body (the cursor at the first):
 * `@align(n)` applies to a local HEY CHRISTMAS TREE (VarDecl.attrs; M7: also
 * a STAY HERE static);
 * anything else after them is E0127, and the line itself is parsed by the
 * block loop as usual. Returns the declaration, or NULL. */
static Stmt *parse_local_attrs(Parser *p) {
    LayoutAttrs a;
    FfiAttrs ffi;
    TokenKind k;
    parse_attr_lines(p, &a, &ffi);
    k = p_kind(p);
    /* before a type declaration (or M6 an import), which is E0126 / E0605
     * here itself: the attributes go with it (one cause, one error) */
    if (!is_type_decl_start(k) && k != TK_COME_WITH_ME_IF_YOU_WANT_TO_LIVE) {
        check_attrs(p, &a, false, k == TK_HEY_CHRISTMAS_TREE || k == TK_STAY_HERE);
        check_ffi(p, &ffi, false, false);
    }
    if (k == TK_HEY_CHRISTMAS_TREE) {
        Stmt *s = parse_decl(p);
        if (s->kind == STMT_DECL) s->decl.attrs = a;
        return s;
    }
    if (k == TK_STAY_HERE) return parse_static_local(p, &a); /* M7 */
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
    case TK_IT_CANT_BE_BARGAINED_WITH:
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
    /* M7 */
    case TK_WHAT_THE_FUCK_DID_I_DO_WRONG:
        return parse_panic(p);
    case TK_TRUST_ME:
        return parse_assert(p);
    case TK_STAY_HERE:
        return parse_static_local(p, NULL);
    case TK_SEE_YOU_AT_THE_PARTY:
        return parse_goto(p);
    case TK_REMEMBER_WHEN_I_SAID_ID_KILL_YOU_LAST:
        return parse_defer(p);
    case TK_YOUVE_JUST_BEEN_ERASED: /* M4 */
        return parse_free(p);
    /* M5: type declarations are top-level only (E0126; t1: E0109) */
    case TK_IM_A_CYBERNETIC_ORGANISM:
    case TK_WERE_TWINS:
    case TK_CRUSH_YOUR_ENEMIES:
    case TK_IF_IM_NOT_ME_THEN_WHO_THE_HELL_AM_I:
    case TK_IM_A_FRIEND_OF_SARAH_CONNOR:
        reject_type_decl(p, false);
        return NULL;
    case TK_COME_WITH_ME_IF_YOU_WANT_TO_LIVE: /* M6: imports are top-level lines (E0605; t1: E0109) */
        import_in_body(p, "a function");
        p_skip_orphans(p);
        return NULL;
    case TK_LIVING_TISSUE_OVER_A_METAL_ENDOSKELETON:
    case TK_WERE_BASICALLY_THE_SAME:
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
    p->fmt_bias++; /* M8 fmt: header lines one level under IT'S SHOWTIME */
    Decl *decl = ast_new_decl(&p->c->arena, DECL_MAIN, open.span);
    FuncDecl *f = &decl->func;
    BlockEnd end;

    f->name.name = NULL;
    f->name.span = open.span;
    f->open_span = open.span;
    f->header = FUNC_HEADER_MAIN;
    add_top_decl(p, decl);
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
    p->fmt_bias--;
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
 *   '(' [param (',' param)*] [',' '...'] ')' [GIVE THESE PEOPLE AIR [type]] EOL
 *   param := name [':' type]          (is_extern, M6: name ':' type)
 * M6: a final `...` makes f variadic (FuncDecl.variadic, ellipsis_span);
 * `...` with no named parameter before it, or not last, is E0616 and is
 * dropped (the rest of the list is still parsed). An extern parameter
 * without `: type` is E0101 (dropped too). Consumes the line. */
static void parse_compact_header(Parser *p, const Token *open, FuncDecl *f, bool is_extern) {
    Token lp = p_advance(p), rp;
    p_fmt_role(p, &lp, FR_CALL_PAREN);
    DiagEngine *e = &p->c->diag;
    Diagnostic *d;
    const char *usage = is_extern ? "an extern is written `I'M A FRIEND OF SARAH CONNOR f(a: c_int, b: *const c_char) "
                                    "GIVE THESE PEOPLE AIR c_int`, every parameter with a name and a type"
                                  : "a one-line header is written `LISTEN TO ME VERY CAREFULLY f(a: i64, b: i64) GIVE "
                                    "THESE PEOPLE AIR i64`";
    f->header = FUNC_HEADER_COMPACT;
    f->legacy_header = false;
    if (p_kind(p) != TK_RPAREN) {
        for (;;) {
            Param prm;
            const Token *t = p_peek(p);
            memset(&prm, 0, sizeof prm);
            if (t->kind == TK_ELLIPSIS) {
                /* M6: `...` (C11: after at least one named parameter, last) */
                Token el = p_advance(p);
                bool ok = true;
                if (vec_len(f->params) == 0) {
                    d = diag_report(e, DIAG_E0616, el.span, "`...` needs a named parameter before it");
                    diag_primary_label(e, d, "no named parameter before `...`");
                    diag_note(e, d, span_none(), "C reads the variable arguments starting after the last named "
                                                 "parameter (va_start), so there must be one");
                    diag_help(e, d, "name the first argument: `%s(fmt: *const c_char, ...)`",
                              f->name.name ? f->name.name : "f");
                    ok = false;
                }
                if (p_kind(p) == TK_COMMA) {
                    if (ok) {
                        d = diag_report(e, DIAG_E0616, el.span, "`...` must be the last parameter");
                        diag_primary_label(e, d, "more parameters follow");
                        diag_help(e, d, "move `...` to the end of the parameter list");
                    }
                    p_advance(p);
                    continue;
                }
                if (ok) {
                    f->variadic = true;
                    f->ellipsis_span = el.span;
                }
                t = p_peek(p);
                if (t->kind == TK_RPAREN) break;
                t = p_peek_bracket_recover(p);
                if (!already_reported(t->kind)) {
                    d = diag_report(e, DIAG_E0113, p_kind_at_eol(t->kind) ? p_after(el.span) : t->span,
                                    "expected `)` after `...` (it ends the parameter list), found %s", p_describe(p, t));
                    diag_primary_label(e, d, "expected `)`");
                    diag_label(e, d, lp.span, "`(` opened here");
                    if (p_kind_at_eol(t->kind) || (t->flags & TF_NL_BEFORE)) diag_fixit(e, d, p_after(el.span), ")");
                }
                p_skip_line(p);
                return;
            }
            if (t->kind != TK_IDENT && !keyword_is_soft(t->kind)) {
                t = p_peek_bracket_recover(p);
                if (!already_reported(t->kind)) {
                    d = diag_report(e, DIAG_E0107, p_kind_at_eol(t->kind) ? p_after(p->last_span) : t->span,
                                    "expected a parameter name, found %s", p_describe(p, t));
                    diag_primary_label(e, d, "expected a name here");
                    diag_help(e, d, "%s", usage);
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
                vec_push(&p->c->arena, f->params, prm);
            } else if (is_extern) {
                /* M6: C needs every parameter's type */
                t = p_peek(p);
                if (!already_reported(t->kind)) {
                    d = diag_report(e, DIAG_E0101, prm.name.span, "the extern parameter `%s` needs a type",
                                    prm.name.name);
                    diag_primary_label(e, d, "expected `: T` after it");
                    diag_help(e, d, "extern parameters are written `name: T` (`%s: c_int`, `%s: *const c_char`)",
                              prm.name.name, prm.name.name);
                }
            } else {
                vec_push(&p->c->arena, f->params, prm);
            }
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
    p_expect_eol(p, is_extern ? "the extern's parameter list" : "the parameter list");
}

/* LISTEN TO ME VERY CAREFULLY name EOL
 * (I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE name [':' type] EOL)*
 * [GIVE THESE PEOPLE AIR [type] EOL] stmt* HASTA LA VISTA, BABY
 * or (M3) the compact header LISTEN TO ME VERY CAREFULLY name(a: T, b)
 * [GIVE THESE PEOPLE AIR [type]] on one line (parse_compact_header). The
 * parameter and return types are M3 (E0109 under t1). */
static void parse_method(Parser *p, const FfiAttrs *ffi) {
    Token open = p_advance(p);
    p->fmt_bias++; /* M8 fmt: legacy header lines one level under the opener */
    Decl *decl = ast_new_decl(&p->c->arena, DECL_FUNC, open.span);
    FuncDecl *f = &decl->func;
    DiagEngine *e = &p->c->diag;
    BlockEnd end;

    f->open_span = open.span;
    f->legacy_header = true;
    f->header = FUNC_HEADER_LEGACY;
    f->ellipsis_span = span_none();
    decl->ffi = *ffi; /* M6: @export (checked by check_ffi) */
    add_top_decl(p, decl);

    if (!p_parse_name(p, open.kind, open.span, &f->name)) {
        f->name.name = NULL;
        f->name.span = open.span;
        p_skip_line(p);
    } else if (p_kind(p) == TK_LPAREN) {
        if (!p->dialect.new_syntax) {
            p_t1_reject(p, p_peek(p)->span, "a one-line function header (a parameter list in parentheses after the name)");
            p_skip_line(p);
        } else {
            parse_compact_header(p, &open, f, false);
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

    p->fmt_bias--;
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
 * unrecognised block: a function, main, (M5) a type declaration or (M6) an
 * import. */
static bool is_toplevel_opener_kind(TokenKind k) {
    return is_toplevel_opener(k) || is_type_decl_start(k) || k == TK_COME_WITH_ME_IF_YOU_WANT_TO_LIVE;
}

/* M3: a top-level HEY CHRISTMAS TREE (global) or IT CAN'T BE BARGAINED WITH (constant):
 * a DECL_VAR in AstModule.globals. E0109 under --std=t1. M5: `attrs` are
 * the attribute lines before it (checked: only `@align` of a global). */
static void parse_global(Parser *p, const LayoutAttrs *attrs) {
    Token kw = p_advance(p);
    VarDecl v;
    Span span;
    Decl *d;
    if (!p->dialect.new_syntax) {
        p_t1_reject(p, kw.span,
                    kw.kind == TK_IT_CANT_BE_BARGAINED_WITH ? "a constant (`IT CAN'T BE BARGAINED WITH`)"
                                                 : "a global variable (`HEY CHRISTMAS TREE` outside a method)");
        p_recover(p);
        return;
    }
    memset(&v, 0, sizeof v);
    if (!parse_var_decl(p, &kw, true, &v, &span)) return;
    v.attrs = *attrs;
    d = ast_new_decl(&p->c->arena, DECL_VAR, span);
    d->var = v;
    add_top_decl(p, d);
}

/* M7: TRUST ME cond [, msg] EOL at the top level (also inside a
 * compile-time if): a DECL_STATIC_ASSERT through add_top_decl (sema checks
 * it after layout: E0418 / E0419). Dropped when its line has a syntax
 * error. E0109 under --std=t1. */
static void parse_static_assert(Parser *p) {
    Token kw = p_advance(p);
    AssertInfo a;
    Span span = kw.span;
    Decl *d;
    if (!p->dialect.new_syntax) {
        p_t1_reject(p, kw.span, "a static assertion (`TRUST ME` outside a function)");
        p_recover(p);
        return;
    }
    memset(&a, 0, sizeof a);
    if (!parse_assert_info(p, &kw, &a, &span)) return;
    if (!p_expect_eol(p, a.msg ? "the message" : "the condition")) return;
    d = ast_new_decl(&p->c->arena, DECL_STATIC_ASSERT, span);
    d->assert_ = a;
    add_top_decl(p, d);
}

/* M7: STAY HERE at the top level (also inside a compile-time if): E0515 at
 * the phrase, then a following HEY CHRISTMAS TREE / IT CAN'T BE BARGAINED WITH is
 * parsed as the global it already is (one error); anything else after the
 * phrase is skipped with the line. E0109 under --std=t1. */
static void parse_top_static(Parser *p, const LayoutAttrs *attrs) {
    DiagEngine *e = &p->c->diag;
    Token st = p_advance(p);
    const Token *t;
    Diagnostic *d;
    if (!p->dialect.new_syntax) {
        p_t1_reject(p, st.span, "the static local `STAY HERE`");
        p_recover(p);
        return;
    }
    if (p_kind(p) == TK_IDENT) p_phrase_typo_if(p, accept_var_kw);
    t = p_peek(p);
    d = diag_report(e, DIAG_E0515, st.span, "`STAY HERE` outside a function");
    diag_primary_label(e, d, "static locals live in function bodies");
    if (accept_var_kw(t->kind)) {
        diag_help(e, d, "drop `STAY HERE`: a top-level `%s` is already static (it lives for the whole program)",
                  p_phrase(t->kind));
        diag_fixit(e, d, span_make(st.span.file, st.span.lo, t->span.lo), "");
        parse_global(p, attrs);
        return;
    }
    diag_help(e, d, "a static local is written `STAY HERE HEY CHRISTMAS TREE name` inside a function; a top-level "
                    "`HEY CHRISTMAS TREE` is already static");
    p_recover(p);
}

/* ---- M6: imports ------------------------------------------------------------------- */

/* Is `t` the identifier `as` in another case (`as`, `As`): a misspelt AS? */
static bool misspelt_as(const Token *t) {
    const char *s = t->kind == TK_IDENT ? t->v.s : NULL;
    return s && (s[0] == 'a' || s[0] == 'A') && (s[1] == 's' || s[1] == 'S') && s[2] == '\0' && strcmp(s, "AS") != 0;
}

/* import := COME WITH ME IF YOU WANT TO LIVE STRING+ [AS name] EOL: a
 * DECL_IMPORT (parse_expr.h "M6 GRAMMAR"). AS is the contextual word (an
 * identifier spelled exactly `AS`). E0109 under --std=t1. */
static void parse_import(Parser *p) {
    DiagEngine *e = &p->c->diag;
    Token kw = p_advance(p);
    const Token *t = p_peek(p);
    Diagnostic *d;
    Decl *decl;
    ImportDecl *im;
    size_t len;
    if (!p->dialect.new_syntax) {
        p_t1_reject(p, kw.span, "an import (`COME WITH ME IF YOU WANT TO LIVE`)");
        p_skip_line(p);
        return;
    }
    if (t->kind != TK_STRING) {
        if (!already_reported(t->kind)) {
            d = diag_report(e, DIAG_E0101, p_kind_at_eol(t->kind) ? p_after(kw.span) : t->span,
                            "expected the module path string after `COME WITH ME IF YOU WANT TO LIVE`, found %s",
                            p_describe(p, t));
            diag_primary_label(e, d, "expected a string here");
            if (t->kind == TK_IDENT && p_kind_at_eol(p_peek_at(p, 1)->kind)) {
                diag_help(e, d, "the path is a string literal: `COME WITH ME IF YOU WANT TO LIVE \"%s\"`", t->v.s);
                diag_fixit(e, d, t->span, arena_printf(&p->c->arena, "\"%s\"", t->v.s));
            } else {
                diag_help(e, d, "an import is written `COME WITH ME IF YOU WANT TO LIVE \"std/libc/stdio\"`, or with "
                                "its own qualifier `COME WITH ME IF YOU WANT TO LIVE \"net/proto\" AS p`");
            }
        }
        p_skip_line(p);
        return;
    }
    decl = ast_new_decl(&p->c->arena, DECL_IMPORT, kw.span);
    im = &decl->import_;
    im->kw_span = kw.span;
    im->as_span = span_none();
    im->path = string_run(p, &len, &im->path_span);
    decl->span = span_join(kw.span, im->path_span);
    t = p_peek(p);
    if (p_ident_is(t, "AS")) {
        Token as = p_advance(p);
        im->as_span = as.span;
        t = p_peek(p);
        if (t->kind == TK_IDENT || keyword_is_soft(t->kind)) {
            Token nt = p_advance(p);
            im->as_name = p_name_expr(p, &nt)->name;
            decl->span = span_join(decl->span, im->as_name.span);
        } else {
            if (!already_reported(t->kind)) {
                d = diag_report(e, DIAG_E0107, p_kind_at_eol(t->kind) ? p_after(as.span) : t->span,
                                "expected a name after `AS`, found %s", p_describe(p, t));
                diag_primary_label(e, d, p_kind_at_eol(t->kind) ? "expected the qualifier here" : "not a name");
                if (p_is_phrase(t->kind))
                    diag_note(e, d, span_none(), "`%s` is an Arnold phrase; a qualifier is a single word",
                              p_phrase(t->kind));
                diag_help(e, d, "`AS name` gives the module the qualifier `name`: `COME WITH ME IF YOU WANT TO LIVE "
                                "\"net/proto\" AS p`, then `p.f(x)`");
            }
            p_skip_line(p);
            return;
        }
    } else if (misspelt_as(t)) {
        Token as = p_advance(p);
        d = diag_report(e, DIAG_E0102, as.span, "expected end of line or `AS` after the module path, found `%s`",
                        as.v.s);
        diag_primary_label(e, d, "write `AS` in capitals");
        diag_help(e, d, "the qualifier is introduced by `AS`: `COME WITH ME IF YOU WANT TO LIVE %s AS name`",
                  p_span_str(p, im->path_span));
        diag_fixit(e, d, as.span, "AS");
        p_skip_line(p);
        add_top_decl(p, decl);
        return;
    }
    add_top_decl(p, decl);
    p_expect_eol(p, im->as_name.name ? "the qualifier" : "the module path");
}

/* ---- M6: compile-time ifs ------------------------------------------------------------ */

/* Skip a top-level compile-time if whose BECAUSE line is at the cursor (or
 * was just consumed), up to and including its closer: every BECAUSE and
 * YOU HAVE NO RESPECT FOR LOGIC line in between is counted (run-time ifs of
 * the functions inside, nested compile-time ifs). Stops at the end of the
 * file. Iterative. */
static void skip_ctif_block(Parser *p) {
    size_t depth = 0;
    p_skip_line(p);
    for (;;) {
        TokenKind k;
        p_skip_newlines(p);
        k = p_kind(p);
        if (k == TK_EOF) return;
        if (k == TK_BECAUSE_IM_GOING_TO_SAY_PLEASE) {
            depth++;
        } else if (k == TK_YOU_HAVE_NO_RESPECT_FOR_LOGIC) {
            if (depth == 0) {
                p_skip_line(p);
                return;
            }
            depth--;
        }
        p_skip_line(p);
    }
}

/* The condition after a compile-time if's BECAUSE / BULLSHIT BECAUSE
 * (consumed: `kw`), a full expression (sema/comptime.c restricts it, E0412);
 * an EXPR_ERROR after a syntax error (the line is skipped). */
static Expr *ctif_cond(Parser *p, const Token *kw, Span *span) {
    Expr *c = parse_expr(p, arena_printf(&p->c->arena, "after `%s`", p_phrase(kw->kind)));
    if (c->kind == EXPR_ERROR) {
        p_skip_line(p);
        return c;
    }
    *span = span_join(kw->span, p_outer_span(c));
    p_expect_eol(p, "the compile-time condition");
    return c;
}

/* ctif := BECAUSE I'M GOING TO SAY PLEASE expr EOL ... (the cursor at the
 * phrase, at the top level): opens a DECL_COMPTIME_IF (added to the current
 * sink first, so a nested one lands in its parent's arm), pushes its
 * BlockFrame and makes its first arm the sink (Parser.ctifs). E0109 under
 * --std=t1 and E0111 past MAX_BLOCK_DEPTH skip the whole block. */
static void open_ctif(Parser *p) {
    DiagEngine *e = &p->c->diag;
    Token kw = p_advance(p);
    Decl *d;
    ComptimeArm arm;
    if (!p->dialect.new_syntax) {
        p_t1_reject(p, kw.span, "a compile-time `if` (`BECAUSE I'M GOING TO SAY PLEASE` outside every function)");
        skip_ctif_block(p);
        return;
    }
    if (vec_len(p->blocks) >= MAX_BLOCK_DEPTH) {
        Diagnostic *dg = diag_report(e, DIAG_E0111, kw.span,
                                     "compile-time ifs nested too deeply: more than %u nested top-level `BECAUSE I'M "
                                     "GOING TO SAY PLEASE` blocks",
                                     (unsigned)MAX_BLOCK_DEPTH);
        diag_primary_label(e, dg, "this block is not checked");
        diag_help(e, dg, "join the conditions with `KNOCK KNOCK` (and) instead of nesting the blocks");
        skip_ctif_block(p);
        return;
    }
    d = ast_new_decl(&p->c->arena, DECL_COMPTIME_IF, kw.span);
    d->comptime_if.taken = -1;
    d->comptime_if.end_span = span_none();
    memset(&arm, 0, sizeof arm);
    arm.kw_span = kw.span;
    arm.cond = ctif_cond(p, &kw, &d->span);
    vec_push(&p->c->arena, d->comptime_if.arms, arm);
    add_top_decl(p, d);
    push_frame(p, kw.kind, kw.span);
    vec_push(&p->c->arena, p->ctifs, d);
}

/* With a compile-time if open: the line at the cursor (starting with `k`)
 * is one of its parts - BULLSHIT BECAUSE ... (a new arm), BULLSHIT (the
 * final arm), YOU HAVE NO RESPECT FOR LOGIC (the end) - handled here
 * (returns true), or anything else (false). An arm after the final
 * BULLSHIT is E0101, as for run-time ifs. */
static bool ctif_part(Parser *p, TokenKind k) {
    DiagEngine *e = &p->c->diag;
    Decl *d = vec_last(p->ctifs);
    BlockFrame *f = &vec_last(p->blocks);
    Token el;
    ComptimeArm arm;
    if (k == TK_YOU_HAVE_NO_RESPECT_FOR_LOGIC) {
        Token close = p_advance(p);
        d->comptime_if.end_span = close.span;
        p_expect_eol(p, "`YOU HAVE NO RESPECT FOR LOGIC`");
        (void)vec_pop(p->blocks);
        (void)vec_pop(p->ctifs);
        return true;
    }
    if (k != TK_BULLSHIT && k != TK_BULLSHIT_BECAUSE_IM_GOING_TO_SAY_PLEASE) return false;
    el = p_advance(p);
    if (el.kind == TK_BULLSHIT && is_word_token(p_peek(p))) {
        /* `BULLSHIT BECAUSE I'M GOING TO SAY PLEAZE c`: a misspelt else-if */
        p_phrase_typo_if(p, is_if_opener);
        if (p_kind(p) == TK_BECAUSE_IM_GOING_TO_SAY_PLEASE) {
            Token rest = p_advance(p);
            el.kind = TK_BULLSHIT_BECAUSE_IM_GOING_TO_SAY_PLEASE;
            el.span = span_join(el.span, rest.span);
        }
    }
    if (f->mid != TK_BULLSHIT) {
        LineCol lc = p_line_col(p, f->span);
        Diagnostic *dg = diag_report(e, DIAG_E0101, el.span, "%s for the compile-time `if` opened at %u:%u",
                                     el.kind == TK_BULLSHIT ? "a second `BULLSHIT`" : "an else-if after `BULLSHIT`",
                                     (unsigned)lc.line, (unsigned)lc.col);
        diag_primary_label(e, dg, "the else branch has already started");
        diag_label(e, dg, f->span, "this `%s`", p_phrase(f->opener));
        if (el.kind != TK_BULLSHIT) diag_help(e, dg, "every else-if comes before the final `BULLSHIT` of its chain");
        p_skip_line(p);
        return true;
    }
    memset(&arm, 0, sizeof arm);
    arm.kw_span = el.span;
    if (el.kind == TK_BULLSHIT_BECAUSE_IM_GOING_TO_SAY_PLEASE) {
        Span sp = el.span;
        arm.cond = ctif_cond(p, &el, &sp);
    } else {
        p_expect_eol(p, "`BULLSHIT`");
        f->mid = TK_NONE;
    }
    vec_push(&p->c->arena, d->comptime_if.arms, arm);
    return true;
}

/* With a compile-time if open: a block closer that is not its own (`CHILL`,
 * `HASTA LA VISTA, BABY`, ...): E0104, and the line is skipped (the
 * compile-time if stays open: functions inside it close their own
 * blocks). */
static void ctif_stray_closer(Parser *p, const Token *t) {
    DiagEngine *e = &p->c->diag;
    const BlockFrame *f = &vec_last(p->blocks);
    LineCol lc = p_line_col(p, f->span);
    Diagnostic *d = diag_report(e, DIAG_E0104, t->span,
                                "`%s` cannot close the compile-time `if` opened at %u:%u: expected `%s`", p_phrase(t->kind),
                                (unsigned)lc.line, (unsigned)lc.col, p_phrase(f->closer));
    diag_primary_label(e, d, "mismatched closer");
    diag_label(e, d, f->span, "compile-time `if` opened here");
    diag_help(e, d, "a top-level `BECAUSE I'M GOING TO SAY PLEASE` holds declarations and ends with `YOU HAVE NO "
                    "RESPECT FOR LOGIC`");
    p_skip_line(p);
}

/* E0626: a statement line inside a top-level compile-time if (the cursor at
 * it). A block statement (a loop, a switch) is skipped with its whole block
 * up to its own closer; anything else with its continuation lines. */
static void ctif_statement(Parser *p) {
    DiagEngine *e = &p->c->diag;
    const Token *t = p_peek(p);
    TokenKind k = t->kind;
    if (!already_reported(k)) {
        Diagnostic *d = diag_report(e, DIAG_E0626, t->span, "a statement (`%s`) inside a top-level compile-time `if`",
                                    p_phrase(k));
        diag_primary_label(e, d, "only declarations are allowed here");
        diag_label(e, d, vec_last(p->blocks).span, "the compile-time `if`");
        diag_note(e, d, span_none(), "a `BECAUSE I'M GOING TO SAY PLEASE` outside every function chooses "
                                     "declarations at compile time: functions, globals, constants, types, imports "
                                     "and externs");
        diag_help(e, d, "put the statement in a function (`LISTEN TO ME VERY CAREFULLY` or `IT'S SHOWTIME`); a run-time "
                        "`if` is a `BECAUSE I'M GOING TO SAY PLEASE` inside a function");
    }
    if (is_body_opener(k)) {
        TokenKind own = closer_for(k);
        size_t depth = 0;
        p_skip_line(p);
        for (;;) {
            TokenKind c;
            p_skip_newlines(p);
            c = p_kind(p);
            if (c == TK_EOF || is_toplevel_opener(c) || is_function_closer(c) || is_top_only_line(c)) return;
            if (is_body_opener(c)) {
                depth++;
            } else if (c == TK_YOU_HAVE_NO_RESPECT_FOR_LOGIC || c == TK_CHILL || c == TK_DO_IT_AGAIN ||
                       c == TK_STOP_WHINING) {
                if (depth == 0) {
                    if (c == own) p_skip_line(p); /* else: the compile-time if's own closer */
                    return;
                }
                depth--;
            }
            p_skip_line(p);
        }
    }
    p_recover(p);
}

/* The top-level loop (parse_expr.h "M6 GRAMMAR": every item of the module
 * and of its compile-time ifs; open compile-time ifs are the explicit
 * stack Parser.ctifs, so nesting never recurses). */
static void parse_top_level(Parser *p, bool *saw_anything) {
    bool lost = false; /* skipping the body of an unrecognised top-level block */
    DiagEngine *e = &p->c->diag;
    for (;;) {
        const Token *t;
        TokenKind k;
        Diagnostic *d;
        LayoutAttrs attrs;
        FfiAttrs ffi;
        bool in_ctif = vec_len(p->ctifs) > 0;
        p_skip_newlines(p);
        if (diag_should_stop(e)) return;
        t = p_peek(p);
        k = t->kind;
        attrs_init(&attrs);
        ffi_init(&ffi);
        if (!lost && at_attr_line(p)) {
            /* M5: attribute lines apply to the declaration after them (M6:
             * @export / @link too) */
            *saw_anything = true;
            parse_attr_lines(p, &attrs, &ffi);
            if (diag_should_stop(e)) return;
            if (attrs_any(&attrs) || ffi_any(&ffi)) (void)p_phrase_typo_if(p, is_toplevel_opener_kind);
            t = p_peek(p);
            k = t->kind;
            check_attrs(p, &attrs, is_record_opener(k),
                        is_record_opener(k) || k == TK_HEY_CHRISTMAS_TREE || k == TK_STAY_HERE);
            check_ffi(p, &ffi, k == TK_LISTEN_TO_ME_VERY_CAREFULLY,
                      k == TK_IM_A_FRIEND_OF_SARAH_CONNOR && !is_record_opener(p_peek_at(p, 1)->kind) &&
                          p_peek_at(p, 1)->kind != TK_CRUSH_YOUR_ENEMIES &&
                          p_peek_at(p, 1)->kind != TK_IF_IM_NOT_ME_THEN_WHO_THE_HELL_AM_I);
        }
        if (k == TK_EOF) break;
        *saw_anything = true;
        if (in_ctif && ctif_part(p, k)) continue; /* M6 */
        if (k == TK_ITS_SHOWTIME) {
            lost = false;
            parse_main(p);
            continue;
        }
        if (k == TK_LISTEN_TO_ME_VERY_CAREFULLY) {
            lost = false;
            parse_method(p, &ffi);
            continue;
        }
        /* a misspelt top-level opener, even one the lexer broke (`IT'S
         * SHOWTME`) or inside a body being skipped, is recovered so the
         * block that follows is parsed rather than skipped */
        if (p_phrase_typo_if(p, is_toplevel_opener_kind)) continue;
        t = p_peek(p); /* the token buffer may have been rebuilt */
        if (is_type_decl_start(k)) {
            /* M5: a record, enum, typedef or opaque record (M6: or extern;
             * also ends the skipping of an unrecognised block: these are
             * top-level only) */
            lost = false;
            parse_type_decl(p, &attrs, &ffi);
            continue;
        }
        if (k == TK_COME_WITH_ME_IF_YOU_WANT_TO_LIVE) { /* M6: top-level only too */
            lost = false;
            parse_import(p);
            continue;
        }
        if (lost) {
            if (is_function_closer(k)) lost = false;
            p_skip_line(p);
            continue;
        }
        if (k == TK_BECAUSE_IM_GOING_TO_SAY_PLEASE) { /* M6: a compile-time if */
            open_ctif(p);
            continue;
        }
        if (already_reported(k)) {
            p_skip_line(p);
            if (in_ctif) p_skip_orphans(p);
            else lost = true;
            continue;
        }
        if (k == TK_HEY_CHRISTMAS_TREE || k == TK_IT_CANT_BE_BARGAINED_WITH) {
            parse_global(p, &attrs); /* M3; M5 attributes */
            continue;
        }
        if (is_block_closer(k) || k == TK_ENOUGH_TALK || is_mid_token(k) || is_type_closer(k)) {
            if (in_ctif && !is_mid_token(k)) {
                ctif_stray_closer(p, t);
                continue;
            }
            d = diag_report(e, DIAG_E0104, t->span, "`%s` does not close any open block", p_phrase(k));
            diag_primary_label(e, d, "no matching opener");
            p_skip_line(p);
            continue;
        }
        if (in_ctif && soft_closer_typo(p)) continue; /* `BULLSHT` */
        if (k == TK_TRUST_ME) { /* M7: a static assertion (also in a compile-time if arm) */
            parse_static_assert(p);
            continue;
        }
        if (k == TK_STAY_HERE) { /* M7: E0515, then the declaration as a global */
            parse_top_static(p, &attrs);
            continue;
        }
        if (!p->dialect.new_syntax && (k == TK_SEE_YOU_AT_THE_PARTY || k == TK_REMEMBER_WHEN_I_SAID_ID_KILL_YOU_LAST)) {
            /* M7 statement phrases: ArnoldC 2 syntax first of all */
            p_t1_reject(p, t->span, k == TK_SEE_YOU_AT_THE_PARTY ? "the goto statement `SEE YOU AT THE PARTY`"
                                                                 : "the defer statement `REMEMBER WHEN I SAID I'D KILL "
                                                                   "YOU LAST`");
            p_recover(p);
            continue;
        }
        if (p_try_phrase_typo(p)) continue;
        if (in_ctif) {
            /* M6: statements are E0626 here; a stray word is E0101 */
            if (tk_is_keyword(k) && kw_class(k) != KC_ATLIT) {
                ctif_statement(p);
            } else {
                p_unknown_line(p, "a declaration (a compile-time `if` holds top-level declarations only)");
                p_recover(p);
            }
            continue;
        }
        if (tk_is_keyword(k) && kw_class(k) != KC_ATLIT) {
            d = diag_report(e, DIAG_E0105, t->span, "`%s` outside of `IT'S SHOWTIME` or a method", p_phrase(k));
            diag_primary_label(e, d, "statement outside of a block");
            diag_help(e, d, "statements go between `IT'S SHOWTIME` and `YOU HAVE BEEN TERMINATED`");
        } else {
            p_unknown_line(p, "`IT'S SHOWTIME` or `LISTEN TO ME VERY CAREFULLY`");
        }
        p_skip_line(p);
        lost = true;
    }
    /* the end of the file: every compile-time if still open is unclosed */
    while (vec_len(p->ctifs) > 0) {
        const BlockFrame *f = &vec_last(p->blocks);
        p_report_unclosed(p, f->opener, f->span, f->closer, p_peek(p));
        (void)vec_pop(p->blocks);
        (void)vec_pop(p->ctifs);
    }
}

static AstModule *parse_file(Compiler *c, const SourceFile *src, bool is_root);

static AstModule *parse_file_traced(Compiler *c, const SourceFile *src, bool is_root, FmtTrace *trace);

AstModule *parse_module(Compiler *c, const SourceFile *src) {
    return parse_file(c, src, true);
}

AstModule *p_parse_module_traced(Compiler *c, const SourceFile *src, FmtTrace *trace) {
    /* as parse_imported_module: fmt formats any module, so a file with no
     * declaration (empty, or only comments) is no E0108 here */
    return parse_file_traced(c, src, false, trace);
}

AstModule *parse_imported_module(Compiler *c, const SourceFile *src) {
    return parse_file(c, src, false);
}

static AstModule *parse_file(Compiler *c, const SourceFile *src, bool is_root) {
    return parse_file_traced(c, src, is_root, NULL);
}

static AstModule *parse_file_traced(Compiler *c, const SourceFile *src, bool is_root, FmtTrace *trace) {
    Parser p;
    bool saw_anything = false;
    DiagEngine *e = &c->diag;
    memset(&p, 0, sizeof p);
    p.c = c;
    p.src = src;
    p.dialect = compiler_dialect(c);
    p.m = ARENA_NEW(&c->arena, AstModule);
    p.m->src = src;
    p.trace = trace;
    lexer_init(&p.lx, c, src);
    parse_top_level(&p, &saw_anything);
    if (is_root && !saw_anything && !diag_has_errors(e)) {
        Diagnostic *d = diag_report(e, DIAG_E0108, eof_span(&p),
                                    "empty program: expected `IT'S SHOWTIME` or `LISTEN TO ME VERY CAREFULLY`");
        diag_help(e, d, "a minimal program is `IT'S SHOWTIME` followed by `YOU HAVE BEEN TERMINATED`");
    }
    return p.m;
}
