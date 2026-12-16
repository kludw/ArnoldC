/* declaim.c - `arnoldc declaim FILE` and the legacy `arnoldc -declaim FILE`
 * (§3.2 src/tools/declaim.c; see declaim.h).
 *
 * The program is turned back into the phrases Arnold would shout, one
 * utterance per line, each ending in "!", in the order of legacy-jvm's
 * Declaimer.scala: main and the methods in source order; a method header as
 * LISTEN TO ME VERY CAREFULLY name / one line per parameter / GIVE THESE
 * PEOPLE AIR; statements with their operands as separate utterances. Two
 * deliberate differences from 1.x, whose declaimer said the Scala toString of
 * some nodes ("YOU SET US UP NumberNode(5)", "WHAT THE FUCK DID I DO WRONG
 * SetValueExpressionNode(...)"): declaration values and the first operand of
 * a chain are spoken as written, and @NO PROBLEMO / @I LIED are spoken as
 * NO PROBLEMO / I LIED rather than 1 / 0.
 *
 * ArnoldC 2 (M2) nodes are spoken in their phrase spelling whatever the
 * source used (symbols become phrases, front/operators.h): an expression
 * as its operands and operator phrases in source order (parentheses are
 * silent), the ternary as IF IT BLEEDS / WE CAN KILL IT / BULLSHIT, a cast
 * as I'M A COP YOU IDIOT with its type, a type alias by its phrase, @min /
 * @max as MIN / MAX with the type, a character literal as its character;
 * one-line and compound assignments, IT'S TURBO TIME / HE'LL LIVE, the new
 * print statements and else-if chains (one YOU HAVE NO RESPECT FOR LOGIC at
 * the end of the chain) by their phrases.
 *
 * M3: a float literal as written by its value ("%.17g", minus sign folded),
 * a call in an expression like a statement call (DO IT NOW name, then its
 * arguments), globals and constants before the functions (HEY CHRISTMAS TREE
 * / IT CAN'T BE BARGAINED WITH, in source order), typed parameters and return types
 * after their names, and the new statements by their phrases: TWO WEEKS with
 * FROM / UNTIL / BY spoken as words, STICK AROUND ... ONE MORE REP, COME ON
 * DO IT ... DO IT AGAIN, LET'S PARTY before a labelled loop, GET OUT,
 * DON'T DISTURB MY FRIEND HE'S DEAD TIRED, the switch phrases, I WON'T BE
 * BACK.
 *
 * M5: type declarations first (records with their member lines, anonymous
 * members by their opener, the opaque I'M A FRIEND OF SARAH CONNOR line,
 * enums with one utterance per member, typedefs), then globals and
 * functions; a function type as FUNCTION TAKING / its parameter types /
 * GIVING / its result; a composite literal as its type name then its
 * elements (a named element's field name before its value); a call of any
 * expression as DO IT NOW then the callee; @align_of / @offset_of as
 * ALIGN OF / OFFSET OF with the type (and the field words).
 *
 * M6: imports first (COME WITH ME IF YOU WANT TO LIVE, the path, AS and the
 * qualifier), then the type declarations, the externs (I'M A FRIEND OF
 * SARAH CONNOR with the name, one I NEED YOUR CLOTHES ... per parameter,
 * AND THE REST for `...`, GIVE THESE PEOPLE AIR and the result; LINK and
 * the library per @link line), the globals, the top-level compile-time ifs
 * (BECAUSE I'M GOING TO SAY PLEASE / the condition / the declarations of
 * each arm / BULLSHIT ... / YOU HAVE NO RESPECT FOR LOGIC), then the
 * functions (EXPORT and the C name before an @export one, AND THE REST for
 * a variadic one; M9: INLINE / NO RETURN before an @inline / @noreturn
 * function, NO RETURN before a @noreturn extern after its LINKs); a qualified type as its qualifier and its name; the M6
 * intrinsics as VA ARG (with the type), VA REST, OS, ARCH, DEBUG, FLAG /
 * HAS FLAG (with the name).
 *
 * The text is then spoken into a file next to the input, with the first tool
 * that works: `say -o <stem>.aiff -f text` (macOS), `espeak-ng -w <stem>.wav
 * -f text` (Linux; also plain `espeak`), else the text itself is written to
 * <stem>.txt. ARNOLDC_DECLAIM=say|espeak-ng|espeak|txt picks one (txt keeps
 * tests and CI deterministic). The path written is printed on stdout.
 * Tools are run with posix_spawnp (proc_run), never through a shell.
 */
#include "tools/declaim.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "compiler.h"
#include "driver/cc.h"
#include "driver/driver.h"
#include "front/lexer.h"
#include "front/operators.h"
#include "front/parse.h"
#include "util/path.h"
#include "util/vec.h"

