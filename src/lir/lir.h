/* lir.h - lowered IR (§2, §3.1): structured three-address code with typed
 * temps. LExpr trees have NO side effects (constants, temps, locals and pure
 * operators); everything with an effect (calls, prints, reads, stores,
 * control transfer) is an LStmt, so evaluation order is explicit. The one
 * exception is integer BIN_DIV / BIN_MOD, which may PANIC (division by zero)
 * but have no other effect: lowering puts each one in its own LS_SET_TEMP,
 * and the panic reports the operator's position (bin.span: line and column,
 * §7; without a span, the statement's #line and column 0).
 *
 * Built by lower.c / lower_expr.c, printed by lir_dump.c, consumed by
 * emit_c.c. All nodes are arena-allocated.
 *
 * M1 LOWERING CONTRACT (input: an AstModule for which sema_check returned
 * true; see sema.h G1-G7. Lowering never reports user errors and never
 * looks at the dialect.)
 *   functions  one LFunc per Decl, in m->decls order (main included, at its
 *              source position); LProgram.main = the LFunc of m->main;
 *              LProgram.legacy_entry = the LFunc of m->legacy_entry;
 *              LProgram.load_failure = m->load_failure (interned).
 *              Calls may target later functions: create every LFunc (name,
 *              ret, params) before lowering any body. ret = LT_I32 if
 *              returns_value else LT_VOID (main: LT_VOID; emit_c's C main
 *              returns 0). (M3: from FuncDecl.sig, see below; this rule
 *              remains for hand-built ASTs without a signature.)
 *   locals     for i in FuncDecl.locals: lir_add_local(..., locals[i]->name,
 *              LT_I32, decl_span, kind == SYM_PARAM) in order, so
 *              LLocalId == Symbol.index; nparams = vec_len(params). C locals
 *              are function-wide and zero-initialised (emit_c), which is
 *              what both scoping dialects need.
 *   values     every legacy value is LT_I32. EXPR_INT -> lir_int(LT_I32,
 *              (uint64_t)int_lit.value); EXPR_BOOL -> (i32 1) / (i32 0);
 *              EXPR_NAME -> LE_LOCAL sym->index.
 *   chain      x = init OP1 a1 OP2 a2 ... folds strictly top to bottom:
 *              %t := init (fresh temp) ; then per step a fresh temp
 *              %t' := (OPk i32 %t ak): ONE LS_SET_TEMP per step, with the
 *              step's span; then LS_SET_LOCAL x := last temp (statement
 *              span). + - * wrap
 *              (emit_c computes in uint64_t); / % are checked (ar_div_i32 /
 *              ar_mod_i32: zero panics, INT_MIN / -1 == INT_MIN,
 *              INT_MIN % -1 == 0, % has the dividend's sign); == and > are
 *              LT_BOOL LE_BINARY wrapped in lir_conv(LT_I32, ...) (0/1);
 *              KNOCK KNOCK / CONSIDER THAT A DIVORCE are LE_BINARY
 *              BIN_LAND / BIN_LOR of type LT_BOOL over the two i32
 *              operands (C truthiness, short-circuit is unobservable on
 *              pure operands), wrapped in lir_conv(LT_I32, ...).
 *   print      EXPR_STRING -> LS_PRINT_STR; atom -> LS_PRINT_INT (i32
 *              prints in decimal); then LS_PRINT_NEWLINE. Both with the
 *              statement span.
 *   if         LS_BRANCH cond Lthen Lelse ; Lthen: ; then ; LS_JUMP Lend ;
 *              Lelse: ; else ; Lend:   (without else: Lelse is Lend).
 *   while      Lhead: ; LS_BRANCH cond Lbody Lend ; Lbody: ; body ;
 *              LS_JUMP Lhead ; Lend:
 *              cond is the atom's LExpr (any integer type: nonzero = true).
 *              Create ONLY labels that some LS_JUMP/LS_BRANCH targets:
 *              unused C labels break -Wall -Werror.
 *   call       args are the atoms' LExprs in source order. dst = a fresh
 *              LT_I32 temp when there is a MARS target (then LS_SET_LOCAL
 *              target := dst), else 0 (a returned value is discarded).
 *              callee = the LFunc of callee->sym (index into m->decls).
 *   read-int   LS_READ_INT dst (fresh i32 temp, then LS_SET_LOCAL target)
 *              or dst = 0 to read and discard.
 *   return     LS_RETURN with the atom's LExpr or NULL.
 *   end        every function ends with an LS_RETURN at close_span: value
 *              (i32 1) when returns_value (the legacy ICONST_1/IRETURN
 *              quirk, §4.6, whether or not implicit_return is set), NULL
 *              otherwise.
 *   spans      every LStmt carries the span of the source line it comes
 *              from; emit_c turns it into `#line N "file"`.
 */
/*
 * M2 LOWERING CONTRACT (input: sema.h S1-S12 in addition to G1-G8; P4 owns
 * lower.c / lower_expr.c / emit_c.c and updates the M1 text above where M2
 * generalises it).
 *   types      every Expr has a concrete Type (S1); map it with ltype_of()
 *              (lower.c): bool -> LT_BOOL, i8..i64 -> LT_I8..LT_I64, isize ->
 *              LT_ISIZE, u8..u64 -> LT_U8..LT_U64, usize -> LT_USIZE. Locals
 *              get ltype_of(Symbol.type); legacy locals are LT_I32 as before.
 *   constants  an Expr with cv.known may be emitted as lir_int(type, cv.bits)
 *              (S2: every EXPR_INT and @min/@max is known).
 *   order      strictly left to right (§4.2): operands are lowered in source
 *              order; any operand that needs statements (a checked / or %,
 *              a short-circuit or ternary, from M3 a call) is evaluated into
 *              a fresh temp at its position, and every operand lowered
 *              BEFORE it that is not a constant is first saved into a temp
 *              too, so `a + (b / c)` cannot observe a later store.
 *   width      no promotion to int (§4.2): a narrow result is stored in a
 *              temp of its own LType; emit_c computes + - * in uint64_t and
 *              converts back, which truncates. Every LE_BINARY/LE_UNARY of an
 *              integer type therefore yields a value of exactly that type.
 *   div / mod  LE_BINARY BIN_DIV/BIN_MOD of any integer type, alone in its
 *              own LS_SET_TEMP, with bin.span = the operator's span (the
 *              panic column, §7): emit_c calls ar_div_<t>/ar_mod_<t>.
 *   shifts     LE_BINARY BIN_SHL/BIN_SHR: a's type == result type; b may be
 *              any integer type (the count; emit_c passes (uint64_t)b to
 *              ar_shl_<t>/ar_shr_<t>, which mask it).
 *   logical    BIN_LAND/BIN_LOR whose right operand lowers to statements
 *              (division, nested short-circuit with division, ternary) MUST
 *              short-circuit through branches into a bool temp; with a pure
 *              right operand an LE_BINARY of type LT_BOOL is fine.
 *   ternary    LS_BRANCH on the bool condition, each arm lowered into the
 *              same fresh temp, then a join label (no select LExpr).
 *   conv       EXPR_CONV and EXPR_CAST -> lir_conv(ltype_of(e->type), operand)
 *              (integer -> integer modulo; integer -> bool != 0; bool ->
 *              integer 0/1); an identity conversion may be dropped.
 *   assignment address, then value, then store (§4.2): for ASSIGN_COMPOUND
 *              / INC / DEC load the target into a temp FIRST, then lower the
 *              right-hand side, then LS_SET_LOCAL target := (op old rhs). In
 *              M2 every target is a local, so the order becomes observable
 *              only with calls (M3) and indexing/dereference (M4), but the
 *              LIR shape is fixed now.
 *   chains     as in M1 with the accumulator in ltype_of(target type) (S10).
 *   print      one LS_PRINT_STR / LS_PRINT_INT per argument in order, all
 *              with the statement span and the stream (LPRINT_STDOUT for
 *              TALK/WHISPER, LPRINT_STDERR for DILLON!), then LS_PRINT_NEWLINE
 *              on the same stream unless PRINT_NO_NEWLINE. LS_PRINT_INT of an
 *              LT_BOOL prints 1/0.
 *   else-if    the inner STMT_IF lowers like any if inside the else branch.
 *   spans      LStmt.span and LExpr bin.span carry the column; emit_c passes
 *              it to ar_panic / ar_div_* / ar_read_int as the `col` argument
 *              (source_line_col(...).col). ar_div_* / ar_mod_* also get the
 *              operator's line as a literal (an operator inside a multi-line
 *              parenthesised expression may sit below the statement's line).
 * AS IMPLEMENTED (P4, lower.c / lower_expr.c; the dumps in test_lower.c):
 *   - narrow (8/16-bit) results of + - * & | ^ << >> - ~ go into a temp of
 *     their type; / and % always get their own temp;
 *   - && / || with a right operand that needs statements: `set %r = a ;
 *     branch %r Lrhs Lend (|| swaps) ; Lrhs: ... ; set %r = b ; Lend:`;
 *   - sema's implicit int -> bool conversion of an if / while / ternary
 *     condition and of a legacy chain's && / || operand is dropped (both
 *     test integers for != 0 themselves), so legacy LIR is unchanged;
 *   - print and call arguments are all evaluated (left to right) before the
 *     first print / the call; an argument followed by one that needs
 *     statements is saved into a temp first;
 *   - constants are folded: any Expr with cv.known, and conversions of
 *     constants;
 *   - every pure tree lower_expr returns is at most LIR_MAX_EXPR_DEPTH tall
 *     (a taller one is evaluated into a temp at its own position), so deeply
 *     nested source expressions stay within the C compiler's limits.
 */
