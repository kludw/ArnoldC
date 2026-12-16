# legacy_interp ("I'LL BE BACK")

An interpreter for **ArnoldC 1.x**, the original JVM language, written in
ArnoldC 2. It is one of the M9 dogfood programs (decision (d1) in
[docs/MIGRATION.md](../../docs/MIGRATION.md)): a real program of well over
500 lines that shows the language can carry one. It has a lexer, a
longest-match phrase recogniser, a recursive-descent parser that builds a
tagged-union tree (`enum` + anonymous union + record) in a `std/arena`, a
resolver with `std/map` symbol tables, a replay of the 1.x JVM class
verifier, and a tree-walking evaluator. It also uses `std/vec`, `std/str`,
`std/io`, `std/fs` and `std/mem`.

```text
legacy_interp [--check | --ast] FILE.arnoldc
```

legacy_interp runs a 1.x program exactly as `arnoldc --std=t1 FILE && ./FILE`
does. The program reads its input from stdin. You get the same stdout, the
same exit status, the same compile errors (code and position) and the same
run-time failures. Two options change what it does:

| Option | Effect |
|---|---|
| `--check` | Only checks the program: prints nothing and exits 0, or reports the errors and exits 1. |
| `--ast` | Prints the resolved tree instead of running the program (see below). |

Exit status:

- **0, or the program's own status:** the program ran. A 1.x program exits
  1 after a division by zero, bad input to the read-int, or a stack
  overflow, and also when 1.x itself could not have run it.
- **1:** a compile error, or a FILE that cannot be read. Errors are
  reported in the compiler's format:

  ```text
  tests/legacy/arithmetic/detect_duplicate_variable_declarations.arnoldc:4:20: error[E0201]: DUPLICATE VARIABLE: VAR
  prog.arnoldc:2:6: error[E0006]: unexpected character `?`
  legacy_interp: missing.arnoldc: No such file or directory
  ```

- **2:** a usage error.

## The 1.x language it runs

1.x has 32 phrases, int variables, a `GET TO THE CHOPPER` chain instead of
expressions, if/else, while, methods with parameters and return values,
printing and reading ints. This program is the kind it runs. The compiler
runs it the same way:

```arnoldc
IT'S SHOWTIME
HEY CHRISTMAS TREE n
YOU SET US UP 6
HEY CHRISTMAS TREE result
YOU SET US UP 0
GET YOUR ASS TO MARS result
DO IT NOW factorial n
TALK TO THE HAND result
TALK TO THE HAND 100000
YOU HAVE BEEN TERMINATED

LISTEN TO ME VERY CAREFULLY factorial
I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE n
GIVE THESE PEOPLE AIR
HEY CHRISTMAS TREE rest
YOU SET US UP 1
HEY CHRISTMAS TREE more
YOU SET US UP 0
GET TO THE CHOPPER more
HERE IS MY INVITATION n
LET OFF SOME STEAM BENNET 1
ENOUGH TALK
BECAUSE I'M GOING TO SAY PLEASE more
GET TO THE CHOPPER more
HERE IS MY INVITATION n
GET DOWN 1
ENOUGH TALK
GET YOUR ASS TO MARS rest
DO IT NOW factorial more
GET TO THE CHOPPER rest
HERE IS MY INVITATION rest
YOU'RE FIRED n
ENOUGH TALK
YOU HAVE NO RESPECT FOR LOGIC
I'LL BE BACK rest
HASTA LA VISTA, BABY
// FLAGS: --std=t1
// EXPECT-STDOUT: 720
// EXPECT-STDOUT: -31072
```

The interpreter follows `--std=t1`, the compiler's 1.x-exact dialect (see
"`--std=t1`" and "Divergences" in
[docs/MIGRATION.md](../../docs/MIGRATION.md)), in every detail:

- **Literals.** 1.x pushed every number with `SIPUSH`, so a literal keeps
  only its low 16 bits: `100000` is -31072. `-2147483648`, which crashed
  1.x, is kept. A literal outside the int range is E0008.
- **Arithmetic.** Arithmetic is on 32-bit ints that wrap. Division and
  modulo truncate toward zero, with the sign of the dividend.
  `INT_MIN / -1` is `INT_MIN` and `INT_MIN % -1` is 0. A zero divisor stops
  the program with `HE HAD TO SPLIT BY ZERO` or `I LET HIM GO BY ZERO`.