/* ---- text ----------------------------------------------------------------------- */

static const char *phrase(TokenKind k) {
    const KeywordInfo *ki = keyword_info(k);
    return ki ? ki->phrase : "";
}

/* The phrase of an operator (operators.def: the canonical row). */
static TokenKind binop_token(BinOp op) { return binop_phrase(op); }

/* One utterance: the text, then "!" and a newline. */
static void say(StrBuf *out, const char *text) {
    strbuf_puts(out, text);
    strbuf_puts(out, "!\n");
}

static void say2(StrBuf *out, const char *a, const char *b) {
    strbuf_puts(out, a);
    strbuf_push(out, ' ');
    strbuf_puts(out, b);
    strbuf_puts(out, "!\n");
}

static void say_expr(StrBuf *out, const Expr *e);

/* A type: its Arnold alias phrase when written as one, else its name. M4:
 * a constructor chain is a list (ast.h), spoken outside-in with a loop; the
 * symbol spellings are spoken as their phrases (`*` POINT BLANK, `const`
 * EVERYTHING FREEZES, `[N]` PHASED PLASMA RIFLE IN THE N WATT RANGE). */
static void say_type(StrBuf *out, const TypeExpr *t) {
    while (t) {
        switch (t->kind) {
        case TYPEX_NAME:
            if (t->qualifier.name) say(out, t->qualifier.name); /* M6: `q.T` */
            if (t->alias != TK_NONE) say(out, phrase(t->alias));
            else if (t->name.name) say(out, t->name.name);
            return;
        case TYPEX_PTR:
            say(out, phrase(TK_POINT_BLANK));
            t = t->ptr.pointee;
            break;
        case TYPEX_ARRAY:
            say(out, phrase(TK_PHASED_PLASMA_RIFLE_IN_THE));
            say_expr(out, t->array.size);
            say(out, phrase(TK_WATT_RANGE));
            t = t->array.elem;
            break;
        case TYPEX_SLICE:
            say(out, "slice of");
            t = t->slice.elem;
            break;
        case TYPEX_QUAL:
            if (t->qual.quals & TQ_CONST) say(out, phrase(TK_EVERYTHING_FREEZES));
            if (t->qual.quals & TQ_VOLATILE) say(out, "volatile");
            t = t->qual.base;
            break;
        case TYPEX_FN: { /* M5: parameter lists nest boundedly (MAX_EXPR_DEPTH) */
            size_t i;
            say(out, "FUNCTION TAKING");
            for (i = 0; i < vec_len(t->fn.params); i++) say_type(out, t->fn.params[i]);
            if (t->fn.variadic) say(out, "AND THE REST"); /* M6 */
            say(out, "GIVING");
            t = t->fn.result;
            break;
        }
        }
    }
}

/* An assignment / MARS / free target: `<phrase> name` in one utterance for a
 * plain name (the 1.x shape), else the phrase, then the lvalue (M4). */
static void say_target(StrBuf *out, TokenKind kw, const Expr *target) {
    if (!target || target->kind == EXPR_NAME) {
        say2(out, phrase(kw), target ? target->name.name : "");
        return;
    }
    say(out, phrase(kw));
    say_expr(out, target);
}

