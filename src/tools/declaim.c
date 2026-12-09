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
#include "front/parse.h"
#include "util/path.h"
#include "util/vec.h"

/* ---- text ----------------------------------------------------------------------- */

static const char *phrase(TokenKind k) {
    const KeywordInfo *ki = keyword_info(k);
    return ki ? ki->phrase : "";
}

static TokenKind binop_token(BinOp op) {
    switch (op) {
    case BIN_ADD: return TK_GET_UP;
    case BIN_SUB: return TK_GET_DOWN;
    case BIN_MUL: return TK_YOURE_FIRED;
    case BIN_DIV: return TK_HE_HAD_TO_SPLIT;
    case BIN_MOD: return TK_I_LET_HIM_GO;
    case BIN_EQ: return TK_YOU_ARE_NOT_YOU_YOU_ARE_ME;
    case BIN_GT: return TK_LET_OFF_SOME_STEAM_BENNET;
    case BIN_LAND: return TK_KNOCK_KNOCK;
    case BIN_LOR: return TK_CONSIDER_THAT_A_DIVORCE;
    default: return TK_NONE;
    }
}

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

/* The spoken form of an operand (never empty for a well-formed AST). */
static void say_expr(StrBuf *out, const Expr *e) {
    if (!e) return;
    switch (e->kind) {
    case EXPR_INT:
        /* As written (before --std=t1 truncation, which sema applies). */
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
    case EXPR_NAME: say(out, e->name.name); break;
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
        say2(out, phrase(TK_DO_IT_NOW), e->call.callee ? e->call.callee->name.name : "");
        for (i = 0; i < vec_len(e->call.args); i++) say_expr(out, e->call.args[i]);
        break;
    }
    case EXPR_READ_INT:
        say(out, phrase(TK_DO_IT_NOW));
        say(out, phrase(TK_I_WANT_TO_ASK_YOU_A_BUNCH_OF_QUESTIONS_AND_I_WANT_TO_HAVE_THEM_ANSWERED_IMMEDIATELY));
        break;
    case EXPR_ERROR:
    case EXPR_UNARY:
    case EXPR_BINARY:
        /* never in a module that parsed without errors in M1 */
        break;
    }
}

static void say_block(StrBuf *out, const Block *b);

static void say_stmt(StrBuf *out, const Stmt *s) {
    switch (s->kind) {
    case STMT_DECL:
        say2(out, phrase(TK_HEY_CHRISTMAS_TREE), s->decl.name.name);
        if (s->decl.init) {
            strbuf_puts(out, phrase(TK_YOU_SET_US_UP));
            strbuf_push(out, ' ');
            say_expr(out, s->decl.init);
        }
        break;
    case STMT_ASSIGN:
        say2(out, phrase(TK_GET_TO_THE_CHOPPER), s->assign.target ? s->assign.target->name.name : "");
        say(out, phrase(TK_HERE_IS_MY_INVITATION));
        say_expr(out, s->assign.value);
        say(out, phrase(TK_ENOUGH_TALK));
        break;
    case STMT_PRINT: {
        size_t i;
        say(out, phrase(TK_TALK_TO_THE_HAND));
        for (i = 0; i < vec_len(s->print.args); i++) say_expr(out, s->print.args[i]);
        break;
    }
    case STMT_IF:
        say(out, phrase(TK_BECAUSE_IM_GOING_TO_SAY_PLEASE));
        say_expr(out, s->if_.cond);
        say_block(out, &s->if_.then_block);
        if (s->if_.has_else && vec_len(s->if_.else_block.stmts) > 0) {
            say(out, phrase(TK_BULLSHIT));
            say_block(out, &s->if_.else_block);
        }
        say(out, phrase(TK_YOU_HAVE_NO_RESPECT_FOR_LOGIC));
        break;
    case STMT_WHILE:
        say(out, phrase(TK_STICK_AROUND));
        say_expr(out, s->while_.cond);
        say_block(out, &s->while_.body);
        say(out, phrase(TK_CHILL));
        break;
    case STMT_CALL:
        if (s->call.target) say2(out, phrase(TK_GET_YOUR_ASS_TO_MARS), s->call.target->name.name);
        say_expr(out, s->call.call);
        break;
    case STMT_RETURN:
        say(out, phrase(TK_ILL_BE_BACK));
        if (s->ret.value) say_expr(out, s->ret.value);
        break;
    case STMT_ERROR: break;
    }
}

static void say_block(StrBuf *out, const Block *b) {
    size_t i;
    for (i = 0; i < vec_len(b->stmts); i++) say_stmt(out, b->stmts[i]);
}

void declaim_text(Compiler *c, const AstModule *m, StrBuf *out) {
    size_t i, k;
    (void)c;
    for (i = 0; i < vec_len(m->decls); i++) {
        const Decl *d = m->decls[i];
        const FuncDecl *f = &d->func;
        if (d->kind == DECL_MAIN) {
            say(out, phrase(TK_ITS_SHOWTIME));
            say_block(out, &f->body);
            say(out, phrase(TK_YOU_HAVE_BEEN_TERMINATED));
            continue;
        }
        say2(out, phrase(TK_LISTEN_TO_ME_VERY_CAREFULLY), f->name.name ? f->name.name : "");
        for (k = 0; k < vec_len(f->params); k++)
            say2(out, phrase(TK_I_NEED_YOUR_CLOTHES_YOUR_BOOTS_AND_YOUR_MOTORCYCLE), f->params[k].name.name);
        if (f->returns_value) say(out, phrase(TK_GIVE_THESE_PEOPLE_AIR));
        say_block(out, &f->body);
        say(out, phrase(TK_HASTA_LA_VISTA_BABY));
    }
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