- **Chains.** A chain folds strictly top to bottom. Comparisons and
  `KNOCK KNOCK` / `CONSIDER THAT A DIVORCE` give 0 or 1. A condition is
  true when it is not 0.
- **Methods.** Each method has one scope: a variable declared in a block
  belongs to the whole method. A method with `GIVE THESE PEOPLE AIR` that
  falls off its end returns 1. Methods and variables have separate names,
  so `DO IT NOW f GET UP` passes the variables `GET` and `UP`.
- **The read-int.** It skips blanks, then reads an optional sign and
  digits. The next read goes on where the last one stopped. Anything else
  stops the program with `bad numeric input`, with the runtime's detail
  (`end of input`, `value out of range`).
- **Programs the JVM refused.** 1.x wrote stack-map frames by hand, so the
  JVM verifier rejected many programs that declare a variable inside a
  block, or that put `STICK AROUND` right after a block. jvm.arnoldc
  replays 1.x's code generation and the verifier's rules, as
  `src/sema/flow.c` does for the compiler (W0506). Such a program prints
  nothing and exits 1 with the same reason:

  ```text
  WHAT THE FUCK DID I DO WRONG: ArnoldC 1.x could not run this program: VerifyError: this jump reaches the stack-map frame of line 7, which lists `x` as an int, but `x` holds main's String[] argument here (prog.arnoldc:3:1)
  ```

  A program without `IT'S SHOWTIME` runs a void method `main` if it has
  one (W0505). Otherwise it exits 1 with `Main method not found`.