/* The spoken form of an operand (never empty for a well-formed AST). */
static void say_expr(StrBuf *out, const Expr *e) {
    size_t i;
    if (!e) return;
    switch (e->kind) {
    case EXPR_INT:
        if (e->int_lit.form == INTLIT_CHAR && e->int_lit.magnitude > 32 && e->int_lit.magnitude < 127) {
            /* a character literal: the character itself */
            strbuf_push(out, (char)e->int_lit.magnitude);
            strbuf_puts(out, "!\n");
            break;
        }
        /* As written (before --std=t1 truncation, which sema applies);
         * hexadecimal, binary and character literals by their value. */
        strbuf_printf(out, "%s%llu!\n", e->int_lit.negative ? "-" : "",
                      (unsigned long long)e->int_lit.magnitude);
        break;
    case EXPR_BOOL:
        /* "@NO PROBLEMO" without the '@', which a speech engine would read
         * out as "at". */
        say(out, e->bool_lit.value ? phrase(TK_AT_NO_PROBLEMO) + 1 : phrase(TK_AT_I_LIED) + 1);
        break;
    case EXPR_STRING: {
        /* One utterance per line: raw newlines in the literal become spaces;
         * other bytes are spoken as they are. */
        size_t i;
        for (i = 0; i < e->str_lit.len; i++) {
            char ch = e->str_lit.bytes[i];
            strbuf_push(out, ch == '\n' || ch == '\r' ? ' ' : ch);
        }
        strbuf_puts(out, "!\n");
        break;
    }
    case EXPR_NAME:
        if (e->qualifier.name) say(out, e->qualifier.name); /* M6 [sema]: `q.name` */
        say(out, e->name.name);
        break;
    case EXPR_CHAIN: {
        size_t i;
        say_expr(out, e->chain.init);
        for (i = 0; i < vec_len(e->chain.steps); i++) {
            const ChainStep *st = &e->chain.steps[i];
            TokenKind k = binop_token(st->op);
            if (k != TK_NONE) say(out, phrase(k));
            say_expr(out, st->operand);
        }
        break;
    }
    case EXPR_CALL: {
        size_t i;
        if (e->call.callee && e->call.callee->kind == EXPR_NAME) {
            say2(out, phrase(TK_DO_IT_NOW), e->call.callee->name.name);
        } else { /* M5: a call of any expression */
            say(out, phrase(TK_DO_IT_NOW));
            say_expr(out, e->call.callee);
        }
        for (i = 0; i < vec_len(e->call.args); i++) say_expr(out, e->call.args[i]);
        break;
    }
    case EXPR_READ_INT:
        say(out, phrase(TK_DO_IT_NOW));
        say(out, phrase(TK_I_WANT_TO_ASK_YOU_A_BUNCH_OF_QUESTIONS_AND_I_WANT_TO_HAVE_THEM_ANSWERED_IMMEDIATELY));
        break;
    case EXPR_UNARY: {
        TokenKind k = unop_phrase(e->unary.op);
        if (k != TK_NONE) say(out, phrase(k));
        say_expr(out, e->unary.operand);
        break;
    }
    case EXPR_BINARY: {
        TokenKind k = binop_token(e->binary.op);
        say_expr(out, e->binary.lhs);
        if (k != TK_NONE) say(out, phrase(k));
        say_expr(out, e->binary.rhs);
        break;
    }
    case EXPR_TERNARY:
        say(out, phrase(TK_IF_IT_BLEEDS));
        say_expr(out, e->ternary.cond);
        say(out, phrase(TK_WE_CAN_KILL_IT));
        say_expr(out, e->ternary.then_);
        say(out, phrase(TK_BULLSHIT));
        say_expr(out, e->ternary.else_);
        break;
    case EXPR_CAST:
        say(out, phrase(TK_IM_A_COP_YOU_IDIOT));
        say_type(out, e->cast.to);
        say_expr(out, e->cast.operand);
        break;
    case EXPR_INTRINSIC:
        say(out, e->intrinsic.which == INTR_MIN        ? "MIN"
                 : e->intrinsic.which == INTR_MAX      ? "MAX"
                 : e->intrinsic.which == INTR_ALIGN_OF ? "ALIGN OF"
                 : e->intrinsic.which == INTR_OFFSET_OF ? "OFFSET OF"
                 : e->intrinsic.which == INTR_VA_ARG    ? "VA ARG" /* M6 */
                 : e->intrinsic.which == INTR_VA_REST   ? "VA REST"
                 : e->intrinsic.which == INTR_OS        ? "OS"
                 : e->intrinsic.which == INTR_ARCH      ? "ARCH"
                 : e->intrinsic.which == INTR_DEBUG     ? "DEBUG"
                 : e->intrinsic.which == INTR_FLAG      ? "FLAG"
                 : e->intrinsic.which == INTR_HAS_FLAG  ? "HAS FLAG"
                                                        : "INTRINSIC");
        say_type(out, e->intrinsic.type_arg);
        for (i = 0; i < vec_len(e->intrinsic.path); i++)
            if (e->intrinsic.path[i].name) say(out, e->intrinsic.path[i].name);
        for (i = 0; i < vec_len(e->intrinsic.args); i++) say_expr(out, e->intrinsic.args[i]);
        break;
    case EXPR_CONV:
        say_expr(out, e->conv.operand);
        break;
    case EXPR_FLOAT:
        strbuf_printf(out, "%.17g!\n", e->float_lit.value);
        break;
    case EXPR_ERROR:
        break;
    /* M4 */
    case EXPR_INDEX:
        say_expr(out, e->index.base);
        say_expr(out, e->index.index);
        break;
    case EXPR_SLICE:
        say_expr(out, e->slice.base);
        say_expr(out, e->slice.lo);
        say_expr(out, e->slice.hi);
        break;
    case EXPR_MEMBER:
        say_expr(out, e->member.base);
        if (e->member.name.name) say(out, e->member.name.name);
        break;
    case EXPR_BRACE:
        if (e->brace.type) say_type(out, e->brace.type); /* M5: `T{...}` */
        for (i = 0; i < vec_len(e->brace.elems); i++) {
            if (e->brace.names && i < vec_len(e->brace.names) && e->brace.names[i].name)
                say(out, e->brace.names[i].name);
            say_expr(out, e->brace.elems[i]);
        }
        break;
    case EXPR_ZERO:
        say(out, phrase(TK_AT_PLAIN_ZERO));
        break;
    case EXPR_SIZEOF:
        say(out, phrase(TK_PUMPING_IRON));
        say_type(out, e->sizeof_.type);
        break;
    case EXPR_ALLOC:
        say(out, phrase(TK_REMEMBER_IT_FOR_YOU_WHOLESALE));
        say_type(out, e->alloc.type);
        say_expr(out, e->alloc.count);
        break;
    case EXPR_FORIN_ELEM: /* M7: sema only, nothing was written */
        break;
    }
}

