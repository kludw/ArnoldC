/* parse.h - parser entry point (parse.c; parse_expr.c / parse_type.c /
 * parse_legacy.c join from M1/M2).
 *
 * M0 grammar (everything else is reported as E0199, never a crash):
 *     program  := NEWLINE* main NEWLINE* EOF
 *     main     := IT'S SHOWTIME NEWLINE stmt* YOU HAVE BEEN TERMINATED
 *     stmt     := TALK TO THE HAND (STRING | INT | '-' INT) NEWLINE
 * Recognised-but-unsupported constructs (any other legacy statement, methods,
 * operands other than literals) produce E0199 at the construct's phrase and
 * the parser skips to the next line. Syntax errors use E01xx codes.
 */
#ifndef ARNOLDC_FRONT_PARSE_H
#define ARNOLDC_FRONT_PARSE_H

#include "front/ast.h"
#include "front/source.h"

struct Compiler;

/* Parse one file. Never returns NULL: on errors the module contains what
 * could be parsed, and diagnostics are in c->diag (check diag_has_errors). */
AstModule *parse_module(struct Compiler *c, const SourceFile *src);

#endif
