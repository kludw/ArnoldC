/* parse.h - parser entry point. Owner: parser (M1; M2: P2).
 *
 * M2: the statement- and expression-level grammar of ArnoldC 2 (Pratt
 * parser, types, one-line/compound assignment, else-if, new print forms,
 * comments) is documented in src/front/parse_expr.h, which extends the M1
 * grammar below; parse_expr.c / parse_type.c join the file split. The M1
 * grammar remains exactly what --std=t1 accepts.
 *
 * The driver calls only parse_module(). Internally the parser is four files
 * sharing a private header src/front/parse_internal.h (the Parser struct,
 * BlockFrame stack, token helpers, recovery helpers, and the prototypes
 * below); M2 added parse_expr.c (the Pratt expression parser) and
 * parse_type.c (types), see parse_expr.h:
 *
 *   parse.c          parse_module; top level (IT'S SHOWTIME, LISTEN TO ME
 *                    VERY CAREFULLY with its legacy multi-line header);
 *                    blocks and the BlockStack (E0103/E0104, recovery that
 *                    synchronises on NEWLINE and on block openers/closers);
 *                    statement dispatch (parse_stmt); HEY CHRISTMAS TREE,
 *                    TALK TO THE HAND, BECAUSE I'M GOING TO SAY PLEASE /
 *                    BULLSHIT / YOU HAVE NO RESPECT FOR LOGIC, STICK AROUND /
 *                    CHILL, I'LL BE BACK; single-name slots (parse_name:
 *                    IDENT, soft keyword, or single-word phrase re-split);
 *                    phrase-typo detection at statement start (E0110 via
 *                    suggest_phrase); E0199 for M2+ syntax.
 *   parse_legacy.c   the 1.x-only shapes:
 *                      Expr *parse_atom(Parser *, const char *context)
 *                        INT | '-'INT | name | @NO PROBLEMO | @I LIED
 *                      Stmt *parse_chain_body(...)          chain mode of GET
 *                        TO THE CHOPPER x / HERE IS MY INVITATION / steps /
 *                        ENOUGH TALK
 *                      Stmt *parse_call_stmt(Parser *)      [MARS r /] DO IT NOW
 *                        callee atoms | callee(atoms) | / read-int
 *                      Expr **parse_atom_list(Parser *, bool *resplit)
 *                        space-separated atoms to end of line with phrase
 *                        re-splitting (W0001) and negative-literal atoms
 *
 * M1 GRAMMAR (EOL = NEWLINE or EOF; `name` = IDENT, or BULLSHIT / CHILL as
 * identifiers, or a single-word keyword token re-split by lex_resplit)
 *   program := (main | method)* EOF                  (none at all: E0108)
 *   main    := IT'S SHOWTIME EOL stmt* YOU HAVE BEEN TERMINATED EOL
 *   method  := LISTEN TO ME VERY CAREFULLY name EOL
 *              (I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE name EOL)*
 *              [GIVE THESE PEOPLE AIR EOL]  stmt*  HASTA LA VISTA, BABY EOL
 *              -> DECL_FUNC, legacy_header = true, returns_value
 *   stmt    := decl | print | chain | if | while | call | return
 *   decl    := HEY CHRISTMAS TREE name EOL [YOU SET US UP atom EOL]
 *              (no YOU SET US UP line: default dialect only, E0109 under t1)
 *   print   := TALK TO THE HAND (STRING | atom) EOL
 *   chain   := GET TO THE CHOPPER name EOL HERE IS MY INVITATION atom EOL
 *              (binop atom EOL)* ENOUGH TALK EOL
 *   if      := BECAUSE I'M GOING TO SAY PLEASE atom EOL stmt*
 *              [BULLSHIT EOL stmt*] YOU HAVE NO RESPECT FOR LOGIC EOL
 *   while   := STICK AROUND atom EOL stmt* CHILL EOL
 *   call    := [GET YOUR ASS TO MARS name EOL] DO IT NOW
 *              ( callee atom* EOL                         CALL_LEGACY
 *              | callee '(' [atom (',' atom)*] ')' EOL    CALL_PAREN: default
 *                                                         dialect only (E0109)
 *              | EOL I WANT TO ASK YOU ... IMMEDIATELY EOL )   EXPR_READ_INT
 *   return  := I'LL BE BACK [atom] EOL
 *   atom    := INT | '-' INT | name | @NO PROBLEMO | @I LIED
 *   binop   := GET UP | GET DOWN | YOU'RE FIRED | HE HAD TO SPLIT |
 *              I LET HIM GO | YOU ARE NOT YOU YOU ARE ME |
 *              LET OFF SOME STEAM BENNET | KNOCK KNOCK | CONSIDER THAT A DIVORCE
 *
 * LEXICAL RULES THE PARSER APPLIES (§4.1)
 *   - Integer atoms are range-checked to [-2147483648, 2147483647] (E0008)
 *     and get int_lit.value; '-' folds into the literal only when it is
 *     immediately followed by digits (TF_DIGIT_AFTER), and inside an atom
 *     list only when it is also preceded by whitespace (TF_SPACE_BEFORE):
 *     `DO IT NOW f a -1` passes two atoms. Any other '-' in an atom list is
 *     an error (E0106).
 *   - Single-name slots (after HEY CHRISTMAS TREE, GET TO THE CHOPPER,
 *     GET YOUR ASS TO MARS, LISTEN TO ME VERY CAREFULLY, I NEED YOUR
 *     CLOTHES...): IDENT, BULLSHIT, CHILL; a multi-word phrase there keeps
 *     its phrase meaning and is E0107.
 *   - Atom lists: a phrase token in callee position starts a legacy call
 *     and every phrase from the callee to the end of the line is re-split
 *     (lex_resplit + lexer_push_front): `DO IT NOW f GET UP` passes GET and
 *     UP; `DO IT NOW GET UP x` calls GET. Each re-split phrase gets W0001
 *     (with the `f(a, b)` fix-it when Dialect.resplit_fixit). A word that is
 *     not an identifier (`YOU'RE`) is E0011 (from lex_resplit).
 *   - BULLSHIT / CHILL are keywords only at statement start (else, end of
 *     while); identifiers in every operand and name slot.
 *   - A line starting with ALL-CAPS identifiers that are not a statement:
 *     E0110 "unknown phrase" with help "did you mean `GET TO THE CHOPPER`?"
 *     when suggest_phrase finds one (otherwise E0101).
 *   - M2: the ArnoldC 2 syntax is parsed in the default dialect
 *     (parse_expr.h) and is E0109 under --std=t1; syntax of later
 *     milestones (pointers, indexing, panic statements, ...) stays E0199
 *     "not supported yet in this milestone".
 *   - M3: typed and compact function headers, calls inside expressions,
 *     floats, globals and constants, and the new loops / jumps / switch /
 *     exit statements: grammar in parse_expr.h ("M3 GRAMMAR"), with the
 *     contextual-word rule of the TWO WEEKS header. The AST shapes are
 *     listed at the top of ast.h.
 *   - M4: pointers, arrays, slices, the heap and the lvalue grammar
 *     (parse_expr.h "M4 GRAMMAR"). M5: records, unions, enums, typedefs and
 *     opaque records (AstModule.types), layout attribute lines, function
 *     types, composite literals, calls of any operand and `DO IT NOW
 *     <postfix>` (parse_expr.h "M5 GRAMMAR" / "M5 PARSER NOTES").
 *   - M6: imports, externs, the @export / @link attribute lines, variadic
 *     headers and fn types, qualified names `q.T`, the M6 intrinsics and
 *     top-level compile-time ifs (parse_expr.h "M6 GRAMMAR" / "M6 PARSER
 *     NOTES"); E0199 for the M7 statements.
 *
 * RECOVERY: one error per broken construct; after an error skip to the end
 * of the line, then skip continuation lines (chain steps, YOU SET US UP,
 * I WANT TO ASK YOU...) until a line that starts a construct; an unexpected
 * closer that belongs to an enclosing block reports E0103 for the inner
 * block and lets the outer block close. Stop when diag_should_stop().
 * Several errors per file are expected (--error-limit, default 20).
 */
