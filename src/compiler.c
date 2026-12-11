/* compiler.c - Compiler context init/teardown and option defaults. */
#include "compiler.h"

#include <stdio.h>
#include <string.h>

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
