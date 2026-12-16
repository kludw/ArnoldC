# Debugging ArnoldC programs: "I'LL BE BACK"

`arnoldc` compiles ArnoldC to C11 and hands the C to your C compiler. The
generated C carries a `#line` directive for every statement, so the debug
information that `cc -g` writes points at your `.arnoldc` file, not at the
generated C. gdb, lldb, sanitizers and crash backtraces all show ArnoldC
lines. This page covers the debugging workflow, the names the generated
code uses, the panic format, internal compiler errors and the test hooks.

## Debug builds: `-g` and `#line`

```sh
arnoldc -g prog.arnoldc -o prog
```

`-g` passes `-g` to the C compiler. On macOS it also runs `dsymutil`, which
writes `prog.dSYM` next to the executable; lldb finds it there. If
`dsymutil` is missing or fails, you get warning W0628
(`-Wno-debug-symbols` silences it). The executable still works, but a
debugger finds no debug information for it.

The default optimisation level is `-O0`, which is the one to debug. At
`-O1` and `-O2` the C compiler may reorder or merge statements, so stepping
jumps around exactly as it does in optimised C.

Every statement of the generated C is preceded by a `#line` directive. In
the debug information, each statement's code therefore belongs to its own
line of the `.arnoldc` file:

```c
#line 2 "prog.arnoldc"
    v_doubled = ((int32_t)ar_mul_u((uint64_t)v_n, (uint64_t)((int32_t)2LL)));
#line 3 "prog.arnoldc"
    return ((int32_t)ar_add_u((uint64_t)v_doubled, (uint64_t)((int32_t)1LL)));
```

The C `main` that starts the program is one C line mapped to the `IT'S
SHOWTIME` line (line 11 of `prog.arnoldc` below), so a breakpoint on the
first statement of `IT'S SHOWTIME` has exactly one location, and the `main`
frame of a backtrace shows the `IT'S SHOWTIME` line. A program without an
entry point maps its do-nothing `main` to the made-up file `<arnoldc main>`.
Likewise a function's prologue (zeroing its locals) belongs to its
`LISTEN TO ME VERY CAREFULLY` line and its epilogue to its closing
`HASTA LA VISTA, BABY` line, so no code claims a blank line or a line past
the end of the file.

The file name in the directive is the path you passed to `arnoldc`. Start
the debugger from the same directory (or set its source path) so that it
can show the source text.

To read the C itself, use `--emit=c` to print it, or `--keep-c` to keep it
next to the output as `prog.c`. The C keeps its `#line` directives, so a
debugger still reports ArnoldC lines. The small runtime helpers
(`ar_div_i32`, `ar_mul_u`, ...) are inline functions in the generated file.
You can step into them, and their frames name the generated C file.

The example program for the rest of this page, `prog.arnoldc`:

```arnoldc
LISTEN TO ME VERY CAREFULLY inner(n: i32) GIVE THESE PEOPLE AIR i32
    HEY CHRISTMAS TREE doubled: i32 YOU SET US UP n YOU'RE FIRED 2
    I'LL BE BACK doubled GET UP 1
HASTA LA VISTA, BABY

LISTEN TO ME VERY CAREFULLY outer(n: i32) GIVE THESE PEOPLE AIR i32
    HEY CHRISTMAS TREE total: i32 YOU SET US UP inner(n) GET UP 100
    I'LL BE BACK total
HASTA LA VISTA, BABY

IT'S SHOWTIME
    TALK TO THE HAND outer(20)
YOU HAVE BEEN TERMINATED
// EXPECT-STDOUT: 141
```

## Names in the debugger

The debugger shows C names. They are readable, and they are injective (no
two ArnoldC names map to the same C name):

