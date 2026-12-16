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
 *   1b. constants: every IT CAN'T BE BARGAINED WITH initialiser (top level first, in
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
 *     f64); zero-initialised without an initialiser. IT CAN'T BE BARGAINED WITH K[: T]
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
 *     initialiser infers int / f64 like a local: `IT CAN'T BE BARGAINED WITH TWO YOU
 *     SET US UP 2` is an i32 and `x * TWO` with x: f64 is E0312 (write
 *     `IT CAN'T BE BARGAINED WITH TWO: f64 ...`).
 *   - Const contexts (IT CAN'T BE BARGAINED WITH and global initialisers, case labels)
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
/*
 * ======================================================================
 * M4 "POINT BLANK": POINTERS, ARRAYS, SLICES, STRINGS, HEAP (P2: src/sema)
 * Types: sema/types.h (hash-consed TY_PTR / TY_ARRAY / TY_SLICE / TY_STR,
 * qualified types, TY_UNTYPED_ZERO). Conversions and operator typing:
 * sema/conv.h "M4 REFERENCE CONVERSIONS" (conv_ref_cell, ONE table).
 *
 * M4 TYPING RULES
 *   - TypeExpr resolution (iterative over the chain, ast.h): TYPEX_PTR ->
 *     type_ptr; TYPEX_ARRAY -> the size is a const context (sema_fold;
 *     E0321 not constant or <= 0, E0330 too large; any integer type,
 *     untyped folded exactly); TYPEX_SLICE -> type_slice; TYPEX_QUAL ->
 *     type_qualified; `str` -> the universe TY_STR. void only as a pointee
 *     (*void) or return type (E0307 for [N]void, []void, a void variable).
 *   - Qualifiers (decision (b)): allowed ONLY at the top of the declared
 *     type of a local, global or parameter (`HEY CHRISTMAS TREE x: const
 *     i32`, `f(p: volatile *u32)`) and directly on a pointee (`*const T`,
 *     at any pointer depth). Anywhere else - array / slice elements, return
 *     types, casts, PUMPING IRON, REMEMBER IT FOR YOU WHOLESALE, IT CAN'T BE
 *     BARGAINED WITH, loop variables - E0340. A `const T` object is read-only after
 *     its initialisation (E0325 for assignment, compound, ++/--, MARS, free,
 *     and for converting &x to a non-const pointer, which E0302 reports
 *     with a note); a `volatile T` object is accessed with every read and
 *     write kept (the emitted C object is volatile).
 *   - IT CAN'T BE BARGAINED WITH constants stay scalar (bool, integers, floats): a
 *     constant of pointer, array, slice or str type, declared or inferred
 *     (`IT CAN'T BE BARGAINED WITH S YOU SET US UP "s"`), is E0199 (M4 has no
 *     aggregate constants; use a global).
 *   - Inference: `HEY CHRISTMAS TREE p YOU SET US UP &x` is *T; a string
 *     literal infers str; an array value infers its array type (a copy); a
 *     brace literal or @PLAIN ZERO with no declared type is E0332.
 *   - Expressions: see S26-S41 for the exact typing. E0324 not a place,
 *     E0325 read-only, E0327 bad dereference, E0328 bad index / slice,
 *     E0329 constant index out of range (every mode), E0331 too many
 *     elements, E0332 no target type, E0333 literal too long, E0334 no such
 *     member (a member of a type that is not an array, slice or str, or a
 *     pointer to one, is E0199 "record members are M5"), E0335 slice of a
 *     temporary, E0336 aggregate comparison, E0337 unprintable value, E0338
 *     free of a non-pointer, E0339 main's args type, W0409 printing *u8 /
 *     *const u8, W0509 returning the address of a local.
 *   - W0509 (check_stmt.c, default on, -Wno-return-local-address):
 *     `I'LL BE BACK e` where e, after sema's conversions and through
 *     pointer-to-pointer conversions and casts, is `&x` or `&x[i]...`, an
 *     'A' array-to-slice conversion of x, or a slice `x[lo:hi]` of x, with
 *     x a local array / variable or a parameter of the function (the object
 *     dies at the return). No escape analysis beyond this direct form.
 *   - --std=t1: every M4 form is E0109 from the parser (decision (a)); the
 *     sema t1 guard rejects any that slipped through (check_stmt.c).
 *
 * M4 DECISIONS (P2; beyond the brief's (a)-(o), documented for
 * docs/MIGRATION.md)
 *   - Assigning an IT CAN'T BE BARGAINED WITH constant stays E0210 (M3) in every form;
 *     E0324 is for its address (`&K`) and for other non-places (calls,
 *     operator results, literals, slices).
 *   - A ternary choosing between string literals (or a literal and a str)
 *     is a `str`; one choosing between two @PLAIN ZEROs takes its target's
 *     type like a lone @PLAIN ZERO.
 *   - The .len of an array (also through a pointer) is the constant N and
 *     its base is NEVER evaluated, even when it contains a call (like C's
 *     sizeof): `f().len`, `a[g()].len` call nothing.
 *   - Slicing a `*const T` / `*volatile T` pointer, or slicing (or
 *     converting with 'A') a const or volatile array, is E0325: slice
 *     elements are never qualified, so the qualifier would be lost silently
 *     (cast the pointer first; for text from a `*const u8` W0409's help
 *     shows the cast).
 *   - Constant index checks: E0329 for a known index outside [0, N) of an
 *     array (every mode); for slices a known negative bound, a known lo >
 *     hi, or (arrays) a known bound beyond N. A known index into a slice /
 *     str is checked at run time only.
 *   - An index, slice bound or allocation count keeps its own integer type
 *     (never converted); an untyped constant one is i64 (u64 when a literal
 *     needs it). A bool or float index is E0302.
 *   - A legacy chain into a pointer or aggregate place takes only its
 *     HERE IS MY INVITATION value; a step on it is E0303.
 *   - Casting [N]T to []T ('A') checks placeness like the implicit
 *     conversion and is represented by an EXPR_CONV under the (then
 *     identity) cast, so lowering sees 'A' only as EXPR_CONV.
 *   - Main's parameter must be exactly `[]str` (untyped: E0339; qualified:
 *     E0340).
 *   - Top-level declarations are ordered over two nodes per global (its
 *     written type, then its initialiser); a cycle through types (`g1:
 *     [g2.len]i32`, `g2: [g1.len]i32`, `IT CAN'T BE BARGAINED WITH M ... g.len` with
 *     `g: [M]i32`, an untyped `g YOU SET US UP &g`) is E0213
 *     ("declarations defined in terms of each other").
 *   - Function signatures are resolved after the top-level declarations
 *     (parameter and return types may use constants), so their type errors
 *     follow the globals' in report order.
 *
 * M4 GUARANTEES TO LOWERING (in addition to G1-G8, S1-S25; when sema_check
 * returns true):
 *   S26 types: every Expr.type is UNQUALIFIED (qualifiers of objects are in
 *       Expr.place and Symbol.type) and is now also a pointer, array,
 *       slice or str type where the rules below say so (S1' extended);
 *       never TY_UNTYPED_ZERO; TY_UNTYPED_STR only for EXPR_STRING print
 *       arguments (as in M3). Symbol.type of a VAR / PARAM / GLOBAL may be
 *       qualified at the top level (never TY_UNTYPED_*). Every TypeExpr
 *       reachable from a statement, a declaration or an expression has
 *       TypeExpr.type set (S11 extended to the chain).
 *   S27 conversions (S3 extended): implicit reference conversions are an
 *       EXPR_CONV whose (operand type, type) has conv_ref_cell 'Q', 'V' or
 *       'O' (pointer -> pointer), or 'A' ([N]T -> []T; the operand is an
 *       array PLACE that is not PL_READONLY); a pointer used as a
 *       condition or as an operand of && || NOT TO BE is an EXPR_CONV to
 *       bool. String literals and @PLAIN ZERO are MATERIALISED, never
 *       wrapped: an EXPR_STRING has type str, *const u8 or (only as an
 *       initialiser or brace-literal element) [N]u8 with N >= its length;
 *       an EXPR_ZERO has its target's type. EXPR_CAST: conv_cast_ok(operand
 *       type, cast type); an untyped integer operand cast to a pointer is
 *       materialised as usize (it fits).
 *   S28 places: Expr.place is set as documented in ast.h. Every
 *       STMT_ASSIGN target, STMT_CALL MARS target and STMT_FREE target has
 *       PL_PLACE and not PL_READONLY. Every EXPR_UNARY UN_ADDR operand has
 *       PL_PLACE; its type is *Q T with T = operand->type and Q = const if
 *       the operand is PL_READONLY, volatile if PL_VOLATILE. EXPR_UNARY
 *       UN_DEREF: operand type *T with T not void; type unqual(T); place
 *       PL_PLACE plus T's qualifiers. SYM_CONST names are never places.
 *   S29 order (§4.2, decision (n)): nothing to annotate; lowering
 *       evaluates a target's address (base, indexes left to right, with
 *       its checks) before the right-hand side / the MARS call's
 *       arguments (lir.h "M4 LOWERING CONTRACT").
 *   S30 EXPR_INDEX: base type [N]T, []T, str or *T (T not void); type T
 *       unqualified (u8 for str); index.index has a concrete integer type
 *       (an untyped constant is materialised as i64, or u64 when it needs
 *       it), never converted. check: ACHK_NONE iff the base is [N]T and
 *       the index is cv.known and 0 <= index < N (a known index outside
 *       that range is E0329 in every mode); ACHK_BOUNDS for any other
 *       array index and every []T / str index; ACHK_POINTER for *T. place:
 *       *T -> PL_PLACE + pointee qualifiers; []T -> PL_PLACE; str ->
 *       PL_PLACE | PL_READONLY; [N]T -> the base's place flags (an rvalue
 *       array gives PL_NONE: readable, not assignable or addressable).
 *   S31 constants: every EXPR_SIZEOF has cv.known (usize: the Type.size of
 *       its type, types.h LP64 layout) and is allowed in const contexts
 *       (array sizes, IT CAN'T BE BARGAINED WITH, globals, case labels); so is .len of
 *       an array (directly or through a pointer: EXPR_MEMBER with cv.known
 *       N, its base never evaluated) - unless the base contains a call or
 *       an allocation (Go's rule for len): then cv is unknown and lowering
 *       evaluates the base once, for its effects only (no dereference of a
 *       pointer base), giving N.
 *   S32 EXPR_SLICE: base [N]T (a PL_PLACE that is not PL_READONLY: E0335 /
 *       E0325), []T, str, or *T (T not void, lo and hi both present:
 *       E0328); type []T (str for str); lo / hi NULL or typed like an
 *       index (S30). check: ACHK_NONE for a pointer base and for an array
 *       whose bounds are all known and 0 <= lo <= hi <= N (known bounds
 *       outside that are E0329); ACHK_BOUNDS otherwise. place PL_NONE.
 *   S33 EXPR_MEMBER: which LEN or PTR; the base after auto-deref is [N]T
 *       (LEN only), []T or str; auto_deref iff base->type is a pointer to
 *       one of those; type usize (LEN), *T ([]T PTR) or *const u8 (str
 *       PTR); place PL_NONE (assigning one is E0325).
 *   S34 EXPR_BRACE: type is an array type [N]T; vec_len(elems) <= N (E0331);
 *       every element has type T exactly (converted as an initialiser:
 *       'N' string literals and nested brace literals included; elements
 *       left out are zero). A brace literal appears only where the target
 *       type is known: initialiser of a typed declaration or global,
 *       right-hand side of an assignment to an array place, argument of
 *       an array parameter, returned value of an array-returning function,
 *       or element of an enclosing brace literal (E0332 elsewhere).
 *   S35 EXPR_ZERO: typed by its target (any value type); never an operand
 *       of anything but == / != with a pointer (S27 materialisation).
 *   S36 globals (S18 extended): a global's initialiser is NULL or a
 *       CONSTANT tree: cv.known scalars as before, plus EXPR_ZERO,
 *       EXPR_STRING (str / *const u8 / [N]u8), EXPR_BRACE of constant
 *       elements, EXPR_SIZEOF, `&g` / `&g[k]` / `&g[k][j]` (g a global
 *       array, every index known and in range), EXPR_CONV / EXPR_CAST
 *       between pointer types over those, an identity EXPR_CAST over one,
 *       and EXPR_CONV 'A' whose operand is `g` / `g[k]` (a global array
 *       place) (E0316 for anything else: reading a global, locals'
 *       addresses, loads, calls, heap, pointer -> integer casts). Lowering
 *       turns it into the constant LExpr tree of lir.h "globals".
 *       init->type == unqual(sym->type).
 *   S37 EXPR_ALLOC: alloc.type->type is an unqualified value type T (E0340
 *       / E0307); count NULL (type *T) or a concrete integer type (type
 *       []T; an untyped constant materialised as i64 / u64; not converted).
 *   S38 STMT_FREE: free_.target is a writable place (S28) of pointer type
 *       (any pointee, *void included) or slice type (E0338).
 *   S39 print (S8 / S24 extended): an argument may also be a pointer (any;
 *       W0409 when the pointee is u8 with any qualifiers) or a str value;
 *       never an array, a slice (E0337) or @PLAIN ZERO (E0332).
 *   S40 main: DECL_MAIN has 0 or 1 Param; with 1, its Symbol.type is []str
 *       (E0339), possibly with a top-level const / volatile like any
 *       parameter, sig->nparams == 1 and type_unqual(sig->params[0]) ==
 *       []str (S14's "main has no params" is amended accordingly).
 *   S41 operators (S3 / S19 extended, conv.h "M4 OPERATOR TYPING"):
 *       BIN_ADD / BIN_SUB with a pointer: exactly one of lhs / rhs is a
 *       pointer *T (T not void) and the other a concrete integer (not
 *       converted), the type is the pointer's; BIN_SUB of two pointers:
 *       lhs->type == rhs->type (pointers, T not void), type isize;
 *       comparisons of pointers: lhs->type == rhs->type (a pointer; an
 *       @PLAIN ZERO operand is an EXPR_ZERO of that type), type bool. No
 *       other operator has a pointer, array, slice or str operand.
 *       Compound assignment and ++ / -- on a pointer place: += / -= with
 *       an integer right-hand side (not converted), ++ / -- step by one
 *       element; any other compound operator on a pointer is E0303.
 *       Array assignment (GET TO THE CHOPPER a HERE IS MY INVITATION b):
 *       value->type == target->type (a copy). Compound assignment, ++ / --
 *       on an array, slice or str place: E0303.
 *   S13' (amends S13) a parameter's type may be qualified at the top
 *       (`p: const *i32`): sig->params[i] (== its Symbol.type) keeps the
 *       qualifier and args[i]->type == type_unqual(sig->params[i]). A MARS
 *       target may be any writable place (S28), not only a name;
 *       conv_implicit(call->type, target->type) holds.
 *   S5' (amends S5) STMT_DECL init->type == type_unqual(decl.sym->type);
 *       an assignment target is any writable place; COMPOUND on a pointer
 *       place has an integer value (S41); INC / DEC also on a pointer to a
 *       non-void type.
 *   S7' (amends S7) a legacy chain whose target is a pointer or aggregate
 *       has no steps (init only, of the target's type).
 */
/*
 * ======================================================================
 * M5 "I'M A CYBERNETIC ORGANISM": RECORDS, ENUMS, TYPEDEFS, FUNCTION TYPES
 * AND VALUES, LAYOUT (P2: src/sema). Types: sema/types.h "M5" (nominal
 * records and enums, hash-consed fn types, the LAYOUT CONTRACT). Conversions
 * and operators: sema/conv.h "M5 USER-TYPE CONVERSIONS" (conv_ref_cell, the
 * same reference table). Names: sema/scope.h "M5 TYPE NAMES" (SYM_TYPE).
 *
 * M5 PASSES (resolve.c / check_decl.c; every walk over user input
 * ITERATIVE or bounded: typedef chains, by-value containment chains and
 * member chains may be 10^4 long; anonymous members nest at most
 * MAX_ANON_DEPTH, fn parameter lists at most MAX_EXPR_DEPTH)
 *   1a. collect types: every AstModule.types entry gets a SYM_TYPE in the
 *       module scope BEFORE globals, constants and functions are collected
 *       (so their types and initialisers may name them in any order): E0214
 *       for a second top-level declaration of the name (type, function,
 *       global or constant, whichever comes second in source order; note at
 *       the first), E0220 for a builtin type name or `fn`. A record gets its
 *       nominal Type now (type_record_new; opaque ones too), an enum after
 *       its base type resolves (builtin integer types only: E0317;
 *       type_enum_new), a typedef when first needed (below).
 *   1b. ONE dependency graph (resolve.c "pass 1b") orders everything at the
 *       top level: per global its written type and its whole declaration
 *       (M4), per record REC (laid out) and RF (every field's full type),
 *       per enum ENM (members folded), per typedef TD (resolved), TC (its
 *       SHAPE known) and TR (resolved, and every record it holds by value
 *       RF), and per function used as a value in a global initialiser its
 *       signature. Tarjan's algorithm, iteratively (10^4-long chains of
 *       typedefs, records or constants cost no recursion); the post-order
 *       processes each node after what it needs, otherwise types first in
 *       source order, then globals as in M4. A record is laid out from the
 *       SHAPES of its fields (check_decl.c): every pointer / slice / fn
 *       subtree is replaced by a stand-in of the same layout (*void, []u8,
 *       fn() void), so only by-value names make edges there and `Link:
 *       *Node` with Node's field `next: Link`, or `kids: *Kids` with
 *       `Kids: [4]Node`, is no cycle; RF then replaces every shape by the
 *       full type, and every other use (globals, literals, signatures,
 *       PUMPING IRON ...) depends on RF / TR, never sees a shape.
 *       Typedefs: aliases are transparent, so a typedef whose resolution
 *       reaches ITSELF again through typedef names alone - whatever
 *       constructors lie in between: `T: *T`, `T: [2]U` with `U: fn(T)
 *       void` - is E0314, once per cycle (label at the first typedef of the
 *       cycle in source order, one note per alias on it); every typedef on
 *       it resolves to poison. Only records (and enums) are nominal and
 *       break a cycle.
 *   1c. records: a cycle through REC / TC nodes (a field of R holding S by
 *       value, possibly under arrays, typedefs and other records, or an
 *       array size / @align of R folding PUMPING IRON / @align_of /
 *       @offset_of of S) is E0320, reported ONCE at the first record of the
 *       cycle in source order, with one note per step ("`A` contains `B` by
 *       value (field `b`)", ...) and a help to use a pointer; every record
 *       on it becomes REC_ERROR (values of it are poison: one cause, one
 *       error). A cycle that also runs through a global, constant, enum or
 *       function is E0213 ("declarations defined in terms of each other",
 *       at the mention that closes it). Then type_record_layout: an empty
 *       body (anonymous members included) E0321 ("a record needs at least
 *       one member"), LAYOUT_DUP_FIELD E0215 (label at the second, note at
 *       the first; anonymous members' fields count), LAYOUT_TOO_LARGE
 *       E0330. Field type rules: a complete value type,
 *       unqualified (a top-level const / volatile is E0340 with the help
 *       "qualify the variable instead"), not void (E0307), not an opaque
 *       record or an array of one (E0322); a field initialiser or missing
 *       type was already E0123 in the parser. Attributes: @align(n) on the
 *       record, a field, a global or a local is a const context (E0316),
 *       folded to a power of two 1..4096 (E0342), and on a field or object
 *       at least its type's alignment unless the field is in a packed
 *       record (E0342, as C11 _Alignas); on a record at least the alignment
 *       it would have without it (unless packed). LayoutAttrs.align_value
 *       holds n; an invalid @align is reported and IGNORED (align_value 0:
 *       the record is still laid out, so its uses report nothing more).
 *   1d. enums: member values in order, each a const context folded exactly
 *       (sema_const_expr) and converted to the BASE type (E0310 out of
 *       range; E0302 for a non-integer); a member without a value is the
 *       previous one + 1 (E0310 past the base's maximum; the first is 0);
 *       duplicate member names E0216 (values may repeat, as in C); no
 *       member E0321. Inside the enum body an EARLIER member may be named
 *       unqualified in a later initialiser: it is a constant of the BASE
 *       type there (so `B YOU SET US UP A GET UP 1` works); `Mood.A`
 *       qualified is the enum value as everywhere else.
 *   1e. constants, globals and function signatures as M4 (they may now use
 *       record, enum and fn types: an enum constant `IT CAN'T BE BARGAINED WITH K: Mood
 *       YOU SET US UP Mood.ANGRY` is a scalar constant; a record or fn
 *       constant stays E0199 as aggregates did in M4 - use a global);
 *       FuncSig.fn_type = type_fn(unqualified params, ret) for every
 *       DECL_FUNC.
 *   2.  bodies as M4 with the rules below.
 *
 * M5 TYPING RULES
 *   - Type names: TYPEX_NAME resolves builtin names first, then SYM_TYPE
 *     (typedefs to their target). fn(A, B) R resolves the parameters (each
 *     an unqualified value type: E0340 / E0307 / E0322 for an opaque record
 *     by value) and R (a value type or void) and builds type_fn. A local,
 *     parameter or loop variable named like a type is E0217; a type name
 *     used as a value is E0219 (except `T.MEMBER` of an enum and `T{...}`).
 *   - Opaque records (E0322): only as a pointee. By value anywhere -
 *     variables, fields, parameters, results, array / slice elements,
 *     @PLAIN ZERO, `*p` / `p[i]` / `p + n` / `p - q` on *Opaque, PUMPING
 *     IRON, @align_of, @offset_of, REMEMBER IT FOR YOU WHOLESALE, field
 *     access, composite literals, fn parameter or result types - is E0322
 *     with a note at the opaque declaration.
 *   - Member access `e.name`: e a record value or place, or exactly one
 *     pointer to a record (auto-deref, as M4's .len / .ptr). Unknown field:
 *     E0334 with a "did you mean `x`?" from the record's FieldHits
 *     (suggest.c) and a note at the record. `pp.x` with pp: **R is E0334
 *     with the help `(*pp).x`. Fields named len / ptr are ordinary fields.
 *     A record VALUE's field (call result, composite literal) is a readable
 *     rvalue (PL_NONE); its array fields may be indexed (the M4 rvalue-array
 *     rule) but not sliced (E0335). `T.NAME` with T an enum type name is
 *     MEMBER_ENUM (E0334 for an unknown member, with a suggestion).
 *   - Read-only fields: the field of a PL_READONLY place (a const record
 *     variable, a record reached through *const R or str ...) is
 *     PL_READONLY: assignment, compound assignment, ++ / --, MARS and free
 *     are E0325, and &x.f has type *const F.
 *   - @packed fields: a field place of an @packed record, and anything
 *     reached from it by member access or indexing, is PL_UNALIGNED; taking
 *     its address in ANY form - &x.f / SARAH CONNOR, 'A' [N]T -> []T
 *     (passing an array field where a slice is expected), slicing it - is
 *     E0323 (label at the operator, note at the @packed line, help "copy the
 *     field into a local first"). Reading, writing, compound assignment, ++
 *     / -- and free through it are fine (lowering accesses it without a
 *     typed pointer).
 *   - Composite literals (EXPR_BRACE): `T{...}` resolves T (E0218 unknown,
 *     E0346 not a record or array type, typedefs followed); an untyped
 *     `{...}` takes its target type as in M4 (E0332 without one), now also
 *     a record type. Record, positional: elements initialise the DIRECT
 *     members in declaration order (an anonymous member takes one element,
 *     itself a `{...}`); more elements than members E0331; fewer zero-fill.
 *     Named: each name a field reachable without a dot (E0334 unknown, with
 *     a suggestion; E0345 twice; two fields of one anonymous union E0344);
 *     missing fields zero. Union: at most ONE element (E0344; `U{}` and
 *     `U{e}` initialise the first member). Elements are converted as
 *     initialisers to their field types (E0302; 'N' string literals,
 *     nested braces and @PLAIN ZERO included). An array literal `A{...}`
 *     with A an array typedef is the M4 brace literal. `I'M A COP YOU
 *     IDIOT(T, T{...})` is an identity cast.
 *   - Value semantics: records assign, initialise, pass and return by value
 *     (conv '=' only between the SAME record; different records with equal
 *     fields are E0302). == != < <= > >= on records or unions: E0336 (note:
 *     compare the fields); printing one: E0337.
 *   - Enums: conv.h "M5" (cast-only to / from integers, no implicit
 *     conversion between enums, comparisons between values of one enum,
 *     no arithmetic: E0303 with the help "cast to the base type: I'M A COP
 *     YOU IDIOT(u8, m)"). Printing an enum prints its integer value. @PLAIN
 *     ZERO of an enum is the value 0. A switch value may be an enum; its
 *     case labels are constant expressions of that enum (members; casts of
 *     constants) - no exhaustiveness check in M5. Enums are not truth-
 *     testable (E0306).
 *   - Function values: a function name used as an operand (not a call's
 *     callee) is a value of its fn type (FuncSig.fn_type) when no value of
 *     that name is in scope (scope.h); IT'S SHOWTIME has no name and is
 *     never one. SARAH CONNOR f / &f on a function name is E0324 with the
 *     help "a function name is already a value". fn values: == / != with
 *     the same fn type or @PLAIN ZERO, truth tests (null is false),
 *     assignment, passing, returning, fields and arrays of them; no
 *     arithmetic, ordering, dereference or indexing (E0303 / E0336 / E0327
 *     / E0328); printing one is E0337.
 *   - Calls: CALL_PAREN with an EXPR_NAME callee: a value of that name in
 *     scope with a fn type is an INDIRECT call; a value of another type is
 *     E0208 (M3 wording kept); no value: the function namespace (direct
 *     call, as M3). Any other callee expression must have a fn type (E0326
 *     "not callable"; E0322 never: fn types cannot hold opaque values).
 *     Arity E0207 (legacy wording, names the callee text), arguments E0318,
 *     a void result used as a value E0308, as for direct calls. CALL_LEGACY
 *     (`DO IT NOW f a b`) still looks in the function namespace first and
 *     never calls a fn-typed variable (E0206, with a help to write `DO IT
 *     NOW f(a, b)`).
 *   - Casts: conv.h cells 'K' 'M' 'F' 'G'; fn -> a different fn type is
 *     E0304 with the help "go through *void deliberately: I'M A COP YOU
 *     IDIOT(fn(...) R, I'M A COP YOU IDIOT(*void, f))"; fn <-> integer
 *     E0304.
 *   - Layout constants: PUMPING IRON(T), @align_of(T) (complete value
 *     types: E0322 opaque, E0307 void) and @offset_of(R, a.b.c) (R a
 *     complete record, each path step a field reachable without a dot from
 *     the previous step's record type, every step but the last a record
 *     field by value: E0343; E0322 opaque) are usize constants, allowed in
 *     every const context.
 *   - --std=t1: every M5 form is E0109 in the parser (decision (a)); the
 *     sema t1 guard rejects any that slipped through.
 *
 * M5 GUARANTEES TO LOWERING (in addition to G1-G8, S1-S41; when sema_check
 * returns true):
 *   S42 types: Expr.type may also be a COMPLETE record (REC_COMPLETE, never
 *       opaque, never REC_ERROR), an enum or a fn type, still unqualified.
 *       Every TypeExpr reachable from a declaration, statement or
 *       expression has its type (typedef names: the target); every
 *       RecordDecl / EnumDecl / TypedefDecl has sym and type; every
 *       FieldDecl has field; every LayoutAttrs.align_value is folded.
 *   S43 records: every record type reachable from the program is complete,
 *       its Fields' types are complete unqualified value types and its
 *       layout follows types.h; no by-value cycle exists.
 *   S44 MEMBER_FIELD: base->type is a complete record R (auto_deref false)
 *       or *Q R (auto_deref true, exactly one level); member.field is the
 *       LEAF FieldHit field of R named member.name and member.offset its
 *       offset from R's start; type = the field's type. place: auto_deref ->
 *       PL_PLACE plus the pointee's qualifiers; otherwise the base's place
 *       flags (PL_NONE for a record value: readable, never assigned or
 *       addressed); plus PL_UNALIGNED when R is @packed or the base place
 *       is PL_UNALIGNED (an auto-deref through a pointer clears it for the
 *       pointee itself: *p is a properly aligned record).
 *   S45 MEMBER_ENUM: base is an EXPR_NAME whose sym is the enum's SYM_TYPE
 *       (never evaluated, never lowered); type = the enum; cv.known with
 *       cv.bits = the member's value at the base type; member.enum_index.
 *   S46 EXPR_BRACE of a record type R (brace.type NULL or resolved):
 *       brace.fields is a vec parallel to elems; each fields[i] is a direct
 *       member of R (positional) or a FieldHit leaf of R (named), no field
 *       initialised twice (and at most one per union, anonymous ones
 *       included); elems[i]->type == fields[i]->type exactly (an anonymous
 *       member's element is an EXPR_BRACE of the anonymous record type);
 *       union literals have at most one element. Array literals keep S34
 *       (brace.fields NULL). Composite literals are never places (E0324)
 *       but may be indexed / member-accessed as rvalues, passed, returned
 *       and assigned. Where an untyped brace may appear (S34) extends to
 *       record targets: initialisers, assignments to record places,
 *       arguments, returns, record and array elements, global initialisers.
 *   S47 function values: an EXPR_NAME whose sym is a SYM_FUNC outside a
 *       call's callee position has type sym->sig->fn_type, place PL_NONE,
 *       cv unknown (it is still a constant for S54).
 *   S48 calls (S13 extended): call.indirect false: S13 unchanged (callee
 *       EXPR_NAME, sym SYM_FUNC). call.indirect true: callee->type is a fn
 *       type F (any expression, never an EXPR_NAME of a SYM_FUNC: a direct
 *       call is never made indirect); vec_len(args) == F->nparams;
 *       args[i]->type == F->params[i]; e->type == F->elem (TY_VOID for a
 *       void result, then the call is only a statement). STMT_CALL with a
 *       MARS target accepts indirect calls under the same rules.
 *   S49 conversions (S27 extended): EXPR_CAST between an enum and an
 *       integer (cells 'K', 'M'; an untyped constant cast to an enum is
 *       materialised at the enum's base type, fits: E0310) and between a fn
 *       type and *void / *const void ('F', 'G'); a fn value used as a
 *       condition or logical operand is an EXPR_CONV to bool. @PLAIN ZERO
 *       of a record, enum or fn type is an EXPR_ZERO of that type (S35:
 *       also an operand of == / != next to a fn value). No other EXPR_CONV
 *       or EXPR_CAST involves a record, enum or fn type except identity
 *       casts (`I'M A COP YOU IDIOT(T, T{...})`, kept as EXPR_CAST with
 *       operand->type == type).
 *   S50 operators (S41 extended): comparisons with lhs->type == rhs->type
 *       == an enum (result bool); == / != with lhs->type == rhs->type == a
 *       fn type (result bool); && || NOT TO BE operands that were fn values
 *       are EXPR_CONV to bool. No other operator has an enum, fn or record
 *       operand. Compound assignment and ++ / -- never target an enum, fn or
 *       record place.
 *   S51 switch (S16 extended): the value may be an enum; every case value
 *       then has that enum type, cv.known, bits pairwise distinct.
 *   S52 EXPR_INTRINSIC INTR_ALIGN_OF / INTR_OFFSET_OF: cv.known, type
 *       usize, type_arg->type a complete value type (a complete record for
 *       @offset_of; the path resolved); allowed in const contexts.
 *       EXPR_SIZEOF (S31) of records, enums and fn types likewise.
 *   S53 places (S28 extended): no EXPR_UNARY UN_ADDR operand, no 'A'
 *       EXPR_CONV operand and no EXPR_SLICE base is PL_UNALIGNED (E0323);
 *       assignment / MARS / free targets may be PL_UNALIGNED (lowering
 *       accesses them through the aligned base, lir.h "unaligned").
 *   S54 globals (S36 extended): constant trees may also contain EXPR_BRACE
 *       of a record type with constant elements, EXPR_NAME of a SYM_FUNC (a
 *       fn value: dispatch tables), EXPR_ZERO of any value type, MEMBER_ENUM
 *       and folded casts of constants to / from enums ('K', 'M'). 'F' / 'G'
 *       casts are NOT constant (C has no integer-to-function-pointer
 *       address constant): E0316 in a global initialiser.
 *   S55 declarations: VarDecl.attrs.align_value of a global or local is 0
 *       or a power of two >= the alignment of its declared type; Symbol.type
 *       of any VAR / PARAM / GLOBAL is never opaque, never a record in
 *       REC_ERROR.
 *   S56 print (S39 extended): an argument may be an enum (printed as its
 *       base integer value, LS_PRINT_INT of the base LType); never a record,
 *       union or fn value (E0337).
 *   S57 YOU'VE JUST BEEN ERASED (S38) and REMEMBER IT FOR YOU WHOLESALE
 *       (S37): T may be a complete record (never opaque: E0322); the free
 *       target may be a field place (`YOU'VE JUST BEEN ERASED t.next`).
 *   S58 assignment order (S29): unchanged; a field place's address is
 *       computed like any other place (base, derefs, indices left to right)
 *       before the right-hand side; composite literal elements are
 *       evaluated in SOURCE order (lir.h "literals").
 *   Lowering still never consults the dialect (S12).
 *
 * M5 DECISIONS (P2; beyond the brief's (a)-(o), for docs/MIGRATION.md)
 *   - Function values exist in the default dialect only: under --std=t1 an
 *     operand naming a method stays E0202 VARIABLE NOT DECLARED (1.x). In
 *     the default dialect `TALK TO THE HAND m` with a method m is now E0337
 *     (a fn value is not printable) instead of M1's E0202, with a note "`m`
 *     is a method"; assignment and MARS targets naming a method stay E0202.
 *   - E0217: the local / parameter / loop variable named like a type is NOT
 *     declared, so inside the function the name stays the type (its uses
 *     are E0219), as scope.h says.
 *   - E0214 between a type and a method: the type keeps type position and
 *     `T{...}` / `T.X`, the method keeps calls; neither is a value. Between
 *     a type and a global or constant: the second in source order is the
 *     error; the value keeps the value namespace.
 *   - Enum bases are builtin integer type names only (a typedef of an
 *     integer is E0317). Inside the body an unqualified earlier member is a
 *     constant of the BASE type, a qualified one (`E.A`) the enum value (so
 *     `E.A GET UP 1` is E0303); a qualified LATER member is E0316 "used
 *     before its value is known".
 *   - A typedef's target may not be qualified at the top (E0340, "qualify
 *     the variable instead"); `T: void` is allowed (usable as a result or a
 *     pointee only, E0307 elsewhere).
 *   - `T{...}` with an unknown T is E0218 (E0305 stays for type positions);
 *     a T that is a scalar, pointer, enum or fn type is E0346. Named
 *     elements for an array type are E0346 too. An element naming an
 *     unknown field is not checked further (one error). A positional union
 *     literal with two or more values is E0344.
 *   - An untyped `{...}` operand of a cast takes the cast's type (an
 *     identity cast), like `T{...}`.
 *   - A failed cast to a fn, record or enum type is poison (E0304 is the one
 *     error; printing or calling the result reports nothing more).
 *   - fn types: a parameter cannot be qualified (E0340), void (E0307) or an
 *     opaque record (E0322); the result can be void, not opaque (E0322) or
 *     qualified (E0340).
 *   - `b: Handle YOU SET US UP I'M A COP YOU IDIOT(Handle, x)` reports E0322
 *     twice: the variable's type and the cast's are two causes.
 *   - In a global initialiser a reference to a global record that has an
 *     error is poison (no second E0316).
 */
/*
 * ======================================================================
 * M6 "I'M A FRIEND OF SARAH CONNOR": MODULES, FFI, C TYPES, VARIADICS,
 * COMPILE-TIME IF (P2: src/sema incl. module.{c,h} and comptime.{c,h}).
 * Inputs: an AstProgram from the loader (driver/loader.h): every module
 * parsed, comptime_apply run on each (taken arms merged, conditions
 * checked: E0412 / E0625 / E0626), imports resolved (ImportDecl.target),
 * ast_program_index done. Names: scope.h "M6 MODULES". Types: types.h "M6
 * KINDS". Conversions: conv.h "M6 C INTEROP CONVERSIONS".
 *
 * M6 PASSES (sema_check_program; every walk ITERATIVE or bounded: import
 * graphs may be 10^4 modules long and cyclic)
 *   0.  modules (module.c, module_check_imports): per module, each active
 *       import's qualifier (AS name, else the last path component without
 *       ".arnoldc"; E0604 when that is not an identifier, help adding AS);
 *       two imports of DIFFERENT modules with one qualifier in one file:
 *       E0602 at the second with a fix-it inserting ` AS <name>` after its
 *       path and a note at the first; the same module twice with the same
 *       qualifier: W0613 (redundant); a self-import: W0612 (redundant);
 *       IT'S SHOWTIME in a non-root module: E0606 at it, note at
 *       AstModule.imported_from ("imported here"). Fills
 *       AstModule.qualifiers and ImportDecl.qualifier / redundant.
 *   1a. collect (resolve.c sema_collect), per module in load order:
 *       functions and extern functions (the module's function namespace),
 *       the ROOT's entry point (W0504 / W0505 only without -c, or with
 *       --main), types; then every enum base (typedef chains may cross
 *       modules); then globals, constants and extern variables (the
 *       module's scope, scope.h "M6"). The M5 duplicate rules apply PER
 *       MODULE (E0203 / E0214 / E0201; an extern function named like a
 *       function of its module is E0203, an extern repeated in one module
 *       shares the first one's entry and is checked by E0614). A value
 *       (function, extern, global, constant) named like one of its file's
 *       qualifiers: E0603 (note at the import); also an ENUM (`E.X` would
 *       name the module); locals, parameters and loop variables: E0603 too
 *       (pass 2). The same name in two modules is never a clash.
 *   1q. qualified references: every `q.name` (an UNPARENTHESISED EXPR_NAME q
 *       directly followed by `.`, where q is a qualifier of the file) is
 *       resolved in q's target module's top-level declarations (types in
 *       type position, values / functions in expressions; E0608 unknown
 *       with a suggestion, E0607 for a `_` name with a note at its
 *       declaration) and the EXPR_MEMBER is rewritten in place (ast.h "M6
 *       shapes"); q never resolves against values or types. TYPEX_NAME with
 *       a qualifier likewise (a value there: E0608 with a note; a q that is
 *       no qualifier of the file: E0305 "unknown type `q.T`"). A redundant
 *       import's qualifier still works (it names the same module). The
 *       rewrite happens before anything is resolved (module.c
 *       sema_qualify_program walks every declaration of every module;
 *       untaken compile-time arms are not in the vecs), so every later pass
 *       sees EXPR_NAME / TYPEX_NAME with `qualifier` and a preset `sym`.
 *   1b. the M5 dependency graph over the WHOLE program (cross-module edges:
 *       a global initialiser naming q.K, a record holding q.T by value,
 *       ...; M6 adds one node per extern for externs named as function
 *       values in global initialisers); cycles across modules are reported
 *       exactly as within one, their names qualified by the modules'
 *       mangling paths when the cycle crosses modules ("records contain
 *       each other by value: prog.Outer -> b.Inner -> prog.Outer").
 *   1e. signatures (functions, variadic definitions, externs), extern
 *       variables and exports; then the C-signature rules below.
 *   2.  bodies of every module's functions, in AstProgram.funcs order.
 *   3.  flow as M5. 4. t1 load as M5 (a t1 program is always one module).
 *
 * M6 TYPING RULES
 *   - Externs (DECL_EXTERN_FUNC / _VAR) and @export functions: parameter
 *     and result types are value types (results may be void) with these
 *     restrictions at ANY position of the signature (fn-type parameters and
 *     results included, records by value searched through every field):
 *     no [N]T as a parameter or result (E0622, help: a pointer to the first
 *     element / a slice's .ptr; an array FIELD of a record passed by value
 *     is fine, C lays it out the same), no str / []T and no record
 *     containing one by value at any depth (E0615, help: pass .ptr and
 *     .len); c_va_list only as a DIRECT parameter of an extern (E0621
 *     elsewhere, @export included: reported where the type is resolved,
 *     sema_type_expr_in). Pointers to anything are fine; records, enums (as
 *     their base), bool, fn types fine. One error per parameter. Names:
 *     mangle_reserved_c_name_reason(name, module->is_std) must be NULL
 *     (E0623, the reason in the message), for externs and extern
 *     variables; an @export C name must be a C identifier (E0627) and
 *     mangle_export_c_name_reason(name) NULL (also no `__x` / `_X`).
 *   - One C symbol, many declarations: externs with one C name in several
 *     modules (or twice in one) must have IDENTICAL C signatures (same
 *     parameter and result types after typedef resolution, same variadic
 *     bit; extern variables: same type), else E0614 naming both; the first
 *     in AstProgram.externs order is ExternInfo.canonical. Two @export
 *     functions with one C name: E0614. An @export C name equal to an
 *     extern's C name: E0614 (whatever the signatures: the program would
 *     define a symbol it also imports).
 *   - @export (FfiAttrs.export_): only on a DECL_FUNC (E0618 on IT'S
 *     SHOWTIME, externs, globals, types: reported by the parser where it is
 *     syntactic); FfiAttrs.c_name = export_name or the function's name;
 *     any module may export. @link: only on externs (E0624 from the
 *     parser).
 *   - Variadic definitions: `...` last with >= 1 named parameter (E0616,
 *     parser); the LAST named parameter's type must be unchanged by
 *     default promotion (C11 7.16.1.4; E0616 with a note naming the
 *     promoted type: clang -Wvarargs would reject the C otherwise).
 *     @va_arg(T) / @va_rest() outside a variadic function: E0619. @va_arg(T)
 *     where default promotion changes T (bool, i8, i16, u8, u16, c_char,
 *     c_schar, c_uchar, c_short, c_ushort, f32, an enum whose base is one of
 *     those): E0620 with a note "read `c_int` (or `f64`) and cast". T may be
 *     an integer or c_* type at least as wide as c_int, f64, a pointer, a fn
 *     type, an enum with such a base, or a record; str, slices and arrays
 *     can never be passed to `...`: E0617. @va_arg in a const context:
 *     E0316. @va_rest() only DIRECTLY
 *     as a call argument whose parameter type is c_va_list (E0621 anywhere
 *     else: stored, returned, compared, printed, passed to `...` or to an
 *     ArnoldC function); its type is c_va_list. FuncDecl.uses_va [sema]
 *     is set when the body contains either intrinsic. --checked cannot
 *     check variadic argument counts or types (documented).
 *   - Variadic CALLS (externs, ArnoldC variadic functions, variadic fn
 *     values): fixed arguments convert as in M5 calls; each extra argument
 *     gets C's default promotion, made explicit: bool, i8, i16, u8, u16,
 *     c_char, c_schar, c_uchar, c_short, c_ushort and enums whose base is
 *     narrower than c_int -> c_int (wider enums -> their base type); f32 ->
 *     f64; an untyped integer constant -> c_int if it fits, else c_long if
 *     it fits, else E0310; an untyped float -> f64; an untyped bool ->
 *     c_int; a string literal -> *const c_char; @PLAIN ZERO -> a null
 *     *void; pointers, fn values and integers of c_int width or wider pass
 *     unchanged. A str, slice, array or record by value, or a brace literal:
 *     E0617 (str: help `printf("%.*s", I'M A COP YOU IDIOT(c_int, s.len),
 *     s.ptr)` and a note that str is not NUL-terminated); c_va_list
 *     (@va_rest) to `...`: E0621. Too few fixed arguments: E0207 ("EXPECTED:
 *     AT LEAST n"). A c_va_list PARAMETER takes only `@va_rest()` written
 *     directly (anything else E0621).
 *   - c_* types are integers for every operator (conv.h "M6": common type,
 *     E0315 / E0313 with a cast help and a note); a char literal 0..127
 *     converts to c_char (its EXPR_INT simply gets the type c_char: as a
 *     value converted to a c_char target, and as an operand next to a
 *     c_char, `c == 'A'`); printing a c_* integer prints its decimal value;
 *     printing a *c_char / *const c_char is W0409 with the help
 *     `printf("%s", p)` through std/libc/stdio. c_* names are universe
 *     TYPE names (type position only): a type declared with one is E0220,
 *     a variable named c_int is fine.
 *   - Reading an extern variable in a const context is E0316 (S59); its
 *     address (of the variable, a constant-index element or a field) is an
 *     address constant like a global's (§4.3), and the global-ordering graph
 *     has an edge to the extern for its type. An extern VARIABLE may be an
 *     array ([N]T: the wrapper has C's layout); str / slices stay E0615.
 *   - @os / @arch / @debug / @flag / @has_flag in ordinary expressions:
 *     rewritten in place to the literal they stand for (comptime.h
 *     comptime_rewrite_intrinsic: EXPR_STRING / EXPR_BOOL / EXPR_INT;
 *     E0625 for @flag of an undefined name), then checked as that literal,
 *     except that a string (@os, @arch, a string -D value) is materialised
 *     at `str` at once: it is a `str` value, so `@os == "macos"` outside a
 *     compile-time if is a str comparison, E0336 as for any str; @debug /
 *     @has_flag / a bool flag are untyped bools, an integer flag an
 *     untyped integer constant.
 *   - Imports inside a function: E0605 (parser). A legacy atom-list call
 *     naming `q.f` (`DO IT NOW q.f a b`, GET YOUR ASS TO MARS r / DO IT
 *     NOW q.f a): E0609 (parser) with the help `DO IT NOW q.f(a, b)`.
 *   - --std=t1: every M6 form is E0109 in the parser; c_* names stay
 *     identifiers outside type position (legacy variables named c_int).
 *   - Diagnostics in an imported module carry its own SourceFile (spans
 *     are per file), so they show its path; the error limit is global.
 *
 * M6 GUARANTEES TO LOWERING (in addition to G1-G8, S1-S56; when
 * sema_check_program returns true):
 *   S57 calls (S13 / S48 extended): call.variadic iff the callee is
 *       variadic; call.nfixed = its fixed parameter count; args[i] for i <
 *       nfixed as S13; args[i] for i >= nfixed have a PROMOTED type (never
 *       bool, i8, i16, u8, u16, c_char, c_schar, c_uchar, c_short,
 *       c_ushort, f32, a narrow enum, untyped, str, slice, array, record,
 *       c_va_list) - an EXPR_CONV to c_int / f64 / the enum's base / *void
 *       inserted where needed (these EXPR_CONVs may convert from an enum
 *       ('K' semantics) or from c_char, exceptions to S49); a string
 *       literal there is an EXPR_STRING of type *const c_char.
 *   S58 variadic definitions: FuncDecl.variadic == sig->variadic; the last
 *       fixed parameter has a promotion-stable type; every EXPR_INTRINSIC
 *       INTR_VA_ARG lies in a variadic function, has type == type_arg->type
 *       (unqualified, promotion-stable) and cv unknown; every INTR_VA_REST
 *       is directly an argument of a call whose corresponding parameter
 *       type is c_va_list, inside a variadic function; FuncDecl.uses_va is
 *       set iff the body contains one of them.
 *   S59 externs: every DECL_EXTERN_FUNC has func.sig (params named; types
 *       per the C-signature rules; variadic as written), func.sym (SYM_FUNC,
 *       index into AstProgram.externs), ext.c_name and ext.canonical (same
 *       C signature); every DECL_EXTERN_VAR has var.sym (SYM_GLOBAL, type a
 *       complete value type, possibly `const T` / `volatile T` at the top,
 *       emitted `extern T const c_name;`), ext.c_name, ext.canonical.
 *       An EXPR_NAME of an extern SYM_GLOBAL is a place (PL_PLACE plus the
 *       type's qualifiers); read in a const context: E0316 (its address
 *       is an address constant).
 *   S60 exports: every DECL_FUNC with ffi.export_ has ffi.c_name, unique
 *       among exports and distinct from every extern C name; its signature
 *       obeys the C-signature rules.
 *   S61 qualified references: no EXPR_MEMBER whose base is an
 *       unparenthesised EXPR_NAME naming a qualifier of its file remains;
 *       such a reference is an EXPR_NAME with `qualifier` and `sym` set
 *       (any top-level kind of the target module, SYM_TYPE only as the base
 *       of MEMBER_ENUM or as brace.type) and is otherwise exactly like an
 *       unqualified reference to that symbol (S47 / S13 / S18 ...). Every
 *       TYPEX_NAME with a qualifier has type (and sym for a user type).
 *   S62 build constants: no EXPR_INTRINSIC INTR_OS / INTR_ARCH / INTR_DEBUG
 *       / INTR_FLAG / INTR_HAS_FLAG remains (rewritten, S2 applies).
 *   S63 C types: wherever S1-S56 allow "a concrete integer type", a c_*
 *       integer type is allowed too (it has an LType by width and
 *       signedness, lir.h "c types"); c_va_list appears only as the type of
 *       an INTR_VA_REST argument and as an extern parameter type.
 *   S64 modules: every Decl has module; every AstModule has scope; every
 *       RecordInfo / EnumInfo has module_path = its module's mangle_path;
 *       the only DECL_MAIN of the program is the root's (m->main of the
 *       root; other modules' main is NULL); every DECL_IMPORT is resolved or
 *       inactive. No DECL_COMPTIME_IF arm is consulted by lowering (taken
 *       arms were merged; untaken ones are unchecked and never lowered).
 *   S65 W0409 extended; c_* print arguments are LS_PRINT_INT values.
 */
/*
 * ======================================================================
 * M7 "STANDARD ISSUE": DEFER, ASSERTIONS, PANIC, STATICS, FOR-IN, GOTO
 * (P2: src/sema). Inputs: the M7 AST shapes of ast.h; docs/MIGRATION.md
 * "M7" decisions (a)-(l). Every walk over user input stays iterative or
 * bounded (blocks nest up to MAX_BLOCK_DEPTH; a function may hold 10^5
 * labels, gotos or defers: use maps / vecs keyed by name or by Stmt*,
 * never a quadratic scan over all pairs).
 *
 * M7 PASSES
 *   1q. qualified references (module.c sema_qualify_program) also walk
 *       AstModule.static_asserts (a static assert may name q.K).
 *   1x. static asserts (consteval.c, after every layout and every constant
 *       is known, i.e. after pass 1e and before bodies): every
 *       DECL_STATIC_ASSERT of AstProgram.static_asserts in order (only
 *       those of taken compile-time arms are there). The condition is a
 *       constant expression by the const-context rules (literals, consts,
 *       qualified consts, PUMPING IRON, @offset_of, @align_of, @min /
 *       @max, the build intrinsics @os @arch @debug @flag @has_flag -
 *       comptime_rewrite_intrinsic first - and operators over those; a
 *       string comparison `@os == "macos"` is allowed HERE as in a
 *       compile-time if); it must be bool or an integer (E0306). Not
 *       constant: E0419 (label at the first non-constant operand, help
 *       "only constants, PUMPING IRON, @offset_of, @align_of and the
 *       build intrinsics"). msg not a string literal: E0419 at msg. False
 *       (zero): E0418 at kw_span through cond_span, message "static
 *       assertion failed: <cond_text>[: <msg>]"; for every comparison
 *       that makes the condition fail (the condition itself, the NOT TO BE
 *       of one, or one reached through KNOCK KNOCK / CONSIDER THAT A
 *       DIVORCE / NOT TO BE: the false conjuncts of an AND, every disjunct
 *       of an OR; 16 at most, then one note counting the rest), one note
 *       per operand that is not a literal: "`<operand text>` is <value>" (values in
 *       decimal; e.g. "`PUMPING IRON(Hdr)` is 12, expected 16" may be
 *       written as two notes or one: P2 fixes the text, tests match the
 *       code and the values). AssertInfo.evaluated / holds are set.
 *   2.  bodies (check_stmt.c), the new statements below.
 *   3.  flow (flow.c): goto / label / defer rules, terminators, E0516.
 *
 * M7 STATEMENT RULES
 *   - STMT_DEFER: the body (a permitted kind, ast.h; the parser already
 *     rejected everything else with E0510 / E0131) is checked ONCE as an
 *     ordinary statement at the defer's position (names resolve there:
 *     `REMEMBER ... TALK TO THE HAND x` names the x visible at the defer,
 *     even if a later declaration in the block shadows it). defer_id set.
 *     Its value expressions are evaluated at EXIT time (lowering), so no
 *     snapshot is taken. A STMT_ASSERT / STMT_PANIC / STMT_EXIT body is
 *     fine. W0507 never applies inside the body.
 *   - STMT_ASSERT: cond by the if-condition rules (bool, integer, pointer;
 *     E0306 otherwise; converted to bool like an if condition, S4); msg
 *     NULL or str (string literals materialised to str, E0302 for any
 *     other type, with a help for *const c_char: `str.from_c(p)`). NOT a
 *     run-time check: never depends on -O / --checked. A constant-true
 *     condition is fine (no warning); a constant-false one is fine too (a
 *     deliberate "unreachable" marker) and is a terminator for flow.
 *   - STMT_PANIC: msg NULL or str (as above). A terminator.
 *   - STAY HERE statics (decl.is_static): checked like a local declaration
 *     (type inferred like a local; E0201 / W0209 / E0217 / E0603 as for
 *     locals), but the initialiser, when present, must be a constant tree
 *     by the GLOBAL initialiser rules S36 / S54 (E0316), where `&s` of
 *     another static of the same function declared EARLIER, and `&s[k]`,
 *     count as address constants like a global's. Without an initialiser it
 *     is zero. sym->is_static. Its address may escape (W0509 is NOT
 *     reported for returning the address of a static).
 *   - STMT_FOR_IN (decision (f)): the source is checked as an expression in
 *     the ENCLOSING scope; its type picks src (ast.h ForInSource): [N]T
 *     place (PL_UNALIGNED: FORIN_ARRAY_VALUE), [N]T value, *[N]T (exactly
 *     one pointer level), []T, str (a string literal materialised to str
 *     first). Anything else: E0347 at the source with a help (an integer:
 *     "count with `TWO WEEKS i FROM 0 UNTIL n`"; a *T that is not *[N]T:
 *     "slice it first: `p[0:n]`"; a record: "iterate one of its fields").
 *     Then a loop scope (like a counting loop's) holds index (usize SYM_VAR,
 *     optional) and elem (SYM_VAR), both in FuncDecl.locals, in that order
 *     (index first); E0201 if they have the same name; W0209 / E0217 /
 *     E0603 as for counting-loop variables; then the body as a block scope.
 *     elem's type: without `: T`, E (unqualified; by_ptr: a pointer to E
 *     with the elements' qualifiers, so `*const u8` for str and *const T
 *     for []const T / a const array place); with `: T`, T must accept
 *     EXPR_FORIN_ELEM by implicit conversion (E0302 with both types). by_ptr
 *     with a FORIN_ARRAY_VALUE source: E0324 (help: store it in a variable
 *     first); a declared `*E` over read-only elements: E0325 (the
 *     existing "non-const pointer through const" rule). elem_init is built
 *     by sema (EXPR_FORIN_ELEM, then the EXPR_CONV if needed: S3 / S27
 *     hold for it). The loop gets loop.loop_id like every loop (S15:
 *     break / continue may target it; a switch inside it as M3).
 *   - Labels and gotos (decision (g)): per function, one label namespace for
 *     STMT_LABEL names and loop labels (LoopInfo.label): a duplicate is
 *     E0211 (label at the second, note at the first), unchanged code from
 *     M3 now covering every label. GET OUT name / DON'T DISTURB name naming
 *     a STMT_LABEL (not a loop): E0212 as before. SEE YOU AT THE PARTY
 *     name: no label of that name in the function: E0511 with a
 *     did-you-mean (suggest.c over the function's labels). The label must
 *     lie in the goto's own block or in an ENCLOSING block (any depth),
 *     forward or backward; otherwise (a label inside a nested block, a
 *     sibling block, a loop body, a case, an if branch, a deeper block of
 *     an enclosing statement) E0512 "jumps into a block", label at the
 *     goto, note at the label and a note at the opener of the block that
 *     would be entered. A FORWARD goto (label later in source order) whose
 *     path in the TARGET block passes a local variable declaration
 *     (STMT_DECL that is not is_const and not is_static) between the
 *     statement containing the goto and the label: E0513, notes at the
 *     declaration and at the label; passing a STMT_DEFER there: E0514,
 *     notes at the defer and at the label (one error per goto: the first
 *     declaration or defer passed). Backward gotos may pass both (the
 *     declaration runs again and zeroes the variable; the defers
 *     registered after the label run before the jump, lir.h "M7").
 *     goto_.target / target_info / backward set; target_info->targeted.
 *
 * M7 FLOW (flow.c)
 *   - Terminators ("cannot complete normally", W0507 after them): I'LL BE
 *     BACK, I WON'T BE BACK, GET OUT, DON'T DISTURB, SEE YOU AT THE PARTY,
 *     the panic statement, and TRUST ME of a constant-false condition.
 *     A STMT_LABEL is never reported as unreachable and makes the code
 *     after it reachable (the next statement after a terminator that is a
 *     label gets no W0507).
 *   - E0501 (missing return) with gotos: reachability is computed over the
 *     function's goto graph, iteratively (worklist over labels, never by
 *     recursion over gotos): a statement is reachable iff it is the first
 *     of the body, or follows a statement that can complete normally, or
 *     is a label (or labelled loop) targeted by a reachable goto; a loop
 *     whose body is entered is analysed as M3. The end of the body is
 *     reachable iff its last statement is reachable and can complete
 *     normally. So `LET'S PARTY top / ... / SEE YOU AT THE PARTY top` at
 *     the end of a typed function is NOT E0501 (an infinite loop built
 *     from gotos), and a forward goto to a final label is.
 *   - E0516 "the defers of this function expand to too many statements":
 *     flow counts, per function, the deferred-statement copies lowering
 *     will make (lir.h "M7": at every exit, the pending defers of every
 *     scope it leaves, plus every block's own defers at its reachable
 *     end); more than SEMA_MAX_DEFER_COPIES (100,000) copies, or more
 *     than SEMA_MAX_DEFER_BYTES (3,000,000) copied source bytes (each copy
 *     weighs the deferred statement's length on its line), is E0516 at the
 *     function's opener with a note at the defer that is copied most
 *     often and the help "move the cleanup into a function and defer one
 *     call, or merge exits". 200 defers x 200 exits = 40,000 copies is
 *     well inside.
 *   - --std=t1 never sees an M7 statement (the parser's E0109).
 *
 * M9 FLOW (flow.c; decision (b): the function attributes)
 *   - Decl.ffi.noreturn (parser: only on DECL_FUNC / DECL_EXTERN_FUNC,
 *     never on main, E0134). A call STATEMENT (STMT_CALL, MARS target or
 *     not) whose EXPR_CALL is direct (!indirect) and whose callee is an
 *     EXPR_NAME of a SYM_FUNC whose owner has ffi.noreturn is a terminator
 *     (sema_is_noreturn_call) in every rule of M3 / M7 FLOW: it never
 *     completes, W0507 reports the next statement ("unreachable code after
 *     the call to `f`, a `@noreturn` function"), and the legacy rule (W0502
 *     / implicit_return) counts it like I'LL BE BACK. Calls through fn
 *     values and calls inside expressions are ordinary. The defers pending
 *     around such a call never run (the callee leaves the process).
 *   - The body of a @noreturn DECL_FUNC: E0518 at every STMT_RETURN (in
 *     source order; a note at the attribute), E0517 at the closer when the
 *     end is reachable by the M7 (non-legacy) rules, whatever the header's
 *     shape. Neither E0501 nor W0502 is reported for it, and
 *     implicit_return stays false.
 *   - @inline changes nothing in sema (Decl.ffi.inline_ is for emit_c).
 *
 * M9 GUARANTEES TO LOWERING (when sema_check_program returns true):
 *   S75 a @noreturn DECL_FUNC contains no STMT_RETURN and its body's end is
 *       unreachable (lowering ends it with a panic instead of the
 *       fall-off return: C `_Noreturn` forbids `return`).
 *
 * M7 GUARANTEES TO LOWERING (in addition to G1-G8, S1-S65; when
 * sema_check_program returns true):
 *   S66 defers: every STMT_DEFER has defer.body of a permitted kind (ast.h),
 *       itself satisfying every guarantee for its kind, and defer_id >= 1
 *       unique in its function; no STMT_DEFER body contains a STMT_RETURN,
 *       STMT_BREAK, STMT_CONTINUE, STMT_GOTO, STMT_LABEL, STMT_DEFER,
 *       STMT_DECL or block statement. The per-function copy count is at
 *       most SEMA_MAX_DEFER_COPIES and the copied source bytes at most
 *       SEMA_MAX_DEFER_BYTES.
 *   S67 assertions: STMT_ASSERT cond is bool (S4 extended: an EXPR_CONV to
 *       bool where needed, which lowering may drop as for if conditions),
 *       cond_text non-NULL, msg NULL or type str. Every DECL_STATIC_ASSERT
 *       of the program held (lowering ignores them).
 *   S68 statics: a STMT_DECL with decl.is_static has decl.sym SYM_VAR with
 *       is_static, in FuncDecl.locals (index == LLocalId); init NULL (zero)
 *       or a constant tree by S36 / S54 whose address constants may also
 *       name EARLIER statics of the same function; init->type ==
 *       unqual(sym->type). Every EXPR_NAME of a static is an ordinary
 *       local place (S28).
 *   S69 panic: STMT_PANIC msg NULL or of type str.
 *   S70 gotos: every STMT_GOTO has target (a STMT_LABEL or a labelled loop
 *       of the same function, lying in a block that encloses or is the
 *       goto's block), target_info (== its LabelTarget, targeted true) and
 *       backward; no forward goto passes a non-const, non-static local
 *       declaration or a STMT_DEFER of the target block.
 *   S71 labels: every STMT_LABEL and every labelled loop has target.label_id
 *       >= 1 (unique per function, shared numbering), defers_before and
 *       block set; labels are unique per function.
 *   S72 for-in: every STMT_FOR_IN has src != FORIN_NONE, elem_sym (SYM_VAR
 *       in FuncDecl.locals), index_sym NULL iff index.name is NULL (else a
 *       usize SYM_VAR, before elem_sym in locals), elem_type (unqualified,
 *       a complete value type), elem_quals, elem_init (type ==
 *       unqual(elem_sym->type); its EXPR_FORIN_ELEM leaf has forin_elem.loop
 *       == this statement), loop.loop_id; source->type is [N]T, *[N]T, []T
 *       or str as src says (FORIN_ARRAY_PLACE: source->place has PL_PLACE).
 *   S73 flow: FuncDecl.implicit_return as M3 (a legacy function with a
 *       defer still returns 1 at a reachable end, after running the
 *       body's defers); E0501 uses the goto-graph reachability above.
 *   S74 W0409 (printing a *c_char / *const c_char / *u8 / *const u8 as a
 *       pointer): the help names std/str.from_c (`str.from_c(p)` with the
 *       qualifier the file imports std/str under, as a fix-it wrapping the
 *       argument; without such an import a help showing the line
 *       `COME WITH ME IF YOU WANT TO LIVE "std/str"`) and keeps the
 *       `printf("%s", p)` alternative. No code change for lowering.
 * SEMA_MAX_DEFER_COPIES (sema_internal.h, P2) = 100000; SEMA_MAX_DEFER_BYTES
 * = 3000000 (the copied source bytes).
 *
 * M7 DECISIONS OF THE IMPLEMENTATION (P2; tests/unit/test_sema_m7.c)
 *   - Diagnostic texts: E0418 "static assertion failed: <cond_text>[:
 *     <msg>]" at TRUST ME through the condition; its notes are "`<operand>`
 *     is <value>" and, when the other operand is a literal, "`<operand>` is
 *     <value>, expected [<op> ]<literal>" (`8 < @offset_of(T, f)` mirrors
 *     to "expected > 8"); a string operand of a folded `@os == "..."` shows
 *     its quoted value; `TRUST ME @I LIED` gets a help instead. E0419 is
 *     reported at the first non-constant operand, found by an explicit-
 *     stack walk BEFORE typing (a global, an extern variable, a function, a
 *     call, an index or slice, & / *, a field of a variable, a brace
 *     literal, @PLAIN ZERO, @va_*), so the const-context E0316 never fires
 *     for those; an unknown name stays E0202 and an undefined -D flag
 *     E0625. A static assertion's condition may also be an enum (its base
 *     integer).
 *   - The message of TRUST ME / the panic statement that is not a str is
 *     E0302 "the message of `TRUST ME` must be a `str`, not ..." with a
 *     help: `str.from_c(p)` / `str.from_c_u8(p)` for C strings and byte
 *     pointers, `I'M A COP YOU IDIOT(str, b)` for []u8, `str.from_int(n)`
 *     for integers.
 *   - For-in: by pointer over an @packed record's array is E0323 (the
 *     element addresses may be misaligned), not E0324; over @PLAIN ZERO
 *     E0347. The declared type is read before the source (source order).
 *     Element types: Expr.type of the source is never qualified, so the
 *     qualifiers of an array PLACE come from Expr.place (a `const [N]T`
 *     variable gives `*const T`); a `*const [N]T` gives `*const T`.
 *   - Gotos: the target is resolved after the body (labels may follow
 *     their gotos). An unresolved goto (E0511 - E0514) is no W0507
 *     terminator (one cause, one diagnostic), but still never completes
 *     for E0501. E0512 has two notes: the label, and the opener of the
 *     outermost block the jump would enter (the `MY DAD IS` line of a
 *     case, the arm of an else-if, the first line of a loop or if). E0513 /
 *     E0514 note the skipped declaration / defer and the label. E0511's
 *     did-you-mean is a fix-it replacing the label word.
 *   - Legacy methods (implicit_return): the panic statement and a goto end
 *     a block too (body_end_reachable in legacy mode); 1.x programs keep
 *     exactly their M1 W0502s.
 *   - E0516 counts every block end's defers whether or not the end is
 *     reachable (an upper bound of lowering's copies; exact for every
 *     function whose block ends are reachable); the note points at the
 *     defer counted most often (the first such in walk order).
 *   - W0409: the from_c help comes first ("to print the C string as text,
 *     wrap it: `q.from_c(p)`" plus the fix-it, or the import line), then
 *     "or call printf: ...", then the *void cast. Byte pointers get
 *     `from_c_u8`. An import of std/str counts when it is active and not
 *     redundant (W0612 / W0613), whatever its AS name.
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

/* M6: check (and annotate) a whole program (the "M6 PASSES" above). Returns
 * true iff no error was reported by sema. sema_check(c, m) is the
 * one-module case. Until P2 lands it, a one-module program is checked with
 * sema_check and a larger one reports E0199. sema.c. */
bool sema_check_program(struct Compiler *c, AstProgram *p);

#endif
