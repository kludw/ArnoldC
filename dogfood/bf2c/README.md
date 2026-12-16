# bf2c ("HASTA LA VISTA, BABY")

A Brainfuck compiler and interpreter written in ArnoldC 2: one of the three
dogfood programs of milestone M9 (REWRITE_PLAN §8, decision (d3) in
[docs/MIGRATION.md](../../docs/MIGRATION.md)). It reads a Brainfuck program,
folds it into a small tagged-union IR, optimises the common loop idioms, and
then either interprets it or emits a C11 program that behaves identically,
byte for byte and error message for error message.

```text
bf2c [-O0|-O1|-O2] [-o OUT.c] FILE.bf   compile to C11 (stdout without -o, or with -o -)
bf2c [-O0|-O1|-O2] --run FILE.bf        compile to a temporary C file, build it with
                                        $CC (default cc) and run it
bf2c [-O0|-O1|-O2] --interp FILE.bf     interpret (the reference)
bf2c --help
```

## Build and run

```sh
make dogfood-bf2c                      # build build/dogfood/bf2c/bf2c and run its tests
build/dogfood/bf2c/bf2c --interp dogfood/bf2c/tests/progs/hello.bf
build/dogfood/bf2c/bf2c --run dogfood/bf2c/tests/progs/rot13.bf < README.md
build/dogfood/bf2c/bf2c -o primes.c dogfood/bf2c/tests/progs/primes.bf && cc -O2 primes.c
```

By hand, from the repository root: `arnoldc -O2 dogfood/bf2c/bf2c.arnoldc -o
bf2c` (the other modules are found next to the main one).

In `--run` and `--interp` modes bf2c's stdin is the Brainfuck program's input
and its exit status is the program's. `--run` creates a private directory
`$TMPDIR/bf2c-XXXXXX` (default `/tmp`) with `mkdtemp`, so nobody else can
plant or swap a file in it, writes `bf2c.c` there, compiles it with `$CC
-std=c11 -O<level> -o DIR/bf2c` through `std/os.run` (no shell; `$CC` may be
several words, such as `ccache gcc`), runs the result the same way and
removes both files and the directory.

Exit status: 0 on success; 1 for an error in the Brainfuck program
(`FILE:LINE:COL: error: ...` on stderr), a run-time error, a file that
cannot be read or written, or a C compiler that fails (`bf2c: ...`); 2 for
a usage error. A program killed by signal s in `--run` mode gives 128 + s.

## The language

bf2c's Brainfuck, the same in every mode:

- The tape has 30000 cells of one unsigned byte each, all 0 at the start;
  the pointer starts at cell 0. `+` and `-` wrap around (255 + 1 is 0).
- Every byte other than `+ - > < . , [ ]` is a comment.
- `.` writes the cell's byte to stdout. `,` reads one byte from stdin; **at
  the end of the input the cell is left unchanged** (so the usual idiom is
  to clear the cell before reading: `,[.[-],]`).
- Moves are checked: a move that would take the pointer off the tape stops
  the program, after the output so far, with status 1 and
  `FILE:LINE:COL: error: tape pointer out of range (cell C, tape is
  0..29999)`. Consecutive `>` (or consecutive `<`), also when comments
  separate them, form one move, and the error names its first character:
  `<<< <<` from cell 3 fails at the first `<`, cell -2. A `>` next to a
  `<` is never folded, so moves are not cancelled out, and a `+` / `-` run
  that cancels out still separates two runs: `<+-<<` from cell 1 is a move
  of one and a move of two, and fails at the second `<` (the first
  character of the second run), cell -2
  ([tests/progs/fold_cancel.bf](tests/progs/fold_cancel.bf)).
- Brackets must match: each unmatched `]` and each `[` still open at the
  end is an error at its position (all are reported). Loops may nest 200
  deep (deeper is an error, because C compilers limit the nesting of the
  blocks the C is made of).

Columns count bytes from 1; a tab is one column.

## How it works

| Module | |
|---|---|
| [bf2c.arnoldc](bf2c.arnoldc) | the command line, `--run` (a private `mkdtemp` directory, `std/os.run` of `$CC` and of the program) |
| [ir.arnoldc](ir.arnoldc) | the ops: `ir.Op` is an enum tag (`ir.Kind`) plus an anonymous union of payloads (a count, a jump target, a `Mult` record), kept in `std/vec` vectors |
| [parse.arnoldc](parse.arnoldc) | source to ops: folds runs of `+ -` into one `ADD` (mod 256) and runs of `>` or `<` into one `MOVE`, matches brackets with a stack |
| [opt.arnoldc](opt.arnoldc) | `-O1` / `-O2`: innermost loops that are idioms become one op |
| [interp.arnoldc](interp.arnoldc) | the interpreter (any op) |
| [emit.arnoldc](emit.arnoldc) | the C11 emitter (a `str.Builder`) |
| [diag.arnoldc](diag.arnoldc) | the error messages |

The optimisations of `-O1` and `-O2` (the default when compiling; `--interp`
runs the unoptimised ops unless given a level):