/*
 * M3 LOWERING CONTRACT (input: sema.h S1'-S25 in addition to the above;
 * lower.c - loops, switch and jumps included, per the §3.2 layout -
 * lower_expr.c, lir_dump.c and emit_c.c). The ONLY control-flow primitives are
 * still LS_LABEL / LS_JUMP / LS_BRANCH, plus LS_SWITCH (a jump table whose
 * every target is a label), LS_RETURN and LS_EXIT. Every loop exit and
 * every continue is an LS_JUMP to an explicit label, so emit_c never writes
 * `break` or `continue` (and in particular never inside a C `switch`).
 *   functions  every LFunc is created before any body (as in M1), now with
 *              ret = ltype_of(FuncDecl.sig->ret) (LT_VOID for void) and
 *              params / locals typed by their Symbol.type (floats
 *              included). main: ret LT_I32 when sig->ret is i32 (emit_c's C
 *              main returns its value), else LT_VOID (C main returns 0).
 *              The fall-off return at the end of a body is: `return 1` for
 *              a value-returning sig->legacy function (implicit_return
 *              quirk), `return 0` for main returning i32, a bare return for
 *              void functions; for any other value-returning function the
 *              end is unreachable (sema E0501), but C still needs a return:
 *              emit `return <zero of ret>` there (dead code).
 *   calls      EXPR_CALL anywhere: arguments are lowered left to right into
 *              pure LExprs, each one followed by an argument that needs
 *              statements being spilled first (lower_spill: every non-
 *              constant, LE_GLOBAL included, because a later call may
 *              write a global); then LS_CALL dst := callee(args) with dst a
 *              fresh temp of the callee's ret type (0 when ret is void or
 *              the value is discarded); the call's value is that temp.
 *              lower_needs_stmts(EXPR_CALL) is true. MARS targets (always a
 *              name in M3) are resolved before the arguments (§4.2 order;
 *              trivial for names) and stored after the call with lir_conv.
 *              An operand lowered BEFORE a call in the same expression is
 *              saved into a temp first (the M2 order rule, now observable:
 *              `g GET UP f()` where f writes the global g reads g first).
 *   floats     LT_F32 / LT_F64 values: LE_FLOAT constants (cv.f; NaN, +-inf
 *              and -0.0 exact), LE_BINARY + - * / % (BIN_DIV / BIN_MOD on
 *              floats never panic: no own temp needed, no span needed; %
 *              is fmod), comparisons (operands of one float type, result
 *              LT_BOOL, IEEE: NaN compares unequal), LE_UNARY UN_NEG.
 *              LE_CONV covers every float conversion (S19): f32 -> f64,
 *              f64 -> f32 (round to nearest), integer -> float (round to
 *              nearest), float -> integer (SATURATING: emit_c calls
 *              ar_f2i_<int>_<f32|f64>; never a bare C cast, which is
 *              undefined out of range). bool <-> float never occurs.
 *   globals    LProgram.globals[i] is AstModule.globals[i] (LGlobalId ==
 *              Symbol.index), constants included (is_const; never read:
 *              every use is folded, S17 - emit_c may skip them). init is
 *              NULL (zero) or an LE_INT / LE_FLOAT constant of the
 *              global's type. Reads are LE_GLOBAL, writes LS_SET_GLOBAL.
 *              A STMT_DECL with decl.is_const (local constant) lowers to
 *              nothing.
 *   while      without step: as M1. With ONE MORE REP:
 *                Lhead: branch cond Lbody Lend ; Lbody: body ;
 *                Lstep: <step assignment> ; jump Lhead ; Lend:
 *              continue -> Lstep, break -> Lend.
 *   do-while   Lbody: body ; Lcond: branch cond Lbody Lend ; Lend:
 *              continue -> Lcond, break -> Lend.
 *   counting   TWO WEEKS i: T FROM a UNTIL b BY s (§4.5; T integer, s of
 *   loop       its own integer type S, s = 1 of type T without BY):
 *                %a := a (T) ; %b := b (T) ; %s := s (S)     left to right,
 *                                         each into its own temp (a constant
 *                                         may stay an LE_INT)
 *                [step not constant (by && !by->cv.known), whatever its
 *                 sign:] branch (%s == 0) Lz Lok ;
 *                  Lz: panic AR_PANIC_ZERO_STEP (span = by's span: the
 *                      column of the step expression) ; Lok:
 *                [step_sign == 0 (signed, not constant):]
 *                  branch (%s < 0) Ldown Lup  (both paths below, joined)
 *                [step_sign +1 / -1: only the up / down path]
 *                up   (s > 0): branch (%b <= %a) Lend Lcu ;
 *                  Lcu: %n := (u64)((u64)%b - (u64)%a - 1) / (u64)%s + 1
 *                down (s < 0): branch (%a <= %b) Lend Lcd ;
 *                  Lcd: %n := (u64)((u64)%a - (u64)%b - 1) / (0 - (u64)%s) + 1
 *                %k := (u64 0)
 *                Lhead: branch (%k == %n) Lend Lbody
 *                Lbody: i := (T)((u64)%a + %k * (u64)%s) ; body ;
 *                Lcont: %k := %k + 1 ; jump Lhead
 *                Lend:
 *              All of `(u64)x` are LE_CONV to LT_U64 (sign-extending a
 *              signed value, so `(u64)%b - (u64)%a` is the exact
 *              difference modulo 2^64, and the true difference of two
 *              values of one type fits in u64); the u64 division is by a
 *              nonzero value (an LE_BINARY BIN_DIV of LT_U64 in its own
 *              LS_SET_TEMP as usual). The trip count never overflows and
 *              the loop never runs forever near a type's maximum (`i: u8
 *              FROM 250 UNTIL 255 BY 10` runs once with i = 250). Assigning
 *              to i in the body does not change the trip count. continue
 *              -> Lcont, break -> Lend. %n and %k are temps assigned more
 *              than once (allowed for loop control, see LS_SET_TEMP).
 *   switch     the value is lowered once into a temp (or constant), then
 *              LS_SWITCH value {case bits -> Lcase_i ...} default -> Ldef
 *              (or Lend without YOU LACK DISCIPLINE); each arm: Lcase_i:
 *              body ; jump Lend. A case with several values (MY DAD IS
 *              1, 2) has one label and several LCase entries. Break /
 *              continue inside an arm are jumps to the enclosing LOOP's
 *              labels (S15), never to Lend.
 *   jumps      STMT_BREAK / STMT_CONTINUE -> LS_JUMP to the labels lowering
 *              created for jump.target (keyed by the target Stmt* or by
 *              loop.loop_id).
 *   return     LS_RETURN with the value (already of the function's type,
 *              S14) or NULL.
 *   exit       I WON'T BE BACK code -> LS_EXIT (code: an i32 LExpr, (i32 0)
 *              when absent): emit_c calls ar_exit(code), which flushes
 *              stdout and exits; nothing after it runs.
 *   print      a float argument -> LS_PRINT_FLOAT (ar_print_f32 / _f64 or
 *              ar_write_f32 / _f64 on the stream): shortest round-trip.
 *   labels     unchanged rule: create ONLY labels that some LS_JUMP,
 *              LS_BRANCH or LS_SWITCH targets (an unused C label breaks
 *              -Wall -Werror), e.g. no Lcont when nothing continues the
 *              loop and the increment can follow the body directly.
 * AS IMPLEMENTED (lower.c, lower_expr.c; dumps and runs in
 * test_lower.c sections 11-13 and M3_RUNS):
 *   - continue labels (Lstep, Lcond, Lcont) are created by the first
 *     continue that targets the loop (Lowerer.loops stack, matched by the
 *     jump.target Stmt*); a plain while continues at Lhead;
 *   - counting loop: %a / %b / %s are saved into temps unless constant; the
 *     zero check exists iff BY is present and not cv.known; an unsigned
 *     step type counts as step_sign +1; each direction's u64 division goes
 *     into its own temp (%q), then %n := %q + 1; the header's statements
 *     carry the TWO WEEKS line's span, the LS_PANIC the BY expression's,
 *     the increment and the back jump the CHILL line's;
 *   - the switch value is saved into a temp unless it is a constant (also
 *     when it is a local); case bits are normalised at the value's LType;
 *   - a while step is lowered by lower_stmt (its own span: the tail after
 *     ONE MORE REP); a do-while condition carries the DO IT AGAIN span;
 *   - MARS targets and assignment targets may be globals (LTarget); a
 *     compound / ++ / -- on a global loads it into a temp first;
 *   - float / and % are pure LE_BINARYs (no temp); ++ / -- of a float adds
 *     (T 1.0); a float local without initialiser is set to (T 0);
 *   - the only LS_PANIC kind lowering creates is LIR_PANIC_ZERO_STEP.
 * DUMP (lir_dump.c): globals first ("global|const <type> @name [= <const>]"
 * and a blank line), @name for LE_GLOBAL, (f64 0.1) for LE_FLOAT (shortest
 * %g that reads back; nan inf -inf -0), print_float [stderr] e, set @g = e,
 * switch e [k -> Ln, ...] default Lm, exit e.
 */
