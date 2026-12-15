/* diag.c - diagnostic collection, -W flags, -Werror, error limit, flushing. */
#if !defined(_POSIX_C_SOURCE) || _POSIX_C_SOURCE < 200809L
#undef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif

#include "diag/diag.h"

#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "util/vec.h"

static const DiagInfo diag_infos[DIAG_CODE_COUNT] = {
#define X(id, sev, on, flag, text) {DIAG_##id, #id, SEV_##sev, (on) != 0, flag, text},
#include "diag/codes.def"
#undef X
};

const DiagInfo *diag_info(DiagCode code) {
    if ((unsigned)code >= (unsigned)DIAG_CODE_COUNT) return NULL;
    return &diag_infos[code];
}

bool diag_code_from_id(const char *id, DiagCode *out) {
    size_t i;
    for (i = 0; i < (size_t)DIAG_CODE_COUNT; i++) {
        if (strcmp(diag_infos[i].id, id) == 0) {
            *out = diag_infos[i].code;
            return true;
        }
    }
    return false;
}

bool diag_code_from_flag(const char *flag, DiagCode *out) {
    size_t i;
    if (!flag[0]) return false;
    for (i = 0; i < (size_t)DIAG_CODE_COUNT; i++) {
        if (diag_infos[i].severity == SEV_WARNING && strcmp(diag_infos[i].flag, flag) == 0) {
            *out = diag_infos[i].code;
            return true;
        }
    }
    return false;
}

void diag_init(DiagEngine *e, Arena *arena, const SourceMap *sources) {
    size_t i;
    memset(e, 0, sizeof *e);
    e->arena = arena;
    e->sources = sources;
    e->error_limit = DIAG_DEFAULT_ERROR_LIMIT;
    for (i = 0; i < (size_t)DIAG_CODE_COUNT; i++)
        e->enabled[i] = diag_infos[i].severity == SEV_ERROR || diag_infos[i].default_on;
    e->render.format = DIAG_FORMAT_HUMAN;
}

void diag_set_enabled(DiagEngine *e, DiagCode code, bool on) {
    if ((unsigned)code >= (unsigned)DIAG_CODE_COUNT) return;
    if (diag_infos[code].severity == SEV_ERROR) return; /* errors are always on */
    e->enabled[code] = on;
}

bool diag_is_enabled(const DiagEngine *e, DiagCode code) {
    return (unsigned)code < (unsigned)DIAG_CODE_COUNT && e->enabled[code];
}

bool diag_apply_wflag(DiagEngine *e, const char *w) {
    DiagCode code;
    bool on = true;
    if (strcmp(w, "error") == 0) {
        e->werror = true;
        return true;
    }
    if (strcmp(w, "no-error") == 0) {
        e->werror = false;
        return true;
    }
    if (strcmp(w, "all") == 0) {
        size_t i;
        for (i = 0; i < (size_t)DIAG_CODE_COUNT; i++)
            if (diag_infos[i].severity == SEV_WARNING) e->enabled[i] = true;
        return true;
    }
    if (strncmp(w, "no-", 3) == 0) {
        on = false;
        w += 3;
    }
    if (!diag_code_from_flag(w, &code)) return false;
    e->enabled[code] = on;
    return true;
}

bool diag_will_report(DiagEngine *e, DiagCode code) {
    const DiagInfo *info = diag_info(code);
    DiagSeverity sev;
    if (!info) return false;
    sev = info->severity;
    if (sev == SEV_WARNING) {
        if (!e->enabled[code]) return false;
        if (e->werror) sev = SEV_ERROR;
    }
    if (sev == SEV_ERROR && e->error_limit && e->error_count >= e->error_limit) {
        e->limit_reached = true; /* as diag_report would have noted */
        return false;
    }
    return true;
}

/* M8: is the span in a std module? An opt-in lint warning (off by default:
 * -Wsymbols, ...) located there is not the user's to fix and is never
 * reported, even with -Wall -Werror (C compilers treat system headers the
 * same way). Default-on warnings still are: the std is kept free of them
 * (tests/lang/m8/std_wall_clean.arnoldc). */
static bool in_std_module(const DiagEngine *e, Span span) {
    const SourceFile *f;
    if (span_is_none(span) || !e->sources) return false;
    f = source_get(e->sources, span.file);
    return f && f->is_std;
}