static void say_block(StrBuf *out, const Block *b);

static void say_var(StrBuf *out, const VarDecl *v) {
    say2(out, phrase(v->is_const ? TK_IT_CANT_BE_BARGAINED_WITH : TK_HEY_CHRISTMAS_TREE), v->name.name ? v->name.name : "");
    say_type(out, v->type);
    if (v->init) {
        say(out, phrase(TK_YOU_SET_US_UP));
        say_expr(out, v->init);
    }
}

static void say_label(StrBuf *out, const LoopInfo *loop) {
    if (loop->label.name) say2(out, phrase(TK_LETS_PARTY), loop->label.name);
}

static void say_stmt(StrBuf *out, const Stmt *s) {
    switch (s->kind) {
    case STMT_DECL:
        if (s->decl.is_const) {
            say_var(out, &s->decl);
            break;
        }
        if (s->decl.is_static) say(out, phrase(TK_STAY_HERE)); /* M7 */
        say2(out, phrase(TK_HEY_CHRISTMAS_TREE), s->decl.name.name);
        say_type(out, s->decl.type);
        if (s->decl.init) {
            strbuf_puts(out, phrase(TK_YOU_SET_US_UP));
            strbuf_push(out, ' ');
            say_expr(out, s->decl.init);
        }
        break;
    case STMT_ASSIGN: {
        const Expr *target = s->assign.target;
        switch (s->assign.form) {
        case ASSIGN_CHAIN:
            say_target(out, TK_GET_TO_THE_CHOPPER, target);
            say(out, phrase(TK_HERE_IS_MY_INVITATION));
            say_expr(out, s->assign.value);
            say(out, phrase(TK_ENOUGH_TALK));
            break;
        case ASSIGN_ONE_LINE:
            say_target(out, TK_GET_TO_THE_CHOPPER, target);
            say(out, phrase(TK_HERE_IS_MY_INVITATION));
            say_expr(out, s->assign.value);
            break;
        case ASSIGN_COMPOUND:
            say_target(out, TK_GET_TO_THE_CHOPPER, target);
            if (binop_token(s->assign.op) != TK_NONE) say(out, phrase(binop_token(s->assign.op)));
            say_expr(out, s->assign.value);
            break;
        case ASSIGN_INC:
            say_target(out, TK_ITS_TURBO_TIME, target);
            break;
        case ASSIGN_DEC:
            say_target(out, TK_HELL_LIVE, target);
            break;
        }
        break;
    }
    case STMT_PRINT: {
        size_t i;
        say(out, phrase(s->print.kind == PRINT_LINE         ? TK_TALK_TO_THE_HAND
                        : s->print.kind == PRINT_NO_NEWLINE ? TK_WHISPER_TO_THE_HAND
                                                            : TK_DILLON_YOU_SON_OF_A_BITCH));
        for (i = 0; i < vec_len(s->print.args); i++) say_expr(out, s->print.args[i]);
        break;
    }
    case STMT_IF: {
        /* an else-if chain is spoken as written: one closer at its end */
        const Stmt *arm = s;
        say(out, phrase(TK_BECAUSE_IM_GOING_TO_SAY_PLEASE));
        for (;;) {
            const Block *els = &arm->if_.else_block;
            say_expr(out, arm->if_.cond);
            say_block(out, &arm->if_.then_block);
            if (!arm->if_.has_else) break;
            if (vec_len(els->stmts) == 1 && els->stmts[0]->kind == STMT_IF && els->stmts[0]->if_.is_else_if) {
                arm = els->stmts[0];
                say(out, phrase(TK_BULLSHIT_BECAUSE_IM_GOING_TO_SAY_PLEASE));
                continue;
            }
            if (vec_len(els->stmts) > 0) {
                say(out, phrase(TK_BULLSHIT));
                say_block(out, els);
            }
            break;
        }
        say(out, phrase(TK_YOU_HAVE_NO_RESPECT_FOR_LOGIC));
        break;
    }
    case STMT_WHILE:
        say_label(out, &s->while_.loop);
        say(out, phrase(TK_STICK_AROUND));
        say_expr(out, s->while_.cond);
        if (s->while_.step) {
            say(out, phrase(TK_ONE_MORE_REP));
            say_stmt(out, s->while_.step);
        }
        say_block(out, &s->while_.body);
        say(out, phrase(TK_CHILL));
        break;
    case STMT_FOR:
        say_label(out, &s->for_.loop);
        say2(out, phrase(TK_TWO_WEEKS), s->for_.var.name ? s->for_.var.name : "");
        say_type(out, s->for_.type);
        say(out, "FROM");
        say_expr(out, s->for_.from);
        say(out, "UNTIL");
        say_expr(out, s->for_.until);
        if (s->for_.by) {
            say(out, "BY");
            say_expr(out, s->for_.by);
        }
        say_block(out, &s->for_.body);
        say(out, phrase(TK_CHILL));
        break;
    case STMT_DO_WHILE:
        say_label(out, &s->do_.loop);
        say(out, phrase(TK_COME_ON_DO_IT));
        say_block(out, &s->do_.body);
        say(out, phrase(TK_DO_IT_AGAIN));
        say_expr(out, s->do_.cond);
        break;
    case STMT_BREAK:
    case STMT_CONTINUE: {
        const char *ph = phrase(s->kind == STMT_BREAK ? TK_GET_OUT : TK_DONT_DISTURB_MY_FRIEND_HES_DEAD_TIRED);
        if (s->jump.label.name) say2(out, ph, s->jump.label.name);
        else say(out, ph);
        break;
    }
    case STMT_SWITCH: {
        size_t i, k;
        say(out, phrase(TK_WHO_IS_YOUR_DADDY_AND_WHAT_DOES_HE_DO));
        say_expr(out, s->switch_.value);
        for (i = 0; i < vec_len(s->switch_.cases); i++) {
            const SwitchCase *sc = &s->switch_.cases[i];
            if (sc->is_default) {
                say(out, phrase(TK_YOU_LACK_DISCIPLINE));
            } else {
                say(out, phrase(TK_MY_DAD_IS));
                for (k = 0; k < vec_len(sc->values); k++) say_expr(out, sc->values[k]);
            }
            say_block(out, &sc->body);
        }
        say(out, phrase(TK_STOP_WHINING));
        break;
    }
    case STMT_EXIT:
        say(out, phrase(TK_I_WONT_BE_BACK));
        if (s->exit_.code) say_expr(out, s->exit_.code);
        break;
    case STMT_FREE: /* M4 */
        say_target(out, TK_YOUVE_JUST_BEEN_ERASED, s->free_.target);
        break;
    case STMT_CALL:
        if (s->call.target) say_target(out, TK_GET_YOUR_ASS_TO_MARS, s->call.target);
        say_expr(out, s->call.call);
        break;
    case STMT_RETURN:
        say(out, phrase(TK_ILL_BE_BACK));
        if (s->ret.value) say_expr(out, s->ret.value);
        break;
    case STMT_ERROR: break;
    /* M7 */
    case STMT_DEFER:
        say(out, phrase(TK_REMEMBER_WHEN_I_SAID_ID_KILL_YOU_LAST));
        if (s->defer.body) say_stmt(out, s->defer.body); /* one simple statement */
        break;
    case STMT_ASSERT:
        say(out, phrase(TK_TRUST_ME));
        say_expr(out, s->assert_.cond);
        say_expr(out, s->assert_.msg);
        break;
    case STMT_PANIC:
        say(out, phrase(TK_WHAT_THE_FUCK_DID_I_DO_WRONG));
        say_expr(out, s->panic.msg);
        break;
    case STMT_GOTO:
        say2(out, phrase(TK_SEE_YOU_AT_THE_PARTY), s->goto_.label.name ? s->goto_.label.name : "");
        break;
    case STMT_LABEL:
        say2(out, phrase(TK_LETS_PARTY), s->label.name.name ? s->label.name.name : "");
        break;
    case STMT_FOR_IN:
        say_label(out, &s->for_in.loop);
        say(out, phrase(TK_TWO_WEEKS));
        if (s->for_in.index.name) say(out, s->for_in.index.name);
        if (s->for_in.by_ptr) say(out, phrase(TK_SARAH_CONNOR));
        say(out, s->for_in.elem.name ? s->for_in.elem.name : "");
        say_type(out, s->for_in.type);
        say(out, "IN");
        say_expr(out, s->for_in.source);
        say_block(out, &s->for_in.body);
        say(out, phrase(TK_CHILL));
        break;
    }
}

