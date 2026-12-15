/* json.c - --diag-format=json: one object per line (JSON Lines):
 *
 * {"code":"E0007","severity":"error","file":"a.arnoldc","line":2,"col":18,
 *  "end":{"line":2,"col":25},"message":"...",
 *  "labels":[{"file":..,"line":..,"col":..,"end":{..},"message":..|null}],
 *  "notes":[{"kind":"note"|"help","message":"..","file":..|null,"line":..,"col":..}],
 *  "fixits":[{"file":..,"line":..,"col":..,"end":{..},"replacement":".."}]}
 *
 * A span-less location is "file":null,"line":0,"col":0 (plus "end":null on
 * diagnostics, labels and fix-its; notes never carry "end").
 * Columns are 1-based code points; "end" is exclusive.
 */
#include <string.h>

#include "diag/diag.h"
#include "util/vec.h"

static void json_str(StrBuf *sb, const char *s) {
    if (!s) {
        strbuf_puts(sb, "null");
        return;
    }
    strbuf_push(sb, '"');
    strbuf_append_escaped(sb, s, strlen(s), ESC_JSON);
    strbuf_push(sb, '"');
}

static void json_loc(const DiagEngine *e, Span s, StrBuf *sb, bool with_end) {
    const SourceFile *f = source_get(e->sources, s.file);
    LineCol a, b;
    if (!f) {
        strbuf_puts(sb, "\"file\":null,\"line\":0,\"col\":0");
        if (with_end) strbuf_puts(sb, ",\"end\":null");
        return;
    }
    a = source_line_col(f, s.lo);
    strbuf_puts(sb, "\"file\":");
    json_str(sb, f->path);
    strbuf_printf(sb, ",\"line\":%u,\"col\":%u", (unsigned)a.line, (unsigned)a.col);
    if (with_end) {
        b = source_line_col(f, s.hi < s.lo ? s.lo : s.hi);
        strbuf_printf(sb, ",\"end\":{\"line\":%u,\"col\":%u}", (unsigned)b.line, (unsigned)b.col);
    }
}

void diag_render_json(const DiagEngine *e, const Diagnostic *d, StrBuf *sb) {
    const DiagInfo *info = diag_info(d->code);
    size_t i;
    strbuf_puts(sb, "{\"code\":");
    json_str(sb, info ? info->id : "?");
    strbuf_puts(sb, ",\"severity\":");
    json_str(sb, d->severity == SEV_ERROR ? "error" : d->severity == SEV_WARNING ? "warning" : "note");
    strbuf_push(sb, ',');
    json_loc(e, d->span, sb, true);
    strbuf_puts(sb, ",\"message\":");
    json_str(sb, d->msg);
    strbuf_puts(sb, ",\"labels\":[");
    if (d->primary_label) {
        strbuf_push(sb, '{');
        json_loc(e, d->span, sb, true);
        strbuf_puts(sb, ",\"primary\":true,\"message\":");
        json_str(sb, d->primary_label);
        strbuf_push(sb, '}');
    }
    for (i = 0; i < vec_len(d->labels); i++) {
        if (i || d->primary_label) strbuf_push(sb, ',');
        strbuf_push(sb, '{');
        json_loc(e, d->labels[i].span, sb, true);
        strbuf_puts(sb, ",\"primary\":false,\"message\":");
        json_str(sb, d->labels[i].msg);
        strbuf_push(sb, '}');
    }
    strbuf_puts(sb, "],\"notes\":[");
    for (i = 0; i < vec_len(d->notes); i++) {
        if (i) strbuf_push(sb, ',');
        strbuf_puts(sb, "{\"kind\":");
        json_str(sb, d->notes[i].kind == NOTE_HELP ? "help" : "note");
        strbuf_puts(sb, ",\"message\":");
        json_str(sb, d->notes[i].msg);
        strbuf_push(sb, ',');
        json_loc(e, d->notes[i].span, sb, false);
        strbuf_push(sb, '}');
    }
    strbuf_puts(sb, "],\"fixits\":[");
    for (i = 0; i < vec_len(d->fixits); i++) {
        if (i) strbuf_push(sb, ',');
        strbuf_push(sb, '{');
        json_loc(e, d->fixits[i].span, sb, true);
        strbuf_puts(sb, ",\"replacement\":");
        json_str(sb, d->fixits[i].replacement);
        strbuf_push(sb, '}');
    }
    strbuf_puts(sb, "]}\n");
}
