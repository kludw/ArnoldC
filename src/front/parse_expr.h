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
 *
 * M3 GRAMMAR ("TWO WEEKS"; P1). Extends the M2 grammar above. Under
 * --std=t1 every M3-only form is E0109 "not part of ArnoldC 1.x" (once per
 * construct, Dialect.new_syntax false), exactly like M2 forms; what 1.x
 * itself accepted (legacy methods, DO IT NOW, GET YOUR ASS TO MARS,
 * I'LL BE BACK in methods, ...) keeps its M1 behaviour. Forms of later
 * milestones stay E0199 (main's `args: []str` M4, for-in `TWO WEEKS x IN
 * xs` (M7 in §8), goto `SEE YOU AT THE PARTY` M7, function values M5, ...).
 *
 * TOP LEVEL
 *   program  := (main | method | global | const)* EOF
 *   global   := HEY CHRISTMAS TREE name [':' type]
 *                 ( YOU SET US UP expr EOL | EOL [YOU SET US UP expr EOL] )
 *                                                   -> DECL_VAR in m->globals
 *   const    := ICE TO SEE YOU name [':' type]
 *                 ( YOU SET US UP expr EOL | EOL YOU SET US UP expr EOL )
 *               (no initialiser: E0119)             -> DECL_VAR, is_const
 *   main     := IT'S SHOWTIME EOL
 *               [GIVE THESE PEOPLE AIR [type] EOL]  (any type parses; sema:
 *                                                    i32 only, E0309; bare =
 *                                                    int)
 *               stmt* YOU HAVE BEEN TERMINATED EOL
 *               (I NEED YOUR CLOTHES ... in main: E0199, M4)
 *   method   := LISTEN TO ME VERY CAREFULLY name
 *                 ( '(' [param (',' param)*] ')'    FUNC_HEADER_COMPACT
 *                   [GIVE THESE PEOPLE AIR [type]] EOL
 *                 | EOL                             FUNC_HEADER_LEGACY
 *                   (I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE
 *                      name [':' type] EOL)*
 *                   [GIVE THESE PEOPLE AIR [type] EOL]
 *                 )
 *               stmt* HASTA LA VISTA, BABY EOL
 *               param := name [':' type]            (untyped: int)
 *               The compact header is one logical line (NEWLINE is
 *               suppressed inside its parentheses); I NEED YOUR CLOTHES
 *               lines after a compact header are E0101. `GIVE THESE PEOPLE
 *               AIR` with no type is int (returns_value, ret_type NULL);
 *               with `void` the function returns nothing.
 *   The top level is order-independent (sema), so globals, constants and
 *   functions may appear in any order.
 *
 * STATEMENTS (start-of-line dispatch: every statement starts with its own
 * phrase token, so one token decides, as in M1/M2; soft BULLSHIT / CHILL as
 * before)
 *   decl     := as M2 (HEY CHRISTMAS TREE ...)
 *   const    := ICE TO SEE YOU name [':' type] YOU SET US UP expr EOL
 *               (two-line form allowed as for decl; none: E0119)
 *                                                   -> STMT_DECL, is_const
 *   while    := [label] STICK AROUND expr [ONE MORE REP step] EOL
 *               stmt* CHILL EOL
 *               step := lvalue HERE IS MY INVITATION expr     ASSIGN_ONE_LINE
 *                     | lvalue cop expr                       ASSIGN_COMPOUND
 *                                                   (E0115 for a comparison or
 *                                                    logical operator, W0411
 *                                                    as for statements)
 *                     | (IT'S TURBO TIME | HE'LL LIVE) lvalue  ASSIGN_INC/DEC
 *               (the chain form cannot be a step: the line must not end
 *               after the lvalue, E0101). The condition expression stops at
 *               ONE MORE REP because it is not an operator.
 *   for      := [label] TWO WEEKS name [':' type] FROM hexpr UNTIL hexpr
 *               [BY hexpr] EOL stmt* CHILL EOL
 *   do       := [label] COME ON DO IT EOL stmt* DO IT AGAIN expr EOL
 *               (DO IT AGAIN is the block's closer, KC_CLOSE: a missing one
 *               is E0103 "COME ON DO IT opened at L:C was never closed")
 *   label    := LET'S PARTY name EOL                (only blank and comment
 *               lines may follow before the loop it names; a LET'S PARTY
 *               that is not followed by STICK AROUND / TWO WEEKS / COME ON
 *               DO IT is E0199 "labels as `SEE YOU AT THE PARTY` targets
 *               are not supported yet (M7)": in M3 a label only names a
 *               loop)
 *   break    := GET OUT [name] EOL                  STMT_BREAK
 *   continue := DON'T DISTURB MY FRIEND HE'S DEAD TIRED [name] EOL
 *                                                   STMT_CONTINUE
 *               (name: a single-name slot, p_parse_name; legality and
 *               targets are sema's: E0508, E0212)
 *   switch   := WHO IS YOUR DADDY AND WHAT DOES HE DO expr EOL
 *               arm* STOP WHINING EOL
 *               arm := MY DADDY IS expr (',' expr)* EOL stmt*
 *                    | YOU LACK DISCIPLINE EOL stmt*
 *               An arm's statements run up to the next MY DADDY IS / YOU
 *               LACK DISCIPLINE / STOP WHINING (KC_MID / KC_CLOSE of the
 *               switch's BlockFrame: mid = TK_MY_DADDY_IS). A statement
 *               before the first arm is E0118; a second YOU LACK DISCIPLINE
 *               is E0416 (label at the second, note at the first; it is
 *               still parsed into cases). A switch with no arm is valid
 *               (the value is evaluated, nothing else happens).
 *   exit     := I WON'T BE BACK [expr] EOL           STMT_EXIT
 *   return   := I'LL BE BACK [expr] EOL              (M2 already allows an
 *               expression; unchanged)
 *   call     := as M2 ([GET YOUR ASS TO MARS name EOL] DO IT NOW ...),
 *               CALL_PAREN arguments are full expressions
 *
 * TWO WEEKS HEADER AND THE CONTEXTUAL WORDS (§4.1). FROM, UNTIL, BY and IN
 * are TK_IDENT everywhere (keywords.def); only this header looks at their
 * spelling (exact, case-sensitive). After TWO WEEKS:
 *   1. name        the loop variable: ANY single-name slot word, the four
 *                  header words included (`TWO WEEKS UNTIL FROM 0 UNTIL n`
 *                  declares a variable UNTIL: the slot right after TWO
 *                  WEEKS is always the name).
 *   2. [':' type]  then the next token must be the IDENT `FROM` (`IN` or
 *                  `,`: E0199 for-in loops, later milestone; anything else
 *                  E0101 "expected `FROM`").
 *   3. hexpr after FROM, UNTIL and BY: parse_expr with the header flag set.
 *      The Pratt loop already stops in front of an IDENT (an identifier is
 *      never an infix operator), so `FROM a UNTIL b BY s` splits without
 *      any lookahead. A header word AFTER a complete operand therefore
 *      always separates. A header word in OPERAND position (directly after
 *      FROM/UNTIL/BY, after a prefix operator, or after an infix operator)
 *      cannot be a separator, so it is a NAME whenever what follows it can
 *      follow an operand: the end of the line, an infix operator, `(` (a
 *      call: `UNTIL BY(3)`), `)` / `,`, WE CAN KILL IT / BULLSHIT, or the
 *      next header word. When it is followed by something that starts an
 *      operand instead (`FROM UNTIL 3`, `UNTIL BY 2`) no reading parses -
 *      the value in front of the header word is missing - and that is
 *      E0117 "expected an expression after `FROM`, found the header word
 *      `UNTIL`" (header_word_error; no fix-it). Inside parentheses and
 *      argument lists the words are plain identifiers, and `(UNTIL)` is
 *      always the variable. The flag is cleared at the end of the header
 *      (the body's expressions are unaffected), so a variable named UNTIL,
 *      BY or IN works everywhere else without parentheses.
 *   4. after `UNTIL hexpr`: EOL, or the IDENT `BY` then hexpr then EOL;
 *      anything else is E0102.
 *   Examples (variables FROM, UNTIL, BY, IN in scope): valid are
 *   `TWO WEEKS i FROM UNTIL UNTIL BY` (from the variable UNTIL until the
 *   variable BY), `TWO WEEKS i FROM FROM UNTIL 3`, `FROM 0 UNTIL IN`,
 *   `FROM 0 UNTIL 3 BY BY`, `FROM 0 UNTIL FROM GET UP 2`, `UNTIL 1 GET UP
 *   UNTIL`, `UNTIL BY(3)` (a call of the function BY) and `FROM 0 UNTIL
 *   (BY) BY 2`; E0117 are `TWO WEEKS i FROM UNTIL 3` and `FROM 0 UNTIL BY
 *   2` (the value before the header word is missing; parsing resumes at
 *   the next line).
 *
 * LET'S PARTY attaches to the loop parsed next: the parser keeps the
 * pending label (Ident + span) and stores it in the loop's LoopInfo; the
 * label line itself produces no statement.
 *
 * EXPRESSIONS (M3 additions)
 *   primary  += FLOAT                                EXPR_FLOAT
 *             | name '(' [expr (',' expr)*] ')'     EXPR_CALL CALL_PAREN, binds
 *                                                   at PREC_POSTFIX (tighter
 *                                                   than every prefix
 *                                                   operator: `-f(x)` is
 *                                                   -(f(x))); whitespace
 *                                                   before `(` is allowed;
 *                                                   NEWLINE is suppressed
 *                                                   inside the arguments
 *             | INTRINSIC '(' type ')'              @min / @max now also of
 *                                                   f32 / f64
 *             (a call of anything but a plain name, `(f)(x)` / `f(x)(y)`:
 *             E0199, function values are M5; indexing / members unchanged)
 *   A prefix '-' / GET DOWN directly before an unparenthesised FLOAT folds
 *   into the literal like an INT (float_lit.negative, value negated, so
 *   `-0.0` is negative zero).
 *   type     += f32 | f64 | void | THE ICE AGE (KC_TYPE "f64"); `void` is
 *               parsed anywhere a type is, sema rejects it outside return
 *               types (E0307). THERE IS NO BATHROOM stays E0199 (M4, with
 *               `*void`).
 *   The `1.` / `.5` forms never reach the parser (lexer E0014).
 *
 * M3 PARSER DECISIONS (P1; tests/unit/test_parse_m3.c)
 *   - Calls: E0113 for a missing `,` / `)` in the argument list (fix-it
 *     `)`), E0112 for an empty argument (`f(1,)`); `(f)(x)`, `f(x)(y)` and
 *     `5(x)` are E0199 "calls of anything but a function name" (M5). A
 *     float literal (and `-1.5`) is also a legacy atom in the default
 *     dialect (`DO IT NOW f 1.5 -2.5`), like a char literal; E0109 under t1.
 *   - Headers: a `GIVE THESE PEOPLE AIR` line after a compact header is
 *     E0101 too ("goes on the header line"); E0107 for a parameter that is
 *     not a name, E0113 for a missing `,` / `)` in the parameter list; a
 *     second GIVE line (legacy header or main) is E0101 and skipped.
 *   - While step: a `GET TO THE CHOPPER` written after ONE MORE REP is
 *     E0101 with a fix-it deleting it, and the rest of the step is parsed
 *     as if it were absent; ONE MORE REP at the start of a statement is
 *     E0101. A broken step skips only its own line (the body follows).
 *   - DO IT AGAIN's condition is a full expression (parse_expr), not a 1.x
 *     slot. A do-while closed by another closer (E0104) or never closed
 *     (E0103) gets an EXPR_ERROR condition.
 *   - TWO WEEKS: a missing FROM or UNTIL is E0101 "expected `FROM`/`UNTIL`
 *     after ..."; a broken header skips the rest of its line but the body
 *     is still parsed, so CHILL closes the loop (from / until become
 *     EXPR_ERROR placeholders). Phrase-typo recovery is off inside a header
 *     expression outside brackets, because the header words are ALL-CAPS
 *     identifiers. `TWO WEEKS i: FROM ...` reads FROM as the type.
 *   - Switch: the statements before the first arm are parsed (so their
 *     blocks nest correctly), reported once (E0118 at the first) and
 *     dropped. Case bodies end at the next arm, at STOP WHINING, or (E0103,
 *     unwinding) at an enclosing block's closer; an arm phrase inside a
 *     nested if / loop of a case ends that block with E0103 and starts the
 *     next arm; an arm phrase with no switch open is E0101.
 *   - LET'S PARTY: under t1 it is E0109 and the loop that follows is parsed
 *     unlabelled; two labels in a row: the first is E0199 (not followed by
 *     a loop), the second names the loop. The loop opener after a label
 *     may be a phrase typo (recovered with E0110).
 *   - Top level under t1: HEY CHRISTMAS TREE / ICE TO SEE YOU are E0109
 *     ("a global variable" / "a constant"), not the M2 E0105; the
 *     initialiser line is skipped with them. A top-level statement of any
 *     other kind stays E0105, and the lines of its lost body (a declaration
 *     among them) are skipped as before.
 *   - A global's or constant's two-line initialiser is never a 1.x slot
 *     (no int_lit.legacy, so no W0005 / E0008: the M2 untyped-constant
 *     rules apply); the Decl.span of a DECL_VAR, like a STMT_DECL's span,
 *     runs from the keyword to the name or type (the initialiser is
 *     var.init).
 *   - E0111 (MAX_BLOCK_DEPTH 1000 in parse.c) counts every nested if, loop
 *     and switch block; the skipped block's openers and closers (CHILL, DO
 *     IT AGAIN, STOP WHINING) are matched, so parsing resumes after it.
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