- **Compile errors.** These are reported with the codes and positions of
  `arnoldc --std=t1`: E0201, E0202, E0203, E0204, E0206, E0207, E0301,
  E0503, the parse errors E0101 to E0108 and E0111, the lexical errors
  E0003, E0006, E0007, E0008, E0009, E0011 and E0012, E0110 for a phrase
  whose words are split by a lone CR, VT or FF (only blanks separate the
  words of a phrase), and E0109 for the ArnoldC 2 forms it recognises.
  Positions are the compiler's too: columns count code points, and a
  missing operand or name is reported right after the phrase, whatever
  trailing blanks, comment or CRLF follow it. The error recovery follows
  the compiler's rules: a stray line is skipped with the continuation
  lines after it, a closer of the wrong kind ends the innermost block
  (E0104, or a stray line when that block's own closer still follows), a
  split phrase is read as the phrase after its E0110, and a block that is
  never closed is one E0103. So a single mistake gives the compiler's one
  error, which the tests check for every case; after several mistakes in
  one program the later errors can differ (see
  [Known differences](#known-differences-from-the-compiler)).

## How it works

| Module | What it does |
|---|---|
| `legacy_interp.arnoldc` | Command line, reading the file, the pipeline below. |
| `lexer.arnoldc` | Source to tokens: words, integers, strings, `@`, `,`, ends of line. |
| `phrase.arnoldc` | The 32 phrases. Matches them word by word, the longest first, so a lone `GET` stays a name. |
| `parser.arnoldc` | Tokens to the tree, with the compiler's error codes and recovery. |
| `ast.arnoldc` | The tagged-union tree, allocated in the arena. |
| `resolve.arnoldc` | Methods, variable slots and the 1.x semantic errors. Also picks the entry point. |
| `jvm.arnoldc` | The 1.x class-load verdict (the verifier replay). |
| `eval.arnoldc` | The evaluator: one int slot array per call, on a growable stack. |
| `dump.arnoldc` | `--ast`. |
| `diag.arnoldc` | Positions, error messages and panic lines. |

`--ast` prints the resolved tree. Every name shows its JVM slot, every call
the callee's arity, and every number its value after truncation:

```text
(main entry slots 2
  (decl limit#0 4464)
  (decl r#1 0)
  (while limit#0
    (call r#1 <- half/2 limit#0 1)
    (assign limit#0 r#1 (|| 0))
    ...
(method half (params n#0 verbose#1) returns slots 2
  (assign n#0 n#0 (/ 2))
  (return n#0))
```

## Building and testing

`make dogfood-legacy_interp` builds the program with
`arnoldc -O2 -Wall -Werror` into `build/dogfood/legacy_interp/legacy_interp`
and runs `tests/run.sh`. `make test` runs it too, through `make dogfood`.
The driver checks:

- **All 89 tests of `tests/legacy`.** The 81 run cases must print exactly
  their `.out` and exit 0. The 8 compile-error cases must report exactly
  the errors of their `.diag` sidecar: the same codes at the same
  `LINE:COL`, each message containing the sidecar's text, and no other
  error.
- **`tests/cases/*.legacy`.** These are our own programs. Their goldens
  (`.out`, `.exit`, `.err`, `.diag`) come from `arnoldc --std=t1`, so this
  is a differential test against the compiler. They cover literal
  truncation, wrapping, division and modulo by zero, every read-int error,
  deep recursion (also inside 50 nested blocks, and 30,000 calls deep) and
  stack overflow, programs without `IT'S SHOWTIME`, every kind of verifier
  failure, phrase words used as names, CRLF, CR, VT, FF and tabs between
  tokens, comments, strings across lines, and about 40 compile-error
  programs (among them `@` literals with a blank after the `@`, phrases
  split by CR, VT or FF, `DO IT NOW` alone on its line, closers of the
  wrong kind, missing operands before trailing blanks, comments and CRLF,
  columns after UTF-8 text, and out-of-range literals in every slot).
  `ast_sample.ast` is the `--ast` golden.
- **The nesting limit.** 1000 nested loops run; 1001 are E0111 at the
  1001st, as in the compiler (the programs are generated by run.sh).
- **The command line.** Usage errors, a missing file, `--check`.
- **Generated programs.** 2 x 100 programs from `tests/gen/gen_legacy`
  with fixed seeds: `--multi-read`, and `--t1` with full-range literals
  that 1.x truncated. The generator's own reference interpreter gives the
  expected output.

`make gen-interp N=1000 SEED=s` runs N programs of each kind with any seed.
`make dogfood-legacy_interp DOGFOOD_SAN=address,undefined` runs it all
under ASan and UBSan. `make asan` and `make test-asan-programs` do too.

## Known differences from the compiler

The tests above check every case they contain; these are the differences
that remain, all in programs that do not compile (except the last).

- **Misspelt phrases.** The compiler's E0110 suggestions for misspelt
  words (`HEY CHRISTMAS` instead of `HEY CHRISTMAS TREE`, `I'MM` for
  `I'M`) are not modelled; only a phrase whose words are split by a CR, VT
  or FF is. Such a line is reported as the compiler's parser would see it
  without the suggestion, usually E0101 or E0102 on the same line (E0006
  for a word with an apostrophe), and the errors that follow from it can
  differ.
- **ArnoldC 2 forms in a 1.x file.** Some get the compiler's E0109:
  operator symbols, float, character, hex, binary and `_` literals,
  braces, string escapes, parenthesised calls, one-line declarations and
  assignments, globals, a declaration without `YOU SET US UP`, a read
  without `GET YOUR ASS TO MARS`, and `I'LL BE BACK` in `IT'S SHOWTIME`.
  The interpreter does not know the ArnoldC 2 phrases or the other
  ArnoldC 2 spellings, so they get another code at the same position:
  a phrase such as `TWO WEEKS` at the start of a line is E0101 or E0102
  (E0109 in the compiler); `+5` is E0109 (the compiler reads `+` as an
  operator and reports E0106); `@PLAIN ZERO` and `@i lied` are E0009
  (E0109); `a-1` is E0102 (E0109); `CHRISTMA@ TREE` is E0101 (E0009 at
  the `@`). The program is never run in either.
- **The error limit.** The compiler stops after 20 errors by default
  (`--error-limit`); the interpreter reports them all.
- **Recursion depth.** The interpreter runs every program without native
  recursion and stops at 100,000 nested calls. The compiled program stops
  where its 8 MiB native stack ends, which for the small methods of 1.x
  programs is between about 100,000 and 250,000 calls (fewer for methods
  with many variables, more at -O2). Both stop with `stack overflow` and
  exit status 1, so only a program that recurses that deep can tell them
  apart (it may print a different number of lines on its way down).