| ArnoldC | C name | Example |
|---|---|---|
| local variable or parameter `x` | `v_x` | `doubled` -> `v_doubled` |
| record field `x` | `f_x` | `p.x` -> `p.f_x` |
| function `f` in module `M` | `a_` + segments + `__` + segment of `f` | `inner` in `prog.arnoldc` -> `a_4prog__5inner` |
| global variable `g` | `a_g` + the same segments | `g` in `prog.arnoldc` -> `a_g4prog__1g` |
| record or enum `T` | `t_` + the same segments | `Point` in `prog.arnoldc` -> `t_4prog__5Point` |
| `IT'S SHOWTIME` | `a__showtime` | |
| `@export` and extern functions | their C name, unmangled | `printf` |
| `@export @inline` function `f` | two symbols: the worker `a_` + segments (as for any function) holds the body; the C name is a wrapper | `@export("add_c") @inline add` in `prog.arnoldc` -> `a_4prog__3add` and `add_c` |

An `@export @inline` function is the exception to the `@export` row. Its
body is a `static inline` worker under the mangled function name, and its
exported C name is a small wrapper that calls the worker. Calls from
ArnoldC go straight to the worker, so a breakpoint on the C name stops only
for calls from C hosts and calls through a function value (a function value
is the exported symbol). To stop for every call, break on the worker's
mangled name, or on a source line of the body. The line works for both
symbols, and it also works at `-O1` and above, where the worker may be
inlined into its callers. To list both symbols, use `nm prog | grep add` or
`arnoldc --emit=c prog.arnoldc`. (MIGRATION.md, M9 (b), describes the
worker and the wrapper.)

A segment is the length of a name followed by the name. Inside a segment,
`_` is doubled, and any other byte outside `[A-Za-z0-9]` (or a leading
digit) becomes `_x` plus two hex digits. The module path is the file stem
for the main file (`prog`). For an imported module it is the import path
without `.arnoldc`, one segment per `/` component. For example, `send_all`
in module `net/proto-v2` becomes `a_3net11proto_x2dv2__9send__all`.
Generated temporaries are `a_t1`, `a_t2`, ... and carry no source name.

## lldb (macOS)

```text
$ arnoldc -g prog.arnoldc -o prog
$ lldb ./prog
(lldb) breakpoint set --file prog.arnoldc --line 3
Breakpoint 1: where = prog`a_4prog__5inner + 40 at prog.arnoldc:3:41, address = 0x...
(lldb) run
* thread #1, queue = 'com.apple.main-thread', stop reason = breakpoint 1.1
    frame #0: 0x... prog`a_4prog__5inner(v_n=20) at prog.arnoldc:3:41
   1    LISTEN TO ME VERY CAREFULLY inner(n: i32) GIVE THESE PEOPLE AIR i32
   2        HEY CHRISTMAS TREE doubled: i32 YOU SET US UP n YOU'RE FIRED 2
-> 3        I'LL BE BACK doubled GET UP 1
                                         ^
(lldb) bt
  * frame #0: 0x... prog`a_4prog__5inner(v_n=20) at prog.arnoldc:3:41
    frame #1: 0x... prog`a_4prog__5outer(v_n=20) at prog.arnoldc:7:12
    frame #2: 0x... prog`a__showtime at prog.arnoldc:12:12
    frame #3: 0x... prog`main(argc=1, argv=0x...) at prog.arnoldc:11:59
(lldb) frame variable
(int32_t) v_n = 20
(int32_t) v_doubled = 40
(lldb) finish
Return value: (int32_t) $0 = 41
    frame #0: 0x... prog`a_4prog__5outer(v_n=20) at prog.arnoldc:7:10
-> 7        HEY CHRISTMAS TREE total: i32 YOU SET US UP inner(n) GET UP 100
(lldb) next
    frame #0: 0x... prog`a_4prog__5outer(v_n=20) at prog.arnoldc:8:12
