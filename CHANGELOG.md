# Changelog

Every release of ArnoldC, newest first. [docs/LANGUAGE.md](docs/LANGUAGE.md#stability) explains the version numbers (the language ArnoldC 2, its specification 2.0, the compiler `arnoldc` 2.0.0) and what a 2.x release may and may not change. [docs/MIGRATION.md](docs/MIGRATION.md) has the details of every change and the decisions behind them, milestone by milestone.

## 2.0.0

"JUDGMENT DAY". The first release of ArnoldC 2. A new compiler, `arnoldc`, written in C11 with no dependencies, replaces the JVM `ArnoldC.jar`: it turns ArnoldC into C and hands it to the system C compiler, so all you need is clang or gcc and `make`. The language grew from 32 phrases about integers into a C-class systems language, and its specification, version 2.0, is now frozen.

### Your 1.x programs

- Every program the jar ran compiles unchanged and prints the same bytes with the same exit status. The few accidents of the JVM build (integer literals cut to 16 bits, a read-int that lost input, methods that could see `main`'s variables, ...) are each diagnosed, fixed, or reproduced under `--std=t1`, which accepts exactly the 1.x language; [docs/MIGRATION.md](docs/MIGRATION.md) lists them.
- `arnoldc prog.arnoldc` writes a native executable `./prog`. `-run` and `-declaim` still work (`-declaim` speaks through `say` or `espeak-ng`).
- Errors come with codes, the source line, a suggestion and often a fix-it, several per run, still under the banner `WHAT THE FUCK DID I DO WRONG`. Run-time failures (division by zero, an index out of range, a failed assertion, a panic) exit with status 1 and name the line and column.
- `arnoldc fmt --migrate` rewrites 1.x code in modern ArnoldC 2 with exactly the same behaviour.

### The language

- **Expressions.** One line is one expression with C precedence. Every operator has an Arnold phrase and its C symbol (`IT'S NOT A TUMOR` or `!=`, `COOL PARTY` or `|`, `WHAT A HOTHEAD` or `<<`, ...), plus the ternary `IF IT BLEEDS c WE CAN KILL IT a BULLSHIT b`, casts, compound assignment, increment and decrement. The old chains still fold top to bottom.
- **Types.** Sized integers (`i8` to `u64`, `isize`, `usize`), `bool`, `f32` and `f64` (`THE ICE AGE`), with Arnold aliases (`YOU'RE ONE UGLY MOTHERFUCKER` is `i32`), checked conversions and untyped constants.
- **Functions and control flow.** Typed functions callable inside expressions, recursion, counting loops (`TWO WEEKS`), do-while, break and continue with labels, else-if, a switch that never falls through, goto, constants and globals, and main's exit status and arguments.
- **Memory.** Pointers, `const` and `volatile`, fixed arrays that copy like values, slices, `str`, a zeroed and overflow-checked heap, and run-time index, slice and null checks at `-O0` that name the failing line.
- **Data types.** Structs (`I'M A CYBERNETIC ORGANISM`), unions (`WE'RE TWINS`), enums (`CRUSH YOUR ENEMIES`), typedefs, opaque records, composite literals, functions as values, `@packed` and `@align`, all with C layout on arm64 and x86-64.
- **Modules and C.** `COME WITH ME IF YOU WANT TO LIVE` imports modules (cycles allowed); externs call C, with variadic calls and definitions; `@export` makes ArnoldC callable from C and C++ through a generated header; a compile-time `if` on `@os`, `@arch`, `@debug` and `-D` flags.
- **Defer, assert, panic.** `REMEMBER WHEN I SAID I'D KILL YOU LAST` defers a statement to the end of its block; `TRUST ME` asserts at run time and, at the top level, at compile time; `WHAT THE FUCK DID I DO WRONG "message"` panics; `STAY HERE` makes a static local; `TWO WEEKS x IN xs` loops over arrays, slices and strings.
- **New in this release (M9):** the function attributes `@noreturn` (the function never returns: the compiler checks that, and code after a call to it is unreachable; emitted as C11 `_Noreturn`) and `@inline` (a hint, emitted as C `inline`).
- **Renamed before the freeze**, after the quote audit ([docs/QUOTES.md](docs/QUOTES.md)), so that each phrase is a line the film really has: the constant declaration `ICE TO SEE YOU` is now `IT CAN'T BE BARGAINED WITH`, the end of a union `SEPARATED AT BIRTH` is now `WE'RE BASICALLY THE SAME`, and the switch case `MY DADDY IS` is now `MY DAD IS`. The struct opener is only `I'M A CYBERNETIC ORGANISM` (the alias without `A` is gone). These phrases were never in a release; the old spellings are errors, two of them with a fix-it.

### The standard library

- `std/io`, `str` (with a string builder), `mem`, `math`, `os` (arguments, environment, clocks, running programs without a shell), `fs`, `vec`, `map` and `arena`, written in ArnoldC and built into the compiler ([docs/STD.md](docs/STD.md)).
- Bindings for C: `std/libc/stdio`, `stdlib`, `string`, `math`, `errno` and `posix`, checked against the system headers.
- `os.exit` and C's `exit` and `abort` (`std/libc/stdlib`) are `@noreturn`, so a function that returns a value may end with them.

### Tools

- `arnoldc run`, `check`, `build`; `-O0`/`-O1`/`-O2`, `--checked`/`--unchecked`, `-g` (debuggers stop on `.arnoldc` lines), `-c`, `--emit-header`, `--emit=tokens|ast|lir|c`, `ARNOLDC_SANITIZE` for sanitizer builds of your program.
- `arnoldc fmt`: one canonical layout, idempotent, comments kept; `--check`, `--migrate`, and `--arnold`, which turns every C symbol into its Arnold phrase.
- `arnoldc explain CODE` for every one of the compiler's errors and warnings, each with an example and its fix.
- A VS Code extension (a TextMate grammar) generated from the compiler's phrase table.
- The documentation: the language specification ([docs/LANGUAGE.md](docs/LANGUAGE.md)), the phrases ([docs/KEYWORDS.md](docs/KEYWORDS.md)) and where they come from ([docs/QUOTES.md](docs/QUOTES.md)), the diagnostics, debugging, the standard library and the self-hosting checklist. Every example in them is compiled and run by the test suite.

### Proof that it works

- The 89 tests of the original Scala suite pass in both dialects, alongside more than 1,500 end-to-end tests, the documentation examples, and random program generators that compare the compiler with C itself (expressions, evaluation order, struct layout, the C calling convention).
- Three programs written in ArnoldC 2, each over 500 lines, build and pass their tests on every change: an interpreter for ArnoldC 1.x that passes all 89 original tests, a strict JSON parser and pretty-printer, and an optimising Brainfuck-to-C compiler.
- The compiler is tested under AddressSanitizer and UndefinedBehaviorSanitizer, its front end is fuzzed every night, the C it generates compiles cleanly with `-Wall -Wextra -Wpedantic -Werror` under gcc and clang, and its front end and C generation handle 100,000 lines in under a second.

### Installing

- `make install` and `make uninstall` (`PREFIX`, `DESTDIR`); a Homebrew formula in `packaging/homebrew/` (attached to each GitHub release as `arnoldc.rb` with the release's checksum filled in); release tarballs with a SHA-256 checksum, built byte for byte the same on every machine.

## 1.x

The original ArnoldC by [Lauri Hartikka](https://github.com/lhartikk/ArnoldC): a compiler written in Scala that turned the 32 phrases into JVM bytecode. Its source stays in `legacy-jvm/` for reference; ArnoldC 2 reproduces its behaviour, and `arnoldc --std=t1` accepts exactly its language.