/*
 * M4 LOWERING CONTRACT ("POINT BLANK"; input: sema.h S26-S40 in addition to
 * the above; P3 owns lower.c, lower_expr.c, the new lower_checks.c,
 * lir_dump.c, emit_c.c and the new emit_types.c).
 *   types      LT_PTR (any pointer) and LT_AGG (an array wrapper, a slice or
 *              str, passed and copied BY VALUE as a C struct) join the
 *              scalar LTypes. Every LExpr, LVar, LGlobal, temp and LFunc
 *              return of type LT_PTR or LT_AGG carries its sema Type in
 *              `sty` (emit_c spells the C type from it: emit_c_type); for
 *              scalars sty may be NULL. ltype_of maps TY_PTR -> LT_PTR,
 *              TY_ARRAY / TY_SLICE / TY_STR -> LT_AGG. Every sty is
 *              UNQUALIFIED at the top level (qualifiers below a pointer
 *              stay: *const u8); the top-level qualifiers of a declared
 *              local / parameter / global are LVar.quals / LGlobal.quals
 *              (emit_c keeps `volatile`, drops `const`).
 *   places     an assignable place lowers to its ADDRESS, a pure LT_PTR
 *              LExpr built from:
 *                LE_ADDR        &local / &global / &temp (a whole object)
 *                LE_ARRAY_ELEMS p: *[N]T -> *T (its first element)
 *                LE_PTR_ADD     p + i (elements, i any integer type)
 *                LE_FIELD PTR   s.ptr of a slice / str VALUE
 *                (and any pointer-valued expression: *p is the place at p)
 *              e.g. a[i] (a: local [N]T) = LE_PTR_ADD(LE_ARRAY_ELEMS(
 *              LE_ADDR(a)), i); s[i] (s: []T) = LE_PTR_ADD(LE_FIELD(s,
 *              PTR), i); p[i] = LE_PTR_ADD(p, i); *p = p. A plain local /
 *              global target may keep using LS_SET_LOCAL / LS_SET_GLOBAL
 *              (whole-object stores, aggregates included: C struct
 *              assignment), and reads of whole locals stay LE_LOCAL.
 *              Reading a place through its address is LE_LOAD, writing it
 *              LS_STORE (volatile_ set when the place is PL_VOLATILE).
 *   rvalue     an EXPR_INDEX of an array that is not a place (f()[i]) spills
 *   arrays     the array value into a temp and indexes LE_ADDR(temp).
 *   order      (§4.2, S29) GET TO THE CHOPPER lv ... : lower lv's address
 *              (base, then each index left to right, each operand that
 *              needs statements evaluated at its position, earlier ones
 *              spilled first, as for operators), INCLUDING its checks; if
 *              the right-hand side needs statements, spill the address
 *              (LT_PTR temp) first; then the right-hand side; then
 *              LS_STORE. Compound / ++ / --: the address once, LE_LOAD,
 *              the right-hand side, LS_STORE. GET YOUR ASS TO MARS lv:
 *              lv's address (with checks, spilled) before the call's
 *              arguments, LS_STORE after the call. YOU'VE JUST BEEN ERASED
 *              lv: address, LE_LOAD, LS_FREE, LS_STORE of LE_ZERO.
 *   checks     every run-time check goes through lower_checks.c
 *              (lower_internal.h), which appends LS_CHECK under --checked
 *              (Lowerer.checked = compiler_checks_enabled) and nothing under
 *              --unchecked; lowering never tests the mode itself:
 *                ACHK_BOUNDS index i of length n: LS_CHECK LCHK_INDEX
 *                  (i, n) right after i is evaluated, before the access
 *                  (n: the constant N, or LE_FIELD LEN of the slice / str
 *                  value, which is spilled first when it is not a local);
 *                ACHK_BOUNDS slice [lo:hi] of length n: LCHK_SLICE (lo,
 *                  hi, n) after both bounds (omitted lo = 0, hi = n);
 *                null: LCHK_NULL (p) before every LE_LOAD / LS_STORE
 *                  through a pointer that is not an LE_ADDR (dereference,
 *                  p[i] on a pointer, auto-deref member load), at the
 *                  position the address is computed (for targets: before
 *                  the right-hand side). &*p, &p[i] and p[lo:hi] check
 *                  nothing; p.len on *[N]T is the constant N (no load).
 *              Span of an LS_CHECK: the `[` of the index / slice, the
 *              `*` / OPEN YOUR MIND of a dereference, the `.` of a member
 *              (the panic's line:col, §7). Division by zero is unchanged
 *              (ar_div_*, always).
 *   conv       EXPR_CONV pointer -> pointer ('Q' 'V' 'O') and EXPR_CAST
 *              ('X'): LE_CONV LT_PTR -> LT_PTR (a C cast); pointer ->
 *              usize / isize and back ('Y' 'U'): LE_CONV (emit_c goes
 *              through uintptr_t); pointer -> bool (conditions, logical
 *              operands): LE_CONV to LT_BOOL (!= null) or the pointer
 *              itself as an LS_BRANCH condition; [N]T place -> []T ('A'):
 *              LE_MAKE_SLICE(LE_ARRAY_ELEMS(address), N); []u8 -> str
 *              ('E'): LE_MAKE_SLICE(LE_CONV(*const u8, LE_FIELD PTR),
 *              LE_FIELD LEN) over a spilled slice. LE_CONV never has an
 *              LT_AGG operand or result.
 *   literals   EXPR_STRING typed str -> LE_STRLIT (LT_AGG, sty str);
 *              *const u8 -> LE_STRLIT (LT_PTR); [N]u8 (initialiser) ->
 *              LE_STRLIT (LT_AGG, sty [N]u8: the bytes, NUL-padded).
 *              EXPR_ZERO -> LE_ZERO of its type. EXPR_BRACE -> LE_ARRAY_LIT
 *              (elements left to right, nested literals nested, missing
 *              trailing elements zero). EXPR_SIZEOF / .len of an array are
 *              folded by sema (cv.known, usize): lower_const.
 *   pointer    LE_PTR_ADD for + and - with an integer (- negates: emit
 *   arithmetic `p - (ptrdiff_t)i`; a BIN_SUB flag in ptr_add.sub);
 *              *T - *T: LE_BINARY BIN_SUB of type LT_ISIZE over two LT_PTR
 *              operands (element distance); comparisons: LE_BINARY of
 *              LT_BOOL over two LT_PTR operands (emit_c compares the
 *              addresses as uintptr_t). ++ / -- / += / -= on a pointer
 *              place: LE_PTR_ADD.
 *   heap       REMEMBER IT FOR YOU WHOLESALE(T) -> LS_ALLOC dst (LT_PTR
 *              temp, sty *T), count NULL; (T, n) -> LS_ALLOC with count n
 *              (its own integer type), then LE_MAKE_SLICE(dst, (usize)n)
 *              with n spilled first. The span is the phrase (out-of-memory
 *              panic position). YOU'VE JUST BEEN ERASED: LS_FREE of the
 *              pointer (a slice: its LE_FIELD PTR), then store LE_ZERO.
 *   print      a pointer argument -> LS_PRINT_PTR; a str argument that is
 *              not a literal -> LS_PRINT_BYTES (the bytes, NULs
 *              included); string literals keep LS_PRINT_STR.
 *   main args  a main with `args: []str` has nparams == 1 (an LT_AGG param,
 *              sty []str); emit_c's C main passes ar_args().
 *   globals    LGlobal.init (M4): NULL (zero) or a CONSTANT LExpr tree
 *              built only from LE_INT, LE_FLOAT, LE_ZERO, LE_STRLIT,
 *              LE_ARRAY_LIT, LE_ADDR of a global, LE_ARRAY_ELEMS /
 *              LE_PTR_ADD with constant indexes over those, LE_MAKE_SLICE
 *              of such an address and a constant length, LE_CONV between
 *              pointer types: exactly what a C static initialiser accepts
 *              (sema S36 guarantees nothing else reaches a global).
 *   depth      the M2 rule holds: lowering spills any LExpr taller than
 *              LIR_MAX_EXPR_DEPTH; LE_ARRAY_LIT counts as one level above
 *              its tallest element, and an array literal with more than
 *              LIR_MAX_ARRAY_LIT elements is built in a temp element by
 *              element (LS_STORE through LE_PTR_ADD) instead.
 *   labels     unchanged (LS_CHECK is not control flow: it panics or falls
 *              through).
 * DUMP (lir_dump.c, P3 chooses the exact text): one form per new kind, e.g.
 *   (addr v), (addr @g), (elems e), (ptradd e i), (load e), (field ptr e),
 *   (slice e n), (zero T), (str "..."), (array T e1 e2 ...); statements
 *   store e = v, check index i n / check slice lo hi n / check null p,
 *   alloc %t = T [n], free e, print_ptr [stderr] e, print_bytes [stderr] e.
 * AS IMPLEMENTED (P3: lower_expr.c "M4" section, lower.c, lower_checks.c;
 * dumps and runs in test_lower.c test_m4_pipeline):
 *   - places: lower_place (lower_internal.h) walks a chain of
 *     dereferences and indexes ITERATIVELY (outermost collected first, then
 *     lowered inside out), so `***p` or `a[0][0]...[0]` never recurse once
 *     per level; a whole variable stays LE_LOCAL / LE_GLOBAL /
 *     LS_SET_LOCAL / LS_SET_GLOBAL; an rvalue array that is indexed lives in
 *     a temp (LE_ADDR LADDR_TEMP). The address sty carries the place's
 *     qualifiers (*volatile T, *const T: the C pointer types then make
 *     every access volatile, and a const place is never stored to);
 *   - checks: bounds checks wherever the index is evaluated (also for &a[i]);
 *     a null check only when the place is ACCESSED (loaded or stored; for an
 *     inner dereference whose pointer is loaded to reach the outer place,
 *     always). The null check of p[i] / p.len follows the index /
 *     precedes the load. lower_check_* drop statically true checks in every
 *     mode (constant index < constant length, x[:] / x[0:], an LE_ADDR or
 *     LE_ARRAY_ELEMS pointer);
 *   - mode independence: lower_needs_stmts is true for every index / slice
 *     with an AccessCheck, every dereference, every auto-deref member and
 *     every allocation WHATEVER the mode, and values used twice (by a check
 *     and the access) are made stable (lower_stable) in both modes, so the
 *     --checked LIR minus its `check` lines is exactly the --unchecked LIR
 *     (test_m4_pipeline checks this for every program);
 *   - assignment targets: the address (with checks) first; an LPLACE_MEM
 *     address is kept in an LT_PTR temp when the right-hand side needs
 *     statements (one-line), always for chains, compound assignment, ++ /
 *     --, MARS and free; compound loads the old value into a temp before the
 *     right-hand side (as in M2); a MARS result is converted to the place's
 *     scalar type at the store (S13 leaves it implicit);
 *   - slices: lo / hi evaluated left to right after the base, each made
 *     stable; `(ptradd? ptr lo)` is a NULLABLE ptr_add for slice / str /
 *     pointer bases (a null buffer with lo == 0 is legal, null + 0 is not in
 *     C); lo == 0 builds no ptradd at all; the length is (sub usize hi lo);
 *   - members: auto-deref loads the whole slice / str through the
 *     (null-checked) pointer, then takes the field;
 *   - long brace literals (> LIR_MAX_ARRAY_LIT): set %t = (zero T), then
 *     one store per element, left to right;
 *   - globals: lower_global_init builds the constant tree (S36); &g[k] is
 *     (ptradd (elems (addr @g)) (usize k));
 *   - PUMPING IRON: every folded EXPR_SIZEOF (also inside a folded tree and
 *     in global initialisers) records its type once in
 *     LProgram.sizeof_types for emit_types.c's static assertions.
 */
/*
 * M5 LOWERING CONTRACT ("I'M A CYBERNETIC ORGANISM"; input: sema.h S42-S58
 * in addition to the above; P3 owns lower.c, lower_expr.c, lower_checks.c,
 * lir_dump.c, emit_c.c, emit_types.c and mangle.c).
 *   types      ltype_of: TY_STRUCT / TY_UNION -> LT_AGG (sty = the record:
 *              copied, passed and returned BY VALUE as a C struct, like M4
 *              arrays); TY_ENUM -> the LType of its BASE (an enum value IS
 *              its base integer in LIR; sty MAY be the enum type, so emit_c
 *              can spell its typedef); TY_FN -> LT_FN (a C function pointer,
 *              sty = the TY_FN type, required).
 *   enums      a member (MEMBER_ENUM, always cv.known) and every folded enum
 *              constant -> lir_int(base LType, cv.bits). Casts enum <->
 *              integer ('K' / 'M') are integer LE_CONVs (dropped when the
 *              LTypes are equal). emit_c never emits a C `enum`.
 *   fields     MEMBER_FIELD of a PLACE -> the place's address extended by
 *              LE_FIELD_ADDR(record address, field, offset): `p.x` with an
 *              auto-deref is LE_FIELD_ADDR(p) after LCHK_NULL(p) (span: the
 *              `.`; unlike M4's bare `&*p`, also for `&p.x` / SARAH CONNOR
 *              p.x: forming `p->x` from a null p is already undefined in
 *              C, so the address of an auto-deref field is checked like an
 *              access); `s.x` of a local / global record is
 *              LE_FIELD_ADDR(LE_ADDR(s)); `a[i].x`, `s.in.x`, `(*pp).x`
 *              compose with the M4 place forms. A field of a record VALUE
 *              (a call result, a composite literal, a loaded copy) is
 *              lir_record_field(value) (LE_FIELD LFIELD_RECORD), never an
 *              address; an indexed array field of a record value spills the
 *              record into a temp first (the M4 rvalue-array rule).
 *              Anonymous members: the Field is the LEAF field and `offset`
 *              its offset from the start of the record the address points
 *              to; C11 names the leaf directly (`p->f_x`), so no path is
 *              needed.
 *   unaligned  a place inside an @packed record (Expr.place PL_UNALIGNED)
 *              has a possibly misaligned address. Its LE_FIELD_ADDR has
 *              `unaligned` set, and so does every LE_LOAD / LS_STORE
 *              through it. Lowering guarantees such an address is NEVER
 *              stored in a temp, passed, returned, converted or compared:
 *              it is consumed only by LE_FIELD_ADDR / LE_ARRAY_ELEMS /
 *              LE_PTR_ADD chains that end in one LE_LOAD or LS_STORE (or
 *              an LS_FREE operand load); when an assignment needs the
 *              address before its right-hand side (order, M4), the ALIGNED
 *              base pointer and the indices are spilled instead and the
 *              chain is rebuilt at the store. emit_c prints such a chain as
 *              a C lvalue path over the aligned base, `(p)->f_a.f_b.a[i]`
 *              (the compiler then generates the unaligned access itself and
 *              no address of a packed member is ever formed, so neither
 *              -Waddress-of-packed-member nor UBSan's alignment check
 *              fires). emit_c may print aligned chains the same way.
 *   copies     record assignment, initialisation, argument passing and
 *              return are LT_AGG values (LS_SET_LOCAL / LS_STORE / LE_LOAD
 *              of the whole record: C struct assignment, as for M4
 *              arrays). Comparisons of records never reach LIR (E0336).
 *   literals   EXPR_BRACE of a record type -> LE_RECORD_LIT: inits in FIELD
 *              DECLARATION order (zero-filled fields omitted); each value a
 *              pure LExpr already evaluated left to right in SOURCE order
 *              (an element that needs statements is computed into a temp at
 *              its source position, earlier ones spilled first: the M2 order
 *              rule); an anonymous member's init is a nested LE_RECORD_LIT of
 *              the anonymous type (emit_c flattens it into designators of
 *              the leaf fields, `.f_x = ...`, which C11 accepts for fields
 *              of anonymous members); a union literal has exactly one init.
 *              A composite literal has no address (E0324); a record literal
 *              with more than LIR_MAX_ARRAY_LIT inits is built in a temp
 *              field by field (as M4 arrays). In a global initialiser it is
 *              a constant tree (S36 extended).
 *   fn values  a function used as a value (EXPR_NAME of a SYM_FUNC) ->
 *              lir_func(callee LFunc, sty fn type): constant, allowed in
 *              global initialisers (dispatch tables). @PLAIN ZERO of a fn
 *              type -> LE_ZERO (the null function pointer).
 *   indirect   EXPR_CALL with call.indirect: the callee expression is
 *   calls      lowered FIRST (§4.2 left to right: callee, then arguments),
 *              spilled into an LT_FN temp when an argument needs statements
 *              (or always: P3's choice), then the arguments as for direct
 *              calls, then under --checked LS_CHECK LCHK_FN (callee value;
 *              span: the call's `(`), then LS_CALL with callee NULL and
 *              callee_value set (dst typed by the fn type's result). Under
 *              --unchecked a null callee jumps to address 0, which the
 *              runtime's SIGSEGV handler reports as "null dereference".
 *   fn conv    'F' fn -> *void: LE_CONV LT_FN -> LT_PTR; 'G' *void -> fn:
 *              LE_CONV LT_PTR -> LT_FN (emit_c: through uintptr_t, never a
 *              direct C cast between function and object pointers); fn as a
 *              condition / logical operand: LE_CONV LT_FN -> LT_BOOL (!=
 *              null); == / != of two LT_FN values: LE_BINARY of LT_BOOL
 *              (emit_c compares them directly or as uintptr_t).
 *   heap       REMEMBER IT FOR YOU WHOLESALE(Rec) is the M4 LS_ALLOC (zeroed);
 *              YOU'VE JUST BEEN ERASED t.next is the M4 free over a field
 *              place.
 *   attributes LVar.align / LGlobal.align (from VarDecl.attrs.align_value)
 *              -> `_Alignas(n)` on the C declaration; record attributes live
 *              in the Type (rec->packed, rec->align_attr, Field.align_attr)
 *              and are emitted by emit_types.c (emit.h "M5").
 *   constants  every folded @align_of / @offset_of records its type ONCE in
 *              LProgram.layout_types (like sizeof_types), so emit_types.c
 *              asserts _Alignof / offsetof for it.
 *   order      unchanged M4 rule for targets (address first, base, derefs
 *              and indices left to right, checks included); a field place
 *              adds no evaluation of its own.
 * DUMP (lir_dump.c): (fieldaddr p .x +8) / (fieldaddr p .x +8 unaligned),
 *   (field v .x) for a field of a record value, (record T .x=e1 .y=e2),
 *   (func @f), (load unaligned p), store unaligned p = v, call %t =
 *   *(e)(args...) for an indirect call, check fn e; fn values print their
 *   type ("temp %t3 fn(i32) i32").
 * AS IMPLEMENTED (P3: lower_expr.c "M5" parts, lower.c, lower_checks.c;
 * dumps and runs in test_lower.c test_m5_*):
 *   - places: lower_place walks member steps in the same iterative chain as
 *     dereferences and indexes (field_step); a field of an rvalue record
 *     that is indexed further copies the record into a temp; a plain field
 *     read of an rvalue record is (field v .x); auto-deref members are
 *     null-checked at the `.` when the place is accessed (also when an
 *     inner step of a longer chain), never for a bare &p.x;
 *   - unaligned: LPlace.unaligned marks a place inside an @packed record;
 *     its address chain is exempt from the depth cap (spilling it would
 *     store a misaligned address), lower_place_pin rebuilds it over a
 *     spilled base pointer and spilled indexes (pin_chain), and every load
 *     and store through it carries `unaligned`;
 *   - record literals: elements flattened in SOURCE order (an anonymous
 *     member's nested literal expanded into its LEAF fields, so no LExpr or
 *     temp ever has an anonymous record type), lowered with the
 *     lower_arg_list spill rule, then sorted into the record's flat field
 *     order; more than LIR_MAX_ARRAY_LIT elements: `set %t = (zero T)` and
 *     one store per element in source order;
 *   - indirect calls: callee lowered first, spilled when an argument needs
 *     statements, else made stable (lower_stable: the check and the call
 *     read it in both modes); `check fn` after the arguments, dropped for an
 *     LE_FUNC callee (`(f)(x)` cannot be null);
 *   - globals: functions are declared (LFunc) before the globals, so
 *     initialisers name them (LE_FUNC); constant trees add LE_RECORD_LIT,
 *     LE_FUNC, identity casts and &g.f / &g[k].f (LE_FIELD_ADDR);
 *   - @align_of / @offset_of fold like PUMPING IRON and record their type in
 *     LProgram.layout_types; LVar.align from Symbol.var->attrs (locals),
 *     LGlobal.align from VarDecl.attrs (globals); lir_add_local zeroes the
 *     LVar it appends (sty, quals, align: set by the caller).
 */
