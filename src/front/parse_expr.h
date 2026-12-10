/* parse_expr.h - M2 grammar and the expression/type parser API.
 * Owner: parser (P2). Private to src/front (parse.c, parse_legacy.c,
 * parse_expr.c, parse_type.c); included by parse_internal.h.
 *
 * ======================================================================
 * M2 GRAMMAR (statement level; extends the M1 grammar in parse.h).
 * EOL = NEWLINE or EOF, or a TK_SHUT_UP comment followed by EOL. `name`
 * as in M1. Under --std=t1 (Dialect.new_syntax false) every M2-only form
 * below is E0109 and legacy slots take atoms only (parse_atom).
 *
 *   decl     := HEY CHRISTMAS TREE name [':' type]
 *                 ( YOU SET US UP expr EOL                same-line init (M2)
 *                 | EOL [YOU SET US UP init EOL]          legacy two-line form
 *                 )
 *               init := expr (default dialect) | atom (t1); a lone literal
 *               there is legacy (int_lit.legacy) when the declaration has
 *               no `: type` (a typed declaration is not a 1.x form, so
 *               `HEY CHRISTMAS TREE y: i64` / `YOU SET US UP 3000000000`
 *               follows the untyped-constant rules, not E0008)
 *   assign   := GET TO THE CHOPPER lvalue
 *                 ( EOL chain                             chain mode (legacy)
 *                 | HERE IS MY INVITATION expr EOL        ASSIGN_ONE_LINE
 *                 | cop expr EOL                          ASSIGN_COMPOUND
 *                 | badop ...                             E0115, fix-it to
 *                                                         `HERE IS MY INVITATION
 *                                                         x <op> ...`
 *                 )
 *               cop   := an INFIX operator token (phrase or symbol) whose
 *                        opcode satisfies binop_compound_ok
 *                        (+ - * / % & | ^ << >>)
 *               badop := an infix comparison or logical operator
 *               `*p`, `a[i]`, `s.f` as targets: E0199 (M4/M5)
 *               The parser decides with ONE token of lookahead after the
 *               lvalue (LL(1), §4.4): EOL -> chain mode; HERE IS MY
 *               INVITATION -> one-line; an infix operator -> compound or
 *               E0115; anything else -> E0101.
 *               W0411 when the compound right-hand side's top-level
 *               operator (unparenthesised) has lower precedence than cop,
 *               or is a ternary: `x YOU'RE FIRED c GET UP 1` is
 *               x *= (c + 1).
 *   chain    := HERE IS MY INVITATION operand EOL (binop operand EOL)*
 *               ENOUGH TALK EOL
 *               operand := expr (default) | atom (t1); folded strictly top
 *               to bottom. W0407 on a step whose operand is an
 *               unparenthesised binary or ternary expression (the warning
 *               shows the effective grouping `acc OP (operand)`); the
 *               HERE IS MY INVITATION operand never warns.
 *   lvalue   := name                                     (M2; deref prefixes
 *                                                         and postfix in M4)
 *   incdec   := (IT'S TURBO TIME | HE'LL LIVE) lvalue EOL  ASSIGN_INC / _DEC
 *   print    := (TALK TO THE HAND | WHISPER TO THE HAND
 *               | DILLON! YOU SON OF A BITCH) parg (',' parg)* EOL
 *               parg := STRING+ (adjacent literals concatenated) | expr
 *               (t1: exactly one STRING or atom after TALK TO THE HAND)
 *   if       := BECAUSE I'M GOING TO SAY PLEASE expr EOL stmt*
 *               (a misspelt else-if phrase is recovered as one; the
 *               arms of an else-if chain are not nesting and do not count
 *               towards E0111: every pass walks a chain iteratively)
 *               (BULLSHIT BECAUSE I'M GOING TO SAY PLEASE expr EOL stmt*)*
 *               [BULLSHIT EOL stmt*] YOU HAVE NO RESPECT FOR LOGIC EOL
 *               (each else-if is an STMT_IF with is_else_if nested in the
 *               previous if's else_block; one BlockFrame for the chain)
 *   while    := STICK AROUND expr EOL stmt* CHILL EOL
 *   return   := I'LL BE BACK [expr] EOL
 *   call     := as in M1; CALL_PAREN arguments are full expressions in the
 *               default dialect; the space-separated legacy atom list is
 *               unchanged (atoms, `-` rule, re-splitting, W0001)
 *   comment  := SHUT UP ...                               (no node) at
 *               statement start, at top level, or after a complete
 *               statement on the same line; t1: E0109
 *
 * EXPRESSIONS (Pratt; table in operators.def / operators.h):
 *   expr     := ternary | binary(OP_LOWEST_BP)
 *   ternary  := IF IT BLEEDS expr WE CAN KILL IT expr BULLSHIT expr
 *               cond and then are full expressions; the else branch is
 *               parsed at OP_LOWEST_BP, so it extends to the end of the
 *               enclosing expression (`IF IT BLEEDS c WE CAN KILL IT a
 *               BULLSHIT b GET UP 1` is c ? a : (b + 1)). Missing WE CAN
 *               KILL IT / BULLSHIT: E0116. BULLSHIT is the separator only
 *               here, in infix position while a ternary is open; it is a
 *               name in operand position.
 *   binary   := unary (infix-op unary)*      precedence climbing with
 *               op_left_bp / op_right_bp
 *   unary    := prefix-op unary | primary
 *               prefix-op := GET DOWN | '-' | NOT TO BE | '!' |
 *                            TONIGHT HELL FREEZES OVER | '~'
 *                            ('&' '*' prefix: E0199 until M4)
 *               A prefix '-' / GET DOWN applied DIRECTLY to an
 *               unparenthesised INT token folds into the literal
 *               (int_lit.negative): `-2147483648` is one literal, `-(5)`
 *               is EXPR_UNARY.
 *   primary  := INT | CHAR | STRING+ | @NO PROBLEMO | @I LIED | name
 *             | '(' expr ')'                      Expr.parens++ (E0113)
 *             | I'M A COP YOU IDIOT '(' type ',' expr ')'      EXPR_CAST
 *             | INTRINSIC '(' type ')'            @min / @max (E0009 for an
 *                                                 unknown name, E0199 for
 *                                                 later intrinsics)
 *             | anything else: E0112 "expected an expression"
 *               (calls `f(a)`, indexing, members: E0199 until M3/M4)
 *   type     := IDENT | KC_TYPE phrase            (parse_type.c; E0114)
 *               An alias phrase yields TypeExpr{name = its keywords.def
 *               doc ("i64"), alias = the token}.
 *
 * OPERATOR GUIDANCE (reported by the parser, never by sema; all of them
 * look only at UNparenthesised operands, Expr.parens == 0):
 *   E0402  a comparison (OPC_REL or OPC_EQ) whose operand is itself a
 *          comparison: `a < b < c`, `a == b == c`, `a < b == c`.
 *   E0405  a bitwise operator (& | ^) with an unparenthesised comparison
 *          operand (with C precedence this is the only way they can mix):
 *          `a & b == c`. The fix-it parenthesises what the user most likely
 *          meant, `(a & b) == c`; a note shows C's grouping `a & (b == c)`.
 *   W0406  && and || mixed: an || whose operand is an && or vice versa.
 *   E0408  a ternary as the operand of any binary or prefix operator:
 *          `x GET UP IF IT BLEEDS ...` (fix-it: parenthesise the ternary).
 *   E0403  an operator token in a role it does not have: `YOU'RE FIRED p`
 *          (phrase with no prefix row in operand position), a prefix-only
 *          phrase in infix position (`a NOT TO BE b`).
 *   W0413  (-Wsymbols, off by default) a symbol operator was used; the
 *          message names its phrase (binop_phrase / unop_phrase).
 *
 * PHRASE TYPOS inside expressions: a run of ALL-CAPS words where an infix
 * operator (`a GET UPP b`) or a prefix-introduced construct (`NOT TO BEE
 * a`) would be is E0110 with the suggestion and parsed as the phrase
 * (p_phrase_typo_if; apostrophe words already reported by the lexer are
 * recovered silently).
 *
 * NEWLINES are suppressed by the lexer inside ( [ {, so a parenthesised
 * expression or a cast may span lines.
 * ======================================================================
 */
