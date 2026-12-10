/* sema.h - semantic analysis entry point (§3.1 [sema]). Owner: sema (M1).
 *
 * M1 checks the legacy language only (no types: every value is the 32-bit
 * wrapping `int`). Files: sema/scope.{c,h} (Symbol, Scope), sema/sema.c
 * (sema_check: driver of the passes), sema/resolve.c (pass 1: collection),
 * sema/check_stmt.c (bodies, scopes), sema/check_expr.c (atoms, chains,
 * literals, calls), sema/flow.c (implicit return), sema/sema_internal.h
 * (private). M2 adds types.c / conv.c / consteval.c (below).
 *
 * PASSES
 *   1. collect   walk AstModule.decls in order: the first DECL_MAIN becomes
 *                m->main, each later one is E0204; each DECL_FUNC gets a
 *                SYM_FUNC in the function namespace (a second one with the
 *                same name is E0203 and is not entered; its body is still
 *                checked so its own errors are reported).
 *   2. bodies    for each function in decl order: function scope, params
 *                (E0201 on a repeated name, W0205 when a method has the
 *                name), then statements (below). Locals are appended to
 *                FuncDecl.locals as they are declared.
 *   3. flow      FuncDecl.implicit_return + W0502 (see below).
 *   4. t1 load   --std=t1, when there was no error: replay 1.x's code
 *                generation and the JVM verifier (flow.c); a predicted
 *                class-load failure sets m->load_failure, W0506.
 *   No main: a void method named `main` is m->legacy_entry (W0505);
 *   otherwise W0504 (the program does nothing; t1: m->load_failure, exit 1).
 *   t1: a method named `main` next to IT'S SHOWTIME is E0203.
 *
 * STATEMENT RULES (dialect switches: compiler.h Dialect)
 *   STMT_DECL    the initialiser is resolved BEFORE the name is entered
 *                (`YOU SET US UP x` cannot see the x being declared). Then:
 *                name visible via scope_lookup_value -> E0201 (same scope
 *                under t1 / any enclosing scope of the same function by
 *                default: M1 does not allow shadowing a local; M2 turns the
 *                enclosing-scope case into W0209, see below); otherwise a
 *                new SYM_VAR in the current scope, appended to locals.
 *                W0205 if a method has the same name.
 *   STMT_ASSIGN  target and every chain operand resolved (E0202).
 *   STMT_PRINT   string or resolved atom.
 *   STMT_IF/WHILE cond resolved; each body opens a block scope (default) or
 *                reuses the function scope (t1); Block.scope_id is set on
 *                every Block, function bodies included.
 *   STMT_CALL    EXPR_CALL: callee lookup per scope.h (E0206 / E0208),
 *                arity (E0207), args resolved; with a MARS target the
 *                callee must return a value (E0301) and the target must be
 *                a declared value (E0202). EXPR_READ_INT: target resolved
 *                if present.
 *   STMT_RETURN  value present in a void function (main included) or absent
 *                in a non-void one: E0503. t1: any return in main is E0109.
 *                (M3: main may GIVE THESE PEOPLE AIR i32; see below.)
 *   read-int     t1: without a MARS target, E0109.
 *   EXPR_INT     truncate_literals: value = (int16_t)(value & 0xFFFF) unless
 *                value == -2147483648. warn_literal_range: W0005 when
 *                value is outside [-32768, 32767] and != -2147483648, except
 *                for CALL_PAREN arguments (not a 1.x statement form).
 *
 * MESSAGES (legacy wording is part of the contract, §7; tests match codes)
 *   E0201  "DUPLICATE VARIABLE: %s"            note at the first declaration
 *   E0202  "VARIABLE: %s NOT DECLARED!"        help with suggest_name() if any
 *   E0203  "DUPLICATE METHOD: %s"              note at the first method
 *   E0204  "MORE THAN ONE IT'S SHOWTIME"       label at the first main
 *   E0206  "METHOD: %s NOT DECLARED!"          note if a variable has the name
 *   E0207  "INVALID NUMBER OF ARGUMENTS WHEN CALLING METHOD: %s
 *           (EXPECTED: %u, GOT: %u)"           span: the call; note at method
 *   E0208  "`%s` is a variable, not a method"  help: rename it or use the
 *                                              legacy `DO IT NOW f a b` form
 *   E0301  "CANNOT ASSIGN VALUE TO VARIABLE %s, METHOD %s IS A TYPE OF VOID"
 *   E0503  "NON VOID METHOD: %s MUST RETURN AN ARGUMENT" /
 *          "VOID METHOD: %s CANNOT RETURN AN ARGUMENT"  (main: `IT'S SHOWTIME`)
 *   W0005  "integer literal %lld does not fit in 16 bits: ArnoldC 1.x
 *           (and --std=t1) uses %d here"
 *   W0205  "`%s` has the same name as a method"  note at the method
 *   W0502  "method `%s` can reach `HASTA LA VISTA, BABY` without
 *           `I'LL BE BACK`: it returns 1 there (ArnoldC 1.x behaviour)"
 *   W0504  "no `IT'S SHOWTIME`: the program does nothing" (t1: "... exits
 *          with status 1, as ArnoldC 1.x did")
 *   W0505  "no `IT'S SHOWTIME`: method `main` is the entry point (ArnoldC
 *          1.x behaviour)"
 *   W0506  "under --std=t1 this program exits with status 1 before running:
 *          ArnoldC 1.x could not run it" + a note with the reason
 *   E0109  t1: "`I'LL BE BACK` in `IT'S SHOWTIME` is not part of ArnoldC 1.x
 *          (--std=t1)" / "a read without `GET YOUR ASS TO MARS` ..."
 *
 * IMPLICIT RETURN (§4.6). For a DECL_FUNC with returns_value, the end of the
 * body is reachable unless the body's last statement is I'LL BE BACK, or is
 * an if with an else whose both branches (recursively) end unreachable.
 * While loops never make the end unreachable. Reachable end ->
 * implicit_return = true and W0502 at close_span (open_span if unclosed).
 *
 * GUARANTEES TO LOWERING. If sema_check returns true (no errors reported),
 * then for the module m:
 *   G1  m->main is the only DECL_MAIN (or NULL); DECL_FUNC names are unique.
 *   G2  every FuncDecl: locals is complete and indexed as described in
 *       ast.h (params first; locals[i]->index == i); every Param.sym and
 *       STMT_DECL decl.sym is set and appears in its function's locals;
 *       DECL_FUNC has sym (SYM_FUNC, index = its position in m->decls).
 *   G3  every EXPR_NAME used as an operand, assignment target or MARS
 *       target has sym of kind SYM_VAR or SYM_PARAM from the SAME
 *       function's locals; every EXPR_CALL callee has sym of kind SYM_FUNC.
 *   G4  every call's argument count equals the callee's parameter count; a
 *       call with a MARS target calls a value-returning method.
 *   G5  STMT_RETURN carries a value iff the function returns a value
 *       (main never does).
 *   G6  every EXPR_INT's int_lit.value is the final i32 value to emit.
 *   G7  no STMT_ERROR / EXPR_ERROR node remains reachable (the parser only
 *       creates them after reporting an error, and lowering never runs when
 *       there are errors).
 *   G8  m->legacy_entry is NULL when m->main is set, else NULL or a void
 *       DECL_FUNC of m; m->load_failure is NULL outside --std=t1.
 *   Lowering must not consult the dialect: everything dialect-dependent is
 *   already resolved in these annotations.
 */