/*
 * M6 LOWERING CONTRACT ("I'M A FRIEND OF SARAH CONNOR"; input: an
 * AstProgram for which sema_check_program returned true, sema.h S57-S68 in
 * addition to the above; P3 owns lower*.c, lir_dump.c, emit*.c, mangle.c).
 *   program    lower_program_ast(c, prog): ONE LProgram for the whole program
 *              (§2: one generated TU). LFuncs: every DECL_MAIN / DECL_FUNC of
 *              AstProgram.funcs in that order (the root's main included;
 *              IT'S SHOWTIME of an imported module never exists: E0606),
 *              then one LFunc per DISTINCT extern C symbol (ExternInfo.
 *              canonical, AstProgram.externs order). LGlobals: AstProgram.
 *              globals in order (LGlobalId == Symbol.index, unchanged), then
 *              one per distinct extern variable symbol (LGlobalId = its
 *              position after them; lowering maps a SYM_GLOBAL whose owner
 *              is a DECL_EXTERN_VAR through ext.canonical). LProgram.main /
 *              legacy_entry / load_failure come from the ROOT module.
 *              lower_program(c, m) is lower_program_ast(c,
 *              ast_program_single(m)).
 *   names      every LFunc / LGlobal records the MANGLING path of its
 *              declaring module (module_path = Decl.module->mangle_path, ""
 *              when NULL); emit_c mangles with it (never LProgram.
 *              module_path, which stays "" for compatibility). Linkage:
 *                LLINK_STATIC  everything defined in ArnoldC (functions,
 *                              globals, constants, string pools, types):
 *                              `static`, mangled (mangle.h);
 *                LLINK_EXPORT  an @export function: defined with external
 *                              linkage under c_name, preceded by its
 *                              prototype `AR_EXPORT R c_name(P...);`; calls
 *                              from ArnoldC use c_name too;
 *                LLINK_EXTERN  an extern function / variable: NO definition;
 *                              its prototype `R c_name(P...);` /
 *                              `extern T c_name;` comes BEFORE every other
 *                              prototype, global and function (brief (n)),
 *                              with the exact C spellings of sig (c_* types,
 *                              `char const *`, fn-pointer parameters through
 *                              their t_F typedefs, `...` when variadic,
 *                              `(void)` for no parameters, no parameter
 *                              names), so redeclaring a libc builtin is
 *                              libc's prototype up to spelling.
 *              With -c (LProgram.emit_c_main false) IT'S SHOWTIME is still
 *              the static MANGLE_MAIN_FUNC and no C `main` is written;
 *              --main sets emit_c_main again.
 *   c types    a value of a c_* type keeps its LType class (ltype_of: the
 *              fixed-width LType of the host width and signedness: c_int ->
 *              LT_I32, c_long -> LT_I64, c_size -> LT_USIZE, c_char -> LT_I8
 *              or LT_U8), and EVERY LExpr, LVar, LGlobal, temp and return
 *              of a c_* type carries sty = that type, so emit_c spells it
 *              exactly ("long", "char", "size_t"): `&x` of a c_long local
 *              is a `long *`, matching extern prototypes. Arithmetic helpers
 *              (ar_div_i64, ...) take the value through C's conversions.
 *   calls      LS_CALL to an extern or export LFunc calls its c_name. A
 *              variadic call (call.variadic) passes args[0..nfixed) converted
 *              as usual and the rest already promoted (S57): LS_CALL.args
 *              holds all of them, left to right; nothing else differs (C
 *              applies no further promotion to an already-promoted value).
 *   variadic   a variadic DEFINITION (LFunc.variadic): if its body uses
 *   bodies     @va_arg or @va_rest (LFunc.uses_va), the function declares
 *              `va_list a_ap;` and lowering emits LS_VA_START first in the
 *              body and LS_VA_END before EVERY LS_RETURN (fall-off
 *              included). I WON'T BE BACK and panics end the process without
 *              it (documented; like defers in M7). @va_arg(T) ->
 *              LS_VA_ARG dst := va_arg(a_ap, T) into a fresh temp of T (in
 *              source order, like a call). @va_rest() as argument k of a call
 *              -> at that argument's position LS_VA_COPY slot (a function-
 *              wide `va_list a_va<slot>`, slot < LFunc.nva_copies, one per
 *              @va_rest occurrence), the argument is LE_VA_LIST(slot), and
 *              right after the LS_CALL LS_VA_END_COPY slot. A variadic
 *              definition with LLINK_EXPORT is callable from C unchanged.
 *   linking    LProgram.link_libs: the @link libraries of every extern that
 *              is part of the program (canonical and duplicates), deduped,
 *              in first-seen order (AstProgram.externs order, lines in
 *              order); the driver appends them after -l libraries of the
 *              command line (cc.h LinkPlan).
 * DUMP (lir_dump.c, P3 fixes the text): `extern func printf(*const c_char,
 *   ...) c_int`, `export func score`, `va_start`, `va_end`, `set %t =
 *   va_arg i32`, `va_copy #0`, `va_end #0`, `(va_list #0)`.
 */