#ifndef ARNOLDC_FRONT_PARSE_H
#define ARNOLDC_FRONT_PARSE_H

#include "front/ast.h"
#include "front/source.h"

struct Compiler;

/* The parser's bound on expression nesting (parse_internal.h
 * MAX_EXPR_DEPTH, E0111): exported for fmt --migrate, which never builds a
 * one-line chain this deep. */
#define PARSE_MAX_EXPR_DEPTH 1000

/* Parse one file. Never returns NULL: on errors the module contains what
 * could be parsed (STMT_ERROR / EXPR_ERROR placeholders where a construct
 * failed), and diagnostics are in c->diag (check diag_has_errors). Reads
 * compiler_dialect(c) for paren_calls, resplit_fixit, decl_without_init.
 * No annotation ([sema] fields in ast.h) is set. */
AstModule *parse_module(struct Compiler *c, const SourceFile *src);

/* M6: parse a module reached through an import (the loader). The same as
 * parse_module except that an empty file (nothing but blank lines and
 * comments) is a valid, empty module: E0108 "empty program" is only for
 * the root file. */
AstModule *parse_imported_module(struct Compiler *c, const SourceFile *src);

/* M5: what a type name reserved for a later milestone stands for, or NULL.
 * M6: always NULL - the C interop names (c_int, ..., c_va_list) that M5
 * reserved here are universe types since M6 (sema refuses to declare a
 * type with a builtin name, E0220). Kept so callers need not change. */
const char *parse_type_name_is_later(const char *name);

#endif