Diagnostic *diag_vreport(DiagEngine *e, DiagCode code, Span span, const char *fmt, va_list ap) {
    const DiagInfo *info = diag_info(code);
    DiagSeverity sev;
    Diagnostic *d;
    if (!info) return NULL;
    sev = info->severity;
    if (sev == SEV_WARNING) {
        if (!e->enabled[code]) return NULL;
        if (!info->default_on && in_std_module(e, span)) return NULL;
        if (e->werror) sev = SEV_ERROR;
    }
    if (sev == SEV_ERROR) {
        if (e->error_limit && e->error_count >= e->error_limit) {
            e->limit_reached = true;
            return NULL;
        }
        e->error_count++;
    } else {
        e->warning_count++;
    }
    d = ARENA_NEW(e->arena, Diagnostic);
    d->code = code;
    d->severity = sev;
    d->span = span;
    d->msg = arena_vprintf(e->arena, fmt, ap);
    vec_push(e->arena, e->diags, d);
    return d;
}

Diagnostic *diag_report(DiagEngine *e, DiagCode code, Span span, const char *fmt, ...) {
    va_list ap;
    Diagnostic *d;
    va_start(ap, fmt);
    d = diag_vreport(e, code, span, fmt, ap);
    va_end(ap);
    return d;
}

void diag_primary_label(DiagEngine *e, Diagnostic *d, const char *fmt, ...) {
    va_list ap;
    if (!d) return;
    va_start(ap, fmt);
    d->primary_label = arena_vprintf(e->arena, fmt, ap);
    va_end(ap);
}

void diag_label(DiagEngine *e, Diagnostic *d, Span span, const char *fmt, ...) {
    va_list ap;
    DiagLabel l;
    if (!d) return;
    l.span = span;
    if (fmt && fmt[0]) {
        va_start(ap, fmt);
        l.msg = arena_vprintf(e->arena, fmt, ap);
        va_end(ap);
    } else {
        l.msg = NULL;
    }
    vec_push(e->arena, d->labels, l);
}

void diag_note(DiagEngine *e, Diagnostic *d, Span span, const char *fmt, ...) {
    va_list ap;
    DiagNote n;
    if (!d) return;
    n.kind = NOTE_NOTE;
    n.span = span;
    va_start(ap, fmt);
    n.msg = arena_vprintf(e->arena, fmt, ap);
    va_end(ap);
    vec_push(e->arena, d->notes, n);
}

void diag_help(DiagEngine *e, Diagnostic *d, const char *fmt, ...) {
    va_list ap;
    DiagNote n;
    if (!d) return;
    n.kind = NOTE_HELP;
    n.span = span_none();
    va_start(ap, fmt);
    n.msg = arena_vprintf(e->arena, fmt, ap);
    va_end(ap);
    vec_push(e->arena, d->notes, n);
}

void diag_fixit(DiagEngine *e, Diagnostic *d, Span span, const char *replacement) {
    DiagFixit f;
    if (!d) return;
    f.span = span;
    f.replacement = arena_strdup(e->arena, replacement ? replacement : "");
    vec_push(e->arena, d->fixits, f);
}

bool diag_stream_wants_color(FILE *f) {
    const char *term;
    if (!f || !isatty(fileno(f))) return false;
    if (getenv("NO_COLOR")) return false;
    term = getenv("TERM");
    if (term && strcmp(term, "dumb") == 0) return false;
    return true;
}

void diag_flush(DiagEngine *e, FILE *out) {
    ArenaMark mark = arena_mark(e->arena);
    StrBuf sb;
    size_t i;
    bool human = e->render.format == DIAG_FORMAT_HUMAN;
    strbuf_init(&sb, e->arena);
    for (i = 0; i < vec_len(e->diags); i++) {
        Diagnostic *d = e->diags[i];
        if (d->rendered) continue;
        /* one diagnostic at a time: a snippet may quote a very long source
         * line, so memory stays bounded by the largest single rendering
         * rather than growing with everything reported (--error-limit=0) */
        if (sb.len) {
            strbuf_write(&sb, out);
            arena_reset_to(e->arena, mark);
            strbuf_init(&sb, e->arena);
        }
        if (human) {
            if (!e->render.plain && d->severity == SEV_ERROR && !e->banner_printed) {
                if (e->render.color) strbuf_puts(&sb, "\x1b[1;31m" DIAG_BANNER "\x1b[0m\n");
                else strbuf_puts(&sb, DIAG_BANNER "\n");
                e->banner_printed = true;
            }
            diag_render_human(e, d, &sb, e->render.color);
        } else {
            diag_render_json(e, d, &sb);
        }
        d->rendered = true;
    }
    if (human && e->limit_reached && !e->limit_announced) {
        strbuf_printf(&sb, "arnoldc: error: too many errors (--error-limit=%u); stopping\n",
                      (unsigned)e->error_limit);
        e->limit_announced = true;
    }
    strbuf_write(&sb, out);
    fflush(out);
    arena_reset_to(e->arena, mark);
}
