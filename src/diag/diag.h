/* diag.h - diagnostics engine (§7).
 *
 * Usage (from any phase; `c` is the Compiler):
 *
 *     Diagnostic *d = diag_report(&c->diag, DIAG_E0007, tok.span,
 *                                 "unterminated string literal");
 *     diag_label(&c->diag, d, open_span, "string starts here");   // optional
 *     diag_note(&c->diag, d, decl_span, "`%s` declared here", name);
 *     diag_help(&c->diag, d, "close it with `\"`");
 *     diag_fixit(&c->diag, d, span_make(f, pos, pos), "\"");
 *
 * diag_report returns NULL when the diagnostic is suppressed (warning disabled
 * by -Wno-*, or the error limit was reached); every diag_* helper accepts NULL
 * and does nothing, so callers never need to check. Messages are printf-style
 * and copied into the engine's arena. Diagnostics are collected and printed by
 * diag_flush (the driver calls it; tests may render individually).
 *
 * Severity comes from codes.def; -Werror promotes enabled warnings to errors
 * (rendered "error[W0002]" and counted in error_count).
 */
#ifndef ARNOLDC_DIAG_DIAG_H
#define ARNOLDC_DIAG_DIAG_H

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include "front/source.h"
#include "util/arena.h"
#include "util/strbuf.h"

typedef enum DiagCode {
#define X(id, sev, on, flag, text) DIAG_##id,
#include "diag/codes.def"
#undef X
    DIAG_CODE_COUNT
} DiagCode;

typedef enum DiagSeverity {
    SEV_NOTE,
    SEV_WARNING,
    SEV_ERROR
} DiagSeverity;

typedef enum DiagFormat {
    DIAG_FORMAT_HUMAN,
    DIAG_FORMAT_JSON /* one JSON object per line (JSON Lines) */
} DiagFormat;

/* Static per-code information from codes.def. */
typedef struct DiagInfo {
    DiagCode code;
    const char *id;       /* "E0003" */
    DiagSeverity severity; /* SEV_ERROR or SEV_WARNING (before -Werror) */
    bool default_on;
    const char *flag;     /* "missing-comma" or "" */
    const char *text;     /* short text */
} DiagInfo;

/* A secondary span with optional text ("this is `i64`"), underlined with '-'. */
typedef struct DiagLabel {
    Span span;
    const char *msg; /* may be NULL */
} DiagLabel;

typedef enum DiagNoteKind {
    NOTE_NOTE, /* "= note: ..." */
    NOTE_HELP  /* "= help: ..." */
} DiagNoteKind;

typedef struct DiagNote {
    DiagNoteKind kind;
    Span span;       /* optional (file == 0): rendered as "msg: file:line:col" */
    const char *msg;
} DiagNote;

/* Replace `span` by `replacement` (insert when span is empty, delete when
 * replacement is ""). */
typedef struct DiagFixit {
    Span span;
    const char *replacement;
} DiagFixit;

typedef struct Diagnostic {
    DiagCode code;
    DiagSeverity severity;  /* effective severity (after -Werror) */
    Span span;              /* primary span (file 0 = no location) */
    const char *msg;
    const char *primary_label; /* text after the ^^^ marker, may be NULL */
    DiagLabel *labels;      /* vec */
    DiagNote *notes;        /* vec */
    DiagFixit *fixits;      /* vec */
    bool rendered;          /* set by diag_flush */
} Diagnostic;

typedef struct DiagRenderConfig {
    DiagFormat format;
    bool plain; /* --plain: no banner, no flavour text */
    bool color; /* ANSI colours (the driver enables it only on a TTY) */
} DiagRenderConfig;

typedef struct DiagEngine {
    Arena *arena;
    const SourceMap *sources;
    Diagnostic **diags;       /* vec, in report order */
    uint32_t error_count;     /* including promoted warnings */
    uint32_t warning_count;
    uint32_t error_limit;     /* 0 = unlimited; default 20 */
    bool werror;
    bool limit_reached;       /* an error was dropped because of the limit */
    bool limit_announced;     /* internal: "too many errors" printed */
    bool banner_printed;      /* internal: banner printed once per engine */
    bool enabled[DIAG_CODE_COUNT];
    DiagRenderConfig render;
} DiagEngine;

#define DIAG_BANNER "WHAT THE FUCK DID I DO WRONG"
#define DIAG_DEFAULT_ERROR_LIMIT 20u

void diag_init(DiagEngine *e, Arena *arena, const SourceMap *sources);

const DiagInfo *diag_info(DiagCode code);
/* Parse "E0003"/"W0002" (exact, upper-case). */
bool diag_code_from_id(const char *id, DiagCode *out);
/* Look up a warning by its flag name. */
bool diag_code_from_flag(const char *flag, DiagCode *out);

/* Apply one -W option body (the text after "-W"): "<flag>" enables a warning,
 * "no-<flag>" disables it, "error" / "no-error" toggles -Werror, "all"
 * enables every warning. Returns false for an unknown name. */
bool diag_apply_wflag(DiagEngine *e, const char *wflag);
void diag_set_enabled(DiagEngine *e, DiagCode code, bool on);
bool diag_is_enabled(const DiagEngine *e, DiagCode code);

/* Would diag_report(e, code, ...) record a diagnostic now (the warning is
 * enabled, the error limit is not reached)? For callers whose message
 * arguments are expensive to build: check first, build only when true. A
 * false answer for an error marks the limit as reached, exactly as the
 * suppressed report would have. */
bool diag_will_report(DiagEngine *e, DiagCode code);

/* Report a diagnostic. Returns NULL if suppressed. */
Diagnostic *diag_report(DiagEngine *e, DiagCode code, Span span, const char *fmt, ...) AC_PRINTF(4, 5);
Diagnostic *diag_vreport(DiagEngine *e, DiagCode code, Span span, const char *fmt, va_list ap) AC_PRINTF(4, 0);

/* Attachments (all accept d == NULL). */
void diag_primary_label(DiagEngine *e, Diagnostic *d, const char *fmt, ...) AC_PRINTF(3, 4);
void diag_label(DiagEngine *e, Diagnostic *d, Span span, const char *fmt, ...) AC_PRINTF(4, 5);
void diag_note(DiagEngine *e, Diagnostic *d, Span span, const char *fmt, ...) AC_PRINTF(4, 5);
void diag_help(DiagEngine *e, Diagnostic *d, const char *fmt, ...) AC_PRINTF(3, 4);
void diag_fixit(DiagEngine *e, Diagnostic *d, Span span, const char *replacement);

static inline bool diag_has_errors(const DiagEngine *e) { return e->error_count > 0; }
/* True once the error limit has been hit: phases should stop early. */
static inline bool diag_should_stop(const DiagEngine *e) { return e->limit_reached; }

/* Render every not-yet-rendered diagnostic to `out` in the configured format,
 * then mark them rendered. Human format prints the banner once (before the
 * first error, unless plain) and a final "too many errors" line when the
 * limit was hit. */
void diag_flush(DiagEngine *e, FILE *out);

/* Renderers (append to sb). render.c / json.c. */
void diag_render_human(const DiagEngine *e, const Diagnostic *d, StrBuf *sb, bool color);
void diag_render_json(const DiagEngine *e, const Diagnostic *d, StrBuf *sb); /* one line incl. '\n' */
/* "file:line:col" for a span ("<unknown>" for none). */
void diag_format_location(const DiagEngine *e, Span span, StrBuf *sb);

/* Should we colour output going to `f`? isatty, NO_COLOR unset, TERM != dumb. */
bool diag_stream_wants_color(FILE *f);

#endif