/*
 * M7 LOWERING CONTRACT ("STANDARD ISSUE"; input: sema.h S66-S74 in addition
 * to the above; P3 owns lower*.c - the new lower_defer.c included -
 * lir_dump.c, emit*.c and the runtime). M7 adds NO control-flow primitive:
 * defers, gotos, labels, for-in, assertions and panics all lower to
 * LS_LABEL / LS_JUMP / LS_BRANCH / LS_PANIC and ordinary statements. The
 * only new LIR fields are LVar.is_static / LVar.init and LS_PANIC's value.
 *   defers     (lower_defer.c) LIR has NO defer node: every STMT_DEFER is
 *              expanded by statement DUPLICATION at each exit (Zig-style).
 *              Lowering keeps, per function, a stack of open SCOPES, one per
 *              Block being lowered (the function body, then / else
 *              branches, loop bodies of every kind, do-while bodies, case
 *              bodies), each with the vec of STMT_DEFERs registered so far
 *              in that block in source order. A STMT_DEFER emits nothing at
 *              its position; it is appended to the innermost scope. At an
 *              EXIT the deferred bodies are lowered (lower_stmt on
 *              defer.body, a fresh lowering each time: new temps, so every
 *              operand is evaluated at exit time) for every scope being
 *              left, innermost scope first, last registered first within a
 *              scope:
 *                block end    falling off the end of a block runs that
 *                             block's defers (skipped when the end is
 *                             unreachable: the last statement lowered was
 *                             an LS_RETURN / LS_JUMP / LS_EXIT / LS_PANIC);
 *                             a loop body's end runs them on EVERY
 *                             iteration, before the step / condition /
 *                             increment; a case body's before `jump Lend`
 *                I'LL BE BACK e   e is lowered FIRST into a temp of the
 *                             return type (not needed for a constant), then
 *                             the defers of EVERY open scope of the
 *                             function, then (M6) LS_VA_END, then
 *                             LS_RETURN temp; the fall-off return at the
 *                             end of a function body comes after the body
 *                             block's defers
 *                GET OUT / DON'T DISTURB (plain or labelled) to loop L:
 *                             the defers of every scope from the innermost
 *                             up to and including L's body, then the
 *                             LS_JUMP (Lend / the continue label)
 *                SEE YOU AT THE PARTY: the defers of every scope nested
 *                             inside target_info->block (that block itself
 *                             excluded), then, when backward, the target
 *                             block's defers registered after the label:
 *                             indices defers_before .. count-1, LIFO; then
 *                             the LS_JUMP to the label
 *              NOT on I WON'T BE BACK, the panic statement, a failed TRUST
 *              ME, a run-time check or a signal (LS_EXIT / LS_PANIC /
 *              LS_CHECK end the process; §4.5). Deferred bodies never
 *              contain an exit (S66), so expansion never nests and is
 *              iterative; its total size per function is bounded by
 *              SEMA_MAX_DEFER_COPIES copies and SEMA_MAX_DEFER_BYTES
 *              copied source bytes (S66, E0516). Every expanded LStmt
 *              carries the span of the deferred statement (the REMEMBER
 *              WHEN line), so #line and --emit=lir point there. A deferred
 *              @va_rest() takes a new va_copy slot per copy.
 *   labels     a STMT_LABEL whose target.targeted is set lowers to LS_LABEL
 *              of a label created for its LabelTarget (keyed by the
 *              LabelTarget pointer, created on first use: forward gotos
 *              see it before the label is lowered); an untargeted one to
 *              nothing (unused C labels break -Wall -Werror). A targeted
 *              labelled LOOP gets that LS_LABEL immediately before its
 *              header code (before its condition / FROM / source is
 *              evaluated: jumping to it starts the loop afresh).
 *   gotos      STMT_GOTO -> the defers above, then LS_JUMP to the label of
 *              goto_.target_info. emit_c keeps writing explicit labels and
 *              gotos (never break / continue); jumping to a label in an
 *              enclosing block is plain C (no VLAs exist).
 *   for-in     TWO WEEKS [i,] x IN xs (S72), evaluated once, left to right:
 *                ARRAY_PLACE  %p := address of element 0 of the place
 *                             (lir_array_elems of its address), %n := N
 *                ARRAY_VALUE  %v := xs (an LT_AGG temp), %p := elements of
 *                             &%v (LADDR_TEMP), %n := N
 *                ARRAY_PTR    %q := xs ; [--checked: LS_CHECK LCHK_NULL %q,
 *                             span = the source] ; %p := elements of %q,
 *                             %n := N
 *                SLICE / STR  %s := xs ; %p := %s.ptr ; %n := %s.len
 *                %k := (usize 0)
 *                Lhead: branch (%k < %n) Lbody Lend
 *                Lbody: [i := %k] ; x := elem_init, where EXPR_FORIN_ELEM
 *                       is (load elem (%p + %k)) - volatile when
 *                       elem_quals has TQ_VOLATILE - or, when by_ptr, the
 *                       pointer (%p + %k) ; body ;
 *                Lcont: %k := %k + 1 ; jump Lhead
 *                Lend:
 *              %p, %n, %k are function-wide temps (%k assigned on every
 *              iteration, like a counting loop's counter). continue ->
 *              Lcont, break -> Lend; Lcont exists only when continued (the
 *              increment otherwise follows the body directly). Element
 *              accesses are in range by construction: no LS_CHECK besides
 *              the one null check. Reassigning the source variable in the
 *              body changes nothing (the snapshot is %p / %n).
 *              lower_expr(EXPR_FORIN_ELEM) returns the element LExpr bound
 *              by the innermost for-in being lowered (only elem_init
 *              contains one).
 *   assert     TRUST ME c [, m]: c lowered like an if condition; LS_BRANCH
 *              c Lok Lfail ; Lfail: [m lowered into a str value] ; LS_PANIC
 *              kind LIR_PANIC_ASSERT, msg = cond_text, value = the str (or
 *              NULL), span = cond_span (the column of the condition) ;
 *              Lok:. ALWAYS emitted, whatever -O / --checked (it is not an
 *              LS_CHECK). A DECL_STATIC_ASSERT lowers to nothing.
 *   panic      WHAT THE FUCK DID I DO WRONG [m]: [m lowered into a str
 *              value] ; LS_PANIC kind LIR_PANIC_EXPLICIT, msg NULL, value =
 *              the str (or NULL: the text "panic"), span = the statement.
 *   LS_PANIC   emit_c: value NULL -> ar_panic(kind, __FILE__, __LINE__, col,
 *              msg as a C string literal or NULL); value v (an LE_TEMP of
 *              type str or a string-literal constant) -> ar_panic_str(kind,
 *              __FILE__, __LINE__, col, msg or NULL, v.ptr, v.len) (runtime
 *              API 7). Printed (§7): "WHAT THE FUCK DID I DO WRONG:
 *              assertion failed: <cond_text>[: <m>] (file:line:col)" /
 *              "WHAT THE FUCK DID I DO WRONG: <m> (file:line:col)" /
 *              "WHAT THE FUCK DID I DO WRONG: panic (file:line:col)".
 *   statics    a STAY HERE local (sym->is_static): its LVar has is_static
 *              and init (NULL: zero; else a constant LExpr tree of exactly
 *              the forms LGlobal.init allows, M4 / M5 "globals", where an
 *              address constant may also be LADDR_LOCAL of an EARLIER
 *              static LVar of the same function). Its STMT_DECL lowers to
 *              NOTHING (no store at the declaration: it is initialised once,
 *              before main). Reads / writes / addresses are LE_LOCAL /
 *              LS_SET_LOCAL / LADDR_LOCAL as for every local. emit_c
 *              declares it among the function's locals, in locals order, as
 *              a C block-scope `static T v_x = <init>;` (zero: `= {0}` or
 *              omitted), never re-zeroes it, and spells NaN / inf
 *              initialisers the way it does for globals (a constant
 *              expression: a block-scope static needs one). Decision (e):
 *              block-scope statics rather than mangled file-scope ones, so
 *              debuggers show them inside their function.
 * DUMP (lir_dump.c): `local static i32 $calls = (i32 10)` in the locals
 *   list (no "= ..." for a zero static), `panic assert "x > 0"`,
 *   `panic assert "x > 0" %t5` / `panic explicit` / `panic explicit %t2`;
 *   defer copies, gotos (jump), labels and for-in loops are plain
 *   statements (goldens: tests/lang/m7/lir).
 * P3 NOTES (as implemented; lower_defer.c, lower.c):
 *   - An exit with no pending defer anywhere in the function emits exactly
 *     the M6 LIR (I'LL BE BACK spills its value only when some defer is
 *     pending).
 *   - Expanding the defers of an exit stops after a deferred I WON'T BE
 *     BACK or panic statement (the remaining copies would be dead code).
 *   - Temps: every copy of one STMT_DEFER after the first is rewritten to
 *     use the temps of its first copy (lower_defer.c lower_copy), so a
 *     function holds one set of temps per defer, not one per copy (clang's
 *     SROA is quadratic in function-wide locals: 200 defers x 200 exits
 *     took 25 s at -O2 with 40,200 temps, 0.7 s with 200). Those temps are
 *     assigned once per copy (the copies never overlap).
 *   - for-in ARRAY_PLACE takes the place's address with lower_place(...,
 *     access = true), so the pointers it goes through are null-checked
 *     under --checked like any access; ARRAY_VALUE reuses the temp of a
 *     call result instead of copying it.
 *   - Statics: LVar.init is lowered at the start of the function's body
 *     (every LFunc and LGlobal exists then, so `&f` and `&g` resolve);
 *     emit_c writes `static T v_x[ = init];` with the other locals, no
 *     initialiser when it is zero, and never zeroes a static on entry
 *     (deep arrays included).
 *   - LS_PANIC with a value whose message is long: the condition text
 *     goes through the a_s<k> table like a long string literal.
 */
#ifndef ARNOLDC_LIR_LIR_H
#define ARNOLDC_LIR_LIR_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "front/ast.h"
#include "front/source.h"
#include "util/arena.h"
#include "util/intern.h"
#include "util/map.h"
#include "util/strbuf.h"
#include "util/vec.h"

struct Compiler;
struct Type;

/* LIR value classes. Scalars are complete in themselves; LT_PTR and LT_AGG
 * (M4) need the sema type (`sty` on the node) for their C spelling. */
typedef enum LType {
    LT_VOID,
    LT_BOOL,
    LT_I8, LT_I16, LT_I32, LT_I64, LT_ISIZE,   /* isize: ptrdiff_t */
    LT_U8, LT_U16, LT_U32, LT_U64, LT_USIZE,   /* usize: size_t */
    LT_F32, LT_F64,
    LT_PTR,     /* any pointer (M4: sty = the TY_PTR type) */
    LT_AGG,     /* M4: [N]T wrapper struct, []T or str (sty = that type);
                   M5: also a record (struct / union) */
    LT_FN,      /* M5: a function pointer (sty = the TY_FN type) */
    LT_VA_LIST, /* M6: a va_list copy (only LE_VA_LIST, only as an argument of
                   a c_va_list extern parameter; sty = the c_va_list type) */
    LT_COUNT_
} LType;

static inline bool ltype_is_signed(LType t) { return t >= LT_I8 && t <= LT_ISIZE; }
static inline bool ltype_is_unsigned(LType t) { return t >= LT_U8 && t <= LT_USIZE; }
static inline bool ltype_is_int(LType t) { return t >= LT_I8 && t <= LT_USIZE; }
static inline bool ltype_is_float(LType t) { return t == LT_F32 || t == LT_F64; }
/* Width in bits (bool 8; isize/usize 64 on every supported target). */
static inline unsigned ltype_bits(LType t) {
    switch (t) {
    case LT_BOOL: case LT_I8: case LT_U8: return 8;
    case LT_I16: case LT_U16: return 16;
    case LT_I32: case LT_U32: case LT_F32: return 32;
    case LT_I64: case LT_U64: case LT_ISIZE: case LT_USIZE: case LT_F64: case LT_PTR: case LT_FN: return 64;
    case LT_VOID: case LT_AGG: case LT_VA_LIST: case LT_COUNT_: break;
    }
    return 0;
}
/* C spelling used by emit_c: "int32_t", "bool", "ptrdiff_t", "size_t", ... */
const char *ltype_c_name(LType t);  /* emit_c.c */
const char *ltype_name(LType t);    /* "i32", "isize", ... (lir_dump.c; also the
                                       ar_div_<name> helper suffix) */
/* The LType of a sema type (types.h): bool, every integer type and (M3)
 * f32 / f64; LT_VOID for void; M4: TY_PTR -> LT_PTR, TY_ARRAY / TY_SLICE /
 * TY_STR -> LT_AGG (top-level qualifiers ignored); M5: TY_STRUCT /
 * TY_UNION -> LT_AGG, TY_ENUM -> its base's LType, TY_FN -> LT_FN; anything
 * else (pseudo types: a sema guarantee was broken) is LT_VOID too. lower.c. */
LType ltype_of(const struct Type *t);

typedef uint32_t LTempId;   /* 1-based within a function; 0 = none */
typedef uint32_t LLocalId;  /* index into LFunc.locals */
typedef uint32_t LLabelId;  /* 1-based within a function */
typedef uint32_t LGlobalId; /* M3: index into LProgram.globals (== the
                               Symbol.index of its SYM_GLOBAL / SYM_CONST) */

typedef struct LExpr LExpr;

