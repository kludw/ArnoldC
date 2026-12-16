# The self-hosting checklist

> "I'm a cybernetic organism. Living tissue over a metal endoskeleton."

ArnoldC 2 is not self-hosting (a compiler for ArnoldC written in ArnoldC is
the optional milestone M10, REWRITE_PLAN §8). Milestone M9 asks for the
next best thing: proof that the language has everything a self-hosting
compiler needs. This page lists each capability and the code that proves
it, in three places:

- **[tests/selfhost/calc_compiler.arnoldc](../tests/selfhost/calc_compiler.arnoldc)**,
  one program that ticks every box: a compiler for a small arithmetic
  language that is also its interpreter. For each source file it lexes,
  parses into a tagged-union syntax tree allocated in an arena, numbers the
  variables through a hash map, evaluates the tree, emits an equivalent C
  program with a string builder, writes it to a file, runs `cc` on it,
  runs the binary and checks that the binary and the evaluator agree. Its
  modules are in [tests/selfhost/calc/](../tests/selfhost/calc) and its
  inputs in [tests/selfhost/calc/programs/](../tests/selfhost/calc/programs).
  It is a runner test, so `make test` runs it (twice: the `good` mode over
  four programs, one of them as deeply nested as the parser allows, the
  `errors` mode over a division by zero, five source errors, two of them
  expressions nested too deeply, and a missing file), also with
  `--strict-c` and under ASan and UBSan (`make test-asan-programs`).
  `make selfhost` runs it alone, with
  [calc_comment_name.arnoldc](../tests/selfhost/calc_comment_name.arnoldc),
  a check of the C file's header comment.
- **The dogfood programs**, each over 500 lines and run by `make dogfood`
  (part of `make test`): [dogfood/legacy_interp](../dogfood/legacy_interp)
  (an interpreter of ArnoldC 1.x that passes the 89 legacy tests),
  [dogfood/json](../dogfood/json) (a strict JSON parser and
  pretty-printer) and [dogfood/bf2c](../dogfood/bf2c) (a Brainfuck
  compiler to C and interpreter).
- The standard library itself ([STD.md](STD.md)), which is written in
  ArnoldC.

## The capabilities