-> 8        I'LL BE BACK total
(lldb) print v_total
(int32_t) 141
```

`b prog.arnoldc:3` is the short form of the breakpoint command. lldb shows
`line:column`: the column is that of the C expression the stop is in,
mapped to the `.arnoldc` line (columns within a line are approximate; lines
are exact). `step` and `next` move one ArnoldC statement at a time, and
`finish` returns from the current function. `step` also enters the inline
runtime helpers (`ar_mul_u`, ...); `finish` gets you out again.

## gdb (Linux)

```text
$ arnoldc -g prog.arnoldc -o prog
$ gdb -q ./prog
(gdb) break prog.arnoldc:3
Breakpoint 1 at 0x...: file prog.arnoldc, line 3.
(gdb) run
Breakpoint 1, a_4prog__5inner (v_n=20) at prog.arnoldc:3
3           I'LL BE BACK doubled GET UP 1
(gdb) bt
#0  a_4prog__5inner (v_n=20) at prog.arnoldc:3
#1  0x... in a_4prog__5outer (v_n=20) at prog.arnoldc:7
#2  0x... in a__showtime () at prog.arnoldc:12
#3  0x... in main (argc=1, argv=0x...) at prog.arnoldc:11
(gdb) info locals
v_doubled = 40
(gdb) print v_doubled
$1 = 40
(gdb) finish
Run till exit from #0  a_4prog__5inner (v_n=20) at prog.arnoldc:3
0x... in a_4prog__5outer (v_n=20) at prog.arnoldc:7
7           HEY CHRISTMAS TREE total: i32 YOU SET US UP inner(n) GET UP 100
Value returned is $2 = 41
(gdb) next
8           I'LL BE BACK total
(gdb) print v_total
$3 = 141
```

`tests/debug/check_debugger.sh` (`make test-debug`) runs these sessions:
gdb where it is installed (CI installs it on Ubuntu), lldb where it can
attach. On both platforms it also checks that the DWARF line table maps the
statements to `.arnoldc` lines, using `readelf`/`objdump` decodedline on
Linux and `dwarfdump --debug-line` on the dSYM on macOS. A debugger that
cannot attach in a sandbox (no ptrace in a container, no debugserver
rights) is skipped and the reason printed. If `CHECK_DEBUGGER_REQUIRE="gdb
lines"` is set, such a skip fails the check instead.

## Panics and backtraces

A run-time failure is a panic. The program prints one line to stderr and
exits with status 1, without running pending `REMEMBER WHEN I SAID I'D
KILL YOU LAST` defers:

```arnoldc
LISTEN TO ME VERY CAREFULLY average(total: i32, count: i32) GIVE THESE PEOPLE AIR i32
    I'LL BE BACK total HE HAD TO SPLIT count
HASTA LA VISTA, BABY

IT'S SHOWTIME
    TALK TO THE HAND average(300, 3)
    TALK TO THE HAND average(300, 0)
YOU HAVE BEEN TERMINATED
// EXPECT-STDOUT: 100
// EXPECT-EXIT 1
// EXPECT-STDERR-CONTAINS: WHAT THE FUCK DID I DO WRONG: HE HAD TO SPLIT BY ZERO (
// EXPECT-STDERR-CONTAINS: DEBUGGING.arnoldc:2:24)
```

Saved as `score.arnoldc`, it prints `100` and then:

```text
WHAT THE FUCK DID I DO WRONG: HE HAD TO SPLIT BY ZERO (score.arnoldc:2:24)
```

The location is `file:line:column` of the operator that failed. The same
format covers index out of bounds, null dereferences, failed `TRUST ME`
assertions, bad numeric input, out-of-memory and `WHAT THE FUCK DID I DO
WRONG "message"` panic statements.

Crashes caught by the runtime's signal handler are the exception: a stack
overflow, a segmentation fault, or a null dereference that `--unchecked`
let through to the hardware print only `WHAT THE FUCK DID I DO WRONG:
stack overflow` (or `segmentation fault`, `null dereference`, ...) with no
`(file:line:col)`, because a signal handler cannot know which statement was
running. Exit status is 1 all the same. To find the line, run the program
with `ARNOLDC_PANIC=abort` under a debugger (below): it stops on the
faulting statement.

