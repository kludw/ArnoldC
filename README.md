# ArnoldC

Programming language based on the one-liners of Arnold Schwarzenegger.

## Motivation

Although the one-liners of Arnold Schwarzenegger are fairly well known the true semantics of the uttering is yet to be understood. This project tries to discover new meanings from the Arnold movies with the means of computer science.

## HelloWorld.arnoldc

```arnoldc
IT'S SHOWTIME
TALK TO THE HAND "hello world"
YOU HAVE BEEN TERMINATED
// EXPECT-STDOUT: hello world
```

## ArnoldC 2: Judgment Day

He said he'd be back. **ArnoldC 2** is the same language grown into a real C-class systems language: sized integers and floats, pointers, arrays, slices and strings, structs, unions, enums, modules, defer, a standard library, and two-way C interop, with an Arnold phrase for every one of them (and the C symbol too, if you must). Every program written for the original ArnoldC still compiles and prints the same thing.

It is compiled by `arnoldc`, a dependency-free C11 compiler that turns your one-liners into C and hands them to the system C compiler. It needs a C compiler (clang or gcc) and `make`. No JVM. No excuses.

This is **`arnoldc` 2.0.0**, which implements **version 2.0 of the ArnoldC 2 specification**, now frozen: within 2.x no phrase is removed or changes meaning and no working program changes behaviour ([the versions and the promise](docs/LANGUAGE.md#stability), [what changed](CHANGELOG.md)).

## Install

**Homebrew.** Homebrew installs formulae from taps, so put the formula in a tap of your own. Take the formula that is attached to the GitHub release (`arnoldc.rb`, with that release's url and sha256 filled in):

```sh
brew tap-new "$USER/arnoldc"
curl -L -o "$(brew --repository "$USER/arnoldc")/Formula/arnoldc.rb" \
  https://github.com/kludw/ArnoldC/releases/download/v2.0.0/arnoldc.rb
brew install "$USER/arnoldc/arnoldc"
```

The same formula is [packaging/homebrew/arnoldc.rb](packaging/homebrew/arnoldc.rb) on the default branch once the release commit has landed (https://raw.githubusercontent.com/kludw/ArnoldC/master/packaging/homebrew/arnoldc.rb). Do not copy it from a release tarball or from the `v2.0.0` tag. The sha256 in the formula is the checksum of the tarball itself, so it can only be written after the tarball is built: the copy inside the tarball and at the tag still has the all-zero placeholder, and Homebrew refuses to install with it. `tools/release.sh` fills the checksum in for the commit that follows the tag, and the CI release job fills it in for the copy it attaches to the release.

**A release tarball.** Each release on GitHub has `arnoldc-VERSION.tar.gz` and its `.sha256`:

```sh
curl -LO https://github.com/kludw/ArnoldC/releases/download/v2.0.0/arnoldc-2.0.0.tar.gz
curl -LO https://github.com/kludw/ArnoldC/releases/download/v2.0.0/arnoldc-2.0.0.tar.gz.sha256
shasum -a 256 -c arnoldc-2.0.0.tar.gz.sha256     # Linux: sha256sum -c
tar -xzf arnoldc-2.0.0.tar.gz && cd arnoldc-2.0.0
make && make test               # make test is optional and takes a few minutes
sudo make install               # or: make install PREFIX="$HOME/.local"
```

**From source.** `git clone https://github.com/kludw/ArnoldC && cd ArnoldC && make`, then use `./arnoldc` in place or `make install`.

`make install` puts two files under `PREFIX` (default `/usr/local`; `DESTDIR` works too): `bin/arnoldc`, and `lib/libarnold_rt.a` for C programs that link ArnoldC objects. The standard library and the runtime are built into the compiler, so nothing else is needed. `make uninstall` removes both. ArnoldC 2 is tested on macOS (arm64, Apple clang) and Linux (x86-64 with gcc and clang, arm64 with gcc).

## Quickstart

```sh
printf "IT'S SHOWTIME\nTALK TO THE HAND \"hello world\"\nYOU HAVE BEEN TERMINATED\n" > hello.arnoldc
arnoldc hello.arnoldc                 # writes the native executable ./hello
./hello
arnoldc run hello.arnoldc             # compile and run in one go (-- passes arguments)
arnoldc check hello.arnoldc           # only look for errors
arnoldc -O2 -o fast hello.arnoldc     # optimise; -g for the debugger, -c for an object
arnoldc fmt hello.arnoldc             # put every GET TO THE CHOPPER in its place
arnoldc explain E0302                 # what went wrong, and how to fix it
```

The 1.x command line still works: `arnoldc -run hello.arnoldc`, and `arnoldc -declaim hello.arnoldc`, which speaks your program through `say` on macOS (`hello.aiff`) or `espeak-ng` on Linux (`hello.wav`), or writes the speech to `hello.txt` when neither is around. `arnoldc --help` lists everything.

## A tour of ArnoldC 2

Every example below is a complete program, and `make test` compiles and runs each one and checks what it prints (the `// EXPECT-...` comments at the end are those checks). [docs/LANGUAGE.md](docs/LANGUAGE.md) has the full story.

**Variables, types and one-liners.** A declaration may give a type (`i8` to `u64`, `isize`, `usize`, `f32`, `f64`, `bool`, `str`) or let the value decide. One line is one expression with C precedence, written with Arnold's phrases or with C's symbols. `TALK TO THE HAND` prints any number of values (a `bool` as `1` or `0`, a float in the shortest form that reads back exactly).

```arnoldc
IT'S SHOWTIME
    HEY CHRISTMAS TREE ammo: i32 YOU SET US UP 30
    HEY CHRISTMAS TREE name: str YOU SET US UP "T-800"
    GET TO THE CHOPPER ammo HERE IS MY INVITATION ammo GET DOWN 2 YOU'RE FIRED 3
    TALK TO THE HAND name, " has ", ammo, " rounds"
    HEY CHRISTMAS TREE range YOU SET US UP 2.5 * 4.2
    TALK TO THE HAND "range: ", range, " km, armed: ", ammo > 0 && range >= 10.0
YOU HAVE BEEN TERMINATED
// EXPECT-STDOUT: T-800 has 24 rounds
// EXPECT-STDOUT: range: 10.5 km, armed: 1
```

**Functions and control flow.** Typed functions are called anywhere an expression goes. There are while loops, counting loops (`TWO WEEKS`), do-while loops, break (`GET OUT`) and continue, else-if, and a switch that never falls through.

```arnoldc
LISTEN TO ME VERY CAREFULLY collatz(n: i64) GIVE THESE PEOPLE AIR i32
    HEY CHRISTMAS TREE steps: i32 YOU SET US UP 0
    STICK AROUND n IT'S NOT A TUMOR 1
        BECAUSE I'M GOING TO SAY PLEASE n I LET HIM GO 2 YOU ARE NOT YOU YOU ARE ME 0
            GET TO THE CHOPPER n HERE IS MY INVITATION n HE HAD TO SPLIT 2
        BULLSHIT
            GET TO THE CHOPPER n HERE IS MY INVITATION 3 YOU'RE FIRED n GET UP 1
        YOU HAVE NO RESPECT FOR LOGIC
        IT'S TURBO TIME steps
    CHILL
    I'LL BE BACK steps
HASTA LA VISTA, BABY

IT'S SHOWTIME
    TWO WEEKS i FROM 1 UNTIL 8
        WHO IS YOUR DADDY AND WHAT DOES HE DO collatz(i)
            MY DAD IS 0
                TALK TO THE HAND i, ": already home"
            MY DAD IS 1, 2, 3
                TALK TO THE HAND i, ": quick"
            YOU LACK DISCIPLINE
                TALK TO THE HAND i, ": ", collatz(i), " steps"
        STOP WHINING
    CHILL
YOU HAVE BEEN TERMINATED
// EXPECT-STDOUT-BEGIN
// 1: already home
// 2: quick
// 3: 7 steps
// 4: quick
// 5: 5 steps
// 6: 8 steps
// 7: 16 steps
// EXPECT-STDOUT-END
```

**Records, enums and unions,** with C layout. A record is a cybernetic organism: living tissue over a metal endoskeleton. An enum crushes your enemies. Composite literals name their fields, and `.` sees through a pointer.

```arnoldc
CRUSH YOUR ENEMIES Mood: u8
    CALM
    ANGRY
    CHILL
HEAR THE LAMENTATION OF THEIR WOMEN

I'M A CYBERNETIC ORGANISM Target
    HEY CHRISTMAS TREE name: str
    HEY CHRISTMAS TREE mood: Mood
    HEY CHRISTMAS TREE distance: f64
LIVING TISSUE OVER A METAL ENDOSKELETON

LISTEN TO ME VERY CAREFULLY approach(t: *Target, by: f64)
    GET TO THE CHOPPER t.distance HERE IS MY INVITATION t.distance GET DOWN by
    BECAUSE I'M GOING TO SAY PLEASE t.distance YOU HIT LIKE A VEGETARIAN 10.0
        GET TO THE CHOPPER t.mood HERE IS MY INVITATION Mood.ANGRY
    YOU HAVE NO RESPECT FOR LOGIC
HASTA LA VISTA, BABY

IT'S SHOWTIME
    HEY CHRISTMAS TREE sarah YOU SET US UP Target{name: "Sarah Connor", mood: Mood.CHILL, distance: 25.0}
    DO IT NOW approach(SARAH CONNOR sarah, 19.5)
    TALK TO THE HAND sarah.name, " at ", sarah.distance, " m, angry: ", sarah.mood YOU ARE NOT YOU YOU ARE ME Mood.ANGRY
    TALK TO THE HAND "a Target weighs ", PUMPING IRON(Target), " bytes"
YOU HAVE BEEN TERMINATED
// EXPECT-STDOUT: Sarah Connor at 5.5 m, angry: 1
// EXPECT-STDOUT: a Target weighs 32 bytes
```

**Memory.** Pointers (`POINT BLANK T`, `SARAH CONNOR x` takes an address, `OPEN YOUR MIND p` follows one), fixed arrays that copy like values, slices, a zeroed heap, and defer: `REMEMBER WHEN I SAID I'D KILL YOU LAST` runs its statement when the block ends, however it ends. Index checks are on at `-O0` and every failure names its line.

```arnoldc
LISTEN TO ME VERY CAREFULLY total(xs: []i32) GIVE THESE PEOPLE AIR i64
    HEY CHRISTMAS TREE sum: i64 YOU SET US UP 0
    TWO WEEKS x IN xs
        GET TO THE CHOPPER sum GET UP x
    CHILL
    I'LL BE BACK sum
HASTA LA VISTA, BABY

IT'S SHOWTIME
    HEY CHRISTMAS TREE n: usize YOU SET US UP 5
    HEY CHRISTMAS TREE kills: []i32 YOU SET US UP REMEMBER IT FOR YOU WHOLESALE(i32, n)
    REMEMBER WHEN I SAID I'D KILL YOU LAST YOU'VE JUST BEEN ERASED kills
    TWO WEEKS i FROM 0 UNTIL n
        GET TO THE CHOPPER kills[i] HERE IS MY INVITATION I'M A COP YOU IDIOT(i32, i) YOU'RE FIRED 10
    CHILL
    HEY CHRISTMAS TREE p: POINT BLANK i32 YOU SET US UP SARAH CONNOR kills[4]
    GET TO THE CHOPPER OPEN YOUR MIND p HERE IS MY INVITATION 1000
    TALK TO THE HAND "total: ", total(kills), ", last three: ", total(kills[2:5])
YOU HAVE BEEN TERMINATED
// EXPECT-STDOUT: total: 1060, last three: 1050
```

**Modules and the standard library.** `COME WITH ME IF YOU WANT TO LIVE` imports a module; `std/io`, `str`, `mem`, `math`, `os`, `fs`, `vec`, `map` and `arena` are written in ArnoldC and ship inside the compiler ([docs/STD.md](docs/STD.md)). Your own modules sit next to your program.

```arnoldc
COME WITH ME IF YOU WANT TO LIVE "std/str"
COME WITH ME IF YOU WANT TO LIVE "std/map"

IT'S SHOWTIME
    HEY CHRISTMAS TREE seen: map.Map YOU SET US UP map.init(PUMPING IRON(i32))
    REMEMBER WHEN I SAID I'D KILL YOU LAST DO IT NOW map.free(&seen)
    HEY CHRISTMAS TREE words: []str YOU SET US UP str.split("get down get up get down", " ")
    REMEMBER WHEN I SAID I'D KILL YOU LAST YOU'VE JUST BEEN ERASED words
    HEY CHRISTMAS TREE order: str.Builder YOU SET US UP str.new()
    REMEMBER WHEN I SAID I'D KILL YOU LAST DO IT NOW str.free(&order)
    TWO WEEKS w IN words
        HEY CHRISTMAS TREE count: POINT BLANK i32 YOU SET US UP I'M A COP YOU IDIOT(*i32, map.get(&seen, w))
        BECAUSE I'M GOING TO SAY PLEASE count YOU ARE NOT YOU YOU ARE ME @PLAIN ZERO
            HEY CHRISTMAS TREE one: i32 YOU SET US UP 1
            DO IT NOW map.put(&seen, w, &one)
            DO IT NOW str.append(&order, w)
            DO IT NOW str.append(&order, " ")
        BULLSHIT
            IT'S TURBO TIME OPEN YOUR MIND count
        YOU HAVE NO RESPECT FOR LOGIC
    CHILL
    TALK TO THE HAND map.len(&seen), " different words: ", str.trim(str.to_str(&order))
    TALK TO THE HAND "down: ", OPEN YOUR MIND I'M A COP YOU IDIOT(*i32, map.get(&seen, "down")), " times"
YOU HAVE BEEN TERMINATED
// EXPECT-STDOUT: 3 different words: get down up
// EXPECT-STDOUT: down: 2 times
```

**Talking to C.** An extern line declares a C function, and the bindings in `std/libc/` (`stdio`, `stdlib`, `string`, `math`, `errno`, `posix`) are checked against your system's headers. `@export` goes the other way: `arnoldc -c lib.arnoldc --emit-header=lib.h` builds an object and a header that C (or C++) can call.

```arnoldc
COME WITH ME IF YOU WANT TO LIVE "std/libc/stdio"

I'M A FRIEND OF SARAH CONNOR abs(x: c_int) GIVE THESE PEOPLE AIR c_int

IT'S SHOWTIME
    DO IT NOW stdio.printf("%s has %d targets, %.1f%% done\n", "T-800", abs(-3), 66.7)
YOU HAVE BEEN TERMINATED
// EXPECT-STDOUT: T-800 has 3 targets, 66.7% done
```

**Functions that never come back.** `@noreturn` on the line before a function promises it never returns (`std/os.exit` and C's `exit` and `abort` are marked so), which the flow checks use: a function that returns a value may end with such a call, and code after it is unreachable. `@inline` is a hint for the C compiler. `WHAT THE FUCK DID I DO WRONG` with a message panics: it prints the message and the line and exits with status 1.

```arnoldc
@noreturn
LISTEN TO ME VERY CAREFULLY self_destruct(why: str)
    WHAT THE FUCK DID I DO WRONG why
HASTA LA VISTA, BABY

@inline
LISTEN TO ME VERY CAREFULLY twice(x: i32) GIVE THESE PEOPLE AIR i32
    I'LL BE BACK x YOU'RE FIRED 2
HASTA LA VISTA, BABY

LISTEN TO ME VERY CAREFULLY checked_half(x: i32) GIVE THESE PEOPLE AIR i32
    BECAUSE I'M GOING TO SAY PLEASE x I LET HIM GO 2 YOU ARE NOT YOU YOU ARE ME 0
        I'LL BE BACK x HE HAD TO SPLIT 2
    YOU HAVE NO RESPECT FOR LOGIC
    DO IT NOW self_destruct("odd number")
HASTA LA VISTA, BABY

IT'S SHOWTIME
    TALK TO THE HAND checked_half(twice(21))
    TALK TO THE HAND checked_half(7)
YOU HAVE BEEN TERMINATED
// EXPECT-STDOUT: 21
// EXPECT-EXIT 1
```

**And the old ways still work.** A 1.x program compiles unchanged: chains fold top to bottom, ints are 32 bits and wrap, `@NO PROBLEMO` is 1. `arnoldc fmt --migrate` rewrites it in modern ArnoldC 2 with the same behaviour, and `--std=t1` accepts only 1.x and brings back its accidents, 16-bit literals included ([docs/MIGRATION.md](docs/MIGRATION.md)).

```arnoldc
IT'S SHOWTIME
HEY CHRISTMAS TREE result
YOU SET US UP @NO PROBLEMO
GET TO THE CHOPPER result
HERE IS MY INVITATION 2
GET UP 3
YOU'RE FIRED 4
ENOUGH TALK
TALK TO THE HAND result
YOU HAVE BEEN TERMINATED
// EXPECT-STDOUT: 20
```

## Brief overview of the keywords

The 1.x keywords, each with the scene it comes from:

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

ArnoldC 2 adds about sixty phrases, from `IT'S NOT A TUMOR` (`!=`) and `TWO WEEKS` (a counting loop) to `I'M A CYBERNETIC ORGANISM` (a struct) and `REMEMBER WHEN I SAID I'D KILL YOU LAST` (defer). [docs/KEYWORDS.md](docs/KEYWORDS.md) lists every phrase with its meaning and its C symbol, and [docs/QUOTES.md](docs/QUOTES.md) tells where each line comes from, and how faithfully we quote it.

## Tooling

- **`arnoldc fmt`** prints a program in the one canonical layout (four spaces per block, one space between tokens, comments exactly where they were) and is idempotent. `fmt --check` names the files that would change, `fmt --migrate` turns 1.x forms into modern ArnoldC 2 with the same behaviour, and `fmt --arnold` replaces every C symbol by its Arnold phrase.
- **`arnoldc explain CODE`** explains any diagnostic, with an example and its fix, and `arnoldc explain --list` lists all of them. Every example is a test. [docs/DIAGNOSTICS.md](docs/DIAGNOSTICS.md) has the format, `--plain`, `--diag-format=json` and the `-W` flags.
- **`arnoldc check`** runs the front end only; **`arnoldc run`** compiles and runs; plain **`arnoldc FILE`** (or `arnoldc build FILE`) builds a native executable; `--emit=c` shows the C, and `--emit=tokens|ast|lir` the compiler's view of your program.
- **Debugging.** With `-g` gdb and lldb stop on `.arnoldc` lines; `ARNOLDC_SANITIZE=address,undefined` builds a program with the sanitizers ([docs/DEBUGGING.md](docs/DEBUGGING.md)).
- **Editors.** `editors/vscode/` is a VS Code extension (a TextMate grammar, usable by any editor that reads those) generated from the compiler's own phrase table. Install it by linking it into your extensions folder:

```sh
ln -s "$PWD/editors/vscode" ~/.vscode/extensions/arnoldc.arnoldc-2.0.0
```

## Documentation

| Document | What is in it |
|---|---|
| [docs/LANGUAGE.md](docs/LANGUAGE.md) | the specification, version 2.0: lexical structure, the complete grammar, types and conversions, every statement, the run-time guarantees, and the stability promise |
| [docs/KEYWORDS.md](docs/KEYWORDS.md) | every phrase, its role, its C symbol and how faithful the quote is (generated) |
| [docs/QUOTES.md](docs/QUOTES.md) | the quote audit: the film and scene behind every phrase |
| [docs/STD.md](docs/STD.md) | the standard library |
| [docs/DIAGNOSTICS.md](docs/DIAGNOSTICS.md) | every error and warning (generated; `arnoldc explain` prints the details) |
| [docs/DEBUGGING.md](docs/DEBUGGING.md) | `-g`, `#line`, gdb and lldb, sanitizers, panics and internal compiler errors |
| [docs/CHECKLIST.md](docs/CHECKLIST.md) | the self-hosting-grade checklist, and the code that proves each item |
| [docs/MIGRATION.md](docs/MIGRATION.md) | coming from the 1.x jar, and the decisions behind every milestone |
| [CHANGELOG.md](CHANGELOG.md) | what changed in each release |
| [docs/REWRITE_PLAN.md](docs/REWRITE_PLAN.md) | the plan behind ArnoldC 2 |

Every complete program in these documents is compiled and run by `make test`, so the documents cannot drift away from the compiler.

## Dogfood

ArnoldC 2 is written in C, but these programs are written in ArnoldC 2, each over 500 lines, and `make test` builds and tests every one of them:

- [dogfood/legacy_interp](dogfood/legacy_interp/): "I'LL BE BACK", an interpreter for 1.x programs that passes all 89 tests of the original compiler;
- [dogfood/json](dogfood/json/): "TRUE LIES", a strict JSON parser and pretty-printer;
- [dogfood/bf2c](dogfood/bf2c/): "HASTA LA VISTA, BABY", an optimising Brainfuck-to-C compiler that can also interpret and run;
- [tests/selfhost](tests/selfhost/): a small compiler for an arithmetic language that lexes, parses into a tagged-union tree in an arena, evaluates, writes C, runs `cc` and checks the result.

## Compatibility with ArnoldC 1.x

Every program that ran on the old `ArnoldC.jar` compiles unchanged and prints the same bytes with the same exit status. The few places where the JVM did something by accident (16-bit literals, a read-int that lost input, ...) are listed in [docs/MIGRATION.md](docs/MIGRATION.md), each one diagnosed, fixed, or reproduced under `--std=t1`. The 89 tests of the original Scala test suite run in both dialects on every change. The old Scala compiler is kept in `legacy-jvm/` for reference; it is not part of a release.

## Building and testing

`make` builds `./arnoldc`; `make test` runs everything that needs only a C compiler, `make` and a POSIX shell: unit tests, the end-to-end runner over `tests/` and `examples/` in both dialects (with the generated C compiled under `-Wall -Wextra -Wpedantic -Werror`), the documentation tests, the formatter and CLI tests, the fuzzing regressions, the dogfood programs and the keyword freeze check. `make asan`, `make ubsan` and `make test-asan-programs` run it under the sanitizers, `make fuzz` fuzzes the front end, and `make dist` / `make distcheck` build and check a release tarball. The Makefile's header lists every target.

## Credits

ArnoldC was created by [Lauri Hartikka](https://github.com/lhartikk/ArnoldC), who discovered that the semantics of an uttering can be found with the means of computer science; the 1.x keywords, the original test suite and the idea are his. ArnoldC 2 keeps all of it. The quotes belong to the films they come from, and to the man who said them.

Licensed under the Apache License 2.0 ([LICENSE](LICENSE)). YOU HAVE BEEN TERMINATED.