static void say_block(StrBuf *out, const Block *b) {
    size_t i;
    for (i = 0; i < vec_len(b->stmts); i++) say_stmt(out, b->stmts[i]);
}

/* M5: a record body, member lines in order (anonymous members recurse, at
 * most MAX_ANON_DEPTH levels). */
static void say_record_body(StrBuf *out, const RecordDecl *r) {
    size_t i;
    for (i = 0; i < vec_len(r->fields); i++) {
        const FieldDecl *f = &r->fields[i];
        if (f->anon) {
            say(out, phrase(f->anon->opener));
            say_record_body(out, f->anon);
            say(out, phrase(f->anon->is_union ? TK_WERE_BASICALLY_THE_SAME : TK_LIVING_TISSUE_OVER_A_METAL_ENDOSKELETON));
            continue;
        }
        say2(out, phrase(TK_HEY_CHRISTMAS_TREE), f->name.name ? f->name.name : "");
        say_type(out, f->type);
    }
}

static void say_type_decl(StrBuf *out, const Decl *d) {
    size_t i;
    switch (d->kind) {
    case DECL_RECORD:
        if (d->record.opaque) say(out, phrase(TK_IM_A_FRIEND_OF_SARAH_CONNOR));
        say2(out, phrase(d->record.opener), d->record.name.name ? d->record.name.name : "");
        if (d->record.opaque) break;
        say_record_body(out, &d->record);
        say(out, phrase(d->record.is_union ? TK_WERE_BASICALLY_THE_SAME : TK_LIVING_TISSUE_OVER_A_METAL_ENDOSKELETON));
        break;
    case DECL_ENUM:
        say2(out, phrase(TK_CRUSH_YOUR_ENEMIES), d->enum_.name.name ? d->enum_.name.name : "");
        say_type(out, d->enum_.base);
        for (i = 0; i < vec_len(d->enum_.members); i++) {
            const EnumMember *m = &d->enum_.members[i];
            say(out, m->name.name ? m->name.name : "");
            if (m->value) {
                say(out, phrase(TK_YOU_SET_US_UP));
                say_expr(out, m->value);
            }
        }
        say(out, phrase(TK_HEAR_THE_LAMENTATION_OF_THEIR_WOMEN));
        break;
    case DECL_TYPEDEF:
        say2(out, phrase(TK_IF_IM_NOT_ME_THEN_WHO_THE_HELL_AM_I), d->typedef_.name.name ? d->typedef_.name.name : "");
        say_type(out, d->typedef_.target);
        break;
    default:
        break;
    }
}