typedef enum LExprKind {
    LE_INT,     /* imm: integer constant (bits, interpreted per type) */
    LE_TEMP,    /* temp */
    LE_LOCAL,   /* local (reads a local/param) */
    LE_UNARY,   /* un: pure operator */
    LE_BINARY,  /* bin: pure operator; division/modulo/shift lower to the
                   ar_* helpers in emit_c, comparisons and BIN_LAND/BIN_LOR
                   yield LT_BOOL. `type` is the RESULT type; for + - * / %
                   both operands have that type too. Operands of comparisons
                   and logical operators share one integer type (LAND/LOR:
                   any integer or bool; nonzero = true). */
    LE_CONV,    /* conv: value conversion of conv.a to `type` (integer/bool
                   to integer: C modulo conversion; to bool: != 0). M1 uses
                   it for bool -> i32 (comparison and logical results).
                   M3: float -> integer SATURATES (ar_f2i_*, NaN -> 0);
                   integer -> float and f64 -> f32 round to nearest; f32 ->
                   f64 is exact; never bool <-> float. */
    /* M3 */
    LE_FLOAT,   /* fimm: float constant of type LT_F32 / LT_F64 (an f32
                   value is exactly representable as float) */
    LE_GLOBAL,  /* global: reads a global variable (LProgram.globals) */
    /* M4 (pure: no effect; LE_LOAD may fault on a bad pointer under
     * --unchecked, which ends the program through the SIGSEGV handler) */
    LE_ADDR,        /* addr: &local / &global / &temp (LT_PTR) */
    LE_ARRAY_ELEMS, /* un.a: *[N]T -> *T, the first element (C: p->a) */
    LE_PTR_ADD,     /* ptr_add: p + i / p - i (LT_PTR; i any integer LType,
                       counted in elements) */
    LE_LOAD,        /* load: *p (type = the pointee's LType, aggregates
                       included: a struct copy) */
    LE_FIELD,       /* field: .ptr / .len of a slice or str VALUE (LT_AGG
                       operand; result LT_PTR / LT_USIZE) */
    LE_MAKE_SLICE,  /* make_slice: {ptr, len} -> a []T or str value (LT_AGG) */
    LE_ZERO,        /* the zero value of `sty` (null, empty slice / str,
                       all-zero array; scalars may use LE_INT / LE_FLOAT) */
    LE_STRLIT,      /* strlit: a string literal as str (LT_AGG, sty str),
                       *const u8 (LT_PTR) or [N]u8 (LT_AGG, NUL-padded) */
    LE_ARRAY_LIT,   /* array_lit: an array value from its elements (LT_AGG,
                       sty [N]T; elems may be fewer than N: the rest are
                       zero) */
    /* M5 */
    LE_FIELD_ADDR,  /* field_addr: the address of a record field (LT_PTR, sty
                       *F with the record pointee's qualifiers) from the
                       address p of the record (C: &(p)->f_<name>) */
    LE_RECORD_LIT,  /* record_lit: a record value from (field, value) inits
                       (LT_AGG, sty the record; missing fields zero) */
    LE_FUNC,        /* func: a function as a value (LT_FN, sty its fn type;
                       C: its mangled name; M6: an extern's / export's c_name) */
    /* M6 */
    LE_VA_LIST      /* va_list: the va_list copy `a_va<slot>` (LT_VA_LIST),
                       only as an LS_CALL argument (M6 contract "variadic
                       bodies") */
} LExprKind;

/* M4: what LE_ADDR takes the address of. */
typedef enum LAddrBase { LADDR_LOCAL, LADDR_GLOBAL, LADDR_TEMP } LAddrBase;
/* M4: LE_FIELD selectors. M5: LFIELD_RECORD, a field of a record VALUE
 * (field.rfield; the result has the field's LType and sty). */
typedef enum LFieldKind { LFIELD_PTR, LFIELD_LEN, LFIELD_RECORD } LFieldKind;

struct Field; /* sema/types.h */

/* M5: one initialiser of an LE_RECORD_LIT. */
typedef struct LRecordInit {
    const struct Field *field; /* a field of the literal's record (a direct
                                  member; an anonymous member's value is a
                                  nested LE_RECORD_LIT), or a LEAF field
                                  inside an anonymous member (named literals);
                                  emit_c writes `.f_<leaf name> = value` */
    LExpr *value;              /* pure, of the field's LType / sty */
} LRecordInit;

struct LExpr {
    LExprKind kind;
    LType type;
    const struct Type *sty; /* M4: the sema type of the value; REQUIRED for
                        LT_PTR and LT_AGG (never top-level qualified), NULL
                        allowed for scalars (the M1-M3 constructors leave it
                        NULL) */
    uint32_t depth;  /* height of this tree: 1 for a leaf, set by the lir_*
                        constructors below (0 in a hand-zeroed node). Lowering
                        spills any expression taller than LIR_MAX_EXPR_DEPTH
                        into a temp, so the emitted C never nests deeper than
                        C compilers accept (clang: 256 brackets). */
    union {
        uint64_t imm;
        double fimm;     /* M3: LE_FLOAT */
        LGlobalId global;/* M3: LE_GLOBAL */
        LTempId temp;
        LLocalId local;
        struct { UnaryOp op; LExpr *a; } un;
        struct {
            BinOp op;
            LExpr *a;
            LExpr *b;
            Span span;  /* M2: the operator's source span (none if unknown):
                           the panic position of BIN_DIV / BIN_MOD */
        } bin;
        struct { LExpr *a; } conv;
        /* M4 */
        struct { LAddrBase base; uint32_t id; } addr;       /* LLocalId / LGlobalId / LTempId */
        struct { LExpr *p; LExpr *i; bool sub; bool nullable; } ptr_add; /* p + i, or p - i
                                    when sub. nullable (P3): p may be null with
                                    i == 0 (a slice's buffer); emit_c then adds
                                    only a nonzero i, since even null + 0 is
                                    undefined in C (UBSan pointer-overflow) */
        struct { LExpr *p; bool volatile_; bool unaligned; } load; /* M5: unaligned (see
                                    "unaligned" in the M5 contract) */
        struct { LExpr *agg; LFieldKind which; const struct Field *rfield; } field; /* M5:
                                    rfield for LFIELD_RECORD */
        struct { LExpr *ptr; LExpr *len; } make_slice;      /* len: LT_USIZE */
        struct { StrId bytes; size_t len; } strlit;         /* decoded bytes (interned) */
        struct { LExpr **elems; /* vec */ } array_lit;
        /* M5 */
        struct {
            LExpr *p;                  /* LT_PTR to the record (sty *R, maybe
                                          qualified pointee) */
            const struct Field *field; /* the LEAF field (anonymous members
                                          flattened, C11) */
            uint64_t offset;           /* of the field from the start of *p */
            bool unaligned;            /* *p is (inside) an @packed record */
        } field_addr;
        struct { LRecordInit *inits; /* vec, field declaration order */ } record_lit;
        struct { const struct LFunc *fn; } func;
        /* M6 */
        struct { uint32_t slot; } va;        /* LE_VA_LIST (not named va_list:
                                               <stdarg.h> names) */
    };
};

/* M4: array literals with more elements than this are built element by
 * element in a temp instead of one LE_ARRAY_LIT (C compilers handle long
 * initialiser lists, but the emitted line stays bounded). */
#define LIR_MAX_ARRAY_LIT 256u

/* Tallest pure LExpr tree lowering hands to emit_c (lower_expr spills a
 * taller one into a temp; emit_c writes at most 3 bracket levels per node). */
#define LIR_MAX_EXPR_DEPTH 24u

static inline uint32_t lir_depth_of(const LExpr *e) { return e ? e->depth : 0; }

/* Output stream of the print statements (0 = stdout, so zeroed LStmts keep
 * the M1 meaning). */
typedef enum LPrintStream { LPRINT_STDOUT = 0, LPRINT_STDERR = 1 } LPrintStream;

typedef enum LStmtKind {
    /* emit_c prints to stdout through the runtime's ar_print_* shorthands
     * (arnold_rt_api.h: ar_write_*(AR_STREAM_STDOUT, ...)) and to stderr
     * through ar_write_*(AR_STREAM_STDERR, ...). */
    LS_PRINT_STR,     /* print_str: ar_print_str / ar_write_str(stream, bytes, len) */
    LS_PRINT_INT,     /* print_int: *_i64 / *_u64 by value->type (signed /
                         unsigned); LT_BOOL prints 1/0 */
    LS_PRINT_NEWLINE, /* print_nl: ar_print_newline / ar_write_newline(stream) */
    LS_RETURN,        /* ret: value NULL for void */
    LS_SET_TEMP,      /* set_temp: temp := value. Each temp is assigned once,
                         except the result temp of a short-circuit && / ||
                         or a ternary (M2), assigned once on each path to
                         its join label, and (M3) the loop-control temps of
                         a counting loop (trip count, counter), assigned on
                         every iteration (M7: also a for-in's counter, and
                         the temps the copies of one defer share, assigned
                         once per copy). Temps are function-wide,
                         zero-initialised C locals, so this is safe. */
    LS_SET_LOCAL,     /* set_local: local := value */
    LS_CALL,          /* call: [dst :=] callee(args...); dst 0 = no result kept.
                         args are pure LExprs, evaluated left to right; arg
                         count == callee->nparams */
    LS_READ_INT,      /* read_int: dst := ar_read_int(file, line, col); dst 0 =
                         read and discard */
    LS_LABEL,         /* label (must be the target of some jump/branch) */
    LS_JUMP,          /* label: goto */
    LS_BRANCH,        /* branch: if (cond) goto if_true; else goto if_false;
                         cond: any integer or bool LExpr, nonzero = true */
    LS_PANIC,         /* panic: ar_panic(kind, file, line, col, msg); M3: the
                         runtime zero step of a counting loop
                         (AR_PANIC_ZERO_STEP, msg NULL, span = the BY
                         expression) */
    /* M3 */
    LS_PRINT_FLOAT,   /* print_float: ar_print_f32 / ar_print_f64 or
                         ar_write_f32 / ar_write_f64(stream, ...) by
                         value->type (shortest round-trip, §4.11) */
    LS_SET_GLOBAL,    /* set_global: global := value (value of the global's type) */
    LS_SWITCH,        /* sw: jump to the label of the LCase whose value equals
                         `value` (an integer or bool LExpr), else to
                         default_label (always set: the end label when the
                         switch has no default). Case values are distinct.
                         emit_c: `switch ((<int type>)v) { case K: goto L; ...
                         default: goto Ld; }` - every arm is a goto; a bool
                         value is cast to int (gcc -Wswitch-bool) */
    LS_EXIT,          /* exit_: ar_exit(code); code is an LT_I32 LExpr */
    /* M4 */
    LS_STORE,         /* store: *ptr = value (value of the pointee's LType,
                         aggregates included); volatile_ informational */
    LS_CHECK,         /* check: a run-time check, created ONLY by
                         lower_checks.c and only under --checked; panics or
                         falls through (span: the operator, §7) */
    LS_ALLOC,         /* alloc: dst := zeroed heap memory for count elements
                         of elem (count NULL: one); out of memory, a
                         negative count or a size overflow panics
                         (AR_PANIC_OOM); dst is an LT_PTR temp (sty *elem) */
    LS_FREE,          /* free_: ar_free(ptr) (null is a no-op) */
    LS_PRINT_PTR,     /* print_ptr: ar_write_ptr(stream, value): "0x" + lowercase
                         hex, "0x0" for null */
    LS_PRINT_BYTES,   /* print_bytes: the bytes of a str VALUE (LT_AGG, sty
                         str), embedded NULs included */
    /* M6 (variadic definitions, contract "variadic bodies") */
    LS_VA_START,      /* va_start(a_ap, <last fixed parameter>) */
    LS_VA_END,        /* va_end(a_ap) */
    LS_VA_ARG,        /* va_arg: dst := va_arg(a_ap, T), T = the temp's type
                         (its sty spelling for c_* / pointers / records) */
    LS_VA_COPY,       /* va_copy: va_copy(a_va<slot>, a_ap) */
    LS_VA_END_COPY    /* va_copy: va_end(a_va<slot>) */
    /* M5: no new statement kinds (indirect calls are LS_CALL with
     * callee_value, the null-function check is LS_CHECK LCHK_FN) */
} LStmtKind;