| Capability | In calc_compiler | In the dogfood programs |
|---|---|---|
| **Tagged-union AST** (enum + union + record) | [calc/ast.arnoldc](../tests/selfhost/calc/ast.arnoldc): `ast.Node` is a `Kind` tag plus an anonymous `WE'RE TWINS` union of a number, a variable slot, an operand pointer and a `Bin` record that points back at `Node` | bf2c's `ir.Op` ([ir.arnoldc](../dogfood/bf2c/ir.arnoldc)); the JSON DOM ([json/dom.arnoldc](../dogfood/json/dom.arnoldc)); the 1.x syntax tree ([legacy_interp/ast.arnoldc](../dogfood/legacy_interp/ast.arnoldc)) |
| **Recursion over the AST** | `eval.value` ([calc/eval.arnoldc](../tests/selfhost/calc/eval.arnoldc)), `cgen.node` ([calc/cgen.arnoldc](../tests/selfhost/calc/cgen.arnoldc)) and `ast.size` walk the tree recursively; the parser is recursive descent and takes the operand parser as a function value (`_chain` in [calc/parser.arnoldc](../tests/selfhost/calc/parser.arnoldc)) | the JSON parser and pretty-printer ([json/parse.arnoldc](../dogfood/json/parse.arnoldc), [json/pretty.arnoldc](../dogfood/json/pretty.arnoldc)); the 1.x parser, resolver and verifier replay over nested blocks ([legacy_interp/parser.arnoldc](../dogfood/legacy_interp/parser.arnoldc), [resolve.arnoldc](../dogfood/legacy_interp/resolve.arnoldc), [jvm.arnoldc](../dogfood/legacy_interp/jvm.arnoldc)); the 1.x evaluator walks the same tree with an explicit stack of frames and blocks instead, so deep recursion in a 1.x program costs it no native stack ([legacy_interp/eval.arnoldc](../dogfood/legacy_interp/eval.arnoldc)) |
| **Arena allocation** (`std/arena`) | every `ast.Node` comes from `arena.alloc` in the program's arena, released in one `arena.free` (`ast._node`, `ast.free_program`) | the JSON DOM ([json/dom.arnoldc](../dogfood/json/dom.arnoldc)); the 1.x syntax tree ([legacy_interp/ast.arnoldc](../dogfood/legacy_interp/ast.arnoldc)) |
| **Growable vectors** (`std/vec`) | the token list (`lexer.lex`), the statement list (`ast.add_stmt`), the C compiler's argument list (`compile` in [calc_compiler.arnoldc](../tests/selfhost/calc_compiler.arnoldc)) | bf2c's op, term and check lists and its bracket stack ([ir.arnoldc](../dogfood/bf2c/ir.arnoldc), [parse.arnoldc](../dogfood/bf2c/parse.arnoldc)) |
| **Hash maps** (`std/map`) | variable names to slots: `ast.lookup` and `ast.define` | the 1.x method and variable tables ([legacy_interp/resolve.arnoldc](../dogfood/legacy_interp/resolve.arnoldc)) |
| **String builder** (`str.Builder`) | the whole C program (`cgen.program`), the evaluator's output text (`eval.run`), file paths (`path_in`), error messages ([calc/diag.arnoldc](../tests/selfhost/calc/diag.arnoldc)) | bf2c's C emitter ([emit.arnoldc](../dogfood/bf2c/emit.arnoldc)) and its interpreter's output buffer ([interp.arnoldc](../dogfood/bf2c/interp.arnoldc)); the JSON pretty-printer |
| **File I/O** (`std/fs`, `std/io`) | `fs.read_all` of the source and of the compiled program's results, `fs.write_str` of the C (`one`) | bf2c reads the program and writes `-o OUT.c` or its temporary C ([bf2c.arnoldc](../dogfood/bf2c/bf2c.arnoldc)); json reads a file or stdin ([json/json.arnoldc](../dogfood/json/json.arnoldc)); legacy_interp reads its program and stdin |
| **Process spawn** (`std/os.run`) | `compile` runs `$CC` (default `cc`, several words allowed) on the generated C; `one` runs the binary | `bf2c --run` compiles its C with `$CC` and runs the result (`compile_and_run` in [bf2c.arnoldc](../dogfood/bf2c/bf2c.arnoldc)) |
| **Error reporting with line:col** | `FILE:LINE:COL: error: ...` from the lexer (a bad character, a number too large) and the parser (expected tokens, undefined variables); the `errors` mode checks three of them | bf2c's unmatched brackets and run-time moves off the tape ([diag.arnoldc](../dogfood/bf2c/diag.arnoldc)); json's syntax errors; legacy_interp's 1.x compile errors with the codes and positions of the `.diag` sidecars |
| **Multi-module program** | seven modules: the main program and `calc/{lexer,ast,parser,eval,cgen,diag}`, imported by path (`COME WITH ME IF YOU WANT TO LIVE "calc/lexer"`) and importing each other by bare name | bf2c: seven modules; json and legacy_interp likewise |
| **Command-line arguments** | `IT'S SHOWTIME` takes `args: []str`: the output directory and the source files | every dogfood program parses options (`bf2c [-O0\|-O1\|-O2] [-o OUT.c] [--run\|--interp] FILE.bf`, `json [--indent N\|--compact] ...`) and reports usage errors with status 2 |
| **Exit status** | 0 when every file compiled and agreed, 1 otherwise, 2 for a usage error (`GIVE THESE PEOPLE AIR i32` and `I'LL BE BACK`); it also compares the compiled program's status with the evaluator's | the dogfood convention: 0, 1 for bad input, 2 for usage; bf2c passes on the Brainfuck program's status |

Beyond the list, the programs also lean on: function values (the
parser's `_chain`), slices and for-in loops over them, defers for every
cleanup, `switch` over enum tags, compile-time-checked casts between
pointer types (a `vec.Vec`'s bytes viewed as `[]T`), and i64 arithmetic
that wraps around by definition (the evaluator relies on it, and the C it
generates reproduces it without undefined behaviour).

## What the calc language is

```text
program = { "let" NAME "=" expr ";" | "print" expr ";" }
expr    = term { ("+" | "-") term }
term    = unary { ("*" | "/" | "%") unary }
unary   = "-" unary | NUMBER | NAME | "(" expr ")"
```

`#` starts a comment. Values are i64 and wrap around; `/` and `%` truncate
toward zero (`MIN / -1` is `MIN`, `MIN % -1` is 0); a division by zero
stops the program with `error at LINE:COL: division by zero`. A variable
must be assigned before it is used. The generated C computes every node
into its own `const int64_t` in evaluation order, through helpers that give
those semantics without undefined behaviour, and is compiled with
`-std=c11 -Wall -Wextra -Wpedantic -Werror -O1`.