/* M6: a function's header and body (main or a method; @export as EXPORT
 * and its C name). */
static void say_func(StrBuf *out, const Decl *d) {
    const FuncDecl *f = &d->func;
    size_t k;
    if (d->kind == DECL_MAIN) {
        say(out, phrase(TK_ITS_SHOWTIME));
        if (f->returns_value) {
            say(out, phrase(TK_GIVE_THESE_PEOPLE_AIR));
            say_type(out, f->ret_type);
        }
        say_block(out, &f->body);
        say(out, phrase(TK_YOU_HAVE_BEEN_TERMINATED));
        return;
    }
    if (d->ffi.export_) {
        say(out, "EXPORT");
        if (d->ffi.export_name) say(out, d->ffi.export_name);
    }
    if (d->ffi.inline_) say(out, "INLINE");      /* M9 */
    if (d->ffi.noreturn) say(out, "NO RETURN"); /* M9 */
    say2(out, phrase(TK_LISTEN_TO_ME_VERY_CAREFULLY), f->name.name ? f->name.name : "");
    for (k = 0; k < vec_len(f->params); k++) {
        say2(out, phrase(TK_I_NEED_YOUR_CLOTHES_YOUR_BOOTS_AND_YOUR_MOTORCYCLE), f->params[k].name.name);
        say_type(out, f->params[k].type);
    }
    if (f->variadic) say(out, "AND THE REST");
    if (f->returns_value) {
        say(out, phrase(TK_GIVE_THESE_PEOPLE_AIR));
        say_type(out, f->ret_type);
    }
    say_block(out, &f->body);
    say(out, phrase(TK_HASTA_LA_VISTA_BABY));
}