#ifndef ARNOLDC_FRONT_PARSE_EXPR_H
#define ARNOLDC_FRONT_PARSE_EXPR_H

#include <stdbool.h>

#include "front/ast.h"
#include "front/operators.h"

struct Parser;

/* A full expression (ternary included) starting at the current token; stops
 * before the first token that cannot continue it (EOL, `,`, `)`, WE CAN KILL
 * IT, BULLSHIT, ENOUGH TALK, ...). Reports and returns an EXPR_ERROR on a
 * syntax error (never NULL). `context` names the slot for messages ("after
 * `HERE IS MY INVITATION`"). parse_expr.c. */
Expr *parse_expr(struct Parser *p, const char *context);
/* The same with a minimum binding power (operators.h): parse_expr is
 * parse_expr_bp(p, OP_LOWEST_BP, context). */
Expr *parse_expr_bp(struct Parser *p, unsigned min_bp, const char *context);
/* An operand in a legacy statement slot: under --std=t1 parse_atom (M1
 * rules); otherwise parse_expr, and a result that is a lone EXPR_INT gets
 * int_lit.legacy = true. parse_expr.c. */
Expr *parse_legacy_slot(struct Parser *p, const char *context, Span ctx_span);
/* A type (parse_type.c). Returns NULL after reporting E0114. */
TypeExpr *parse_type(struct Parser *p);

#endif