/*
 * ======================================================================
 * M2: TYPES (P3). Files: sema/types.{c,h} (hash-consed Type, TypeTable via
 * types_get(c)), sema/conv.{c,h} (THE conversion matrix and operator
 * typing), sema/consteval.c (folding of untyped and typed constants:
 * ExprConst, W0311), check_expr.c / check_stmt.c (typed checking).
 *
 * TYPING RULES (§4.2, details in conv.h)
 *   - Every value has a static type. Legacy declarations and parameters are
 *     `int` (i32). `HEY CHRISTMAS TREE x: T [YOU SET US UP e]` has type T
 *     (TypeExpr.type resolved through type_lookup; E0305 for an unknown
 *     name); `HEY CHRISTMAS TREE x YOU SET US UP e` infers the type of e,
 *     with untyped constants and @-literals inferring `int`; no type and no
 *     initialiser: `int`.
 *   - Expressions are checked bidirectionally: check_expr(e, expected) where
 *     `expected` is the target type when one exists (initialiser of a typed
 *     declaration, right-hand side of an assignment, chain step: the
 *     chain's target type, cast operand: none). An expression whose
 *     operands are all untyped stays untyped until it meets a typed operand
 *     or its target, and is then computed AT that type with wrapping (§4.2
 *     rule 3: `b: u8 YOU SET US UP 200 GET UP 100` stores 44, W0311 when the
 *     folder sees the wrap). By inference it becomes `int`; where no target
 *     exists at all (print arguments, conditions, the operands of a
 *     comparison of two constants) the first of int, i64, u64 that holds
 *     every literal.
 *   - A SINGLE untyped constant converted to a typed target (initialiser,
 *     assignment, operand next to a typed operand, cast excepted) must fit:
 *     E0310 otherwise (`b: u8 YOU SET US UP 300`, `x GET UP 300` with x: u8).
 *     Legacy literals (int_lit.legacy) keep the M1 rules instead: W0005 in
 *     the default dialect, SIPUSH truncation under --std=t1 (decision (d)).
 *   - Implicit conversions: conv_implicit (conv.h); anything else is E0302
 *     "mismatched types: cannot assign `T` to `U`" (assignment, initialiser)
 *     or E0313 / E0315 for operands; casts: conv_cast_ok, else E0304.
 *   - Operators: conv_binary / conv_unary (E0303 for an operator that is not
 *     defined for the type, e.g. `GET UP` on two bools, `NOT TO BE` on a
 *     string; a bool next to an integer widens to it, 'B').
 *   - Conditions (if, else-if, while, ternary): conv_truth_ok, else E0306.
 *   - Compound assignment `x OP= e` is checked as `x = x OP e` (so the
 *     result must convert implicitly back to x's type: `u8 GET UP i32` is
 *     E0302); IT'S TURBO TIME / HE'LL LIVE need an integer variable (E0303).
 *   - Chains: the accumulator has the target's type T; every step operand
 *     is checked as `acc OP operand` with acc: T and the result converted
 *     back to T (comparison and logical results are bool -> T, implicit).
 *   - @min(T) / @max(T): T must be an integer type (E0303); the result is a
 *     constant of type T.
 *   - Print arguments: any scalar value or a string literal; untyped
 *     constants print as `int` (a constant that does not fit int: i64 if it
 *     fits there, else u64).
 *   - Shadowing (decision (b)): in the default dialect a declaration in a
 *     nested block whose name is visible from an enclosing block of the same
 *     function, or is a parameter, is accepted with W0209 "`x` shadows ..."
 *     (note at the shadowed declaration); a redeclaration in the SAME scope
 *     (including the function body's top level vs. a parameter) stays E0201
 *     DUPLICATE VARIABLE. --std=t1 is unchanged (one scope per function).
 *
 * M2 GUARANTEES TO LOWERING (in addition to G1-G8; when sema_check returns
 * true):
 *   S1  every Expr reachable from a statement has a non-NULL `type` that is
 *       bool or a concrete integer type -- never untyped, never poison --
 *       except EXPR_STRING print arguments (TY_UNTYPED_STR) and the
 *       EXPR_CHAIN / EXPR_CALL / EXPR_READ_INT nodes of legacy statements,
 *       whose type is the value they produce (i32) or NULL for a call
 *       without a MARS target.
 *   S2  every EXPR_INT (legacy or not), EXPR_BOOL and EXPR_INTRINSIC has
 *       cv.known with cv.bits being its value at its type (legacy literals:
 *       cv.bits == the final int_lit.value, so G6 still holds). Any other
 *       node may have cv.known (folded constants, never a panicking
 *       operation such as division by a constant zero).
 *   S3  conversions are explicit: whenever a value is used at a type other
 *       than its own, sema has wrapped it in an EXPR_CONV whose type is the
 *       target. Consequently:
 *         - arithmetic (+ - * / %) and bitwise (& | ^): lhs->type ==
 *           rhs->type == the expression's type;
 *         - shifts: lhs->type == the expression's type; rhs is any integer
 *           type (the count, never converted);
 *         - comparisons (== != < <= > >=): lhs->type == rhs->type (integer
 *           or, for == / !=, bool); the expression is bool;
 *         - && || and NOT TO BE: operands are bool; the expression is bool;
 *         - unary - and ~: operand type == expression type (an integer);
 *         - ternary: cond is bool; then_->type == else_->type == the
 *           expression's type;
 *         - EXPR_CAST: type == cast.to->type, conv_cast_ok(operand, type).
 *   S4  conditions of STMT_IF (else-if included) and STMT_WHILE are bool.
 *   S5  STMT_DECL: decl.sym->type is set; init (if any) has exactly that
 *       type. STMT_ASSIGN ONE_LINE: value->type == target->type. COMPOUND:
 *       value->type == target->type, except for shifts, where value is any
 *       integer type (the count). INC / DEC: target is an integer variable.
 *   S6  every Symbol (VAR/PARAM) of every function has a non-NULL type;
 *       legacy ones are i32.
 *   S7  chains: the EXPR_CHAIN's type is the target's type T; chain.init
 *       has type T; every step operand has type T, except shift counts (any
 *       integer type) and the operands of && || (bool); the fold is
 *       acc = (T)(acc OP operand) with comparison/logical results converted
 *       0/1.
 *   S8  STMT_PRINT arguments: EXPR_STRING, or an expression of type bool or
 *       a concrete integer type (printed in decimal, bool as 1/0).
 *   S9  EXPR_INTRINSIC @min/@max: folded (S2), type = the type argument.
 *   S10 no EXPR_CONV is an identity conversion (operand type == type).
 *   S11 TypeExpr.type is set on every TypeExpr reachable from a statement.
 *   S12 lowering never needs the dialect, the AST spellings (phrase vs
 *       symbol), or Expr.parens.
 *
 * M2 DETAILS (P3; implementation in check_expr.c / check_stmt.c /
 * consteval.c, protocol in sema_internal.h)
 *   - Untyped constants are not wrapped in EXPR_CONV: a literal or @-literal
 *     materialised at T simply HAS type T (an EXPR_BOOL may have an integer
 *     type, value 1/0; an EXPR_INT may have type bool only via a cast's
 *     operand: never, casts take i64/u64). Its cv is its value at T.
 *   - A literal leaf of a pending tree must fit the type the tree is
 *     materialised at (E0310): `b: u8 YOU SET US UP 300 GET DOWN 100` is
 *     E0310 at 300, `b: u8 YOU SET US UP 200 GET UP 100` is W0311 and 44.
 *   - W0005 fires only for a legacy literal that ends up as `int` (a 1.x
 *     form); a typed two-line declaration `x: i64` / `YOU SET US UP 100000`
 *     does not warn.
 *   - Unary minus on an unsigned type wraps (C semantics): `GET DOWN b` with
 *     b: u8 = 5 is 251 (W0311 when folded).
 *   - Comparison operands that are all untyped are int (bool for two untyped
 *     bools under == / !=); shift counts that are untyped are int.
 *   - A legacy chain step whose operand would make the step compute in a
 *     type other than the accumulator's (i32 accumulator, i64 operand) is
 *     E0302; a step on a bool accumulator with an arithmetic operator is
 *     E0303. Chains never get W0311 (1.x semantics: they wrap silently).
 *   - EXPR_CALL.type is i32 when the callee returns a value, NULL for a void
 *     method (M3: always sig->ret, the TY_VOID singleton for a void
 *     function, S13); EXPR_READ_INT.type is i32. A MARS target may have any type
 *     that i32 converts to implicitly (i32, i64, isize; E0302 otherwise):
 *     lowering stores the i32 result with C's (widening) conversion.
 *   - Legacy methods: parameters, arguments and returned values are i32;
 *     typed parameters and results are E0199 until M3 (M3: FuncSig).
 *   - Folded constants: every EXPR_INT / EXPR_BOOL / EXPR_INTRINSIC, plus any
 *     operator, conversion, cast or ternary whose operands are known (never
 *     a division or modulo by a constant zero). W0311 once per statement
 *     expression, at the innermost visibly wrapping operation.
 */