/* M6: an import, an extern function or variable. */
static void say_m6_decl(StrBuf *out, const Decl *d) {
    size_t k;
    switch (d->kind) {
    case DECL_IMPORT:
        say(out, phrase(TK_COME_WITH_ME_IF_YOU_WANT_TO_LIVE));
        say(out, d->import_.path ? d->import_.path : "");
        if (d->import_.as_name.name) say2(out, "AS", d->import_.as_name.name);
        break;
    case DECL_EXTERN_FUNC:
    case DECL_EXTERN_VAR:
        for (k = 0; k < vec_len(d->ffi.links); k++) say2(out, "LINK", d->ffi.links[k]);
        if (d->ffi.noreturn) say(out, "NO RETURN"); /* M9 */
        if (d->kind == DECL_EXTERN_VAR) {
            say2(out, phrase(TK_IM_A_FRIEND_OF_SARAH_CONNOR), d->var.name.name ? d->var.name.name : "");
            say_type(out, d->var.type);
            break;
        }
        say2(out, phrase(TK_IM_A_FRIEND_OF_SARAH_CONNOR), d->func.name.name ? d->func.name.name : "");
        for (k = 0; k < vec_len(d->func.params); k++) {
            say2(out, phrase(TK_I_NEED_YOUR_CLOTHES_YOUR_BOOTS_AND_YOUR_MOTORCYCLE), d->func.params[k].name.name);
            say_type(out, d->func.params[k].type);
        }
        if (d->func.variadic) say(out, "AND THE REST");
        if (d->func.returns_value) {
            say(out, phrase(TK_GIVE_THESE_PEOPLE_AIR));
            say_type(out, d->func.ret_type);
        }
        break;
    default:
        break;
    }
}

/* M6: one declaration of any kind, in a compile-time if's arm (nested ones
 * recurse: at most MAX_BLOCK_DEPTH levels, the parser's E0111). */
static void say_any_decl(StrBuf *out, const Decl *d) {
    size_t i, j;
    switch (d->kind) {
    case DECL_MAIN:
    case DECL_FUNC: say_func(out, d); break;
    case DECL_VAR: say_var(out, &d->var); break;
    case DECL_RECORD:
    case DECL_ENUM:
    case DECL_TYPEDEF: say_type_decl(out, d); break;
    case DECL_IMPORT:
    case DECL_EXTERN_FUNC:
    case DECL_EXTERN_VAR: say_m6_decl(out, d); break;
    case DECL_STATIC_ASSERT: /* M7 */
        say(out, phrase(TK_TRUST_ME));
        say_expr(out, d->assert_.cond);
        say_expr(out, d->assert_.msg);
        break;
    case DECL_COMPTIME_IF: {
        const ComptimeIf *ci = &d->comptime_if;
        for (i = 0; i < vec_len(ci->arms); i++) {
            const ComptimeArm *arm = &ci->arms[i];
            if (i == 0) say(out, phrase(TK_BECAUSE_IM_GOING_TO_SAY_PLEASE));
            else say(out, phrase(arm->cond ? TK_BULLSHIT_BECAUSE_IM_GOING_TO_SAY_PLEASE : TK_BULLSHIT));
            say_expr(out, arm->cond);
            for (j = 0; j < vec_len(arm->items); j++) say_any_decl(out, arm->items[j]);
        }
        say(out, phrase(TK_YOU_HAVE_NO_RESPECT_FOR_LOGIC));
        break;
    }
    }
}

void declaim_text(Compiler *c, const AstModule *m, StrBuf *out) {
    size_t i;
    (void)c;
    for (i = 0; i < vec_len(m->imports); i++) say_m6_decl(out, m->imports[i]);
    for (i = 0; i < vec_len(m->types); i++) say_type_decl(out, m->types[i]);
    for (i = 0; i < vec_len(m->externs); i++) say_m6_decl(out, m->externs[i]);
    for (i = 0; i < vec_len(m->globals); i++)
        if (m->globals[i]->kind == DECL_VAR) say_var(out, &m->globals[i]->var);
    for (i = 0; i < vec_len(m->comptime_ifs); i++) say_any_decl(out, m->comptime_ifs[i]);
    for (i = 0; i < vec_len(m->static_asserts); i++) say_any_decl(out, m->static_asserts[i]); /* M7 */
    for (i = 0; i < vec_len(m->decls); i++) say_func(out, m->decls[i]);
}

/* ---- speaking ------------------------------------------------------------------- */

typedef enum Voice { VOICE_SAY, VOICE_ESPEAK_NG, VOICE_ESPEAK, VOICE_TXT, VOICE_COUNT } Voice;

typedef struct VoiceInfo {
    const char *name;     /* ARNOLDC_DECLAIM value and program name */
    const char *ext;      /* output extension */
    const char *out_flag; /* "-o" / "-w" */
} VoiceInfo;

static const VoiceInfo voices[VOICE_COUNT] = {
    {"say", ".aiff", "-o"},
    {"espeak-ng", ".wav", "-w"},
    {"espeak", ".wav", "-w"},
    {"txt", ".txt", NULL},
};

