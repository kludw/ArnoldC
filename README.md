# ArnoldC

Programming language based on the one-liners of Arnold Schwarzenegger.

## Motivation

Although the one-liners of Arnold Schwarzenegger are fairly well known the true semantics of the uttering is yet to be understood. This project tries to discover new meanings from the Arnold movies with the means of computer science.

## HelloWorld.arnoldc

```arnoldc
IT'S SHOWTIME
TALK TO THE HAND "hello world"
YOU HAVE BEEN TERMINATED
```

## Quick Start

ArnoldC is now compiled by `arnoldc`, a dependency-free C11 compiler that turns your one-liners into C and hands them to the system `cc`. All it needs is a C compiler (clang or gcc) and `make`. No JVM. No excuses.

```sh
make
printf "IT'S SHOWTIME\nTALK TO THE HAND \"hello world\"\nYOU HAVE BEEN TERMINATED\n" > hello.arnoldc
./arnoldc hello.arnoldc
./hello
```

Or compile and run in one go (the jar's `-run` still works too):

```sh
./arnoldc run hello.arnoldc
./arnoldc -run hello.arnoldc
```

To create some "audible" output you can try the -declaim option. It speaks through `say` on macOS (`hello.aiff`) or `espeak-ng` on Linux (`hello.wav`), and writes the speech as `hello.txt` when neither is around:

```sh
./arnoldc -declaim hello.arnoldc
```

`make install` puts `arnoldc` in `/usr/local/bin`; `./arnoldc --help` lists the options. Every program that ran on the old `ArnoldC.jar` compiles unchanged; the handful of places where the JVM did something accidental (16-bit literals, read-int losing input, ...) are listed in [docs/MIGRATION.md](docs/MIGRATION.md), and `--std=t1` brings back the old behaviour where that is possible.

## ArnoldC 2 is in progress

He said he'd be back. The plan for turning ArnoldC into a real C-class systems language - sized integers, floats, pointers, structs, modules, a libc FFI, and an Arnold phrase for every one of them - is in [docs/REWRITE_PLAN.md](docs/REWRITE_PLAN.md). Milestone M1 ("I'LL BE BACK") covers the whole 1.x language; M2 ("GET TO THE CHOPPER") adds one-line expressions with C precedence over typed integers (`i8` to `u64`, `isize`, `usize`) and `bool`; M3 ("TWO WEEKS") adds typed functions you can call inside expressions, `f32` / `f64`, constants and globals, counting and do-while loops, break and continue, and a switch (try `examples/mandelbrot.arnoldc`); M4 ("POINT BLANK") adds pointers, fixed arrays, slices, `str`, the heap and checked indexing (try `examples/quicksort.arnoldc` and `examples/life.arnoldc`); M5 ("I'M A CYBERNETIC ORGANISM") adds structs, unions, enums, typedefs, opaque records and functions as values, all with C layout (try `examples/bst.arnoldc`, `examples/hashmap.arnoldc` and `examples/dispatch.arnoldc`); M6 ("I'M A FRIEND OF SARAH CONNOR") adds modules, C interop both ways, variadic functions and compile-time `if`, which makes ArnoldC a usable C replacement (try `examples/hitlist.arnoldc`, `examples/qsort_targets.arnoldc`, `examples/modules/` and `examples/ffi/`); M7 ("STANDARD ISSUE") adds defer, assertions, panic, statics, for-in loops, goto and a standard library written in ArnoldC itself (try `examples/defer_showcase.arnoldc`, and `examples/wc.arnoldc`, `cat.arnoldc` and `grep_lite.arnoldc`, which match your system's tools byte for byte: `make test-clones`); M8 ("WHAT THE FUCK DID I DO WRONG") adds the tools that make it pleasant to use and hard to crash: a formatter that also migrates 1.x code, `arnoldc explain` for every diagnostic, an editor grammar, the language reference and fuzzing (see [Tooling](#tooling) below). The old Scala compiler lives in `legacy-jvm/` until the frozen jar goldens are in.

## Brief overview of the keywords

Check the [wiki](http://github.com/lhartikk/ArnoldC/wiki/ArnoldC) for more details

[False](http://www.youtube.com/watch?v=_wk-jT9rn-8) `I LIED`

[True](http://www.youtube.com/watch?v=CtNb1dnEaSQ) `NO PROBLEMO`

[If](http://www.youtube.com/watch?v=MiB7GLyvvJQ) `BECAUSE I'M GOING TO SAY PLEASE`

[Else](http://www.youtube.com/watch?v=c4psKYpfnYs) `BULLSHIT`

[EndIf](http://youtu.be/uGstM8QMCjQ?t=1m23s) `YOU HAVE NO RESPECT FOR LOGIC`

[While](http://www.youtube.com/watch?v=wDztrw_0N8M) `STICK AROUND`

[EndWhile](http://www.youtube.com/watch?v=R39e30FL37U) `CHILL`

PlusOperator `GET UP`

[MinusOperator](http://www.youtube.com/watch?v=7Ox0Ehq-FRQ) `GET DOWN`

[MultiplicationOperator](http://www.youtube.com/watch?v=lf3Kyv_iaNs) `YOU'RE FIRED`

[DivisionOperator](http://www.youtube.com/watch?v=9VHtuqXZQeo) `HE HAD TO SPLIT`

[ModuloOperator](http://www.youtube.com/watch?v=ybJWKZB0Erk&feature=youtu.be&t=6m59s)  `I LET HIM GO`

[EqualTo](http://www.youtube.com/watch?v=A1-wUV0-_JY) `YOU ARE NOT YOU YOU ARE ME`

[GreaterThan](http://www.youtube.com/watch?v=19R2fDXCzcM) `LET OFF SOME STEAM BENNET`

[Or](http://www.youtube.com/watch?v=RYtQMhnBtTw) `CONSIDER THAT A DIVORCE`

[And](http://www.youtube.com/watch?v=ZQ_Q2b_aXjk) `KNOCK KNOCK`

[DeclareMethod](http://www.youtube.com/watch?v=uCwrOpnyXeo) `LISTEN TO ME VERY CAREFULLY`

[NonVoidMethod](http://www.youtube.com/watch?v=WANa9Oku-JM) `GIVE THESE PEOPLE AIR`

[MethodArguments](http://www.youtube.com/watch?v=FWmH9ylqYYQ) `I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE`

[Return](http://www.youtube.com/watch?v=-YEG9DgRHhA) `I'LL BE BACK`

[EndMethodDeclaration](http://www.youtube.com/watch?v=Hhm7aWp8gvc) `HASTA LA VISTA, BABY`

[CallMethod](http://www.youtube.com/watch?v=HGhP3p6lI3U) `DO IT NOW`

[AssignVariableFromMethodCall](http://www.youtube.com/watch?v=HkkibBYm2WI) `GET YOUR ASS TO MARS`

[DeclareInt](http://www.youtube.com/watch?v=PZwwqjcEDUQ) `HEY CHRISTMAS TREE`

[SetInitialValue](http://www.youtube.com/watch?v=lwqzA6F7nws) `YOU SET US UP`

[BeginMain](http://www.youtube.com/watch?v=TKTL2EDTFSo) `IT'S SHOWTIME`

[EndMain](http://www.youtube.com/watch?v=iy_BBBGBpqA) `YOU HAVE BEEN TERMINATED`

[Print](http://www.youtube.com/watch?v=dQ6m8ztEzfA) `TALK TO THE HAND`

[ReadInteger](https://www.youtube.com/watch?v=1mC9eOqsyTg) `I WANT TO ASK YOU A BUNCH OF QUESTIONS AND I WANT TO HAVE THEM ANSWERED IMMEDIATELY`

[AssignVariable](http://www.youtube.com/watch?v=-9-Te-DPbSE) `GET TO THE CHOPPER`

[SetValue](http://www.youtube.com/watch?v=RrPXRkJ_P90) `HERE IS MY INVITATION`

[EndAssignVariable](http://www.youtube.com/watch?v=rk9WHasIZk0) `ENOUGH TALK`

[ParseError](http://www.youtube.com/watch?v=oGcRTJK43OM) `WHAT THE FUCK DID I DO WRONG`

### New in ArnoldC 2

Every operator can be said as an Arnold phrase or written as its C symbol, and one line is one expression with C precedence (the old chain on separate lines still folds top to bottom). See [docs/MIGRATION.md](docs/MIGRATION.md) for the details.

NotEqualTo `IT'S NOT A TUMOR` (`!=`)

LessThan `YOU HIT LIKE A VEGETARIAN` (`<`), LessOrEqual `I'M AN OBSOLETE DESIGN` (`<=`), GreaterOrEqual `I'M OLD NOT OBSOLETE` (`>=`)

BitwiseAnd `THEY WERE ALL BAD` (`&`), BitwiseOr `COOL PARTY` (`|`), BitwiseXor `ONLY THEIR MOTHER CAN TELL THEM APART` (`^`)

ShiftLeft `WHAT A HOTHEAD` (`<<`), ShiftRight `EVERYBODY CHILL` (`>>`)

Not `NOT TO BE` (`!`), BitwiseNot `TONIGHT HELL FREEZES OVER` (`~`), Negate `GET DOWN x`

Ternary `IF IT BLEEDS c WE CAN KILL IT a BULLSHIT b`

Cast `I'M A COP YOU IDIOT(u8, x)`

ElseIf `BULLSHIT BECAUSE I'M GOING TO SAY PLEASE`

Increment `IT'S TURBO TIME x`, Decrement `HE'LL LIVE x`, compound assignment `GET TO THE CHOPPER x GET UP 1`

PrintWithoutNewline `WHISPER TO THE HAND`, PrintToStderr `DILLON! YOU SON OF A BITCH`, Comment `SHUT UP` (or `//`)

Types `MILK IS FOR BABIES` (`i8`), `YOU'RE ONE UGLY MOTHERFUCKER` (`i32`), `BIG MISTAKE` (`i64`), `TRUE LIES` (`bool`): `HEY CHRISTMAS TREE kills: BIG MISTAKE YOU SET US UP 0`

Functions get typed: `LISTEN TO ME VERY CAREFULLY gcd(a: i64, b: i64) GIVE THESE PEOPLE AIR i64`, called like `gcd(a, b)` anywhere an expression goes

ForLoop `TWO WEEKS i FROM 0 UNTIL 10 BY 2` ... `CHILL` (it will be back in two weeks, and never one iteration later)

WhileStep `STICK AROUND i < n ONE MORE REP IT'S TURBO TIME i`, DoWhile `COME ON DO IT` ... `DO IT AGAIN cond`

Break `GET OUT`, Continue `DON'T DISTURB MY FRIEND HE'S DEAD TIRED`, LoopLabel `LET'S PARTY outer`

Switch `WHO IS YOUR DADDY AND WHAT DOES HE DO x`, Case `MY DADDY IS 1, 2`, Default `YOU LACK DISCIPLINE`, EndSwitch `STOP WHINING` (no fallthrough, no crying)

Constant `ICE TO SEE YOU MAX: i32 YOU SET US UP 100`, Exit `I WON'T BE BACK 3`

Floats `f32`, `f64` alias `THE ICE AGE`: `HEY CHRISTMAS TREE temperature: THE ICE AGE YOU SET US UP -273.15`

Pointers `POINT BLANK i32` (`*i32`), AddressOf `SARAH CONNOR x` (`&x`), Dereference `OPEN YOUR MIND p` (`*p`, also as a target: `GET TO THE CHOPPER OPEN YOUR MIND p HERE IS MY INVITATION 1`), Null `@PLAIN ZERO`, ReadOnly `EVERYTHING FREEZES` (`const`): `HEY CHRISTMAS TREE skynet: POINT BLANK EVERYTHING FREEZES u8`

Arrays `PHASED PLASMA RIFLE IN THE 40 WATT RANGE u8` (`[40]u8`, a value: it copies), `{1, 2, 3}`, `a[i]`, `a.len`; slices `[]i32` and `a[lo:hi]`; strings `str`: `HEY CHRISTMAS TREE line: str YOU SET US UP "I'll be back"`

Heap `REMEMBER IT FOR YOU WHOLESALE(i32, n)` (zeroed), Free `YOU'VE JUST BEEN ERASED p` (and it really is null afterwards), SizeOf `PUMPING IRON(T)`

MainArguments `IT'S SHOWTIME` / `I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE args: []str` (`./arnoldc run examples/echo_args.arnoldc -- Come with me if you want to live`)

Struct `I'M A CYBERNETIC ORGANISM Target` ... `LIVING TISSUE OVER A METAL ENDOSKELETON` (living tissue over a metal endoskeleton, C layout inside), members `HEY CHRISTMAS TREE name: str`, fields `t.name` (one `.` sees through one pointer), literals `Target{name: "Bennett"}`

Union `WE'RE TWINS Bits` ... `SEPARATED AT BIRTH` (only their mother can tell them apart, and only by reading the other member)

Enum `CRUSH YOUR ENEMIES Mood: u8` ... `HEAR THE LAMENTATION OF THEIR WOMEN`, members `Mood.ANGRY` (yes, a member may be called `CHILL`)

Typedef `IF I'M NOT ME THEN WHO THE HELL AM I Callback: fn(*Target) void`, OpaqueRecord `I'M A FRIEND OF SARAH CONNOR I'M A CYBERNETIC ORGANISM FILE`

Functions are values: `HEY CHRISTMAS TREE ops: [4]fn(i32, i32) i32 YOU SET US UP {add, sub, mul, div}`, then `ops[i](a, b)`

Layout `@packed`, `@align(16)`, `@align_of(T)`, `@offset_of(T, field)`; `make gen-layout` checks them against C on arm64 and x86-64

An index out of range is `WHAT THE FUCK DID I DO WRONG: index out of bounds: index 3, length 3 (prog.arnoldc:9:50)` at `-O0` (`--checked`); `-O1` / `-O2` turn the checks off (`--unchecked`), except for division by zero, which is always checked

Import `COME WITH ME IF YOU WANT TO LIVE "std/libc/stdio"` (then `stdio.printf(...)`; `... "net/proto" AS p` for another name). Modules may import each other in circles - it's not a tumor - and names starting with `_` stay in their module

Extern `I'M A FRIEND OF SARAH CONNOR strlen(s: *const c_char) GIVE THESE PEOPLE AIR c_size` (C functions and variables, `c_int`, `c_long`, `c_char`, `c_size` and friends spelled exactly as C does), `@link("m")` on the line before pulls in a library

Varargs `LISTEN TO ME VERY CAREFULLY log(fmt: *const c_char, ...)`, read with `@va_arg(c_int)`, hand the rest to C with `vprintf(fmt, @va_rest())`

Export `@export("arnold_score")` on the line before a function makes it callable from C; `arnoldc -c score.arnoldc --emit-header=score.h` writes the object and its header

CompileTimeIf a top-level `BECAUSE I'M GOING TO SAY PLEASE @os == "linux"` (also `@arch`, `@debug`, `@flag("NAME")` and `@has_flag("NAME")` from `-D NAME=value`) keeps only the declarations of the branch that is true

Defer `REMEMBER WHEN I SAID I'D KILL YOU LAST DO IT NOW close(f)`: he lied, he kills it LAST - when the block ends, on `I'LL BE BACK` (after the return value is computed), on `GET OUT`, `DON'T DISTURB` and `SEE YOU AT THE PARTY`, last registered first. Not on `I WON'T BE BACK` or a panic: when the process is terminated, nobody cleans up

Assert `TRUST ME n I'M OLD NOT OBSOLETE 0, "negative ammo"` is checked at every `-O` (`WHAT THE FUCK DID I DO WRONG: assertion failed: n I'M OLD NOT OBSOLETE 0: negative ammo (ammo.arnoldc:12:10)`); at the top level it is a static assertion: `TRUST ME PUMPING IRON(Header) YOU ARE NOT YOU YOU ARE ME 16` fails the BUILD, and the compiler tells you what `PUMPING IRON(Header)` really is

Panic `WHAT THE FUCK DID I DO WRONG "Skynet became self-aware"` (the old parse-error banner, now yours to use)

Static `STAY HERE HEY CHRISTMAS TREE calls: i32` inside a function stays here between the calls

ForIn `TWO WEEKS target IN targets`, with an index `TWO WEEKS i, target IN targets`, by pointer `TWO WEEKS &target IN targets` (arrays, slices, `str`)

Goto `SEE YOU AT THE PARTY retry` jumps to `LET'S PARTY retry` in the same or an enclosing block (never into one, never over a variable or a defer)

### The standard library

`std/io`, `str`, `mem`, `math`, `os`, `fs`, `vec`, `map` and `arena` are written in ArnoldC and ship inside the compiler ([docs/STD.md](docs/STD.md) has every function). Heap results belong to you: give them back with `YOU'VE JUST BEEN ERASED` (or `str.free_str`), ideally in a defer on the next line.

```arnoldc
COME WITH ME IF YOU WANT TO LIVE "std/io"
COME WITH ME IF YOU WANT TO LIVE "std/str"
COME WITH ME IF YOU WANT TO LIVE "std/fs"

IT'S SHOWTIME
HEY CHRISTMAS TREE lines: []str
BECAUSE I'M GOING TO SAY PLEASE NOT TO BE fs.lines("hitlist.txt", &lines)
    WHAT THE FUCK DID I DO WRONG "no hit list, no mission"
YOU HAVE NO RESPECT FOR LOGIC
REMEMBER WHEN I SAID I'D KILL YOU LAST DO IT NOW fs.free_lines(lines)
TWO WEEKS line IN lines
    BECAUSE I'M GOING TO SAY PLEASE str.contains(line, "Connor")
        DO IT NOW io.writeln(line)
    YOU HAVE NO RESPECT FOR LOGIC
CHILL
YOU HAVE BEEN TERMINATED
// NO-RUN: it reads your hitlist.txt, so make test-docs only compiles it
```

`std/os.run` starts programs without a shell, `std/map` keeps its own copies of the keys, `std/vec` grows by doubling, `std/arena` frees everything at once, and every programming error (an index past the end, an element size of 0) panics in every build mode. Every module has its own tests, written in ArnoldC, under `tests/std/`.

### Talking to C

Calling C needs only an extern line, or one of the bindings that ship inside the compiler: `std/libc/stdio`, `stdlib`, `string`, `math`, `errno` and (M7) `posix` (`make test-headers` proves every prototype against your system's headers).

```arnoldc
COME WITH ME IF YOU WANT TO LIVE "std/libc/stdio"
IT'S SHOWTIME
DO IT NOW stdio.printf("%s has %d targets\n", "T-800", 3)
YOU HAVE BEEN TERMINATED
```

Calling ArnoldC from C: export the functions, build an object and a header, and link with the runtime archive (`make install` installs it as `/usr/local/lib/libarnold_rt.a`; `arnoldc --print-runtime` prints where the compiler keeps its own copy). Only exported functions are visible outside the object, so any number of ArnoldC objects fit into one program:

```sh
./arnoldc -c examples/ffi/score.arnoldc -o score.o --emit-header=score.h
cc -I. examples/ffi/score_host.c score.o "$(./arnoldc --print-runtime)" -lm -o score
./score
```

The header is plain C11 that is also valid C23 and C++11 or later (the prototypes sit inside `extern "C"`), so a C++ host includes it unchanged. `--emit-header=FILE` alone writes just the header, also for a library without `IT'S SHOWTIME`. A flag that does not fit the command (`-l` with `-c`, `-o` with `check`, `--print-runtime` with `run`, ...) is an error rather than silently ignored, and so are two outputs of one run that name the same file (also `out.o` and `OUT.O` on macOS's case-insensitive disks); [docs/MIGRATION.md](docs/MIGRATION.md) has the full flag table. With `-g` a debugger stops on `.arnoldc` lines (on macOS arnoldc writes `OUT.dSYM` next to the executable for it).

## Tooling

### `arnoldc fmt`: GET TO THE CHOPPER, in the right place

```sh
./arnoldc fmt prog.arnoldc                # rewrite in place (atomically)
./arnoldc fmt --check src/*.arnoldc       # name the files that would change, exit 1 if any
./arnoldc fmt --stdout prog.arnoldc       # print instead of rewriting; - or no file: stdin to stdout
./arnoldc fmt --migrate old.arnoldc       # 1.x forms -> modern ArnoldC 2, same behaviour
./arnoldc fmt --arnold prog.arnoldc       # every C symbol -> its Arnold phrase
```

`fmt` prints the token stream back with one canonical layout: four spaces per block, one space between tokens (none inside brackets, before commas or around `.`), one blank line at most, LF line endings, one final newline. Every comment stays exactly where it was. It never joins or splits statements and never changes identifiers, literal spellings, phrase-versus-symbol or alias-versus-type choices; it only puts back the comma of `HASTA LA VISTA, BABY` that you forgot (W0002). It is idempotent, its output parses to the same AST, and a file with syntax errors is never touched.

`--migrate` turns the 1.x shapes into ArnoldC 2 while preserving behaviour exactly, 32-bit wrapping, int truthiness and top-to-bottom chains included: a chain becomes one line with exactly the parentheses its meaning needs (`GET TO THE CHOPPER x HERE IS MY INVITATION (a GET UP b) YOU'RE FIRED c`), legacy calls become `DO IT NOW f(a, b)`, legacy methods get typed headers (and an explicit `I'LL BE BACK 1` where the JVM's implicit one used to lurk), and two-line declarations become one. Every one of the 81 runnable ported 1.x tests prints the same bytes after `fmt --migrate`, without a single warning, and the 8 that never compiled are refused with their error codes, untouched. `--arnold` is for purists: `x + 1` becomes `x GET UP 1`, `*p` becomes `OPEN YOUR MIND p` (the parser decides which `*` is which), and afterwards `-Wsymbols` has nothing left to say, except about a symbol inside a `TRUST ME` condition (a failing assertion quotes its condition, and fmt never changes what your program prints) or a symbol whose phrase would run into the identifier next to it (`KNOCK && x` stays: `KNOCK KNOCK KNOCK x` would lex as something else).

### `arnoldc explain`: WHAT THE FUCK DID I DO WRONG?

```sh
./arnoldc explain E0302        # what is wrong, why ArnoldC says so, an example and its fix
./arnoldc explain --list       # every code, its severity, its -W flag and its short text
```

Every error and warning has a page in [docs/diagnostics/](docs/diagnostics/), embedded in the compiler, and every example on those pages is a test: the example really triggers the code and the fix really compiles without it. [docs/DIAGNOSTICS.md](docs/DIAGNOSTICS.md) explains the format, `--plain`, `--diag-format=json`, the `-W` flags, and lists all the codes; `make check-codes` makes sure each of them has a test.

### Editor support

`editors/vscode/` is a minimal VS Code extension generated from the same `keywords.def` the compiler is built from: phrases are matched longest first with apostrophe-aware word boundaries, so `BULLSHIT BECAUSE I'M GOING TO SAY PLEASE` is one keyword and `GETUP` is no keyword at all. Install it by linking it into your extensions folder:

```sh
ln -s "$PWD/editors/vscode" ~/.vscode/extensions/arnoldc.arnoldc-2.0.0
```

The grammar (`editors/vscode/syntaxes/arnoldc.tmLanguage.json`) is a plain TextMate grammar, so any editor that reads those can use it. `make docs` regenerates it with `docs/KEYWORDS.md` and the other generated docs, `make check-docs` fails when one is stale, and `make test-editors` checks that every phrase gets the right colour.

### Fuzzing

The lexer, the parser, the checker and the formatter are fuzzed, in process, with a fresh compiler per input: `make fuzz FUZZ_TARGET=fuzz_parse FUZZ_TIME=900` uses libFuzzer where the C compiler has it and a portable mutational fuzzer (seeded from every program in the repository, armed with every phrase and operator, and fond of 10,000-deep nesting) everywhere else, always under ASan and UBSan. A nightly CI job runs every target; every crash it ever found is replayed by `make test`. Nesting too deep is error E0111, never a stack overflow.

### Documentation

| Document | What is in it |
|---|---|
| [docs/LANGUAGE.md](docs/LANGUAGE.md) | the language reference: lexical structure, the complete grammar, types and conversions, every statement, the run-time guarantees |
| [docs/KEYWORDS.md](docs/KEYWORDS.md) | every phrase, its role, its C symbol and how faithful the quote is (generated) |
| [docs/STD.md](docs/STD.md) | the standard library |
| [docs/DIAGNOSTICS.md](docs/DIAGNOSTICS.md) | every error and warning (generated; `arnoldc explain` prints the details) |
| [docs/DEBUGGING.md](docs/DEBUGGING.md) | `-g`, `#line`, gdb and lldb, sanitizers, panics and internal compiler errors |
| [docs/MIGRATION.md](docs/MIGRATION.md) | coming from the 1.x jar, and the decisions of every milestone |
| [docs/REWRITE_PLAN.md](docs/REWRITE_PLAN.md) | the plan behind ArnoldC 2 |

Every complete program in these documents is compiled and run by `make test` (`make test-docs`), so the docs cannot drift away from the compiler. YOU HAVE BEEN TERMINATED.