To get a backtrace, set `ARNOLDC_PANIC=abort`. The runtime then calls
`abort()` instead of `exit(1)`, so a debugger stops at the panic and the
system writes a core dump if core dumps are enabled:

```text
$ arnoldc -g score.arnoldc -o score
$ lldb --batch -o 'process launch --environment ARNOLDC_PANIC=abort' -k bt ./score
WHAT THE FUCK DID I DO WRONG: HE HAD TO SPLIT BY ZERO (score.arnoldc:2:24)
* thread #1, stop reason = signal SIGABRT
  ...
    frame #3: score`ar_panic_finish(text="HE HAD TO SPLIT BY ZERO", file="score.arnoldc", line=2, col=24) at arnold_rt.c:122:34
    ...
    frame #6: score`ar_div_i32(a=300, b=0, file="score.arnoldc", line=2, col=24) at score.c:452:1
    frame #7: score`a_5score__7average(v_total=300, v_count=0) at score.arnoldc:2:12
    frame #8: score`a__showtime at score.arnoldc:7:12
```

With gdb: `ARNOLDC_PANIC=abort gdb -batch -ex run -ex bt ./score`. Under
`ARNOLDC_PANIC=abort` the exit status is that of `abort()` (SIGABRT, 134 in
a shell) instead of 1.

## Sanitizers on generated programs

`ARNOLDC_SANITIZE=LIST` builds the program and its runtime with
`-fsanitize=LIST`:

```sh
ARNOLDC_SANITIZE=address,undefined arnoldc -g prog.arnoldc -o prog
UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 ./prog
```

The generated C has no undefined behaviour by construction: arithmetic
wraps, shifts are masked, conversions saturate and division is checked. So
a sanitizer report from a program means a bug in arnoldc, unless the
program calls C code through `I'M A FRIEND OF SARAH CONNOR` externs. Please
report it. Under a sanitizer the runtime does not install its own SIGSEGV
handler, so the sanitizer reports segfaults and stack overflows itself.
`make test-asan-programs` runs the whole test suite this way.

The runtime archive is built once per flag set and cached
(`arnoldc --print-runtime` prints its path). When no cache directory is
writable, arnoldc builds the runtime in its temporary directory instead
(W0638, off by default: `-Wruntime-cache`).

## Internal compiler errors

Error E0699, `I'M A CYBORG, NOT PERFECT: internal compiler error`, is a bug
in arnoldc, not in your program:

```text
arnoldc: error[E0699]: I'M A CYBORG, NOT PERFECT: internal compiler error: lowering: ...
   = help: this is a bug in arnoldc, not in your program; please report it with the source file
```