/* M4: LS_CHECK kinds (emit_c calls the matching ar_chk_* helper of
 * arnold_rt_api.h). */
typedef enum LCheckKind {
    LCHK_INDEX,       /* 0 <= a < c (a: the index, any integer LType; a
                         negative signed index fails), c: LT_USIZE length */
    LCHK_SLICE,       /* 0 <= a <= b <= c (a lo, b hi: any integer LTypes) */
    LCHK_NULL,        /* a != null (a: LT_PTR) */
    LCHK_FN           /* M5: a != null (a: LT_FN, an indirect callee):
                         ar_chk_fn, panic "null function call" */
} LCheckKind;

/* LS_PANIC kinds lowering creates: the AR_PANIC_* values of
 * runtime/arnold_rt_api.h (the compiler does not include that header).
 * M4 checks are LS_CHECK, not LS_PANIC; their panic kinds (AR_PANIC_BOUNDS,
 * AR_PANIC_SLICE, AR_PANIC_NULL, AR_PANIC_OOM) are chosen by the runtime
 * helpers. */
#define LIR_PANIC_ZERO_STEP 7 /* AR_PANIC_ZERO_STEP */
/* M7 (contract "M7": assert, panic) */
#define LIR_PANIC_EXPLICIT 0  /* AR_PANIC_EXPLICIT: the panic statement */
#define LIR_PANIC_ASSERT 5    /* AR_PANIC_ASSERT: a failed TRUST ME */

/* M3: one entry of an LS_SWITCH jump table. */
typedef struct LCase {
    uint64_t value;   /* the case constant in ExprConst.bits form at the
                         switch value's LType */
    LLabelId target;
} LCase;

typedef struct LFunc LFunc;

typedef struct LStmt {
    LStmtKind kind;
    Span span;        /* source position, emitted as #line */
    union {
        struct { StrId bytes; size_t len; LPrintStream stream; } print_str;
        struct { LExpr *value; LPrintStream stream; } print_int;
        struct { LPrintStream stream; } print_nl;
        struct { LExpr *value; } ret;
        struct { LTempId dst; LExpr *value; } set_temp;
        struct { LLocalId dst; LExpr *value; } set_local;
        struct {
            LTempId dst;
            const LFunc *callee;  /* NULL for an indirect call (M5) */
            LExpr **args;         /* vec */
            LExpr *callee_value;  /* M5: indirect call: the LT_FN value to call
                                     (pure; evaluated before args, see the M5
                                     contract); NULL for a direct call */
        } call;
        struct { LTempId dst; } read_int;
        LLabelId label;
        struct { LExpr *cond; LLabelId if_true; LLabelId if_false; } branch;
        struct {
            int kind;     /* AR_PANIC_* (LIR_PANIC_*) */
            StrId msg;    /* constant text or NULL; M7: the condition text
                             of a failed TRUST ME (LIR_PANIC_ASSERT) */
            LExpr *value; /* M7: a str-typed run-time message (an LE_TEMP of
                             type str, or a string-literal constant) or
                             NULL; emit_c: ar_panic_str (contract "M7") */
        } panic;
        /* M3 */
        struct { LExpr *value; LPrintStream stream; } print_float;
        struct { LGlobalId dst; LExpr *value; } set_global;
        struct { LExpr *value; LCase *cases; /* vec */ LLabelId default_label; } sw;
        struct { LExpr *code; } exit_;
        /* M4 */
        struct { LExpr *ptr; LExpr *value; bool volatile_; bool unaligned; } store; /* M5: unaligned */
        struct { LCheckKind kind; LExpr *a; LExpr *b; LExpr *c; } check;
        struct { LTempId dst; const struct Type *elem; LExpr *count; /* NULL: one */ } alloc;
        struct { LExpr *ptr; } free_;
        struct { LExpr *value; LPrintStream stream; } print_ptr;
        struct { LExpr *value; LPrintStream stream; } print_bytes;
        /* M6 */
        struct {
            LTempId dst;      /* LS_VA_ARG */
            uint32_t slot;    /* LS_VA_COPY / LS_VA_END_COPY */
        } va;                 /* every LS_VA_* (not va_arg / va_copy: those
                                 are <stdarg.h> macros) */
    };
} LStmt;

/* M6: linkage of a function or global (contract "names"). */
typedef enum LLinkage {
    LLINK_STATIC = 0, /* defined here, `static`, mangled */
    LLINK_EXPORT,     /* @export function: external, AR_EXPORT, c_name */
    LLINK_EXTERN      /* extern function / variable: declared only, c_name */
} LLinkage;

/* M3: a global variable or constant (see "globals" in the M3 contract). */
typedef struct LGlobal {
    StrId name;       /* source name (mangled by emit_c like a module-level
                         name, so it can never clash with a function, a
                         local or a runtime symbol) */
    LType type;
    const struct Type *sty; /* M4: the UNQUALIFIED declared type; required for
                         LT_PTR / LT_AGG */
    uint8_t quals;    /* M4: TQ_* of the declared global (emit_c: `volatile`
                         kept, `const` dropped) */
    LExpr *init;      /* NULL: zero; else an LE_INT / LE_FLOAT of `type`
                         (M4: a constant tree, see "globals" in the M4
                         contract) */
    Span span;        /* the declaration */
    bool is_const;    /* IT CAN'T BE BARGAINED WITH: never referenced by LIR (folded) */
    uint32_t align;   /* M5: @align(n) (_Alignas(n)); 0: natural */
    /* M6 */
    const char *module_path; /* mangling path of the declaring module ("") */
    LLinkage linkage; /* LLINK_STATIC, or LLINK_EXTERN for an extern variable
                         (init NULL; `extern T c_name;`) */
    StrId c_name;     /* LLINK_EXTERN: the C symbol; NULL otherwise */
} LGlobal;

typedef struct LVar {
    StrId name;       /* source name */
    LType type;
    const struct Type *sty; /* M4: the UNQUALIFIED declared type
                         (type_unqual(Symbol.type)); required for LT_PTR /
                         LT_AGG; set after lir_add_local (lower.c) */
    uint8_t quals;    /* M4: TQ_* of the declared object (`const T` / `volatile
                         T` variable or parameter): emit_c declares a volatile
                         one `volatile`, never `const` (C locals are assigned
                         after their declaration; sema enforces const) */
    Span span;
    bool is_param;
    uint32_t dup;     /* 0: first local of this name in the function, emitted
                         as v_<name> (mangle_local); k > 0: the (k+1)-th
                         (block-scoped redeclaration in a sibling block),
                         emitted as a_l<id>_<name>. Set by lir_add_local. */
    uint32_t align;   /* M5: @align(n) on the local (_Alignas(n)); 0: natural.
                         Set after lir_add_local, like sty */
    /* M7 (contract "statics"): set after lir_add_local, like sty */
    bool is_static;   /* STAY HERE: a C block-scope static (never a param) */
    LExpr *init;      /* is_static: its constant initialiser (forms of
                         LGlobal.init), NULL for zero; NULL otherwise */
} LVar;

struct LFunc {
    StrId name;       /* source name; NULL for main */
    bool is_main;     /* IT'S SHOWTIME (M4: nparams 1 when it takes
                         `args: []str`; emit_c's C main passes ar_args()) */
    LType ret;        /* LT_VOID for main in M0 */
    const struct Type *ret_sty; /* M4: sig->ret when ret is LT_PTR / LT_AGG */
    Span span;
    LVar *locals;     /* vec: params first (is_param), then locals */
    Map local_names;  /* lir_add_local: StrId -> uint32_t * count of locals with
                         that name so far (O(1) LVar.dup; arena == NULL until
                         the first local) */
    size_t nparams;
    LType *temp_types;/* vec indexed by LTempId; slot 0 unused */
    const struct Type **temp_stys; /* M4: vec parallel to temp_types (sema type
                         of LT_PTR / LT_AGG temps, else NULL); filled by
                         lir_new_temp / lir_new_temp_sty */
    uint32_t nlabels;
    LStmt **body;     /* vec */
    /* M6 */
    const char *module_path; /* mangling path of the declaring module ("") */
    LLinkage linkage; /* LLINK_EXTERN: no body, no locals */
    StrId c_name;     /* LLINK_EXPORT / LLINK_EXTERN: the C symbol */
    const struct FuncSig *sig; /* the sema signature (exact parameter and
                         result types for prototypes; c_* spellings) */
    bool variadic;    /* a final `...` (sig->variadic) */
    bool uses_va;     /* the body uses @va_arg / @va_rest: `va_list a_ap`,
                         LS_VA_START / LS_VA_END */
    uint32_t nva_copies; /* va_list copy slots a_va0 .. a_va<n-1> */
    StrId *links;     /* LLINK_EXTERN: @link libraries of its declarations */
    /* M9 (decision (b); lir.h "M9") */
    bool inline_;     /* @inline: C `inline` (static inline, or an export's
                         inline external definition) */
    bool noreturn;    /* @noreturn: C `_Noreturn`; LLINK_EXTERN: some
                         declaration of the C symbol says so. A body ends in
                         an LS_PANIC instead of the fall-off LS_RETURN */
};

typedef struct LProgram {
    const SourceFile *src;   /* main source (for #line file names) */
    const char *module_path; /* mangling module path of the main file ("" in M0) */
    LFunc **funcs;           /* vec, in source order (main included) */
    LFunc *main;             /* NULL if there is no IT'S SHOWTIME */
    LFunc *legacy_entry;     /* no IT'S SHOWTIME: the method `main` the C main
                                calls (with 0 for every parameter), from
                                AstModule.legacy_entry; NULL otherwise */
    StrId load_failure;      /* AstModule.load_failure (--std=t1): the C main
                                panics with it (AR_PANIC_LEGACY_LOAD) before
                                calling anything; NULL otherwise */
    Span load_failure_span;
    LGlobal *globals;        /* M3: vec, AstModule.globals order (LGlobalId) */
    const struct Type **sizeof_types; /* M4 (P3): vec, the distinct types of every
                                PUMPING IRON lowering folded, in first-use order;
                                emit_types.c asserts sizeof == Type.size for each */
    const struct Type **layout_types; /* M5: vec, the distinct types of every
                                @align_of / @offset_of lowering folded, in
                                first-use order (emit_types.c asserts their
                                _Alignof / offsetof; records also get their
                                sizeof and every field offset asserted) */
    /* M6 */
    const AstProgram *ast;   /* the program it was lowered from (NULL for a
                                hand-built LProgram) */
    bool emit_c_main;        /* write the C `main` (false only with -c and
                                without --main); lowering sets it from the
                                options (P3: emit_c must treat a zeroed
                                hand-built LProgram as M5 did) */
    StrId *link_libs;        /* vec: @link libraries, deduped, first-seen
                                order (contract "linking") */
} LProgram;

/* ---- construction helpers (inline so every phase can build LIR) ---------- */