| Idiom | Example | Becomes |
|---|---|---|
| run-length folding (always, part of parsing) | `+++++` `>>>` | `t[p] += 5;`, one checked `p += 3;` |
| clear loop: one `ADD` of an odd amount | `[-]` `[+]` `[---]` | `t[p] = 0;` (an even amount could loop forever and is kept) |
| scan loop: one `MOVE` | `[>]` `[<]` `[>>]` | `memchr` for `[>]`, a tight checked loop otherwise |
| multiply / copy loop: only `ADD`s and `MOVE`s, the moves add up to 0, the loop cell changes by exactly -1 or +1 | `[->+>++<<]` `[+<--->]` | `n = t[p]` (or `256 - t[p]`), `t[p + k] += f * n` for every other cell, `t[p] = 0` |

A multiply loop keeps every move of its body as a bounds check, in order,
done once when the loop runs at all, so even its errors are the
unoptimised program's: the first move that would leave the tape is
reported at its own position.

The ops are a tagged union, the shape the self-hosting checklist asks for
([docs/CHECKLIST.md](../../docs/CHECKLIST.md)). A cut-down version, runnable
on its own:

```arnoldc
CRUSH YOUR ENEMIES Kind
    ADD
    MOVE
    OUTPUT
HEAR THE LAMENTATION OF THEIR WOMEN

I'M A CYBERNETIC ORGANISM Op
    HEY CHRISTMAS TREE kind: Kind
    WE'RE TWINS
        HEY CHRISTMAS TREE n: i32
        HEY CHRISTMAS TREE jump: i32
    WE'RE BASICALLY THE SAME
LIVING TISSUE OVER A METAL ENDOSKELETON

IT'S SHOWTIME
    HEY CHRISTMAS TREE code: [4]Op YOU SET US UP {
        Op{kind: Kind.ADD, n: 72},
        Op{kind: Kind.OUTPUT},
        Op{kind: Kind.ADD, n: 33},
        Op{kind: Kind.OUTPUT},
    }
    HEY CHRISTMAS TREE tape: [8]u8
    HEY CHRISTMAS TREE p: i32 YOU SET US UP 0
    TWO WEEKS op IN code
        WHO IS YOUR DADDY AND WHAT DOES HE DO op.kind
            MY DAD IS Kind.ADD
                GET TO THE CHOPPER tape[p] GET UP I'M A COP YOU IDIOT(u8, op.n)
            MY DAD IS Kind.MOVE
                GET TO THE CHOPPER p GET UP op.n
            MY DAD IS Kind.OUTPUT
                WHISPER TO THE HAND I'M A COP YOU IDIOT(i32, tape[p]), " "
        STOP WHINING
    CHILL
    TALK TO THE HAND ""
YOU HAVE BEEN TERMINATED
// EXPECT-STDOUT: 72 105 
```

## Tests

`make dogfood-bf2c` (part of `make dogfood` and so of `make test`) builds
bf2c with `-O2 -Wall -Werror`, checks its C under `-std=c11 -Wall -Wextra
-Wpedantic -Werror`, and runs [tests/run.sh](tests/run.sh):

1. **Hand-written programs**, [tests/progs/](tests/progs): `NAME.bf` with
   its stdin `NAME.in`, expected stdout `NAME.out`, stderr `NAME.err` and
   exit status `NAME.exit` (the last three empty / 0 when absent). Each runs
   with `--interp`, `--interp -O2` and `--run`, and as C at `-O0` and at
   `-O2`, with identical results. They are hello, cat, reverse, rot13, a
   decimal adder, 1 to 100, squares, Fibonacci, primes by trial division,
   wrap-around, multiply / copy loops, scan loops, nesting (60 loops each run
   once, 150 never run, exactly 200 deep), an empty program, moves off the
   tape at both ends (a plain move, a scan loop, a multiply loop), unmatched
   brackets of both kinds and nesting 201 deep. The bigger ones were written
   with a small macro assembler (cells, copies, if-zero, divide by ten) and
   carry a description of how they work in their comments; every expected
   output was also checked against an independent interpreter.
2. **The command line**: usage errors (status 2 and the usage text), a
   missing file, `-o FILE` / `-o -` / stdout giving the same C, an
   unwritable output, `$CC` with several words, a failing and a missing C
   compiler, a run-time error under `--run -O1`, no temporary files left
   behind, and greps proving the idioms are optimised at `-O2` and not at
   `-O0`.
3. **Random programs**: [tests/gen/gen_bf.c](../../tests/gen/gen_bf.c)
   writes `BF2C_GEN_N` (300) programs from a fixed seed, each with the
   result its own C reference interpreter expects (well formed, terminating
   within 200000 steps, mixing runs, I/O, comments, every loop idiom and
   near-idioms, and moves off both ends of the tape); each must give exactly
   that with `--interp`, `--interp -O2` and as C at `-O2` (and every other
   one at `-O0`). `make gen-bf N=1000 SEED=7` runs this part alone with a
   fresh seed.

All the C goes through one batch build (one translation unit per program,
`main` renamed by a `#define`, four compiler processes) linked with
[tests/harness.c](tests/harness.c), which runs every case and compares the
results in one process. Under `make asan` the bf2c binary itself is built
with AddressSanitizer and UndefinedBehaviorSanitizer and any report fails
the case.