The message names the compiler phase (lexer, parser, sema, lowering,
emission, or fmt's safety net). The compilation stops without writing C or
an executable, and the exit status is 1. To report one, attach the
`.arnoldc` file (and its imports), the exact command line and `arnoldc
--version`. `--emit=ast` and `--emit=lir` show how far the compiler got.
`--diag-format=json` gives the same report in machine-readable form.

A C compiler that rejects or crashes on the generated C is an arnoldc bug
too (or one of the C compiler's own limits): E0639 reports a crash, E0635 a
failed runtime build. `--keep-c` keeps the C file so you can reproduce the
failure by hand.

## Test hooks

These exist for the test suite. You do not need them for normal use, but
they are documented here so that their effect is never a surprise.

| Hook | Effect |
|---|---|
| `ARNOLDC_INTERNAL_TEST=ice` | the compiler reports an E0699 internal compiler error right after lowering, as a broken sema guarantee would (no C, no executable, exit 1). Compiled into every build; any other value is ignored. Used by `tests/cli/e0699_ice.sh` |
| `TMPDIR` | where arnoldc creates its temporary directory; a missing or unwritable directory gives E0634 |
| `--cc=PATH` / `CC` | the C compiler. The CLI tests point it at small scripts that fail, crash or are missing to produce E0633, E0635 and E0639 |
| `XDG_CACHE_HOME` | the runtime cache's parent directory (W0638 when unwritable) |
| `ARNOLDC_STD`, `ARNOLDC_PATH` | std modules from a directory instead of the embedded copy; module search path |
| `ARNOLDC_PANIC=abort` | panics call `abort()` (see above) |
| `ARNOLDC_SANITIZE=LIST` | sanitizers for generated programs (see above) |
| `ARNOLDC_TIME_PHASES=1` | the compiler prints the time of each phase on stderr (see "Phase timer" below) |

## Phase timer

`ARNOLDC_TIME_PHASES=1` makes a compilation print, on stderr and after it
ends (whatever the outcome), how long each phase of the compiler took, in
milliseconds of wall-clock time, plus the peak resident set size. It is
for finding out where a slow compile spends its time; `make bench` uses
it (the performance gate: `arnoldc --emit=c` over a generated
100,000-line program in at most a second, `BENCH_LIMIT`).

```text
$ ARNOLDC_TIME_PHASES=1 arnoldc --emit=c bench.arnoldc -o bench.c
arnoldc: phase times (ARNOLDC_TIME_PHASES; wall clock, ms):
  lex          37.1  (a separate lex-only pass: 6 modules, 100121 lines, 922225 tokens)
  parse        36.5  (load 73.5 minus lex: parsing, imports, compile-time ifs)
  sema         22.8
  lir          19.1
  emit         87.5  (29.7 MB of C)
  total       198.1  (the compilation, without the lex-only pass)
  peak RSS    409.1 MB  (arena: 356.9 MB handed out)
```

- `load` is everything up to sema: reading every module, lexing and
  parsing it (the parser pulls tokens from the lexer as it goes, so the two
  are interleaved), following imports and evaluating compile-time ifs. To
  separate them, the timer lexes every loaded module once more, alone,
  after the compilation (with a scratch compiler, so no diagnostic is
  reported twice): that is `lex`, and `parse` is `load` minus `lex`.
- `sema` is name resolution, type checking and flow analysis; `lir` is
  lowering; `emit` is C emission (and the `--emit-header` header). A build
  adds `cc`: the C compiler, the link and the runtime cache.
- `total` runs from the start of the compilation to its end; the
  difference from the sum of the phases is writing the output. Under
  `arnoldc run` the report comes out when the executable is built, before
  the program starts, so neither `total` nor any phase includes the run.
- Any value but empty and `0` turns it on. It costs one `getenv` when off,
  and never changes the output.

## Fuzzing the compiler

`tests/fuzz/` holds four fuzz targets that drive the compiler as a library:

- `fuzz_lex`: the lexer.
- `fuzz_parse`: the lexer and the parser.
- `fuzz_check`: parse, compile-time `if`, imports, sema, lowering and C
  emission, without running cc.
- `fuzz_fmt`: the `arnoldc fmt` invariants.

`make fuzz FUZZ_TARGET=fuzz_check FUZZ_TIME=900` runs one target under
ASan and UBSan. It uses libFuzzer where `$CC -fsanitize=fuzzer` links (clang
on Linux; the nightly CI job). Elsewhere it uses the portable
coverage-guided driver `tests/fuzz/standalone.c` (Apple clang, gcc).
`make fuzz-all` runs the four targets in turn.

A finding is written to `build/fuzz/artifacts/<target>/crash-<sha1>`
(also `timeout-`, `oom-`, and `slow-unit-` for slow inputs, which are
reported but do not fail the run). Replay it with the binary that found
it. The build directory is named after the engine and the coverage
flavour: `standalone-inline8` (clang), `standalone-pc` (gcc) or
`libfuzzer-libfuzzer`:

```sh
build/fuzz/standalone-inline8/bin/fuzz_check path/to/crash-<sha1>
```

A target reports a violated property, such as an E0699 internal compiler
error or `fmt` output that does not re-parse, by printing it and calling
`abort()`. Once the cause is fixed, the input goes into
`tests/fuzz/regressions/<target>/`. `make test` replays every file there
through every target (`make test-fuzz-regressions`).