static inline LExpr *lir_int(Arena *a, LType t, uint64_t bits) {
    LExpr *e = ARENA_NEW(a, LExpr);
    e->kind = LE_INT;
    e->type = t;
    e->depth = 1;
    e->imm = bits;
    return e;
}
/* M3: a float constant of type t (LT_F32 / LT_F64). */
static inline LExpr *lir_float(Arena *a, LType t, double v) {
    LExpr *e = ARENA_NEW(a, LExpr);
    e->kind = LE_FLOAT;
    e->type = t;
    e->depth = 1;
    e->fimm = v;
    return e;
}
/* M3: a read of global g (type taken from the program's table). */
static inline LExpr *lir_global(Arena *a, const LProgram *p, LGlobalId g) {
    LExpr *e = ARENA_NEW(a, LExpr);
    e->kind = LE_GLOBAL;
    e->type = p->globals[g].type;
    e->depth = 1;
    e->global = g;
    return e;
}
static inline LStmt *lir_stmt(Arena *a, LFunc *f, LStmtKind kind, Span span) {
    LStmt *s = ARENA_NEW(a, LStmt);
    s->kind = kind;
    s->span = span;
    vec_push(a, f->body, s);
    return s;
}
static inline LTempId lir_new_temp(Arena *a, LFunc *f, LType t) {
    if (vec_len(f->temp_types) == 0) {
        const struct Type *none = NULL;
        vec_push(a, f->temp_types, LT_VOID); /* slot 0 */
        vec_push(a, f->temp_stys, none);
    }
    vec_push(a, f->temp_types, t);
    {
        const struct Type *none = NULL;
        vec_push(a, f->temp_stys, none);
    }
    return (LTempId)(vec_len(f->temp_types) - 1);
}
/* M4: a temp of LType t with sema type sty (required for LT_PTR / LT_AGG). */
static inline LTempId lir_new_temp_sty(Arena *a, LFunc *f, LType t, const struct Type *sty) {
    LTempId id = lir_new_temp(a, f, t);
    f->temp_stys[id] = sty;
    return id;
}
static inline LLabelId lir_new_label(LFunc *f) { return ++f->nlabels; }

/* Append a local (params first, in order: also bump f->nparams yourself or
 * set it after adding them). Returns its LLocalId (== index in f->locals).
 * Computes LVar.dup by name (interned pointers) so two block-scoped `x`
 * get distinct C names; a per-function name -> count map keeps this O(1),
 * so a function with n locals lowers in O(n). */
static inline LLocalId lir_add_local(Arena *a, LFunc *f, StrId name, LType t, Span span, bool is_param) {
    LVar v;
    uint32_t *count;
    memset(&v, 0, sizeof v); /* sty, quals, align: set by the caller */
    if (!f->local_names.arena) map_init(&f->local_names, a);
    count = (uint32_t *)map_get(&f->local_names, name);
    if (!count) {
        count = ARENA_NEW(a, uint32_t);
        *count = 0;
        map_put(&f->local_names, name, count);
    }
    v.name = name;
    v.type = t;
    v.span = span;
    v.is_param = is_param;
    v.dup = (*count)++;
    vec_push(a, f->locals, v);
    return (LLocalId)(vec_len(f->locals) - 1);
}

static inline LExpr *lir_temp(Arena *a, const LFunc *f, LTempId t) {
    LExpr *e = ARENA_NEW(a, LExpr);
    e->kind = LE_TEMP;
    e->type = f->temp_types[t];
    e->sty = t < vec_len(f->temp_stys) ? f->temp_stys[t] : NULL;
    e->depth = 1;
    e->temp = t;
    return e;
}
static inline LExpr *lir_local(Arena *a, const LFunc *f, LLocalId id) {
    LExpr *e = ARENA_NEW(a, LExpr);
    e->kind = LE_LOCAL;
    e->type = f->locals[id].type;
    e->sty = f->locals[id].sty; /* M4: unqualified (LVar.sty) */
    e->depth = 1;
    e->local = id;
    return e;
}
static inline LExpr *lir_binary(Arena *a, BinOp op, LType result, LExpr *x, LExpr *y) {
    LExpr *e = ARENA_NEW(a, LExpr);
    e->kind = LE_BINARY;
    e->type = result;
    e->depth = 1 + (lir_depth_of(x) > lir_depth_of(y) ? lir_depth_of(x) : lir_depth_of(y));
    e->bin.op = op;
    e->bin.a = x;
    e->bin.b = y;
    return e;
}
/* A binary LExpr that remembers its operator span (M2: required for
 * BIN_DIV / BIN_MOD so the panic reports the column). */
static inline LExpr *lir_binary_at(Arena *a, BinOp op, LType result, LExpr *x, LExpr *y, Span op_span) {
    LExpr *e = lir_binary(a, op, result, x, y);
    e->bin.span = op_span;
    return e;
}
static inline LExpr *lir_unary(Arena *a, UnaryOp op, LType t, LExpr *x) {
    LExpr *e = ARENA_NEW(a, LExpr);
    e->kind = LE_UNARY;
    e->type = t;
    e->depth = 1 + lir_depth_of(x);
    e->un.op = op;
    e->un.a = x;
    return e;
}
static inline LExpr *lir_conv(Arena *a, LType to, LExpr *x) {
    LExpr *e = ARENA_NEW(a, LExpr);
    e->kind = LE_CONV;
    e->type = to;
    e->depth = 1 + lir_depth_of(x);
    e->conv.a = x;
    return e;
}

/* ---- M4 constructors (every one sets type, sty and depth) ---------------- */
static inline LExpr *lir_new_m4(Arena *a, LExprKind kind, LType t, const struct Type *sty, uint32_t depth) {
    LExpr *e = ARENA_NEW(a, LExpr);
    e->kind = kind;
    e->type = t;
    e->sty = sty;
    e->depth = depth;
    return e;
}
static inline uint32_t lir_depth_max(const LExpr *x, const LExpr *y) {
    return lir_depth_of(x) > lir_depth_of(y) ? lir_depth_of(x) : lir_depth_of(y);
}
/* &local / &global / &temp; ptr_sty = the pointer type (*T). */
static inline LExpr *lir_addr(Arena *a, LAddrBase base, uint32_t id, const struct Type *ptr_sty) {
    LExpr *e = lir_new_m4(a, LE_ADDR, LT_PTR, ptr_sty, 1);
    e->addr.base = base;
    e->addr.id = id;
    return e;
}
/* p: *[N]T -> *T; ptr_sty = *T. */
static inline LExpr *lir_array_elems(Arena *a, LExpr *p, const struct Type *ptr_sty) {
    LExpr *e = lir_new_m4(a, LE_ARRAY_ELEMS, LT_PTR, ptr_sty, 1 + lir_depth_of(p));
    e->un.op = UN_NONE;
    e->un.a = p;
    return e;
}
/* p + i (sub: p - i); the result has p's type. */
static inline LExpr *lir_ptr_add(Arena *a, LExpr *p, LExpr *i, bool sub) {
    LExpr *e = lir_new_m4(a, LE_PTR_ADD, LT_PTR, p ? p->sty : NULL, 1 + lir_depth_max(p, i));
    e->ptr_add.p = p;
    e->ptr_add.i = i;
    e->ptr_add.sub = sub;
    return e;
}
/* *p; t / sty = the pointee's LType and unqualified sema type. */
static inline LExpr *lir_load(Arena *a, LExpr *p, LType t, const struct Type *sty, bool volatile_) {
    LExpr *e = lir_new_m4(a, LE_LOAD, t, sty, 1 + lir_depth_of(p));
    e->load.p = p;
    e->load.volatile_ = volatile_;
    return e;
}
/* .ptr (ptr_sty = *T or *const u8) / .len (LT_USIZE, ptr_sty ignored) of a
 * slice or str value. */
static inline LExpr *lir_field(Arena *a, LExpr *agg, LFieldKind which, const struct Type *ptr_sty) {
    LExpr *e = lir_new_m4(a, LE_FIELD, which == LFIELD_PTR ? LT_PTR : LT_USIZE, which == LFIELD_PTR ? ptr_sty : NULL,
                          1 + lir_depth_of(agg));
    e->field.agg = agg;
    e->field.which = which;
    return e;
}
/* {ptr, len} as a value of slice / str type sty (len: LT_USIZE). */
static inline LExpr *lir_make_slice(Arena *a, LExpr *ptr, LExpr *len, const struct Type *sty) {
    LExpr *e = lir_new_m4(a, LE_MAKE_SLICE, LT_AGG, sty, 1 + lir_depth_max(ptr, len));
    e->make_slice.ptr = ptr;
    e->make_slice.len = len;
    return e;
}
/* The zero value of sty (t = ltype_of(sty)). */
static inline LExpr *lir_zero(Arena *a, LType t, const struct Type *sty) { return lir_new_m4(a, LE_ZERO, t, sty, 1); }
/* A string literal at sty: str (LT_AGG), *const u8 (LT_PTR) or [N]u8
 * (LT_AGG). */
static inline LExpr *lir_strlit(Arena *a, LType t, const struct Type *sty, StrId bytes, size_t len) {
    LExpr *e = lir_new_m4(a, LE_STRLIT, t, sty, 1);
    e->strlit.bytes = bytes;
    e->strlit.len = len;
    return e;
}
/* An array value of type sty from elems (a vec, at most N elements). */
static inline LExpr *lir_array_lit(Arena *a, const struct Type *sty, LExpr **elems) {
    uint32_t d = 0;
    size_t i;
    LExpr *e;
    for (i = 0; i < vec_len(elems); i++)
        if (lir_depth_of(elems[i]) > d) d = lir_depth_of(elems[i]);
    e = lir_new_m4(a, LE_ARRAY_LIT, LT_AGG, sty, 1 + d);
    e->array_lit.elems = elems;
    return e;
}

/* ---- M5 constructors ------------------------------------------------------ */
/* &(p)->field; ptr_sty = *F (qualifiers of p's pointee carried); offset of
 * the (leaf) field from the start of *p. */
static inline LExpr *lir_field_addr(Arena *a, LExpr *p, const struct Field *field, uint64_t offset,
                                    const struct Type *ptr_sty, bool unaligned) {
    LExpr *e = lir_new_m4(a, LE_FIELD_ADDR, LT_PTR, ptr_sty, 1 + lir_depth_of(p));
    e->field_addr.p = p;
    e->field_addr.field = field;
    e->field_addr.offset = offset;
    e->field_addr.unaligned = unaligned;
    return e;
}
/* (agg).field of a record VALUE; t / sty = the field's LType and type. */
static inline LExpr *lir_record_field(Arena *a, LExpr *agg, const struct Field *field, LType t,
                                      const struct Type *sty) {
    LExpr *e = lir_new_m4(a, LE_FIELD, t, sty, 1 + lir_depth_of(agg));
    e->field.agg = agg;
    e->field.which = LFIELD_RECORD;
    e->field.rfield = field;
    return e;
}
/* A record value of type sty from inits (a vec, field declaration order). */
static inline LExpr *lir_record_lit(Arena *a, const struct Type *sty, LRecordInit *inits) {
    uint32_t d = 0;
    size_t i;
    LExpr *e;
    for (i = 0; i < vec_len(inits); i++)
        if (lir_depth_of(inits[i].value) > d) d = lir_depth_of(inits[i].value);
    e = lir_new_m4(a, LE_RECORD_LIT, LT_AGG, sty, 1 + d);
    e->record_lit.inits = inits;
    return e;
}
/* The function fn as a value of fn type fn_sty. */
static inline LExpr *lir_func(Arena *a, const struct LFunc *fn, const struct Type *fn_sty) {
    LExpr *e = lir_new_m4(a, LE_FUNC, LT_FN, fn_sty, 1);
    e->func.fn = fn;
    return e;
}

/* Lower a module that passed sema_check (see the contract above). Never
 * NULL; reports E0199 for constructs not lowered yet in this milestone
 * (M2+ node kinds). lower.c. */
LProgram *lower_program(struct Compiler *c, const AstModule *m);
/* M6: lower a whole program that passed sema_check_program (contract "M6").
 * Until P3 lands it, a one-module program is lowered through lower_program
 * and a larger one reports E0199. lower.c. */
LProgram *lower_program_ast(struct Compiler *c, const AstProgram *p);

/* --emit=lir (lir_dump.c), deterministic text, e.g.
 *     func main() void
 *       print_str "hello world"   ; 2:1
 *       print_newline             ; 2:1
 *       return
 */
void lir_dump(const LProgram *p, StrBuf *out);

#endif
