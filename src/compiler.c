/* compiler.c - Compiler context init/teardown and option defaults. */
#include "compiler.h"

#include <stdio.h>
#include <string.h>

#include "util/vec.h"

void options_init(Options *o) {
    memset(o, 0, sizeof *o);
    o->command = CMD_BUILD;
    o->emit = EMIT_EXE;
    o->opt_level = 0;
    o->std = STD_T2;
    o->diag_format = DIAG_FORMAT_HUMAN;
    o->error_limit = DIAG_DEFAULT_ERROR_LIMIT;
    o->color = COLOR_AUTO;
    o->checks = CHECKS_DEFAULT; /* M4: checked at -O0, unchecked at -O1/-O2 */
}

void compiler_init(Compiler *c, const Options *opts) {
    size_t i;
    memset(c, 0, sizeof *c);
    c->opts = *opts;
    arena_init(&c->arena, 0);
    arena_init(&c->scratch, 0);
    interner_init(&c->strs, &c->arena);
    source_map_init(&c->sources, &c->arena);
    diag_init(&c->diag, &c->arena, &c->sources);
    c->diag.error_limit = opts->error_limit;
    c->diag.render.format = opts->diag_format;
    c->diag.render.plain = opts->plain;
    switch (opts->color) {
    case COLOR_ALWAYS: c->diag.render.color = true; break;
    case COLOR_NEVER: c->diag.render.color = false; break;
    case COLOR_AUTO:
    default: c->diag.render.color = opts->diag_format == DIAG_FORMAT_HUMAN && diag_stream_wants_color(stderr); break;
    }
    for (i = 0; i < opts->nwflags; i++) {
        if (!diag_apply_wflag(&c->diag, opts->wflags[i]))
            diag_report(&c->diag, DIAG_E0637, span_none(), "unknown warning option `-W%s`", opts->wflags[i]);
    }
}

void compiler_free(Compiler *c) {
    arena_free(&c->scratch);
    arena_free(&c->arena);
    memset(c, 0, sizeof *c);
}

/* ---- M6: -D flags and the build configuration --------------------------------- */

static bool is_ident_start(char ch) { return (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || ch == '_'; }
static bool is_ident_char(char ch) { return is_ident_start(ch) || (ch >= '0' && ch <= '9'); }

static int digit_value(char ch) {
    if (ch >= '0' && ch <= '9') return ch - '0';
    if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
    if (ch >= 'A' && ch <= 'F') return ch - 'A' + 10;
    return -1;
}

/* An ArnoldC integer literal with an optional leading '-' (lexer.h TK_INT
 * forms). 1: parsed; 0: not integer-shaped (a string flag); -1: integer-
 * shaped but out of range. */
static int parse_int_value(const char *v, uint64_t *mag, bool *neg) {
    unsigned base = 10;
    uint64_t acc = 0;
    bool any = false, prev_us = false, overflow = false;
    *neg = false;
    if (*v == '-') {
        *neg = true;
        v++;
    }
    if (v[0] == '0' && (v[1] == 'x' || v[1] == 'X')) base = 16, v += 2;
    else if (v[0] == '0' && (v[1] == 'b' || v[1] == 'B')) base = 2, v += 2;
    if (!*v) return 0;
    for (; *v; v++) {
        int d;
        if (*v == '_') {
            if (!any || prev_us) return 0;
            prev_us = true;
            continue;
        }
        d = digit_value(*v);
        if (d < 0 || (unsigned)d >= base) return 0;
        if (acc > (UINT64_MAX - (uint64_t)d) / base) overflow = true;
        acc = acc * base + (uint64_t)d;
        any = true;
        prev_us = false;
    }
    if (!any || prev_us) return 0;
    if (overflow) return -1;
    *mag = acc;
    if (acc == 0) *neg = false;
    return 1;
}

bool define_check(const char *arg, const char **why) {
    const char *p = arg;
    if (!arg || !is_ident_start(*arg)) {
        if (why) *why = "-D needs NAME or NAME=VALUE, where NAME is an identifier ([A-Za-z_][A-Za-z0-9_]*)";
        return false;
    }
    while (is_ident_char(*p)) p++;
    if (*p && *p != '=') {
        if (why) *why = "-D needs NAME or NAME=VALUE, where NAME is an identifier ([A-Za-z_][A-Za-z0-9_]*)";
        return false;
    }
    if (*p == '=') {
        uint64_t mag;
        bool neg;
        if (parse_int_value(p + 1, &mag, &neg) < 0) {
            if (why) *why = "the -D value is an integer literal out of range (at most 2^64 - 1 in magnitude)";
            return false;
        }
    }
    return true;
}

const DefineFlag *build_config_flag(const BuildConfig *b, StrId name) {
    size_t i;
    if (!b || !name) return NULL;
    for (i = 0; i < vec_len(b->flags); i++)
        if (b->flags[i].name == name) return &b->flags[i];
    return NULL;
}

const BuildConfig *compiler_build_config(Compiler *c) {
    BuildConfig *b;
    size_t i;
    if (c->build) return c->build;
    b = ARENA_NEW(&c->arena, BuildConfig);
#if defined(__APPLE__)
    b->os = "macos";
#else
    b->os = "linux";
#endif
#if defined(__x86_64__) || defined(_M_X64)
    b->arch = "x86_64";
#else
    b->arch = "arm64";
#endif
    b->debug = compiler_checks_enabled(c);
    for (i = 0; i < c->opts.ndefines; i++) {
        const char *arg = c->opts.defines[i], *eq;
        DefineFlag f;
        DefineFlag *slot;
        if (!define_check(arg, NULL)) continue;
        memset(&f, 0, sizeof f);
        eq = strchr(arg, '=');
        f.name = compiler_intern(c, arg, eq ? (size_t)(eq - arg) : strlen(arg));
        if (!eq) {
            f.kind = FLAG_BOOL;
            f.b = true;
        } else if (strcmp(eq + 1, "true") == 0 || strcmp(eq + 1, "false") == 0) {
            f.kind = FLAG_BOOL;
            f.b = eq[1] == 't';
        } else if (parse_int_value(eq + 1, &f.mag, &f.neg) == 1) {
            f.kind = FLAG_INT;
        } else {
            f.kind = FLAG_STR;
            f.len = strlen(eq + 1);
            f.str = compiler_intern(c, eq + 1, f.len);
        }
        slot = (DefineFlag *)build_config_flag(b, f.name);
        if (slot) *slot = f;
        else vec_push(&c->arena, b->flags, f);
    }
    c->build = b;
    return b;
}
