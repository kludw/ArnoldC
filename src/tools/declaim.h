/* declaim.h - `arnoldc declaim FILE` / legacy `-declaim FILE` (§3.2
 * src/tools/declaim.c). Owner: driver/tools (M1). The driver's CMD_DECLAIM
 * case calls declaim_command() (DRIVER HOOK below).
 *
 * Mirrors legacy-jvm Declaimer.scala: the program is spoken phrase by
 * phrase, each utterance followed by "!", in AST order (main and methods in
 * source order; method header with name, one line per parameter, GIVE THESE
 * PEOPLE AIR when non-void; chains as GET TO THE CHOPPER x / HERE IS MY
 * INVITATION / operands and operator phrases / ENOUGH TALK; ...).
 */
#ifndef ARNOLDC_TOOLS_DECLAIM_H
#define ARNOLDC_TOOLS_DECLAIM_H

#include "front/ast.h"
#include "util/strbuf.h"

struct Compiler;

/* The text to speak, one utterance per line ("IT'S SHOWTIME!\n" ...).
 * Works on any parsed module (sema not required). */
void declaim_text(struct Compiler *c, const AstModule *m, StrBuf *out);

/* Write the speech next to the input: <stem>.aiff with `say -o` (macOS),
 * else <stem>.wav with `espeak-ng -w`, else <stem>.txt holding
 * declaim_text (always works). Tools are run with posix_spawnp, never a
 * shell. Returns the process exit status (0 ok, 1 with a diagnostic). */
int declaim_run(struct Compiler *c, const AstModule *m, const char *input_path);

/* DRIVER HOOK (M1): the whole command for CMD_DECLAIM, called by
 * driver_run in place of the M0 "not in this milestone" answer:
 *     case CMD_DECLAIM: status = declaim_command(c); break;
 * Loads c->opts.input_path (E0637 if none, E0630 if unreadable), parses it
 * (parse errors: returns 1 with the diagnostics collected), then
 * declaim_run. Writes <stem>.aiff / .wav / .txt next to the input and prints
 * that path on stdout. ARNOLDC_DECLAIM=say|espeak-ng|espeak|txt forces a
 * voice (txt: no audio tool, deterministic). Returns the exit status. */
int declaim_command(struct Compiler *c);

#endif