/*
 * ======================================================================
 * M3 "TWO WEEKS": FUNCTIONS, FLOATS, GLOBALS, CONTROL FLOW (P2: src/sema)
 *
 * PASSES (M3)
 *   1. collect (resolve.c)  as M1, plus: every AstModule.globals entry gets
 *      a SYM_GLOBAL / SYM_CONST in the module scope (E0201 DUPLICATE
 *      VARIABLE for two top-level values with one name; W0205 when a
 *      function has the name), and every function's header types are
 *      resolved into a FuncSig (Symbol.sig, FuncDecl.sig): untyped params
 *      i32, bare GIVE THESE PEOPLE AIR i32, none (or `void`) TY_VOID,
 *      `void` as a parameter type E0307, main's type E0309 unless i32.
 *   1b. constants: every ICE TO SEE YOU initialiser (top level first, in
 *      dependency order) is checked and folded; a reference cycle is E0213
 *      (naming the constants on the cycle). The dependency walk and the
 *      ordering must be ITERATIVE (explicit stacks): a chain of 10^5
 *      constants must not recurse 10^5 C frames deep. Then every global's
 *      initialiser (constant expressions only: literals, constants, @min /
 *      @max, casts and operators over those, E0316 otherwise; folded in
 *      exact integer / double arithmetic and range-checked against the
 *      target, E0310).
 *   2. bodies as M2, plus the M3 statements below.
 *   3. flow (flow.c) per function: E0501 / W0502 / W0507 (below).
 *   4. t1 load: unchanged (M3 forms never reach it: E0109 in the parser).
 *
 * M3 TYPING RULES (details: conv.h)
 *   - Floats: f32, f64 (THE ICE AGE). Untyped float literals default to
 *     f64 and convert implicitly to f32 / f64 only; untyped INT constants
 *     convert implicitly to f32 / f64 too (`x * 2` with x: f64). Mixing a
 *     float and an integer (or bool) operand is E0312 (`x * i`; also an
 *     untyped float next to a typed integer: `i GET UP 1.5`); f32 op f64
 *     widens the f32 operand ('W'). + - * / % < <= > >= == != and unary
 *     minus work on floats (IEEE: / never panics, % is fmod, NaN != NaN);
 *     & | ^ << >> ~ NOT TO BE && || on a float operand are E0303; a float
 *     condition is E0306 (floats are not truth-testable). ++/-- and every
 *     arithmetic compound assignment work on float variables.
 *   - Casts: int <-> float allowed (float -> int saturates, NaN -> 0:
 *     ar_f2i_*), f32 <-> f64 allowed, bool <-> float NOT allowed (E0304:
 *     compare with 0.0, or cast through an integer).
 *   - Calls (EXPR_CALL in expressions and STMT_CALL): callee lookup as in
 *     M1/M2 (E0206 METHOD: f NOT DECLARED!, E0208, the legacy forms look in
 *     the function namespace first); arity E0207 (legacy wording, every
 *     form); each argument converted implicitly to its parameter type
 *     (E0318 when it does not convert; a single untyped constant must fit:
 *     E0310); a void call used as a value (operand, initialiser, argument,
 *     MARS target, return value, condition, print argument) is E0308 (the
 *     legacy MARS form keeps E0301's wording). DO IT NOW f(...) may call
 *     any function and discards a returned value.
 *   - Returns: I'LL BE BACK e converts e to the function's return type
 *     (E0319 when it does not convert, E0310 for an untyped constant that
 *     does not fit); I'LL BE BACK without a value in a value-returning
 *     function and I'LL BE BACK e in a void one are E0503 (M1 wording kept
 *     for legacy methods; main without a GIVE THESE PEOPLE AIR line is
 *     void: a bare I'LL BE BACK there exits 0). Main with GIVE THESE
 *     PEOPLE AIR i32: I'LL BE BACK n sets the exit status; falling off the
 *     end exits 0 (no E0501 for main).
 *   - I WON'T BE BACK [code]: code is any integer or bool expression
 *     (untyped: must fit i32, E0310), converted to i32 (C conversion);
 *     a float code is E0302.
 *   - Globals: HEY CHRISTMAS TREE g[: T] [YOU SET US UP const-expr] at top
 *     level; inference as for locals (untyped int -> int, untyped float ->
 *     f64); zero-initialised without an initialiser. ICE TO SEE YOU K[: T]
 *     YOU SET US UP const-expr at top level or in a body: same inference;
 *     assigning to (or ++/--, compound, MARS into) a constant is E0210.
 *     A local named like a global or constant shadows it silently.
 *   - Counting loop TWO WEEKS i[: T] FROM a UNTIL b [BY s]: T is `: T` or
 *     the common type of a and b as for a binary operator (both untyped:
 *     int); T must be an integer type (E0414; floats and bool included);
 *     a and b are converted to T (untyped constants must fit, E0310). The
 *     step has its own type: an integer expression of any integer type
 *     (untyped: i64 if it fits, else u64; a float step is E0414); a
 *     constant zero step is E0410. The loop variable is a fresh SYM_VAR
 *     of type T in the loop's own scope (enclosing the body; W0209 if it
 *     shadows a local of an enclosing block), appended to FuncDecl.locals
 *     when the loop is reached in source order.
 *   - While step (ONE MORE REP): checked like the assignment statement it
 *     is, in the scope enclosing the loop.
 *   - Do-while: the body is a block scope; DO IT AGAIN's condition is
 *     checked after the body, in the enclosing scope (S4 applies).
 *   - Loops and jumps: every loop gets LoopInfo.loop_id; LET'S PARTY
 *     labels are unique per function (E0211, note at the first); GET OUT /
 *     DON'T DISTURB ... target the innermost enclosing loop, or the
 *     enclosing loop with that label (E0212 when no enclosing loop has it,
 *     including a label of a loop that does not enclose the statement);
 *     outside every loop E0508 (inside a switch outside a loop too: the
 *     help says a switch has no fallthrough, so nothing needs leaving).
 *   - Switch: the value is bool or a concrete integer (an untyped value
 *     defaults to int; floats and strings E0417); each case value is a
 *     constant expression (E0316), converted to the value's type (E0310
 *     out of range; E0302 when it does not convert) and folded; two equal
 *     case values are E0415 (label at the second, note at the first);
 *     every case body is its own block scope.
 *
 * M3 FLOW (flow.c)
 *   - E0501 "typed function can fall off the end": a function whose
 *     sig->ret is not void and that is NOT sig->legacy and not main, when
 *     its body "can complete normally" (Java's rule, JLS 14.22, reduced to
 *     M3 statements):
 *       I'LL BE BACK, I WON'T BE BACK, GET OUT, DON'T DISTURB ...  never;
 *       a block: iff every statement in it can (so a return in the middle
 *         of a block ends it: the rest is unreachable, W0507);
 *       if without else: always; if / else-if / else: iff some branch can;
 *       switch: iff it has no default, or some arm's body can (an arm
 *         that ends normally continues after STOP WHINING);
 *       STICK AROUND loop: iff its condition is not the constant true
 *         (cv.known nonzero) or some GET OUT targets it;
 *       COME ON DO IT loop: iff ((its body can, or some DON'T DISTURB
 *         targets it) and DO IT AGAIN's condition is not the constant
 *         true) or some GET OUT targets it;
 *       TWO WEEKS loop: always;
 *       every other statement: always.
 *   - sig->legacy functions keep EXACTLY the M1 rule (sema_block_terminates:
 *     last statement I'LL BE BACK, or an if/else whose branches both
 *     terminate; while loops never terminate a block) for implicit_return
 *     and W0502, so legacy diagnostics do not change.
 *   - W0507 unreachable code: the first statement that directly follows an
 *     I'LL BE BACK, I WON'T BE BACK, GET OUT or DON'T DISTURB ... in the
 *     same block, once per block (label "unreachable", note at the
 *     terminating statement). NOT reported for a statement following an
 *     I'LL BE BACK in a sig->legacy function or in a main without a GIVE
 *     THESE PEOPLE AIR line: 1.x programs do that (tests/legacy/method/
 *     evalute_*_unreachable_code, ..._permutation3, ..._branched_statements)
 *     and legacy tests must stay warning-free in both dialects.
 *   - E0501 is reported at the function's HASTA LA VISTA, BABY (where
 *     control falls off, like W0502), with a note at its return type.
 *   - The legacy M1 rule also counts I WON'T BE BACK as ending a block (no
 *     1.x program contains it, so no legacy diagnostic changes).
 *
 * M3 DECISIONS (P2; the details live in check_expr.c / check_stmt.c /
 * resolve.c / consteval.c / flow.c)
 *   - Floats are NOT truth values: a float (or untyped float) condition is
 *     E0306, a float operand of && || NOT TO BE is E0303, with a help that
 *     writes the comparison `x IT'S NOT A TUMOR 0.0`.
 *   - A pending (all-untyped) tree takes the type of its target, operations
 *     included (§4.2 rule 3, as in M2) when the target is an INTEGER type
 *     (`b: u8 YOU SET US UP 200 GET UP 100` is 44, W0311). When it meets
 *     a FLOAT type the KIND RULE applies (M3 review decision (1), like Go's
 *     untyped constants): the kind of each operation is decided bottom-up -
 *     an operator over untyped integers only is integer arithmetic, folded
 *     exactly in 128 bits (/ truncates, % takes the dividend's sign, shifts,
 *     bitwise operators and ~ as integers; a division by zero is E0316, a
 *     value beyond 128 bits E0310) and its finished value converted to the
 *     float type once, rounded to nearest; an operator with an untyped float
 *     operand is a float operation at the target type (its integer operand
 *     converted first). So `x: f64 YOU SET US UP 7 HE HAD TO SPLIT 2` is 3,
 *     `x * (7 HE HAD TO SPLIT 2)` multiplies by 3.0, `(7 / 2) + 0.5` is 3.5,
 *     `7 / 2.0` is 3.5 and `0 * -5` is +0.0. A fully constant float-kind
 *     tree is folded operation by operation at its type (at f32 every
 *     intermediate result is rounded to f32, as in the chain form and with
 *     typed operands). Every context agrees: operands, initialisers,
 *     assignments, compound assignments, arguments, returns, ternary
 *     branches, comparisons, casts to a float, const and global
 *     initialisers. A run-time ternary at the top of an integer-kind tree
 *     converts each branch on its own (`c ? A : B` is `c ? (T)A : (T)B`);
 *     a tree that is not constant for another reason (a run-time ternary
 *     under an operator, `1 << k`) is computed at run time in i64 (u64 when
 *     a literal needs it), wrapping there, then converted once - but its
 *     constant parts are still checked (E0316 / E0310) in any operand order.
 *   - Constants are typed (scope.h: never untyped), so an untyped
 *     initialiser infers int / f64 like a local: `ICE TO SEE YOU TWO YOU
 *     SET US UP 2` is an i32 and `x * TWO` with x: f64 is E0312 (write
 *     `ICE TO SEE YOU TWO: f64 ...`).
 *   - Const contexts (ICE TO SEE YOU and global initialisers, case labels)
 *     fold untyped integer trees exactly in 128 bits and range-check only the
 *     result (`2147483647 GET UP 1 GET DOWN 1` is a valid i32 constant;
 *     beyond 128 bits is E0310); a typed operation that would wrap is E0310
 *     (where a runtime expression gets W0311); a division by a constant
 *     zero, a variable (local, parameter or global), a call or a runtime
 *     ternary condition is E0316. Floats fold in IEEE arithmetic (1.0 /
 *     0.0 and arithmetic on an infinite operand are valid infinite
 *     constants); a finite literal beyond the target type, or an operation
 *     whose finite operands overflow its float type (`1e300 * 1e300` at
 *     f64 as much as `1e30 * 1e30` at f32), is E0310 - in const contexts
 *     and in every materialised constant (pending) tree.
 *   - Top-level declarations are checked after the constants their
 *     initialisers mention (iterative depth-first search), otherwise in
 *     source order; E0213 names the constants on the cycle.
 *   - Argument mismatches are E0318 and returned-value mismatches E0319 for
 *     every function, legacy methods included (M2 used E0302); MARS targets
 *     keep E0302 (and E0301 for a void method).
 *   - A void call used as a value is E0308 wherever it appears (operand,
 *     initialiser, argument, condition, print argument, return value).
 *   - `void` as the type of a variable, parameter, constant, global, cast or
 *     loop variable is E0307; @min / @max(void) is E0303.
 *   - Counting loops: an untyped step is i64 (u64 for a literal beyond
 *     i64); a bool step is E0414.
 *   - Switch: an untyped value (int or bool constant) defaults to int;
 *     duplicate case values are found with a hash of their bits (E0415 at
 *     every later duplicate, note at the first).
 *   - W0507 also follows a GET OUT / DON'T DISTURB ... that has an error
 *     (E0508 / E0212): the statement still jumps.
 *
 * M3 GUARANTEES TO LOWERING (in addition to G1-G8 and S1-S12, which keep
 * their meaning with "integer" read as "integer or float" where noted;
 * when sema_check returns true):
 *   S1' (amends S1) every Expr reachable from a statement or from a global
 *       initialiser has a non-NULL type that is bool, a concrete integer
 *       type or f32 / f64 -- never untyped, never poison -- except
 *       EXPR_STRING print arguments and: EXPR_CALL nodes whose callee
 *       returns nothing have the TY_VOID singleton (they occur only as
 *       STMT_CALL.call); legacy EXPR_CHAIN / EXPR_READ_INT as in S1.
 *   S2' (amends S2) every EXPR_FLOAT has cv.known with cv.f its value at
 *       its type (f32: rounded once from the literal text, value_f32);
 *       every EXPR_NAME of a SYM_CONST has cv.known (the constant's value,
 *       type == the constant's type). As in M2, an untyped constant is
 *       MATERIALISED at its target type rather than wrapped in EXPR_CONV,
 *       so an EXPR_INT (or a pending untyped tree) may now have type f32 /
 *       f64 (`x: f64 YOU SET US UP 2`, `x YOU'RE FIRED 2`): its value is
 *       then cv.f (cv.bits is 0). Lowering must therefore pick
 *       lir_float(cv.f) or lir_int(cv.bits) by the Expr's TYPE, never by
 *       its kind. A fully constant float-kind pending tree materialised at
 *       f32 is folded at f32 operation by operation (every leaf and
 *       intermediate result rounded with type_float_round; the root gets
 *       cv.known); a lone float literal uses float_lit.value_f32 (one
 *       rounding from the decimal text), a lone integer literal its value
 *       rounded once. A compound integer-kind subtree that met a float type
 *       T (the kind rule) is an EXPR_CONV of type T over the subtree typed
 *       i64 (u64 when a literal needs it): with cv.known (its exact value
 *       rounded once to T) when it folded - lowering emits the constant and
 *       never visits the integer nodes below, which are not folded - else
 *       without, computed at run time as an integer and converted. An
 *       integer-kind EXPR_TERNARY whose condition is not constant is
 *       instead typed T itself, each branch materialised at T as above.
 *   S13 calls: every EXPR_CALL (CALL_LEGACY or CALL_PAREN, statement or
 *       expression) has callee->sym SYM_FUNC with sig set; vec_len(args)
 *       == sig->nparams; args[i]->type == sig->params[i] exactly (sema
 *       inserted EXPR_CONV where needed); e->type == sig->ret (TY_VOID for
 *       void). An EXPR_CALL whose type is TY_VOID is never an operand.
 *       STMT_CALL with a MARS target: the call returns a value and
 *       conv_implicit(call->type, target->type) holds (lowering converts
 *       with lir_conv); the target is a SYM_VAR, SYM_PARAM or SYM_GLOBAL.
 *   S14 returns: STMT_RETURN has a value iff the function's sig->ret is
 *       not void, and value->type == sig->ret. FuncDecl.sig is set for
 *       every DECL_FUNC and DECL_MAIN (main: ret void or i32, no params).
 *       Every Param.type (when written) and ret_type (when written) has
 *       TypeExpr.type set; Symbol.type of a param == sig->params[i].
 *   S15 loops and jumps: every STMT_WHILE / STMT_FOR / STMT_DO_WHILE has a
 *       distinct loop.loop_id >= 1 within its function; every STMT_BREAK /
 *       STMT_CONTINUE has jump.target = an ENCLOSING loop statement of the
 *       same function (never a switch, never NULL).
 *   S16 switch: switch_.value->type is bool or a concrete integer type;
 *       every case value has cv.known, type == value->type, and the
 *       cv.bits of all case values of one switch are pairwise distinct;
 *       at most one case has is_default and default_index is its index
 *       (-1 if none); every case body Block has its scope_id.
 *   S17 constants: SYM_CONST symbols are never assignment, compound, INC /
 *       DEC or MARS targets and never in FuncDecl.locals; every use is an
 *       EXPR_NAME with cv.known (S2'), so lowering never reads one; a
 *       STMT_DECL with decl.is_const lowers to nothing; a DECL_VAR with
 *       var.is_const has var.init->cv.known and var.init->type ==
 *       var.sym->type.
 *   S18 globals: every non-const DECL_VAR has var.sym (SYM_GLOBAL, type
 *       concrete, never void) and either var.init == NULL (zero) or
 *       var.init->cv.known with var.init->type == var.sym->type (so the
 *       C initialiser is a constant). EXPR_NAME of a SYM_GLOBAL may be an
 *       operand or an assignment / compound / INC / DEC / MARS target.
 *   S19 floats: in every EXPR_BINARY whose operands are floats, lhs->type
 *       == rhs->type (f32 or f64) and the operator is + - * / % or a
 *       comparison (result bool); EXPR_UNARY on a float is UN_NEG (same
 *       type); no float reaches && || NOT TO BE a condition, a shift, a
 *       bitwise operator, a switch or a counting loop. Conversions
 *       (EXPR_CONV / EXPR_CAST) involving floats are exactly: f32 -> f64
 *       (implicit, exact), f64 -> f32 (cast; IEEE round to nearest,
 *       overflow -> +-inf), integer -> float (cast, or the EXPR_CONV over
 *       an integer-kind subtree of S2'; round to nearest),
 *       float -> integer (cast; SATURATING: NaN -> 0, below the minimum ->
 *       minimum, above the maximum -> maximum, otherwise truncation toward
 *       zero, i.e. the ar_f2i_<int>_<float> helpers); never bool <-> float.
 *   S20 counting loops: for_.sym is a SYM_VAR in FuncDecl.locals with an
 *       integer type T == from->type == until->type; for_.by is NULL or
 *       has a concrete integer type (any width or signedness; not
 *       converted to T); for_.step_sign is +1 / -1 when the step is known
 *       (by NULL or by->cv.known, value nonzero) or the step type is
 *       unsigned (+1), else 0 (the sign is tested at run time and a zero
 *       step panics).
 *   S21 while steps: while_.step is NULL or an STMT_ASSIGN that satisfies
 *       S5 (form ONE_LINE, COMPOUND, INC or DEC).
 *   S22 exit: STMT_EXIT exit_.code is NULL or has type i32.
 *   S23 do-while: do_.cond is bool (S4 extended to do-while conditions).
 *   S24 print arguments may also be f32 / f64 (printed shortest
 *       round-trip, §4.11).
 *   S25 @min / @max of f32 / f64: cv.f is -FLT_MAX / FLT_MAX or -DBL_MAX /
 *       DBL_MAX (the finite extremes).
 *   Lowering still never consults the dialect (S12).
 */
#ifndef ARNOLDC_SEMA_SEMA_H
#define ARNOLDC_SEMA_SEMA_H

#include <stdbool.h>

#include "front/ast.h"
#include "sema/scope.h"

struct Compiler;

/* Check (and annotate) a parsed module. Reports into c->diag. Returns true
 * iff no error was reported by sema (warnings allowed). Safe to call on a
 * module produced with parse errors (it checks what is there, skipping
 * STMT_ERROR / EXPR_ERROR without further reports), but the driver only
 * calls it when parsing succeeded. */
bool sema_check(struct Compiler *c, AstModule *m);

#endif
