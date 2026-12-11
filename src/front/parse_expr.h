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
 *               (M4: any lvalue of the LVALUE GRAMMAR below; `*p * 2` is
 *               `*p *= 2`)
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
 *   lvalue   := name                                     (M2; M4: the LVALUE
 *                                                         GRAMMAR below)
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
 *                            (M4: '&' / SARAH CONNOR, '*' / OPEN
 *                            YOUR MIND)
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
 *               (calls `f(a)` M3; indexing, slicing, members M4)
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
 *
 * M4 GRAMMAR ("POINT BLANK"; P1). Extends the M2 / M3 grammars above. Under
 * --std=t1 every M4-only form is E0109 once per construct (decision (a);
 * the M4 phrases are SINCE_T2, the symbols `&` `*` `[` `{` `.` in these
 * roles are new syntax). Later forms stay E0199: function types `fn(...)`
 * (M5), record literals `T{...}` and record types (M5), c_* types (M6),
 * calls of anything but a function name (M5), for-in (M7).
 *
 * TYPES (parse_type.c; ITERATIVE: a loop collects the constructor prefixes,
 * parses the base, then links the chain, so `[2][2]...[2]i32` or
 * `**...*i32` 10^4 deep parse without recursion; ast.h "M4 shapes")
 *   type     := qualrun? ctor
 *   qualrun  := ( IDENT `const` | IDENT `volatile` | EVERYTHING FREEZES )+
 *               -> one TYPEX_QUAL (quals OR-ed); a word repeated in one
 *               run is E0101; `const` / `volatile` are compared exactly
 *               (lowercase) and ONLY at the start of a type, so variables
 *               named const / volatile work everywhere else
 *   ctor     := ( '*' | POINT BLANK ) type                     TYPEX_PTR
 *             | '[' ']' type                                   TYPEX_SLICE
 *             | '[' expr ']' type                              TYPEX_ARRAY
 *             | PHASED PLASMA RIFLE IN THE expr WATT RANGE type TYPEX_ARRAY
 *             | base
 *   base     := IDENT | KC_TYPE phrase | THERE IS NO BATHROOM  (M2 / M3;
 *               `str` is now a valid name: TYPEX_NAME "str")
 *   The size is a full expression (parse_expr: its depth counts towards
 *   MAX_EXPR_DEPTH); newlines inside `[ ]` are suppressed by the lexer,
 *   the PHASED ... WATT RANGE form must stay on one line. A missing `]` /
 *   WATT RANGE is E0122; a qualifier run or constructor not followed by a
 *   type is E0114. `*` in type position is always the pointer
 *   constructor. Where a type appears is unchanged (`: T`, GIVE THESE
 *   PEOPLE AIR T, casts, @min / @max) plus PUMPING IRON(T) and REMEMBER IT
 *   FOR YOU WHOLESALE(T, ...); sema restricts qualifiers and void.
 *
 * EXPRESSIONS
 *   unary    += ( SARAH CONNOR | '&' ) unary         EXPR_UNARY UN_ADDR
 *             | ( OPEN YOUR MIND | '*' ) unary       EXPR_UNARY UN_DEREF
 *               In operand position `&` / `*` are prefix (operators.def
 *               rows); after an operand they are infix (bitwise and,
 *               multiply). The phrases are prefix-only: `a SARAH CONNOR
 *               b` / `a OPEN YOUR MIND b` are E0403. W0413 (-Wsymbols) for
 *               the symbols. A prefix `*` / `&` applied to an INT or
 *               FLOAT literal does NOT fold (only `-` does).
 *   primary  += @PLAIN ZERO                                EXPR_ZERO
 *             | PUMPING IRON '(' type ')'                  EXPR_SIZEOF
 *             | REMEMBER IT FOR YOU WHOLESALE '(' type [',' expr] ')'
 *                                                          EXPR_ALLOC
 *             | '{' [expr (',' expr)* [',']] '}'           EXPR_BRACE
 *               (a trailing comma and `{}` are allowed; elements are full
 *               expressions, brace literals included; each `{` counts
 *               towards MAX_EXPR_DEPTH like a `(`; a missing `}` is E0122
 *               with a label at the `{`; NEWLINE is suppressed inside)
 *   postfix  := primary ( '(' args ')'        call (M3: callee a plain name)
 *                       | '[' expr ']'        EXPR_INDEX
 *                       | '[' [expr] ':' [expr] ']'   EXPR_SLICE (`[:]`,
 *                                             `[lo:]`, `[:hi]`, `[lo:hi]`)
 *                       | '.' name            EXPR_MEMBER (name: any
 *                                             identifier or soft keyword; a
 *                                             phrase there is E0107)
 *                       )*
 *               after ANY primary: names, parenthesised expressions,
 *               casts, literals (`"abc"[1]` parses; sema types it). Postfix
 *               binds at PREC_POSTFIX, tighter than every prefix operator:
 *               `*p[i]` is *(p[i]), `SARAH CONNOR a[i]` is &(a[i]),
 *               `-a.len` is -(a.len); write `(*p)[i]` to index through a
 *               pointer to an array (indexing never auto-derefs; members
 *               do, sema). Missing `]` E0122. In a TWO WEEKS header `[`
 *               and `{` count like `(` (hdr_brackets).
 *
 * LVALUE GRAMMAR (decision (n); §4.4 "deref prefixes plus postfix only",
 * so a following operator is never swallowed). Used by GET TO THE
 * CHOPPER, IT'S TURBO TIME, HE'LL LIVE, the ONE MORE REP tail, GET YOUR
 * ASS TO MARS and YOU'VE JUST BEEN ERASED:
 *   lvalue   := deref* lvbase lvpost*
 *   deref    := OPEN YOUR MIND | '*'                       -> EXPR_UNARY UN_DEREF
 *   lvbase   := name                  (the M1 single-name slot: soft
 *                                     keywords and any identifier; a
 *                                     multi-word phrase keeps its phrase
 *                                     meaning, so `GET TO THE CHOPPER OPEN
 *                                     YOUR MIND p` is a dereference)
 *             | '(' expr ')'          (a full expression: `(p + 1)[0]`,
 *                                     `(*pp)[i]`; Expr.parens++)
 *   lvpost   := '[' index-or-slice ']' | '.' name | '(' args ')' (call only
 *               directly after a plain name, as in expressions)
 *   Anything else where an lvalue must start is E0120 (`GET TO THE CHOPPER
 *   5 ...`, `GET TO THE CHOPPER &x ...`). Placeness is sema's (E0324:
 *   `GET TO THE CHOPPER f(x) ...`, slices, members; E0325 read-only).
 *   The form after the lvalue is still decided by ONE token (M2): EOL ->
 *   chain mode, HERE IS MY INVITATION -> one-line, an infix operator ->
 *   compound (or E0115), anything else E0101. So `GET TO THE CHOPPER *p *
 *   2` is `*p *= 2` and `GET TO THE CHOPPER a[i] GET UP 1` is `a[i] += 1`.
 *
 * STATEMENTS
 *   free     := YOU'VE JUST BEEN ERASED lvalue EOL          STMT_FREE
 *   mars     := GET YOUR ASS TO MARS lvalue EOL DO IT NOW ... (M1 shape,
 *               the target generalised)
 *   main     := IT'S SHOWTIME EOL hdr* stmt* YOU HAVE BEEN TERMINATED EOL
 *               hdr := GIVE THESE PEOPLE AIR [type] EOL           (M3)
 *                    | I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE
 *                      name [':' type] EOL                       (M4: one
 *                      Param in FuncDecl.params; sema requires `[]str`,
 *                      E0339, an untyped one included)
 *               at most one of each, in either order, directly after IT'S
 *               SHOWTIME (a second one, or one after a statement: E0101)
 *
 * M4 PARSER NOTES (P1; tests/unit/test_parse_m4.c)
 *   - The postfix loop and the lvalue grammar share one implementation of
 *     index / slice / member parsing (parse_expr.c), so both accept exactly
 *     the same postfix forms.
 *   - `{` is a primary only; a brace literal is never a statement. A
 *     trailing comma is allowed (`{1, 2,}`), `{}` is empty, `{,}` is E0112
 *     (an element is missing). A missing `}` is E0122 with a label at the
 *     `{` and a fix-it inserting `}` after the last element; `{1,` followed
 *     by the next statement is E0122 too (not E0112).
 *   - Index / slice errors: `a[]` is E0112 (the index is missing; a slice
 *     needs its `:`), `a[1, 2]` and `a[1` are E0122 "expected `]` or `:`",
 *     `s[1:2:3]` is E0122 "expected `]`". A member name is any identifier or
 *     soft keyword (`x.BULLSHIT`); anything else after `.` is E0107. Members
 *     other than len / ptr parse and are sema's (E0334 / E0199).
 *   - Assignment-target starts: nothing (end of line) and a phrase that
 *     cannot start an expression (`GET YOUR ASS TO MARS KNOCK KNOCK`) keep
 *     the M1 single-name E0107; every other token that cannot start a place
 *     (literals, `&` / SARAH CONNOR, `-` / GET DOWN, NOT TO BE, `{`, @PLAIN
 *     ZERO, PUMPING IRON, casts, ternaries; and anything after a deref
 *     prefix) is E0120, with a note for `&x` and for literals. A run of
 *     ALL-CAPS words close to OPEN YOUR MIND at the start is recovered as
 *     the phrase (E0110). A legacy name that is a phrase's first word
 *     (`GET TO THE CHOPPER OPEN`) stays a name.
 *   - Messages and fix-its that name the target (E0101 after the target,
 *     E0115's fix-it, W0411, the chain's "expected HERE IS MY INVITATION",
 *     MARS's "expected DO IT NOW") quote its source text (`a[0]`, `*p`).
 *   - @PLAIN ZERO is a legacy atom in the default dialect (`DO IT NOW f
 *     @PLAIN ZERO`), like the M2 character and M3 float literals; brackets
 *     and members never are (E0106, with a hint to the parenthesised call).
 *   - --std=t1: every M4 form is one E0109 and parsing goes on (parse_atom
 *     for `&` `*` SARAH CONNOR OPEN YOUR MIND `{` @PLAIN ZERO PUMPING IRON
 *     REMEMBER IT FOR YOU WHOLESALE, the end-of-line check for `[` `.` after
 *     an operand or target, the statement YOU'VE JUST BEEN ERASED, a target
 *     starting with `*` / OPEN YOUR MIND / `(`, and main's argument line).
 *     Types never reach the parser under t1 (a `: T` is already E0109).
 *   - Depth: every `(` `[` `{` and prefix operator counts towards
 *     MAX_EXPR_DEPTH (E0111), and long deref chains (`* * * ... p`, 10^4)
 *     never recurse once per `*` beyond that limit: E0111 is the outcome
 *     past MAX_EXPR_DEPTH, never a C stack overflow. Postfix chains
 *     (`a[0][0]...`, `.len.len...`) and lvalue deref prefixes are loops
 *     bounded by the same height. An array size inside a type that is
 *     inside an expression (a cast, PUMPING IRON, REMEMBER IT FOR YOU
 *     WHOLESALE, @min) adds its height to the enclosing expression's, so
 *     sema and lowering stay within the bound; type chains themselves are
 *     loops with no bound.
 *   - A prefix `-` folds into a directly following INT / FLOAT literal
 *     before postfix syntax (M2 rule), so `-5[0]` is (-5)[0]; `-a[0]` is
 *     -(a[0]).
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
/* A type (parse_type.c). Returns NULL after reporting E0114. M4: the whole
 * constructor grammar above, iteratively (E0122 / E0101 / E0114). */
TypeExpr *parse_type(struct Parser *p);
/* M4: an lvalue per the LVALUE GRAMMAR above, starting at the current
 * token; `after` is the statement phrase before it (for E0120 / E0107
 * messages). Returns an EXPR_ERROR after reporting (never NULL).
 * parse_expr.c (P1; parse.c's static M2 parse_lvalue then delegates to it
 * for every target slot listed above). */
Expr *parse_lvalue_expr(struct Parser *p, TokenKind after, Span after_span);

#endif