static bool write_text_file(const char *path, const StrBuf *sb) {
    FILE *f = fopen(path, "wb");
    bool ok;
    if (!f) return false;
    ok = sb->len == 0 || fwrite(sb->data, 1, sb->len, f) == sb->len;
    ok = (fclose(f) == 0) && ok;
    return ok;
}

/* Run `<tool> <out_flag> <out> -f <text>`; true if it exited 0 and wrote
 * the file. Not found / failed: false, quietly (the next voice is tried). */
static bool speak_with(Compiler *c, Voice v, const char *text_path, const char *out_path) {
    const char *argv[7];
    ProcResult r;
    argv[0] = voices[v].name;
    argv[1] = voices[v].out_flag;
    argv[2] = path_for_argv(&c->arena, out_path);
    argv[3] = "-f";
    argv[4] = path_for_argv(&c->arena, text_path);
    argv[5] = NULL;
    argv[6] = NULL;
    memset(&r, 0, sizeof r);
    /* captured streams are discarded: a missing voice is not an error */
    if (!proc_run(c, argv, true, true, &r) || !r.spawned) return false;
    return r.exited && r.exit_code == 0 && path_exists(out_path);
}

int declaim_run(Compiler *c, const AstModule *m, const char *input_path) {
    StrBuf text;
    const char *stem, *forced = getenv("ARNOLDC_DECLAIM");
    const char *text_path = NULL, *out_path;
    Voice order[VOICE_COUNT];
    size_t n = 0, i;

    strbuf_init(&text, &c->arena);
    declaim_text(c, m, &text);

    stem = path_has_extension(input_path, ".arnoldc") ? path_strip_extension(&c->arena, input_path)
                                                      : input_path;
    if (!*path_basename(stem)) stem = input_path;

    if (forced && *forced) {
        for (i = 0; i < VOICE_COUNT; i++)
            if (strcmp(forced, voices[i].name) == 0) order[n++] = (Voice)i;
        if (n == 0) {
            Diagnostic *d = diag_report(&c->diag, DIAG_E0637, span_none(),
                                        "ARNOLDC_DECLAIM=%s is not a voice", forced);
            diag_help(&c->diag, d, "use say, espeak-ng, espeak or txt");
            return 1;
        }
    } else {
#if defined(__APPLE__)
        order[n++] = VOICE_SAY;
#endif
        order[n++] = VOICE_ESPEAK_NG;
        order[n++] = VOICE_ESPEAK;
        order[n++] = VOICE_TXT;
    }

    for (i = 0; i < n; i++) {
        Voice v = order[i];
        out_path = arena_printf(&c->arena, "%s%s", stem, voices[v].ext);
        if (path_exists(out_path) && path_same_file(out_path, input_path)) continue; /* never the source */
        if (v == VOICE_TXT) {
            if (!write_text_file(out_path, &text)) {
                diag_report(&c->diag, DIAG_E0631, span_none(), "cannot write `%s`: %s", out_path, strerror(errno));
                return 1;
            }
        } else {
            if (!text_path) {
                const char *tmp = driver_temp_dir(c);
                if (!tmp) return 1;
                text_path = path_join(&c->arena, tmp, "declaim.txt");
                if (!write_text_file(text_path, &text)) {
                    diag_report(&c->diag, DIAG_E0631, span_none(), "cannot write `%s`: %s", text_path,
                                strerror(errno));
                    return 1;
                }
            }
            if (!speak_with(c, v, text_path, out_path)) continue;
        }
        printf("%s\n", out_path);
        return fflush(stdout) == 0 ? 0 : 1;
    }
    {
        Diagnostic *d = diag_report(&c->diag, DIAG_E0636, span_none(), "no voice could declaim `%s`",
                                    input_path);
        diag_help(&c->diag, d, "unset ARNOLDC_DECLAIM to fall back to a .txt file");
    }
    return 1;
}

int declaim_command(Compiler *c) {
    const char *input = c->opts.input_path;
    const SourceFile *src;
    AstModule *m;
    int err = 0;
    if (!input) {
        Diagnostic *d = diag_report(&c->diag, DIAG_E0637, span_none(), "no input file");
        diag_help(&c->diag, d, "usage: arnoldc declaim FILE.arnoldc (legacy: arnoldc -declaim FILE.arnoldc)");
        return 1;
    }
    src = source_load(&c->sources, input, &err);
    if (!src) {
        diag_report(&c->diag, DIAG_E0630, span_none(), "cannot read `%s`: %s", input, strerror(err));
        return 1;
    }
    m = parse_module(c, src);
    if (diag_has_errors(&c->diag)) return 1;
    return declaim_run(c, m, input);
}
