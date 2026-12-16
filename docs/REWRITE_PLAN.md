# ArnoldC 2 "Judgment Day": rewriting ArnoldC in C as a real C-class systems language

**TL;DR**
- **Approach.** We replace the Scala, parboiled and JVM-bytecode toolchain with one dependency-free C11 compiler, `arnoldc`. Its pipeline is phrase-trie lexer, then recursive-descent and Pratt parser, then typed semantic analysis, then a small lowered IR (LIR), then portable C11. The system `cc` (clang on macOS arm64, gcc or clang on Linux x86-64) turns that C into a native executable.
- **Language scope.** The language grows to C level: sized integers, floats, bool, pointers, arrays, slices, `str`, structs, unions, enums, typedefs, function pointers, consts, globals, full control flow (for, do-while, switch, break/continue, goto, defer), modules, compile-time conditionals, and a libc FFI that supports varargs in both directions. Every new construct is spelled with an Arnold one-liner. Symbolic C operators are also accepted as exact aliases, so bit-heavy code stays writable.
- **Legacy compatibility.** The new grammar is a superset of the old one. Every existing program compiles unchanged and keeps its JVM-era behaviour: 32-bit wrapping `int`, strictly top-to-bottom `GET TO THE CHOPPER` chains, separate namespaces for methods and variables, and the implicit `return 1` quirk. The few places where the JVM build behaved accidentally are listed in §1.1: each is diagnosed at compile time, reproduced under `--std=t1` (16-bit literals, function-wide scoping), or fixed outright and documented in `docs/MIGRATION.md` (Scanner buffering). All 89 Scala tests are ported first and, together with frozen outputs from the released jar, act as the gate for deleting the JVM code.
- **Defined semantics.** The C backend handles registers, ABIs, `-O2` and lldb/gdb (through `#line`). An explicit lowering stage removes C's undefined behaviour: arithmetic wraps, evaluation is left to right, small integers truncate, shifts are masked and computed unsigned, float-to-int conversions saturate, and integer division by zero is checked.
- **Plan shape.** There are 10 milestones, M0 to M9, always green from M1 on (M0 commits the ported legacy cases as expected failures). Hello world runs natively at M0. M1 reaches legacy parity, M6 gives a usable C replacement, and M9 is 1.0, proven by a self-hosting-grade feature checklist. Self-hosting and a native backend are optional work after 1.0.

---

## 1. Goals and non-goals

**Goals**
1. **A real language.** Anything you would write in C11 without the preprocessor should be expressible in ArnoldC 2, with defined semantics wherever C has undefined behaviour.
2. **Still the meme.** Every statement starts with an Arnold quote, and every operator and declaration form has an Arnold phrase. Errors still shout `WHAT THE FUCK DID I DO WRONG`.
3. **Full backward compatibility.** Every ArnoldC 1.x program that the JVM build ran produces byte-identical stdout and the same success or failure status, except for the divergences listed in §1.1, each of which is diagnosed at compile time, reproduced exactly under `--std=t1`, or fixed in both dialects, documented in `docs/MIGRATION.md` and excluded from the jar differential (§9, item 6). The 8 legacy negative tests and the legacy error classes (duplicate variable, malformed identifier, undeclared variable or method, arity, return misuse, unclosed blocks) stay compile errors, with better messages. Otherwise the grammar is a superset, so some programs 1.x rejected now compile.
4. **A small, dependency-free compiler.** C11, a single Makefile, nothing beyond libc and the system `cc`. It must build warning-free with clang and gcc on macOS arm64 and Linux x86-64.
5. **Real interop.** Calling libc and other C libraries (including printf-style varargs and qsort-style callbacks) must be ABI-correct. ArnoldC code must also be callable from C.
6. **Always shippable.** Every milestone ends with a working compiler and named example programs, and every milestone from M1 on ends with a green legacy suite (at M0 the 89 ported cases are committed as expected failures).

**Non-goals (1.0)**
- Writing our own native code generator, register allocator or object-file writer. The C backend stays the reference permanently, and QBE or a native backend is optional after 1.0.
- Generics, methods or classes, operator overloading, a garbage collector, RAII, exceptions, threads or atomics in the language. Threads remain reachable through FFI.
- A textual preprocessor. Modules, consts and compile-time `if` cover its jobs.
- Bitfields and `restrict`. Bitfields are reachable through masks and shifts (or an `@packed` record of whole bytes); `restrict` is an optimisation hint the C backend does not need.
- Windows support. Keeping the JVM backend.
- Reproducing JVM implementation accidents by default. The bug that let methods read main's locals becomes a compile error; the other accidents are listed in §1.1.

### 1.1 Legacy divergences

The 1.x compiler was a thin parboiled-to-ASM translator, and a few of its behaviours were accidents of the JVM rather than language design. Each one below has a fixed default-mode behaviour, a diagnostic where the difference is observable at compile time, a `--std=t1` behaviour, and an entry in `docs/MIGRATION.md`.

| 1.x behaviour (source) | Default mode | `--std=t1` |
|---|---|---|
| **Integer literals were truncated to 16 bits.** `NumberNode` emits `SIPUSH number`, and ASM keeps only the low 16 bits, so `YOU SET US UP 100000` printed `-31072`. | Literals are true 32-bit values. Any literal outside `[-32768, 32767]` in a statement form that 1.x accepted gets warning **W0005**, which shows the value the JVM would have produced. `-2147483648` is exempt (next row). | Reproduces the truncation exactly (`(int16_t)` of the low 16 bits), so differential runs against the jar are meaningful. `-2147483648` is exempt (next row). |
| **`-2147483648` crashed the compiler** (`-matched.toInt` on `"2147483648"` throws `NumberFormatException`). | Accepted: unary minus is folded into the literal before the range check (§4.1), giving the full 32-bit value. No W0005, because the jar never produced a value for it; like any program 1.x rejected, it simply compiles now (§1, Goal 3). | Same as default: the folded `-2147483648` is **not** truncated to 16 bits (which would give 0), because there is no 1.x behaviour to reproduce. |
| **Read-int created a new `java.util.Scanner` per read.** Each Scanner buffers up to 1 KB, so with piped or file input the second read lost data and threw `NoSuchElementException` (exit 1). `Scanner.nextInt` also accepted locale grouping (`1,234`). | Every read continues exactly where the previous one stopped, using the grammar in §4.11. No grouping separators. | Same as default. Programs with more than one read are excluded from the jar differential (§9). |
| **One symbol table per method:** a declaration inside an `if` or `while` body was function-scoped, so declaring the same name in both branches was `DUPLICATE VARIABLE`, and a name declared in a block was resolvable after it. | C-style block scoping: each branch and loop body is a scope, the two-branch case compiles, and use after the block is `VARIABLE: x NOT DECLARED!`. | Function-wide scoping with legacy `DUPLICATE VARIABLE` semantics, and a use after the declaring block compiles. Its run-time behaviour is **not yet verified** against 1.x: 1.x required `YOU SET US UP` on every declaration and wrote V1_7 classes with `ClassWriter(0)` (no stack-map frames), so a local that is unassigned on some path to the use most likely failed JVM verification at load time (no output, exit 1). The M1 jar goldens include such programs, and t1 reproduces exactly what they record: either that load-time failure (detected statically with the verifier's definite-assignment rule, exiting 1 before main runs) or the value read. If t1 ends up deliberately differing, the difference is added here and to `docs/MIGRATION.md`. |
| **Duplicate method names and several `IT'S SHOWTIME` blocks** parsed, then produced an invalid class file that failed at load time (exit 1). | Compile errors E0203 (duplicate function) and E0204 (more than one main). | Same as default. |
| **Methods could read main's locals** through shared JVM slot numbers. | Compile error (`VARIABLE: x NOT DECLARED!`). | Same as default. |
| **Source bytes went through the platform charset**, so a Latin-1 file printed whatever the JVM's decoder made of it. | String-literal bytes pass through unchanged; invalid UTF-8 gets warning W0004, never an error. | Same as default. |

Deliberately **preserved**: 32-bit wrapping `int`, top-to-bottom chains, the implicit `return 1`, int truthiness, separate namespaces for methods and variables (§4.4), `%` taking the dividend's sign, and exit status 1 on any runtime failure.

---

## 2. Key decisions

| Decision | Choice | Why |
|---|---|---|
| Implementation language | **C11** (`-std=c11 -Wall -Wextra -Wpedantic -Werror`), no compiler extensions in the compiler's own source; it also builds as C17 | C11 is available on every target. It gives `_Static_assert`, anonymous unions and `stdint.h`, and nothing exotic. |
| Build system | **One POSIX Makefile** that also works with the GNU make 3.81 macOS ships. No cmake, no configure. Targets: `all test test-legacy unit asan ubsan fuzz install clean` | cmake is not installed on the host. The project is small enough that a hand-written Makefile is simpler than any generator. |
| Backend | **Emit portable C11, then call `$CC`/`cc`** through `posix_spawnp` with `-std=c11 -fwrapv -fno-strict-aliasing -fno-delete-null-pointer-checks -O{0,1,2} [-g]` (the user's `-O` level passed through unchanged), plus `#line` directives back to `.arnoldc`. The generated C is ISO C11 plus a small, documented set of gcc/clang attributes (`packed`, `aligned`, `visibility("default")`, `noinline`/`always_inline`), each used only through a macro in `arnold_rt_api.h` (`AR_PACKED`, `AR_EXPORT`, ...) | Register allocation, both C ABIs, struct-by-value passing, Apple arm64 varargs, `-O2` and debuggers all come for free. The project's effort goes into the language, not codegen. All three judges favoured this. |
| Supported C compilers | **clang and gcc only** (probe `$CC`, then `cc`, `clang`, `gcc`) | We rely on their documented behaviour: `-fwrapv` and modulo conversion when narrowing to a signed type. |
| Translation unit model | **Whole program → one generated TU** (main file, every imported module, the std modules in use) plus **one separate runtime TU** that is compiled once and cached. Every symbol that is neither `@export` nor `extern` is emitted `static`, so two ArnoldC objects (or an ArnoldC object and a C program) never clash at link time. The `ar_` prefix is reserved for the runtime. | A single TU avoids stale per-module caches and cross-TU layout drift (a fatal flaw in the language-designer proposal). Keeping the runtime separate means the user TU never includes libc headers, so hand-written `extern` prototypes cannot conflict with `<stdio.h>` (a fatal flaw in the ship-first proposal). |
| IR | **Typed AST → LIR → C.** LIR is structured three-address code with typed temps; its expressions have no side effects. | LIR fixes left-to-right evaluation order, short-circuit evaluation with side effects, small-integer truncation after C's integer promotion, defer expansion at every exit, runtime-check insertion and legacy-chain lowering. `emit_c.c` then stays a simple pretty-printer, and a later QBE or native backend can plug in at the same point. |
| Compiler memory | **Arenas only, never freed**, all owned by a `Compiler` context struct. **No mutable globals.** Interned strings compare by pointer. Structural types are hash-consed, so type equality is pointer equality. | Simple and fast. The compiler can run as a library inside unit tests and libFuzzer harnesses. |
| Runtime | `runtime/arnold_rt.c` (print, read, panic, signal handler, alloc, stdio/errno shims) is embedded in the compiler binary as a string and compiled on first use into the cache directory (`$XDG_CACHE_HOME/arnoldc`, else `~/Library/Caches/arnoldc` on macOS and `~/.cache/arnoldc` on Linux), or into the temp dir on every build if no cache is writable. The cache key hashes the compiler version, the cc identity (resolved path plus `--version` output), the target triple, the sanitizer set, `-g`, `-O` and every other flag that affects code generation, so an ASan build always links an ASan runtime. The object is written to a temporary file in the same directory and published with an atomic `rename(2)`, so parallel cold-cache builds (the test runner) never see a torn file; the loser of a race simply discards its copy. A runtime built with sanitizers does not install its own SIGSEGV handler. `runtime/arnold_rt_api.h` is pasted into every generated TU and contains exactly four things: the freestanding headers `<stdint.h>`, `<stddef.h>`, `<stdbool.h>` and `<stdarg.h>` (the last for `va_list` and `va_copy`); the `AR_*` attribute macros (`AR_PACKED`, `AR_ALIGNED(n)`, `AR_EXPORT`, `AR_NOINLINE`, `AR_ALWAYS_INLINE`); the static-inline arithmetic helpers; and the `ar_*` prototypes. | Nothing to install, the compiler stays a single binary, and the user TU has no libc prototypes. |
| Legacy strategy | **One superset grammar, no editions.** A program's semantics depend on the *shape* of each construct (legacy chain versus one-line expression, untyped versus typed method), never on a file extension or mode. `--std=t1` is a strict mode that disables every new phrase and reproduces the accidents listed in §1.1 (16-bit literals, function-wide scoping); it exists for differential testing against the jar and as an escape hatch. | Choosing editions by file extension gives mixed-module programs incoherent semantics (fatal flaw in the native-purist proposal). |
| Keyword policy | **Every new keyword is a multi-word phrase.** Single words are never reserved. The two single-word legacy keywords `BULLSHIT` and `CHILL` are **soft**: keywords at statement start (and `BULLSHIT` as the ternary separator in infix position), identifiers everywhere else. The contextual words are defined per construct (§4.1): `FROM`, `UNTIL`, `BY`, `IN` in a `TWO WEEKS` header, `AS` after an import path, and the lowercase type-grammar words `const`, `volatile` and `fn` in type position. Phrase tokens keep per-word spans, so the parser can split a phrase back into identifiers in a legacy atom list. Builtins are `@`-intrinsics; primitive type names live in a universe scope that user code can shadow. | No valid legacy program changes meaning: every legacy identifier slot accepts every legacy identifier, including `CHILL`, `BULLSHIT`, and phrase-looking runs such as `DO IT NOW f GET UP`. The lexicon's single-word proposals (`NOW`, `NEGATIVE`, `AFFIRMATIVE`, `JUNIOR`) are rejected. |
| Operators | **Arnold phrases are canonical. Symbols are exact aliases per operator role**: a symbol is accepted wherever the phrase for the same role is. The symbols `*`, `&` and `-` each serve more than one role and are resolved by the parser from their position (prefix, infix or type), whereas each phrase is valid only in its own role (§4.4). **C precedence**, except that mixing bitwise and comparison operators without parentheses is an error. | Phrases keep the joke. Symbols keep systems code writable. C precedence lets the expression oracle compare directly against clang. The parenthesis rule removes C's `a & b == c` trap without changing the meaning of any accepted program. |
| Single source of truth | `src/front/keywords.def`: `X(TOK, "PHRASE", class, since, confidence, "doc")` | It generates the token enum, the trie, the Pratt table, the docs, the declaimer, the editor grammar and the typo suggestions. Renaming a quote is a one-line change plus `fmt`. |
| File extension | **`.arnoldc`** for everything. The output binary is named after the file with `.arnoldc` removed (`hitlist.arnoldc` → `./hitlist`). If the input has no `.arnoldc` extension, or the derived path would name the input itself (same path, or same device and inode), the output is `<input>.out` instead; an explicit `-o` that names the input is an error. The compiler never overwrites its own source. | Continuity with the existing language. The legacy tool always appended `.class`, so it could not clobber its input either. |
| CLI | `arnoldc [build] file.arnoldc [-o out]` · `arnoldc run file.arnoldc [-- args]` · `arnoldc check` · `arnoldc fmt [--migrate\|--arnold]` · `arnoldc explain E0302` (any E or W code) · `arnoldc declaim`. Flags: `-O0..2 -g --checked/--unchecked -c [--main] --emit=tokens\|ast\|lir\|c --emit-header=file.h --keep-c -I -L -l -D name=val --cc --std=t1\|t2 --diag-format=human\|json --plain --error-limit=N -W<name> -Werror --list-keywords --print-runtime`. **The legacy forms `arnoldc -run file.arnoldc` and `arnoldc -declaim file.arnoldc` keep working.** | Familiar, mirrors `cc`/`go`, and stays compatible with the old jar usage. |
| Checks policy | `--checked` (bounds, null and slice checks) is the default at `-O0`, and `--unchecked` at `-O1` and `-O2`. Integer division by zero is **always** checked, whichever mode is selected (float division follows IEEE). Panics exit with status **1** (the JVM's uncaught-exception status), not `abort()`; set `ARNOLDC_PANIC=abort` to get a core dump. | Matches legacy behaviour, keeps CI fast and avoids macOS ReportCrash. |

---

## 3. Architecture

### 3.1 Pipeline

```
 .arnoldc files
     │
     ▼
 [source]  load, strip UTF-8 BOM, CRLF → LF, UTF-8 check (warn only), line tables ── Span{file, lo, hi}
     │
     ▼
 [lexer]   on demand (the parser pulls tokens): word-trie longest match over keywords.def,
           phrase tokens keep per-word spans; idents, literals, @-literals/intrinsics,
           symbols, NEWLINE tokens (suppressed inside ( [ { )            --emit=tokens
     │
     ▼
 [parser]  recursive descent (decls/stmts, BlockStack recovery)
           + Pratt (expressions) + parse_type + parse_legacy (chains,
           space-separated calls, MARS, read-int); re-splits phrase
           tokens in identifier slots and legacy atom lists              --emit=ast
     │
     ▼
 [modules] worklist, starting from the main file; for each module as it is parsed:
           [comptime] evaluate its top-level compile-time ifs (@os/@arch/@debug/-D only),
           then follow the COME WITH ME IF YOU WANT TO LIVE imports that survive:
           relative → -I → $ARNOLDC_PATH → embedded std; new modules join the worklist
     │
     ▼
 [sema]    collect all top-level decls (order-independent) → resolve types
           → consteval (consts, array sizes, enum values; on demand, cycle-checked) → layout
           → check bodies (conversions made explicit as Cast nodes; case labels folded)
           → static asserts → flow
     │
     ▼
 [lower]   typed AST → LIR: temps in source order, short-circuit to branches,
           legacy chain fold, defer expansion, runtime checks, small-int truncation  --emit=lir
     │
     ▼
 [emit_c]  one named typedef per array/slice/fn type in dependency order, mangled names,
           non-exported symbols static, #line per statement               --emit=c, --emit-header
     │
     ▼
 [driver]  cc -std=c11 -fwrapv ... prog.c  +  cached arnold_rt.o  -lm  [-l...]  → ./prog
           (-c → prog.o without main, linked by C projects against libarnold_rt.a;
            `run` → exec, propagate status)
```

### 3.2 Source tree

```
Makefile                      all/test/test-legacy/unit/asan/ubsan/fuzz/install/clean; clang+gcc; GNU make 3.81-compatible
src/main.c                    CLI parsing, subcommand dispatch, legacy -run/-declaim aliases
src/compiler.{h,c}            Compiler context: arenas, interner, diag sink, options (no globals anywhere)
src/util/arena.{c,h}          chunked bump allocator
src/util/vec.h                type-safe stretchy-buffer macros (vec_push, vec_len)
src/util/map.{c,h}            open-addressing hash map keyed by interned pointers
src/util/intern.{c,h}         string interning (StrId = canonical const char*)
src/util/strbuf.{c,h}         growable byte buffer with printf-style appends
src/util/utf8.{c,h}           UTF-8 checking (warnings only) and column computation
src/util/path.{c,h}           path joining and normalisation for module search
src/diag/codes.def            every diagnostic: code, severity, default flag, short text
src/diag/diag.{c,h}           collection, error limit, -W flags, -Werror, poisoned-type cascade suppression
src/diag/render.c             human renderer: banner, carets, labels, notes, colour on TTY only
src/diag/json.c               --diag-format=json (for the test runner and a future LSP)
src/diag/suggest.c            word-level Damerau-Levenshtein over phrases and in-scope identifiers
src/front/source.{c,h}        SourceFile{path,text,line_starts}, Span → line:col
src/front/keywords.def        X-macro table of every Arnold phrase (single source of truth)
src/front/trie.{c,h}          word trie built from keywords.def; in-phrase punctuation (' , !) is part of the words (§4.1)
src/front/lexer.{c,h}         pull lexer; Token{kind, span, word_spans, flags, union{u64 i; double f; StrId s}}; lex_resplit()
src/front/ast.{h,c}           tagged-union Decl/Stmt/Expr/TypeExpr, arena-allocated, each with Span
src/front/ast_dump.c          deterministic S-expression dump for golden tests
src/front/parse.c             declarations and statements, BlockStack{opener, span, expected closer}
src/front/parse_expr.c        Pratt parser; binding powers generated from keywords.def
src/front/parse_type.c        type grammar: *T  [N]T  []T  fn(A,B) R (R mandatory)  const  volatile  names  phrase aliases
src/front/parse_legacy.c      legacy chain, `DO IT NOW f a b`, GET YOUR ASS TO MARS, read-int
src/sema/types.{c,h}          hash-consed Type, sizes/alignment per target, struct layout
src/sema/comptime.c           per-module pre-pass: evaluate a module's top-level compile-time ifs as it is loaded, before its imports are followed and before resolve.c runs
src/sema/scope.{c,h}          Scope/Symbol, universe scope (primitive and c_* types), function namespace for legacy calls
src/sema/module.{c,h}         import graph, qualified names, `_private` visibility
src/sema/resolve.c            pass 1: collect all top-level decls across modules
src/sema/check_decl.c         pass 2: types, layouts, by-value recursion detection
src/sema/check_stmt.c         statements, lvalues, legacy method rules
src/sema/check_expr.c         expressions, untyped constants, implicit conversion insertion
src/sema/conv.c               the conversion matrix (one table, unit-tested)
src/sema/consteval.c          constant folding: consts, array sizes and enum values (before layout), case labels, static asserts
src/sema/flow.c               missing return, unreachable code, goto/defer/break legality
src/lir/lir.h                 LFunc / LStmt / LExpr / typed temps
src/lir/lower.c               statements and control flow
src/lir/lower_expr.c          evaluation order, short-circuit, small-int truncation, legacy chain fold
src/lir/lower_defer.c         defer expansion at every scope exit (return/break/continue/goto)
src/lir/lower_checks.c        bounds/null/div/slice checks; va_start/va_end insertion
src/lir/lir_dump.c            --emit=lir
src/emit/emit_c.c             LIR → C text with #line
src/emit/emit_types.c         C typedefs in dependency order; one named typedef per array, slice and fn type
src/emit/emit_header.c        --emit-header: C prototypes and types for every @export
src/emit/mangle.c             injective length-prefixed names (§4.9), v_<local>, f_<field>; extern/@export unmangled
src/driver/driver.c           pipeline orchestration, temp dir, --keep-c
src/driver/cc.c               C compiler probe, argv building, posix_spawnp, cc failure → ICE / link-error translation
src/driver/rtcache.c          compile and cache arnold_rt.o / libarnold_rt.a keyed by version, cc, target and flags; atomic rename
src/tools/fmt.c               canonical formatter; --migrate (legacy → modern), --arnold (symbols → phrases)
src/tools/declaim.c           AST → phrases → `say -o x.aiff` / `espeak-ng -w x.wav` / x.txt fallback
src/tools/explain.c           `arnoldc explain E0xxx|W0xxx` (every code in codes.def)
runtime/arnold_rt_api.h       pasted into generated C: the four freestanding headers, AR_* attribute macros, static-inline div/mod/shift/f2i helpers, ar_* prototypes (§2)
runtime/arnold_rt.c           print (shortest round-trip floats), read, panic, alloc, SIGSEGV handler on sigaltstack, stdout/stderr/errno shims
lib/std/*.arnoldc             io, str, mem, math, os, fs, vec, map, arena, libc/{stdio,stdlib,string,math,errno}
tools/embed.c                 turns runtime/ and lib/std/ into build/gen/embedded.c
tools/port_scala_tests.py     one-off migration script (its output is committed; not needed to build or test)
tools/freeze_jar_goldens.sh   one-off M1 script: runs gen_legacy programs through the released jar (needs a JVM once)
tests/runner.c                parallel test runner in C (fork/exec, diff, directive parsing, --filter)
tests/{legacy,lang,diag,unit,ffi,examples}/   test corpora (see §9); tests/legacy/jar/ holds frozen jar outputs
tests/gen/{gen_legacy,gen_expr,gen_abi,gen_layout}.c   self-checking program generators
tests/fuzz/{fuzz_lex,fuzz_parse,fuzz_check}.c          libFuzzer harnesses (Linux CI)
docs/{LANGUAGE,KEYWORDS,DIAGNOSTICS,MIGRATION,DEBUGGING}.md   KEYWORDS.md generated from keywords.def
editors/textmate/             grammar generated from keywords.def
examples/                     programs that are also end-to-end tests
```

Estimated size: about 2k LOC at M1, about 7k at M5, and 12 to 14k at M9.

---

## 4. The language

### 4.1 Lexical rules (summary)
- **Keywords** are ALL-CAPS phrases matched greedily, whole word by whole word, through a trie. An apostrophe between letters belongs to the word (`I'LL`). Any other punctuation that appears inside a phrase in `keywords.def` is an edge in the trie: the comma in `HASTA LA VISTA, BABY` and the `!` in `DILLON! YOU SON OF A BITCH` belong to their phrase while a match is in progress. If the phrase does not complete, the lexer backs off, so `DILLON!x` outside that phrase is the identifier `DILLON` followed by the `!` (`NOT TO BE`) operator. If the comma is missing, the compiler accepts the phrase, emits warning W0002 and offers a fix-it. A partial phrase match falls back to identifiers, so a legacy variable named `GET` still works.
- **Phrase tokens can be split back into identifiers.** parboiled parsed 1.x scannerlessly, so a legacy identifier slot accepted any word, and the lexer alone cannot know which slot it is in. Each phrase token therefore records the span of every word, and the parser, which pulls tokens on demand, calls `lex_resplit` wherever only identifiers are allowed:
  - **Single-name slots** (the name after `HEY CHRISTMAS TREE`, `GET TO THE CHOPPER`, `GET YOUR ASS TO MARS`, `LISTEN TO ME VERY CAREFULLY`, `I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE`) accept every single-word legacy identifier, soft keywords included. In 1.x these slots held exactly one word followed by end of line, so a multi-word phrase there was already an error and keeps its phrase meaning (`GET TO THE CHOPPER OPEN YOUR MIND p` is a dereference lvalue).
  - **Legacy atom lists.** After `DO IT NOW`, a phrase token in callee position starts a legacy call, and every phrase from the callee to the end of the line is re-split into identifiers. So `DO IT NOW f GET UP` passes the variables `GET` and `UP`, `DO IT NOW f NOT TO BE` passes three, `DO IT NOW f TRUE LIES` passes two, and `DO IT NOW GET UP x` calls a method named `GET`. Warning **W0001** ("phrase re-split into identifiers in a legacy atom list") suggests the parenthesised call form `DO IT NOW f(GET, UP)` (available from M1; the fix-it is omitted under `--std=t1`, which does not accept that form). A phrase containing a word that is not a valid identifier (`YOU'RE FIRED`) cannot be re-split and is an error, exactly as in 1.x. These rules hold under `--std=t1` too, because `GET UP` is itself a legacy phrase.
  - **Soft keywords.** `BULLSHIT` and `CHILL` are the only single-word keywords, and both are 1.x keywords that 1.x also accepted as variable names (`HEY CHRISTMAS TREE CHILL`, `TALK TO THE HAND BULLSHIT`). No statement in a function body begins with an identifier, so they are keywords at statement start and identifiers in every operand and identifier slot. The one exception is `BULLSHIT` in infix position while a ternary is open, where it is the separator. Enum bodies are the one place a line begins with a bare name: there the parser reads every leading word as a member name (re-splitting any phrase token other than the closing `HEAR THE LAMENTATION OF THEIR WOMEN`), so members named `CHILL` or `BULLSHIT` work.
- **Contextual words** are ordinary identifiers except inside one named construct each, and an operand spelled like one must be parenthesised there:
  - `TWO WEEKS` header: the for-header parser treats the identifiers `FROM`, `UNTIL`, `BY` and `IN` as terminators of the preceding expression, so `TWO WEEKS i FROM (UNTIL) UNTIL (BY)` is the way to use variables with those names.
  - Import: `AS` after the path string of `COME WITH ME IF YOU WANT TO LIVE`.
  - Type position: the lowercase words `const`, `volatile` and `fn`.
- **Identifiers** are `[A-Za-z_][A-Za-z0-9_]*`; legacy names (`[A-Za-z][A-Za-z0-9]*`) are a subset. The style guide recommends lowercase or camelCase, because those can never collide with a phrase.
- **Literals**: `42`, `0xFF`, `0b1010`, `1_000_000`, `3.25`, `1e9`, `'A'` (u8), `"text\n"` with C escapes and adjacent-literal concatenation, `@NO PROBLEMO`, `@I LIED`, `@PLAIN ZERO`. Legacy strings could not contain backslashes, so adding escapes changes nothing for old programs. String-literal bytes are copied through unchanged; invalid UTF-8 inside a literal or comment is warning W0004 (Latin-1 legacy files still compile), and any other non-ASCII byte outside a literal or comment is error E0003.
- **Minus.** `-` always lexes as an operator token, flagged with whether whitespace preceded it and whether a digit immediately follows. The legacy atom-list parser treats a `-` that is preceded by whitespace and immediately followed by digits as a negative literal, so `DO IT NOW f a -1` is two arguments, as in 1.x (any other `-` in an atom list is an error there, as it was in 1.x). Everywhere else the Pratt parser treats `-` as binary or unary minus, so `a -1`, `a - 1` and `a-1` all mean `a - 1`. Unary minus applied to an integer literal is folded into the literal before the range check, so `-2147483648` is a valid `i32`.
- **Intrinsics** are `@` followed by a lowercase name: `@align_of`, `@offset_of`, `@min`, `@max`, `@va_arg`, `@va_rest`, `@os`, `@arch`, `@debug`, `@export`, `@link`, `@inline`, `@noreturn`, `@packed`, `@align`. They live in their own namespace and never collide with user names. Because each intrinsic declares which of its arguments are types, the parser handles `[N]T` and `fn(A) R` arguments correctly. This fixes the "parse types as expressions" weakness all three judges raised.
- **Comments**: `//` to end of line. The Arnold alias `SHUT UP` is lexed as a token carrying the rest of the line. The parser treats it as a comment only at statement start or where it expects the end of a complete statement; inside a legacy atom list it is re-split into identifiers like any other phrase (so `//` is the safe choice there). It is never recognised inside literals.
- **Lines**: one statement per line. NEWLINE is suppressed inside `( [ {`, so long calls and literals can wrap. LF and CRLF line endings are both accepted (1.x's EOL rule skipped `\r`), a leading UTF-8 BOM is skipped, and the last line needs no trailing newline.
- **Punctuation** is for structure only: `( ) [ ] { } . , : ...`. Operators may be phrases or symbols (§4.4).

### 4.2 Type system
Static typing. Records (struct, union, enum) are nominal. Pointers, arrays, slices and function types are structural and hash-consed. There are no generics.

| Kind | Spelling (canonical) | Arnold alias (optional) |
|---|---|---|
| Signed ints | `i8 i16 i32 i64 isize` | `MILK IS FOR BABIES` (i8), `YOU'RE ONE UGLY MOTHERFUCKER` (i32), `BIG MISTAKE` (i64) |
| Unsigned ints | `u8 u16 u32 u64 usize` | none |
| Legacy int | `int` = `i32` | `YOU'RE ONE UGLY MOTHERFUCKER` |
| Floats | `f32 f64` | `THE ICE AGE` (f64) |
| Bool / void | `bool`, `void` | `TRUE LIES`, `THERE IS NO BATHROOM` |
| C interop types | `c_char c_schar c_uchar c_short c_ushort c_int c_uint c_long c_ulong c_longlong c_ulonglong c_size c_ssize c_ptrdiff` (distinct primitives); `c_float c_double` (transparent aliases of `f32 f64`); `c_va_list` (opaque, §4.6) | none |
| Pointer | `*T`, `*void`, `*const T`, `*volatile T` | `POINT BLANK T`; `const` = `EVERYTHING FREEZES` |
| Fixed array | `[N]T` (N is a const expression, N ≥ 1; value type) | `PHASED PLASMA RIFLE IN THE N WATT RANGE T` (two phrase tokens around the size expression) |
| Slice | `[]T` = `{ptr: *T, len: usize}` | none |
| String | `str` = `{ptr: *const u8, len: usize}` | none |
| Function pointer | `fn(A, B) R`, `fn(*const c_char, ...) c_int` | none |
| User types | struct / union / enum / typedef names | none |

**Semantics**
- **Inference.** `HEY CHRISTMAS TREE x YOU SET US UP e` without `: T` infers the type of `e`, except that **untyped integer constants and `@NO PROBLEMO`/`@I LIED` infer as `int`**. That is exactly the legacy rule, and it never narrows a typed expression (`YOU SET US UP strlen(s)` infers `c_size`). With no initialiser and no type, the variable is `int` (legacy).
- **Untyped constants.** Three rules, applied in this order:
  - **Const contexts** (`ICE TO SEE YOU` initialisers, global initialisers, array sizes, enum values, case labels and compile-time-if conditions) fold with arbitrary precision, and the result is range-checked against the target type: `ICE TO SEE YOU K: i32 YOU SET US UP 2147483647 GET UP 1` is error E0310.
  - **A single untyped constant converted to a typed target** is range-checked wherever it appears (initialiser, assignment, argument, return value, or operand of an operator whose other operand is typed): `HEY CHRISTMAS TREE b: u8 YOU SET US UP 300`, a local, is E0310, and so is `x GET UP 300` with `x: u8`.
  - **Runtime expressions** (every legacy chain step, every operator outside a const context): each untyped operand takes the other operand's type, or, when every operand is untyped, the type of the target (`int` when there is none), and the arithmetic wraps at that type, exactly as on the JVM. So `HEY CHRISTMAS TREE b: u8 YOU SET US UP 200 GET UP 100` is computed in `u8` and stores 44, and the chain `HERE IS MY INVITATION 30000` / `YOU'RE FIRED 30000` / `YOU'RE FIRED 30000` into an `int` compiles and wraps. When the folder can see that such an expression wraps, it emits warning W0311 instead of an error.
- **C interop types.** Each `c_*` integer type is a distinct primitive that emits its exact C spelling (`char`, `signed char`, `long`, `size_t`, `ptrdiff_t`, ...; `c_ssize` emits `long`, which is what `ssize_t` names on both supported targets, because the user TU never includes `<sys/types.h>`), so extern prototypes match libc's declarations character for character and `*c_long` is never confused with `*i64` (`long*` and `long long*` are incompatible in C even where both are 64 bits). Each has a documented size and signedness per target; `c_char` signedness is target-defined (signed on both current targets, Apple arm64 and Linux x86-64, but unsigned on targets such as Linux arm64), and code may not depend on it. A `c_*` type converts implicitly to or from a fixed-width type only when the conversion is lossless on **every** supported target (`c_int` ↔ `i32`, `c_long` → `i64`, `u32` → `c_size`); `c_char` converts implicitly only from untyped constants and char literals. Pointers to distinct types never convert implicitly. `usize` and `isize` emit as `size_t` and `ptrdiff_t`.
- **Implicit conversions**: integer widening within the same signedness; unsigned to a strictly wider signed type; the lossless `c_*` conversions above; f32 to f64; untyped constant to float; `*T` to `*void` and back; `*T` to `*const T` and `*volatile T`; `[N]T` to `[]T`; `bool` to integer; a **string literal** to `*const u8` or `*const c_char` (literals are NUL-terminated). Binary operators apply the same rule to their operands: mixing signed and unsigned in arithmetic or comparisons is error E0315 unless the unsigned operand is strictly narrower than the signed one, in which case it widens implicitly (`i32 GET UP u8` is `i32`, but `i32 GET UP u32` and `u64 GET UP i32` need a cast).
- **Casts** use the delimited form `I'M A COP YOU IDIOT(T, expr)`, which has no ambiguity with function types, braced literals or shadowed type names. Everything that is not implicit needs one. Beyond numeric casts, the cast matrix (in `conv.c`, one table, every cell tested) allows: integer ↔ enum; float ↔ integer (float to integer goes through `ar_f2i_*` helpers that **saturate**, with NaN giving 0, as in Java and Rust, because C leaves out-of-range conversion undefined and x86-64 and arm64 really do differ); `*T` ↔ `usize`/`isize`; `*T` ↔ `*U`; and `fn(...) R` ↔ `*void` (for `dlsym`; lowered through `uintptr_t` so the generated C stays clean under `-Wpedantic`).
- **Limits.** `@min(T)` and `@max(T)` give the extreme values of an integer or float type as constants.
- **Arithmetic width.** A binary operation's result type is the wider operand's type. There is **no** promotion to int, so `i8 + i8` is `i8` and wraps at 8 bits. LIR stores every narrow result into a typed temp, which truncates after C's integer promotion.
- **Defined behaviour.**
  - Two's-complement wrapping (`-fwrapv`).
  - Integer `/` and `%` truncate toward zero; `%` takes the sign of the dividend, as on the JVM.
  - Integer `x / 0` and `x % 0` panic. Float division is IEEE (`1.0 / 0.0` is inf, `0.0 / 0.0` is NaN) and never panics.
  - `%` on floats is C's `fmod` (the sign of the dividend again, matching Java's float `%`).
  - `INT_MIN / -1` gives `INT_MIN` and `INT_MIN % -1` gives `0`.
  - Shift counts are masked to the bit width, and the `ar_shl_*`/`ar_shr_*` helpers compute in the unsigned type of the same width and convert back, so `-1 << 3` is `-8` rather than C's undefined behaviour. `>>` on signed types is arithmetic.
  - Float to integer conversion saturates (see Casts).
  - IEEE floats.
  - Evaluation is strictly left to right, including function arguments. **Assignments** evaluate the lvalue's address first (base, then each index, left to right), then the right-hand side, then store. A compound assignment computes the address once, loads through it, evaluates the right-hand side, then stores. `GET YOUR ASS TO MARS` targets follow the same rule: the target address is computed before the call's arguments.
  - Locals are zero-initialised.
- **Conditions and logical operators.** Conditions (`if`, `while`, do-while, `assert`, ternary) and the operands of `KNOCK KNOCK`, `CONSIDER THAT A DIVORCE` and `NOT TO BE` accept bool, integers or pointers with C truthiness; the logical operators always yield `bool`. Legacy code needs this because its conditions and logical chains operate on int variables. Each accepted operand kind has its own conversion-matrix test.
- **Booleans** print as `1`/`0`, which is legacy-compatible.

### 4.3 Declarations
```
HEY CHRISTMAS TREE n                          // int, zero-initialised (1.x required an initialiser)

HEY CHRISTMAS TREE x                          // int x = 5 (legacy two-line form)
YOU SET US UP 5

HEY CHRISTMAS TREE y: i64 YOU SET US UP 5     // typed, same line
HEY CHRISTMAS TREE p YOU SET US UP &x         // inferred *int (symbol alias of SARAH CONNOR)
ICE TO SEE YOU MAX: usize YOU SET US UP 64    // compile-time constant when the initialiser is const
STAY HERE HEY CHRISTMAS TREE calls: i32       // static local (persists across calls)
```
- A `HEY CHRISTMAS TREE` at top level declares a global. Global initialisers must be constant: literals, consts, addresses of globals and functions, and string literals. Because of this there is no initialisation-order problem.
- Every top-level name is visible module-wide regardless of declaration order, as legacy methods were.
- Locals are block-scoped, as in C: every `if` branch, loop body, case and do-while body is a scope. This is a deliberate change from 1.x's function-wide scoping (§1.1); `--std=t1` restores the old rule.
- `volatile` is a type qualifier written like `const` (`HEY CHRISTMAS TREE flag: volatile i32`, `*volatile u32` for MMIO), for signal handlers, `setjmp` and memory-mapped registers. Every access through it is a separate LIR load or store.

### 4.4 Expressions and precedence

**Rule: one line is one expression with C precedence and parentheses. A legacy chain is a sequence of lines folded strictly top to bottom.** Every operator below can be written as its Arnold phrase or its C symbol, and the two are interchangeable **within one operator role**. Each phrase is its own token kind and is valid only in its role. The symbols `*`, `&` and `-` serve several roles, so each lexes to one symbol token that the parser resolves by position: `*` is dereference in prefix position (`OPEN YOUR MIND`), multiply in infix position (`YOU'RE FIRED`) and pointer in type position (`POINT BLANK`); `&` is address-of in prefix position (`SARAH CONNOR`) and bitwise and in infix position (`THEY WERE ALL BAD`). Phrases do not cross roles: `YOU'RE FIRED p` is not a dereference and `a SARAH CONNOR b` is not a bitwise and. `GET DOWN` is the one phrase that, like `-`, is both prefix negate and infix subtract.

| Prec. (high → low) | Operator | Arnold phrase | Assoc. |
|---|---|---|---|
| 0 primary | cast, sizeof (type only; yields `usize`), typed zeroed heap allocation: all delimited | `I'M A COP YOU IDIOT(T, expr)`, `PUMPING IRON(T)`, `REMEMBER IT FOR YOU WHOLESALE(T)` → `*T` or `(T, n)` → `[]T` | n/a |
| 1 postfix | call / index / slice / member (auto-deref) | `f(a, b)`, `a[i]`, `a[lo:hi]` (also on `*T`, unchecked), `s.f` (punctuation only) | left |
| 2 prefix | negate | `GET DOWN x` (prefix use of the legacy minus) | right |
| | logical not `!` | `NOT TO BE` | |
| | bitwise not `~` | `TONIGHT HELL FREEZES OVER` | |
| | address-of `&` | `SARAH CONNOR` | |
| | dereference `*` (also an lvalue) | `OPEN YOUR MIND` | |
| 3 | `*` `/` `%` | `YOU'RE FIRED`, `HE HAD TO SPLIT`, `I LET HIM GO` | left |
| 4 | `+` `-` (pointer arithmetic too) | `GET UP`, `GET DOWN` | left |
| 5 | `<<` `>>` | `WHAT A HOTHEAD`, `EVERYBODY CHILL` | left |
| 6 | `<` `<=` `>` `>=` | `YOU HIT LIKE A VEGETARIAN`, `I'M AN OBSOLETE DESIGN`, `LET OFF SOME STEAM BENNET`, `I'M OLD NOT OBSOLETE` | **non-assoc** |
| 7 | `==` `!=` | `YOU ARE NOT YOU YOU ARE ME`, `IT'S NOT A TUMOR` | **non-assoc** |
| 8 | `&` | `THEY WERE ALL BAD` | left |
| 9 | `^` | `ONLY THEIR MOTHER CAN TELL THEM APART` | left |
| 10 | `\|` | `COOL PARTY` | left |
| 11 | `&&` (short-circuit) | `KNOCK KNOCK` | left |
| 12 | `\|\|` (short-circuit) | `CONSIDER THAT A DIVORCE` | left |
| 13 | ternary | `IF IT BLEEDS c WE CAN KILL IT a BULLSHIT b` | right |

**Precedence rules**
- The table is C's own, so the expression oracle can compare against clang directly.
- Mixing levels 8 to 10 with levels 6 and 7 without parentheses is **E0405** (with a fix-it), which removes the `a & b == c` trap.
- `a < b < c` is **E0402**.
- Mixing `KNOCK KNOCK` and `CONSIDER THAT A DIVORCE` without parentheses is warning **W0406**.
- **Ternary extent.** `IF IT BLEEDS` is a prefix-introduced construct. Its condition and middle operand are full expressions, and its else branch is parsed at ternary (lowest) precedence, so it extends to the end of the enclosing expression: in `GET TO THE CHOPPER y HERE IS MY INVITATION IF IT BLEEDS c WE CAN KILL IT a BULLSHIT b GET UP 1`, the `GET UP 1` belongs to the else branch. A ternary used as an operand of any binary or prefix operator (`x GET UP IF IT BLEEDS …`) must be parenthesised: error **E0408**, with a fix-it.
- Assignment is never an expression, so `if (x = y)` cannot happen.

**Assignment statements.** The parser tells the forms apart by the token after the lvalue, which keeps it LL(1). The lvalue itself uses a restricted grammar of deref prefixes plus postfix only, so a following `GET UP` is never swallowed.
```
GET TO THE CHOPPER s.kills HERE IS MY INVITATION s.kills YOU'RE FIRED 2 GET UP 1   // one-line: = expr
GET TO THE CHOPPER i GET UP 1                                                      // compound: i += 1
GET TO THE CHOPPER mask COOL PARTY FLAG_X                                          // compound: mask |= FLAG_X
IT'S TURBO TIME i                                                                  // i++
HE'LL LIVE i                                                                       // i--
```
- **Compound assignment** exists only for the arithmetic, bitwise and shift operators (`+ - * / % & | ^ << >>`). A comparison or logical operator in that position (`GET TO THE CHOPPER x LET OFF SOME STEAM BENNET 3`, `... KNOCK KNOCK y`) is syntax error E0115, with a fix-it to the one-line form `GET TO THE CHOPPER x HERE IS MY INVITATION x LET OFF SOME STEAM BENNET 3`.
- The right-hand side of a compound assignment is one full expression, as in C: `GET TO THE CHOPPER x YOU'RE FIRED c GET UP 1` is `x *= (c + 1)`, not the chain-style `(x * c) + 1`. Because that surprises chain users, warning **W0411** fires whenever the right-hand side contains an unparenthesised operator of lower precedence than the compound operator.
- Evaluation order is fixed (§4.2): address, then right-hand side, then store.

**How the legacy linear form still works.** If `GET TO THE CHOPPER <lvalue>` ends the line, the parser enters chain mode. It reads `HERE IS MY INVITATION <expr>`, then any number of `<binop> <expr>` lines, then `ENOUGH TALK`. Each line is applied to the accumulator (`acc = acc OP (line expr)`), and `lower_expr.c` folds the result into an explicit left-nested tree. Legacy operands are atoms, so every old program means exactly what it meant before. New code may use a full expression on each step line. With `a=2, b=3, c=4`:
```
GET TO THE CHOPPER x HERE IS MY INVITATION a GET UP b YOU'RE FIRED c     // one line, precedence: 2+(3*4) = 14

GET TO THE CHOPPER x          // legacy chain, top to bottom: (2+3)*4 = 20
HERE IS MY INVITATION a
GET UP b
YOU'RE FIRED c
ENOUGH TALK
```
A chain step whose operand mixes operators without parentheses (`YOU'RE FIRED c GET UP 1`) gets warning **W0407**, which shows the effective grouping. `arnoldc fmt --migrate` rewrites chains into one-liners with parentheses that preserve their meaning, such as `(a GET UP b) YOU'RE FIRED c`.

**Calls.** Inside expressions, a call is always `f(a, b)`. As a statement it is `DO IT NOW f(a, b)`. The legacy `DO IT NOW f a -1` form (space-separated *atoms*, so `a -1` is two arguments, §4.1) is used when no `(` follows the callee. The legacy `GET YOUR ASS TO MARS r` plus a `DO IT NOW ...` line on the next line still assigns the call's result, including the read-int form.

**Legacy calls look in the function namespace first.** 1.x kept methods and variables in separate tables, so `HEY CHRISTMAS TREE square` next to `DO IT NOW square 7` was valid. The callee of a legacy call form (`DO IT NOW name atoms...`, with or without a preceding `GET YOUR ASS TO MARS`) is therefore looked up among function declarations first, and in value scope only when no function of that name exists. Parenthesised calls `f(a, b)` use ordinary lexical scoping, where a local can shadow a function. Declaring a value with the same name as a function gives warning **W0205** in either case.

**Composite literals**: `Target{name: "x", threat: 1}`, and `{1, 2, 3}` or `{x: 1}` when the target type is known. A struct or array initialised with `@PLAIN ZERO` is all zeros.

### 4.5 Statements and control flow
```
BECAUSE I'M GOING TO SAY PLEASE cond               // if
BULLSHIT BECAUSE I'M GOING TO SAY PLEASE cond      // else-if (same line)
BULLSHIT                                           // else
YOU HAVE NO RESPECT FOR LOGIC                      // ends the whole chain

STICK AROUND cond [ONE MORE REP <assignment-tail>] // while; the step also runs on continue (C for)
CHILL
TWO WEEKS i [: T] FROM a UNTIL b [BY s]            // counting for, half-open; negative BY counts down
CHILL
TWO WEEKS x IN xs   /   TWO WEEKS i, x IN xs       // for-in over arrays/slices/str
CHILL
COME ON DO IT                                      // do-while body
DO IT AGAIN cond

GET OUT [label]                                    // break
DON'T DISTURB MY FRIEND HE'S DEAD TIRED [label]    // continue
LET'S PARTY name                                   // label (also names loops for labelled break/continue)
SEE YOU AT THE PARTY name                          // goto (cannot jump into a block, or into or out of a defer)

WHO IS YOUR DADDY AND WHAT DOES HE DO expr         // switch (no fallthrough)
MY DADDY IS 1, 2                                   // case, several constants allowed, duplicates rejected
YOU LACK DISCIPLINE                                // default
STOP WHINING                                       // end switch; non-exhaustive switch over an enum warns

REMEMBER WHEN I SAID I'D KILL YOU LAST <stmt>      // defer: LIFO on every scope exit (block end, return, break, continue, goto); evaluated at exit
TRUST ME cond [, "msg"]                            // assert (at top level with a const cond: static assert)
WHAT THE FUCK DID I DO WRONG "msg"                 // panic
I WON'T BE BACK [code]                             // exit(code)
I'LL BE BACK [expr]                                // return
```
- **Break and continue never target a switch.** `GET OUT` and `DON'T DISTURB MY FRIEND HE'S DEAD TIRED` always target the innermost enclosing loop, or the loop named by the label. A switch has no fallthrough, so a switch-level break would be meaningless. LIR lowers every loop exit and continue to an explicit label plus `goto`, and `emit_c` never emits a bare `break` or `continue` inside a C `switch` (where `break` would only leave the switch). A continue inside a `STICK AROUND … ONE MORE REP` loop, including one inside a switch, jumps to the step, as in a C `for`.
- **Labels.** `LET'S PARTY name` on the line before a loop names it for labelled `GET OUT name` / `DON'T DISTURB … name`. The same statement anywhere else is a `goto` target for `SEE YOU AT THE PARTY`.
- **Counting loops run a precomputed trip count.** `TWO WEEKS i: T FROM a UNTIL b BY s` evaluates `a`, `b` and `s` once, left to right. LIR computes an unsigned trip count in `u64` arithmetic (for `s > 0`: zero if `b <= a`, else `(b - a - 1) / s + 1`; the mirror image for `s < 0`), so no intermediate value wraps, then counts it down, assigning `i = a + k*s` (always in range) on each iteration. The loop therefore never runs forever near a type's maximum (`i: u8 FROM 250 UNTIL 255 BY 10` runs once). A constant `BY 0` is error E0410 and a runtime zero step panics. When `s` is not constant its sign is tested at run time to pick the direction. `i` is a fresh variable per loop; assigning to it inside the body does not change the trip count.
- **Defers do not run on process exit.** `I WON'T BE BACK`, a panic (including a failed `TRUST ME` and a runtime check) and a fatal signal end the process immediately: stdout is flushed, and pending defers are skipped, as with C's `exit`.

**Compile-time conditionals** need no new keyword. A `BECAUSE I'M GOING TO SAY PLEASE` at **top level** is evaluated at compile time, and only declarations are allowed inside it. Example: `BECAUSE I'M GOING TO SAY PLEASE @os YOU ARE NOT YOU YOU ARE ME "macos"`. Its condition may use only `@os`, `@arch`, `@debug`, `-D name=value` constants, literals, and operators applied to those. It may **not** name consts or any other declaration, because `comptime.c` evaluates each module's compile-time blocks as that module is loaded, before its imports are followed (so an import inside a compile-time block is conditional) and before `resolve.c` collects declarations (which keeps declaration collection order-independent even across import cycles). Anything else in the condition is error E0412. A static (top-level) `TRUST ME` is checked after layout instead, so its condition may additionally use consts, `PUMPING IRON`, `@offset_of` and `@align_of`.

### 4.6 Functions
```
LISTEN TO ME VERY CAREFULLY gcd(a: i64, b: i64) GIVE THESE PEOPLE AIR i64   // compact one-line header
    ...
HASTA LA VISTA, BABY

LISTEN TO ME VERY CAREFULLY legacyAdd                                       // legacy multi-line header
I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE x
I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE y: i32                   // typed param line also allowed
GIVE THESE PEOPLE AIR                                                       // bare = returns int
    ...
HASTA LA VISTA, BABY
```
- Untyped parameters are `int`. A missing `GIVE THESE PEOPLE AIR` means void. Recursion and mutual recursion work, and declaration order does not matter.
- **Legacy quirk.** A method whose header is entirely untyped and which returns int returns **1** if it falls off the end, matching the JVM's `ICONST_1/IRETURN`, and gets warning W0502. A typed function that falls off the end is error E0501.
- **Functions are values.** `HEY CHRISTMAS TREE cmp: fn(*const void, *const void) c_int YOU SET US UP by_threat`. Function types always spell their return type (`fn(*void) void`), so a type is never followed by an optional part that could swallow an expression. Legacy call statements still see functions and variables in separate namespaces (§4.4).
- **Uniqueness.** Two functions with the same name in one module are error E0203 (1.x accepted them and then failed at class-load time), and more than one `IT'S SHOWTIME` in a program is error E0204. A user function named `main` is mangled like any other, so it never clashes with the C entry point.
- **Variadic definitions.** A final `...` parameter makes a function variadic. `@va_arg(T)` reads the next argument; T must be a type that default argument promotion leaves unchanged (an integer or `c_*` type at least as wide as `c_int`, `f64`, a pointer or a record), because narrower types and `f32` arrive promoted and reading them is undefined in C (E0620, with a note naming the promoted type to read and cast from). LIR gives each variadic function one `va_list`, started at entry and ended on every exit path.
- **`c_va_list` is opaque and non-copyable**, because it is an array type on x86-64 SysV (`__va_list_tag[1]`, which decays to a pointer and cannot be assigned or returned) and `char*` on Apple arm64. It may appear only as the type of an extern parameter (`vprintf(fmt: *const c_char, ap: c_va_list)`), and `@va_rest()` may appear only directly as such an argument. Each `@va_rest()` lowers to a fresh copy of the function's list (`va_list ap2; va_copy(ap2, ap); vprintf(fmt, ap2); va_end(ap2);`), so forwarding the rest any number of times and reading with `@va_arg` can be mixed. Storing, returning or passing a `c_va_list` anywhere else is E0621.
- **Calls to C variadics** apply C's default argument promotions (f32 to f64, narrow integers to `c_int`).
- **main.** `IT'S SHOWTIME` may be followed by `I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE args: []str` and `GIVE THESE PEOPLE AIR i32`, after which `I'LL BE BACK n` sets the exit status. A program with no main compiles with a warning, as legacy did, producing an executable that does nothing, or a library with `-c`. With `-c`, `IT'S SHOWTIME` is emitted as a static function and no C `main` is produced, so the object links into a host C program; `--main` emits the C `main` anyway.

### 4.7 Structs, unions, enums, typedef
```
I'M A CYBERNETIC ORGANISM Target                  // struct
    HEY CHRISTMAS TREE name: str
    HEY CHRISTMAS TREE next: *Target
LIVING TISSUE OVER A METAL ENDOSKELETON

WE'RE TWINS Bits                                  // union
    HEY CHRISTMAS TREE f: f32
    HEY CHRISTMAS TREE u: u32
SEPARATED AT BIRTH

CRUSH YOUR ENEMIES Mood: u8                       // enum, optional base type (default i32)
    CALM
    ANGRY YOU SET US UP 10
HEAR THE LAMENTATION OF THEIR WOMEN               // members are scoped: Mood.ANGRY

IF I'M NOT ME THEN WHO THE HELL AM I Callback: fn(*void) void   // typedef (transparent)

I'M A FRIEND OF SARAH CONNOR I'M A CYBERNETIC ORGANISM FILE   // opaque record: no body, no closer
```
- Records use C layout because they are emitted as C structs, which makes them ABI-identical. They have value semantics (assign, pass and return by value) and can nest anonymous members.
- **Opaque records** are declared with the extern prefix, `I'M A FRIEND OF SARAH CONNOR I'M A CYBERNETIC ORGANISM name`, a single line with no body and no closer. The marker is explicit because member lines (`HEY CHRISTMAS TREE name: T`) look exactly like global declarations and indentation is not significant: without it, a bodiless struct followed by a global could not be told apart from a struct with one member. A plain `I'M A CYBERNETIC ORGANISM name` always opens a body that must be closed. Opaque records are emitted as incomplete C structs. They can only be used behind pointers (`*FILE`, `*DIR`, `*pthread_mutex_t` handles from FFI); by-value use, `PUMPING IRON` and field access are E0322.
- A record with no members and a zero-length array are E0321: both are invalid ISO C11 and fail under `-Wpedantic`.
- `.` dereferences through one pointer level automatically, so there is no `->`.
- A by-value containment cycle is error E0320.
- `@packed` and `@align(n)` are written on the line before a declaration; `@offset_of(T, field)` gives a field offset. They are emitted through the `AR_PACKED` and `AR_ALIGNED(n)` macros in `arnold_rt_api.h`. Taking the address of a field of an `@packed` record is error E0323, because the resulting pointer may be misaligned; copy the field into a local instead.
- Enums convert to their base type only through a cast.

### 4.8 Pointers, arrays, strings, heap
- **Pointers.**
  - Use `SARAH CONNOR x` / `&x` to take an address and `OPEN YOUR MIND p` / `*p` to dereference.
  - Pointer arithmetic is unchecked, as in C, and so are pointer differences (`isize`).
  - `p[lo:hi]` on a `*T` builds a `[]T` without any check, which is how C buffers (`p`, `n`) become slices.
  - `@PLAIN ZERO` is null.
  - Under `--checked`, auto-deref and `OPEN YOUR MIND` are null-checked.
- **Arrays.**
  - `[N]T` is a value type. In C it is emitted as a struct wrapping `T a[N]`, so it copies, passes and returns by value. Because two separately written anonymous structs of the same shape are incompatible C types, `emit_types.c` emits exactly **one named typedef per hash-consed array type** (and likewise per slice and function type), in dependency order.
  - `[N]T` as the parameter or return type of an extern function is error E0622, with a note suggesting `*T`: C passes a decayed pointer there, while the wrapper struct would be passed by value.
  - Array literals `{1, 2, 3}` and `@PLAIN ZERO` initialise arrays.
  - Arrays convert to slices implicitly, and `a.len` is a compile-time constant.
  - A constant out-of-range index is a compile error; dynamic indexes are checked under `--checked`.
- **Slices and str.**
  - Both are `{ptr, len}`; slice with `a[lo:hi]`.
  - String literals are static and NUL-terminated, so they pass straight to C.
  - UTF-8 bytes pass through untouched, which keeps the legacy "äöä" test passing.
  - `std/str` provides `eq`, `find`, `split`, `from_int`, `from_c` (wraps a NUL-terminated `*const c_char` or `*const u8` as a `str`), `parse_int`, `concat` and `Builder`.
- **Heap.**
  - `REMEMBER IT FOR YOU WHOLESALE(T)` / `(T, n)` is an overflow-checked `calloc` that panics on out-of-memory.
  - `YOU'VE JUST BEEN ERASED p` frees a pointer or a slice's buffer, then sets the lvalue to `@PLAIN ZERO`.
  - Use `std/mem.resize` to grow allocations.
  - Raw `malloc`, `realloc` and `free` are available through `std/libc/stdlib`.

### 4.9 Modules
```
COME WITH ME IF YOU WANT TO LIVE "std/io"            // qualified access: io.print(...)
COME WITH ME IF YOU WANT TO LIVE "net/proto" AS p    // alias
```
- Paths resolve relative to the importing file, then against `-I` directories, then `$ARNOLDC_PATH`, then the embedded `std/`. Each module is included once.
- Import cycles are **allowed**. Declarations are order-independent across the whole program and global initialisers are constant, so cycles are harmless. By-value type cycles are still caught.
- `AS` is a contextual word only after the path string.
- **Qualifiers.** A module's qualifier is the `AS` name if given, otherwise the last component of its import path (`std/io` → `io`, `std/libc/stdio` → `stdio`). Qualifiers are per file and live in their own namespace, separate from types and values: a name directly followed by `.` is looked up among the file's qualifiers first, and nowhere else is a qualifier ever consulted. So `COME WITH ME IF YOU WANT TO LIVE "std/str"` and `HEY CHRISTMAS TREE s: str` coexist: `str` in type position is always the primitive, and `str.parse_int(...)` names the module. Two imports with the same qualifier in one file (`std/math` and `std/libc/math`) are error E0602, with a fix-it adding `AS`. A value declared in a file with the same name as one of its qualifiers is error E0603, because `name.member` would be ambiguous.
- Names beginning with `_` are module-private: other modules cannot name them. (In the generated C every non-exported symbol is `static` anyway.)
- **Mangling is injective.** Each module path component and the declared name are encoded by doubling `_` and writing every byte outside `[A-Za-z0-9]` (and a leading digit) as `_xHH`, then prefixed with the encoded length: module `net/proto-v2`, name `send_all` becomes `a_3net11proto_x2dv2__9send__all`. Because segments are length-delimited, module `foo` + name `bar__baz` and module `foo__bar` + name `baz` can never meet. Locals are emitted as `v_<name>` and fields as `f_<name>`, so names such as `default`, `int`, `register`, `main`, `exit` or `printf` are always safe in C and never clash with libc. Generated type names use `t_`. Mangling is in place from M0, because the legacy programs of M1 already use such names.
- **Reserved C names.** Extern and `@export` names are emitted unmangled into the same flat C namespace as the generated names, so they may not start with `ar_` (the runtime's namespace) or with one of the generated prefixes `a_`, `v_`, `f_` and `t_`, may not be `main` (the generated C entry point), and may not be a C keyword or any identifier or macro defined by `<stdint.h>`, `<stddef.h>`, `<stdbool.h>` or `<stdarg.h>` (`bool`, `true`, `NULL`, `offsetof`, `va_list`, `int32_t`, `SIZE_MAX`, ...): error E0623. Without this, a local `count` (emitted as `v_count`) would shadow an extern `v_count` inside its function, and `@export("main")` would clash with the C `main`. A unit test declares an extern and an export with each reserved prefix and with `main`.

### 4.10 FFI to libc, including varargs
```
I'M A FRIEND OF SARAH CONNOR printf(fmt: *const c_char, ...) GIVE THESE PEOPLE AIR c_int
I'M A FRIEND OF SARAH CONNOR qsort(base: *void, n: c_size, sz: c_size, cmp: fn(*const void, *const void) c_int)
I'M A FRIEND OF SARAH CONNOR environ: **c_char        // extern variable
@link("m")
I'M A FRIEND OF SARAH CONNOR sqrt(x: f64) GIVE THESE PEOPLE AIR f64
@export("arnold_score")                               // C-callable, unmangled
LISTEN TO ME VERY CAREFULLY score(x: i32) GIVE THESE PEOPLE AIR i32 ...
```
- Extern symbols are emitted unmangled with C prototypes. The user TU never includes libc headers, so there is no conflicting-type error with `<stdio.h>`. Struct-by-value arguments, Apple arm64 variadics and callbacks are handled by `cc`.
- clang and gcc know the signatures of builtins such as `printf` and `strlen` even without headers, and warn (`-Wincompatible-library-redeclaration`, `-Wbuiltin-declaration-mismatch`) when a prototype differs. A user-written extern is the user's claim, so the driver passes `-Wno-incompatible-library-redeclaration` (clang) or `-Wno-builtin-declaration-mismatch` (gcc) when compiling generated C, including under the `-Werror` hygiene build (§9, item 8). The `c_*` types make the std bindings match exactly, and the header-conformance test proves it. A test with a deliberately mistyped extern checks that the build still succeeds and that the mismatch is not reported as an internal compiler error.
- **Using ArnoldC from C.** `-c` produces an object with no C `main` (unless `--main`), in which only `@export` symbols are external. `--emit-header=x.h` writes the C prototypes and type definitions for every `@export`, using the same typedef names as the object. The runtime ships separately as `libarnold_rt.a`, installed by `make install` and built into the cache on demand (`arnoldc --print-runtime` prints its path), so a host links `cc host.c prog.o -larnold_rt -lm`, and two ArnoldC objects in one program share a single runtime. `@export` functions are emitted with `AR_EXPORT` (default visibility).
- `std/libc/*` ships correct bindings, using `const` and `c_*` types. CI checks them against the real headers (§9).
- `stdout`, `stderr` and `errno` are macros in C, so std exposes runtime shims: `stdio.stdout()` and `stdio.stderr()` in `std/libc/stdio`, and `errno.get()` and `errno.set(e)` in `std/libc/errno`.
- `-l`, `-L` and `@link` are passed through to the linker. Unresolved extern symbols at link time are translated back into source diagnostics (E0610, which points at the `I'M A FRIEND OF SARAH CONNOR` line and suggests `-l<lib>`).

### 4.11 Runtime and standard library
- **Built-in print and read statements.**
  - `TALK TO THE HAND a, b, c` prints each argument according to its static type, with no separators, then a newline. This keeps legacy single-operand behaviour.
    - Integers of every width (including `u8` and char literals such as `'A'`, which print `65`) and `c_*` integer types print in decimal; `bool` prints `1`/`0`; `str` and string literals print their bytes.
    - Pointers print as hex, **including** `*const c_char` and `*const u8`. Because a C programmer expects text there, printing one is warning W0409, which suggests `std/str.from_c` or an extern `printf("%s")`.
    - Floats print in the shortest form that round-trips. The loop only picks the digit count: the runtime tries `%.{N-1}e` for N = 1 to 17 and keeps the smallest N whose output `strtod` reads back exactly. Those N significant digits are then laid out by the decimal exponent e, as JavaScript's number-to-string does: plain decimal, with no trailing `.0`, when -6 ≤ e < 21, and exponent form (`d.ddde+XX`, as C prints it) otherwise. So `0.1` prints `0.1`, `100.0` prints `100`, `10.0` prints `10`, `123456.0` prints `123456`, `1e16` prints `10000000000000000`, `1e21` prints `1e+21`, `1e300` prints `1e+300` and `-0.0` prints `-0`. NaN and infinities are handled before formatting and print `nan`, `inf` and `-inf` on every platform (glibc would otherwise print `-nan`).
  - `WHISPER TO THE HAND ...` prints without a newline.
  - `DILLON! YOU SON OF A BITCH ...` prints to stderr.
  - The legacy read-int reads one token from stdin with this exact grammar: skip ASCII whitespace; then an optional `+` or `-` and one or more ASCII digits, ending at whitespace or end of file. A token that is not entirely of that form (`12x`, `1,234`), a value outside `i32`, or end of file before any digit panics with "bad numeric input" (exit 1). The delimiter after the token is not consumed, so consecutive reads continue exactly where the previous one stopped (a deliberate divergence from 1.x's per-read `Scanner`, §1.1), and input without a trailing newline works.
  - All of these share stdio's `stdout` buffer with `printf`, so output interleaves correctly.
- **Runtime (`arnold_rt.c`, about 500 LOC).**
  - `ar_print_*`, `ar_read_int` and `ar_panic(kind, file, line, msg)`. Panics flush stdout, print to stderr and exit with status 1.
  - A SIGSEGV/SIGBUS handler on `sigaltstack` that reports a null dereference or stack overflow and exits with status 1, like every other runtime failure, so deep recursion fails with the same status as the JVM's `StackOverflowError` (§1.1, preserved behaviour). It is not installed when the runtime is built with sanitizers, so ASan's own handler reports the fault.
  - `ar_alloc`.
  - The stdio and errno shims.
  - `arnold_rt_api.h` holds the inline `ar_div_*`, `ar_mod_*`, `ar_shl_*`, `ar_shr_*` and saturating `ar_f2i_*` helpers, and the `AR_*` attribute macros.
  - Every runtime symbol starts with `ar_`, a prefix reserved from user externs and exports.
- **Std** is written in ArnoldC and embedded in the compiler (overridable with `ARNOLDC_STD`): `io`, `str`, `mem` (copy, set, compare, resize), `math` (over libm), `os` (args, env, exit, time, spawn), `fs` (read_all, write, lines), `vec` (growable, element-size based), `map` (str-keyed open addressing), `arena` (bump allocator), and `libc/{stdio,stdlib,string,math,errno}`.

---

## 5. Keyword reference

Confidence values: **V** = verified line from the film; **L** = likely real, needs a clip check; **P** = paraphrase or excerpt, or spoken by a character other than Arnold; **I** = invented in the spirit of the films, a movie title, or an in-joke. Status values: legacy, new, or alias (optional sugar, never needed).

> **Note (M9).** This section is the plan as written. The M9 quote audit
> ([QUOTES.md](QUOTES.md)) renamed three of the new phrases before the
> keyword freeze: `ICE TO SEE YOU` is `IT CAN'T BE BARGAINED WITH`,
> `SEPARATED AT BIRTH` is `WE'RE BASICALLY THE SAME` and `MY DADDY IS` is
> `MY DAD IS` (the old spellings below and in the examples of §4 are
> history, not ArnoldC 2). The implemented phrase list is
> [KEYWORDS.md](KEYWORDS.md).

### 5.1 Legacy (all 32 phrases plus the error banner, kept exactly)
| Concept | Keyword | Source | Status |
|---|---|---|---|
| begin / end main | `IT'S SHOWTIME` / `YOU HAVE BEEN TERMINATED` | ArnoldC 1.x | legacy |
| declare var / initialiser | `HEY CHRISTMAS TREE` / `YOU SET US UP` | ArnoldC 1.x | legacy (adds `: T`, same-line init) |
| assignment (chain or one-line) | `GET TO THE CHOPPER` / `HERE IS MY INVITATION` / `ENOUGH TALK` | ArnoldC 1.x | legacy (any lvalue) |
| `+ - * / %` | `GET UP`, `GET DOWN`, `YOU'RE FIRED`, `HE HAD TO SPLIT`, `I LET HIM GO` | ArnoldC 1.x | legacy (also infix; `GET DOWN` also prefix) |
| `==`, `>` | `YOU ARE NOT YOU YOU ARE ME`, `LET OFF SOME STEAM BENNET` | ArnoldC 1.x | legacy |
| `&&`, `\|\|` | `KNOCK KNOCK`, `CONSIDER THAT A DIVORCE` | ArnoldC 1.x | legacy (short-circuit) |
| true / false | `@NO PROBLEMO`, `@I LIED` | ArnoldC 1.x | legacy (`@` still required) |
| if / else / end if | `BECAUSE I'M GOING TO SAY PLEASE`, `BULLSHIT`, `YOU HAVE NO RESPECT FOR LOGIC` | ArnoldC 1.x | legacy (`BULLSHIT` is a soft keyword) |
| while / end loop | `STICK AROUND` / `CHILL` | ArnoldC 1.x | legacy (`CHILL` closes all loops; soft keyword) |
| function, param, non-void, return, end | `LISTEN TO ME VERY CAREFULLY`, `I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE`, `GIVE THESE PEOPLE AIR`, `I'LL BE BACK`, `HASTA LA VISTA, BABY` | ArnoldC 1.x | legacy (adds types) |
| call / assign call result | `DO IT NOW` / `GET YOUR ASS TO MARS` | ArnoldC 1.x | legacy |
| print line | `TALK TO THE HAND` | ArnoldC 1.x | legacy (adds multi-arg) |
| read int | `I WANT TO ASK YOU A BUNCH OF QUESTIONS AND I WANT TO HAVE THEM ANSWERED IMMEDIATELY` | ArnoldC 1.x | legacy |
| error banner, now also panic statement | `WHAT THE FUCK DID I DO WRONG` | ArnoldC 1.x | legacy and new |

### 5.2 New
| Concept | Keyword | Source | Status | Conf. |
|---|---|---|---|---|
| else-if | `BULLSHIT BECAUSE I'M GOING TO SAY PLEASE` | composite of legacy | new | V |
| constant | `ICE TO SEE YOU` | Batman & Robin (Mr. Freeze pun) | new | L |
| static local | `STAY HERE` | T2 ("Stay here. I'll be back.") | new | P |
| struct begin / end | `I'M A CYBERNETIC ORGANISM` / `LIVING TISSUE OVER A METAL ENDOSKELETON` | T2 | new | V (the film omits "A"; both accepted) |
| union begin / end | `WE'RE TWINS` / `SEPARATED AT BIRTH` | Twins | new | P / I |
| enum begin / end | `CRUSH YOUR ENEMIES` / `HEAR THE LAMENTATION OF THEIR WOMEN` | Conan the Barbarian | new | V |
| typedef | `IF I'M NOT ME THEN WHO THE HELL AM I` | Total Recall | new | V |
| extern / FFI | `I'M A FRIEND OF SARAH CONNOR` | The Terminator | new | V |
| import | `COME WITH ME IF YOU WANT TO LIVE` (+ contextual `AS`) | T1 / T2 | new | V |
| for | `TWO WEEKS` (+ `FROM UNTIL BY IN`, contextual inside the header only) | Total Recall (said by the disguise) | new | P |
| while step clause | `ONE MORE REP` | Pumping Iron gym culture | new | I |
| do-while | `COME ON DO IT` / `DO IT AGAIN` | Predator | new | P / I |
| break | `GET OUT` | T2 / Total Recall | new | P |
| continue | `DON'T DISTURB MY FRIEND HE'S DEAD TIRED` | Commando | new | V |
| switch / case / default / end | `WHO IS YOUR DADDY AND WHAT DOES HE DO` / `MY DADDY IS` / `YOU LACK DISCIPLINE` / `STOP WHINING` | Kindergarten Cop | new | V / P / L / V |
| label / goto | `LET'S PARTY` / `SEE YOU AT THE PARTY` | Commando / Total Recall (excerpt) | new | V / P |
| defer | `REMEMBER WHEN I SAID I'D KILL YOU LAST` | Commando | new | V |
| assert (static at top level) | `TRUST ME` | T2 | new | V |
| exit | `I WON'T BE BACK` | Terminator: Dark Fate | new | L |
| `++` / `--` (statements) | `IT'S TURBO TIME` / `HE'LL LIVE` | Jingle All the Way / T2 | new | V |
| free | `YOU'VE JUST BEEN ERASED` | Eraser | new | V |
| typed alloc | `REMEMBER IT FOR YOU WHOLESALE` | Total Recall source story | new | P |
| print without newline / to stderr | `WHISPER TO THE HAND` / `DILLON! YOU SON OF A BITCH` | invented / Predator | new | I / V |
| `!=` | `IT'S NOT A TUMOR` | Kindergarten Cop | new | V |
| `<` | `YOU HIT LIKE A VEGETARIAN` | Escape Plan | new | V |
| `<=` / `>=` | `I'M AN OBSOLETE DESIGN` / `I'M OLD NOT OBSOLETE` | T3 / Genisys | new | V |
| `!` | `NOT TO BE` | Last Action Hero | new | V |
| `~` | `TONIGHT HELL FREEZES OVER` | Batman & Robin | new | V |
| `&` `\|` `^` | `THEY WERE ALL BAD`, `COOL PARTY`, `ONLY THEIR MOTHER CAN TELL THEM APART` | True Lies, Batman & Robin, Twins tagline | new | V, V, P |
| `<<` `>>` | `WHAT A HOTHEAD`, `EVERYBODY CHILL` | The Running Man, Batman & Robin | new | V, P |
| address-of / deref | `SARAH CONNOR` / `OPEN YOUR MIND` | The Terminator / Total Recall (Kuato) | new | V / P |
| cast | `I'M A COP YOU IDIOT` | Kindergarten Cop | new | V |
| sizeof | `PUMPING IRON` | documentary title | new | I |
| ternary | `IF IT BLEEDS … WE CAN KILL IT … BULLSHIT …` | Predator | new | V |
| null | `@PLAIN ZERO` | The Running Man (excerpt) | new | P |
| line comment | `SHUT UP` (alias of `//`) | Kindergarten Cop | alias | V |
| type aliases | `YOU'RE ONE UGLY MOTHERFUCKER` (i32), `BIG MISTAKE` (i64), `MILK IS FOR BABIES` (i8), `THE ICE AGE` (f64), `TRUE LIES` (bool), `THERE IS NO BATHROOM` (void), `POINT BLANK` (`*`), `EVERYTHING FREEZES` (`const`), `PHASED PLASMA RIFLE IN THE` N `WATT RANGE` (`[N]`) | Predator, Last Action Hero, Pumping Iron, B&R, True Lies, Kindergarten Cop, invented, B&R, The Terminator | alias | V, V, V, V, I, V, I, V, V |

### 5.3 Rejected or renamed from the lexicon
| Lexicon proposal | Decision | Reason |
|---|---|---|
| `NEGATIVE`, `AFFIRMATIVE`, `JUNIOR`, `NOW` as single words | dropped (use prefix `GET DOWN`, `TRUST ME`, `i16`) | Would break legacy identifiers |
| `PUT THAT COOKIE DOWN … NOW` grouping, `WHAT IS BEST IN LIFE` index, `GIVE ME YOUR` / `SEND ME YOUR` member | dropped; punctuation `( ) [ ] .` | Structure stays punctuation; auto-deref removes `->` |
| `YOU SET US UP` as inline assignment | dropped | Assignment is statement-only |
| `TRUST ME` as prototype terminator | repurposed as assert | Declaration order doesn't matter, so prototypes are unnecessary |
| `STICK AROUND` as for-header condition, `GET READY FOR A SURPRISE` for-end | dropped | Ambiguous with a nested while; `CHILL` closes every loop |
| `BOYS HAVE A PENIS…` default, fall-through `MY DADDY IS` | default is `YOU LACK DISCIPLINE`; no fallthrough | Clarity, and avoids the C fallthrough bug |
| `ICE TO MEET YOU` (f32) | dropped | Too easily confused with `ICE TO SEE YOU` (const) |
| `THERE'S ONLY ONE ABSOLUTE` (unsigned), `JACK SLATER` (char) | dropped; use `u8…u64`, `c_char` | Fewer type-grammar forms |
| `AND EVERYTHING ELSE`, `ANYTHING ELSE` (varargs), `I NEED A BIGGER GUN` (realloc), `WHERE IS BENNETT` (fgets), `LOWER ME INTO THE STEEL` (abort), `HOW BIG IS IT` | `...`, `@va_arg`, `std/mem.resize`, `std/io.read_line`, panic, `PUMPING IRON` | Cheaper as punctuation, intrinsics or std functions |
| P1's `I'LL BE RIGHT BACK` (continue), P2's `I'M BACK` | rejected | Too easily confused with `I'LL BE BACK` (return) |

---

## 6. Sample programs

**Hello world** (valid legacy and ArnoldC 2, works from M0):
```
IT'S SHOWTIME
TALK TO THE HAND "hello world"
YOU HAVE BEEN TERMINATED
```

**`hitlist.arnoldc`** uses structs, pointers, pointer-to-pointer, heap, array literals, a `for` loop, functions, printf through FFI, and a legacy chain. It is the M6 exit criterion, so it uses only features delivered by M0 to M6 (defer arrives in M7, so the list is freed explicitly). The expected output below was checked by running an equivalent C program.
```
SHUT UP hitlist.arnoldc -- ArnoldC 2: a linked list of targets
I'M A FRIEND OF SARAH CONNOR printf(fmt: *const c_char, ...) GIVE THESE PEOPLE AIR c_int

I'M A CYBERNETIC ORGANISM Target
    HEY CHRISTMAS TREE name: *const c_char
    HEY CHRISTMAS TREE threat: i32
    HEY CHRISTMAS TREE next: *Target
LIVING TISSUE OVER A METAL ENDOSKELETON

LISTEN TO ME VERY CAREFULLY push(head: *Target, name: *const c_char, threat: i32) GIVE THESE PEOPLE AIR *Target
    HEY CHRISTMAS TREE t YOU SET US UP REMEMBER IT FOR YOU WHOLESALE(Target)
    GET TO THE CHOPPER t.name HERE IS MY INVITATION name
    GET TO THE CHOPPER t.threat HERE IS MY INVITATION threat
    GET TO THE CHOPPER t.next HERE IS MY INVITATION head
    I'LL BE BACK t
HASTA LA VISTA, BABY

LISTEN TO ME VERY CAREFULLY total_threat(head: *Target) GIVE THESE PEOPLE AIR i64
    HEY CHRISTMAS TREE sum: i64 YOU SET US UP 0
    HEY CHRISTMAS TREE t YOU SET US UP head
    STICK AROUND t IT'S NOT A TUMOR @PLAIN ZERO ONE MORE REP t HERE IS MY INVITATION t.next
        GET TO THE CHOPPER sum GET UP t.threat
    CHILL
    I'LL BE BACK sum
HASTA LA VISTA, BABY

LISTEN TO ME VERY CAREFULLY free_all(head: *Target)
    STICK AROUND head IT'S NOT A TUMOR @PLAIN ZERO
        HEY CHRISTMAS TREE dead YOU SET US UP head
        GET TO THE CHOPPER head HERE IS MY INVITATION head.next
        YOU'VE JUST BEEN ERASED dead
    CHILL
HASTA LA VISTA, BABY

IT'S SHOWTIME
    HEY CHRISTMAS TREE names: [4]*const c_char YOU SET US UP {"T-1000", "Bennett", "Sully", "Cooke"}
    HEY CHRISTMAS TREE threats: [4]i32 YOU SET US UP {9, 5, 1, 3}
    HEY CHRISTMAS TREE list: *Target YOU SET US UP @PLAIN ZERO
    HEY CHRISTMAS TREE kills: i32

    TWO WEEKS i FROM 0 UNTIL 4
        GET TO THE CHOPPER list HERE IS MY INVITATION push(list, names[i], threats[i])
    CHILL

    SHUT UP unlink and erase every target with threat >= 3
    HEY CHRISTMAS TREE link: **Target YOU SET US UP SARAH CONNOR list
    STICK AROUND OPEN YOUR MIND link IT'S NOT A TUMOR @PLAIN ZERO
        HEY CHRISTMAS TREE t YOU SET US UP OPEN YOUR MIND link
        BECAUSE I'M GOING TO SAY PLEASE t.threat I'M OLD NOT OBSOLETE 3
            DO IT NOW printf("terminated %-8s threat %d\n", t.name, t.threat)
            GET TO THE CHOPPER OPEN YOUR MIND link HERE IS MY INVITATION t.next
            YOU'VE JUST BEEN ERASED t
            IT'S TURBO TIME kills
        BULLSHIT
            GET TO THE CHOPPER link HERE IS MY INVITATION SARAH CONNOR t.next
        YOU HAVE NO RESPECT FOR LOGIC
    CHILL

    SHUT UP the legacy chain still works, strictly top to bottom: (3 + 4) * 10
    HEY CHRISTMAS TREE bonus
    YOU SET US UP 3
    GET TO THE CHOPPER bonus
    HERE IS MY INVITATION bonus
    GET UP 4
    YOU'RE FIRED 10
    ENOUGH TALK

    TALK TO THE HAND "survivors:"
    HEY CHRISTMAS TREE p YOU SET US UP list
    STICK AROUND p IT'S NOT A TUMOR @PLAIN ZERO ONE MORE REP p HERE IS MY INVITATION p.next
        DO IT NOW printf("  %s (threat %d)\n", p.name, p.threat)
    CHILL
    TALK TO THE HAND "remaining threat: ", total_threat(list), ", terminated: ", kills, ", bonus: ", bonus
    DO IT NOW free_all(list)
YOU HAVE BEEN TERMINATED
```
Expected output:
```
terminated Cooke    threat 3
terminated Bennett  threat 5
terminated T-1000   threat 9
survivors:
  Sully (threat 1)
remaining threat: 1, terminated: 3, bonus: 70
```

---

## 7. Diagnostics design

**Format.** The style is rustc/clang. The banner is canonical and stays. Tests match on codes and spans, not on wording.
```
WHAT THE FUCK DID I DO WRONG
score.arnoldc:14:52: error[E0302]: cannot assign `str` to `i64`
   14 |     GET TO THE CHOPPER score HERE IS MY INVITATION "42"
      |                        -----                       ^^^^ this is `str`
      |                        |
      |                        this is `i64`
   = note: `score` declared here: score.arnoldc:9:24
   = help: parse it: `str.parse_int("42")`
```
- **Error codes.** They come from `codes.def`: E00xx lexical, E01xx syntax and blocks, E02xx names, E03xx types, E04xx operators and expressions, E05xx flow, E06xx modules, FFI and driver. Warnings use the same category digits (W00xx lexical, W02xx names, W03xx types, W04xx operators, W05xx flow), and E and W codes share one number space, so no number is ever used by both (hence W0005 rather than W0003, which would shadow E0003). `arnoldc explain E0302` (or any W code) prints an explanation with a minimal example and the fix.
- **Legacy wording is kept** inside the new messages: `DUPLICATE VARIABLE: x`, `VARIABLE: x NOT DECLARED!`, `METHOD: f NOT DECLARED!`, and the new `DUPLICATE METHOD: f` (E0203) and `MORE THAN ONE IT'S SHOWTIME` (E0204), which 1.x only discovered at class-load time. A note then points at the first declaration and suggests similar names in scope.
- **Phrase typos.** A run of ALL-CAPS words that is not a phrase is fuzzy-matched by word-level Damerau-Levenshtein against `keywords.def`. `GET TO THE CHOPPA` suggests `GET TO THE CHOPPER?`. `HASTA LA VISTA BABY` is accepted with W0002 and a comma fix-it. `IT'S NOT A TUMOUR` suggests `IT'S NOT A TUMOR`. The legacy `RIGHT? WRONG! VAR` test is the first suggestion test.
- **Block stack.** The parser tracks `{opener, span, expected closer}`. That gives messages such as `STICK AROUND opened at 7:5 was never closed: expected CHILL before HASTA LA VISTA, BABY at 19:1`. A mismatched closer names both ends.
- **Recovery** starts at M1. The parser synchronises on NEWLINE and on block openers and closers. Sema propagates a poison type so that one cause produces one error. The default error limit is 20 (`--error-limit`).
- **Operator guidance**: E0402 for chained comparisons, E0405 for bitwise mixed with comparison (with a parenthesising fix-it), W0406 for mixed `&&`/`||`, W0407 for a chain step that mixes operators, E0408 for an unparenthesised ternary operand, W0411 for a compound assignment whose right-hand side contains a lower-precedence operator, and E0115 for a comparison or logical operator used as a compound assignment. `-Wsymbols` (off by default) flags C symbols and points to `fmt --arnold`.
- **Warnings**: unused variable, parameter or function; the legacy implicit `return 1` (W0502); a value with the same name as a function (W0205); shadowing; unreachable code after `I'LL BE BACK`; a non-exhaustive enum switch; a phrase re-split into identifiers in a legacy atom list (W0001, suggesting the parenthesised call); a literal outside the 16-bit range in a 1.x statement form, showing the value the JVM printed (W0005); invalid UTF-8 in a literal or comment (W0004); a runtime constant expression that visibly wraps (W0311); printing a `*const c_char`/`*const u8` as a pointer (W0409). `-W<name>`, `-Wno-<name>` and `-Werror` are supported.
- **Output modes.** `--plain` drops the banner and flavour text for CI logs. `--diag-format=json` emits `{code, severity, file, line, col, end, message, notes[], fixits[]}`. Colour is used only on a TTY.
- **Runtime panics**: `WHAT THE FUCK DID I DO WRONG: HE HAD TO SPLIT BY ZERO (score.arnoldc:22:31)`. The same format covers index out of bounds, null dereference, a failed `TRUST ME` (which includes the condition's source text), out-of-memory, bad numeric input, and a segfault or stack overflow (reported by the signal handler). Panics, including signals caught by the handler, exit with status 1 after flushing stdout and without running pending defers. With `-g`, `#line` makes backtraces show `.arnoldc` lines.
- **Backend failures.** If `cc` rejects our C, that is a compiler bug. The driver reports `I'M A CYBORG, NOT PERFECT: internal compiler error`, the first lines of cc's stderr, the path of the generated `.c` file (which the driver always keeps when cc fails, with or without `--keep-c`; this path exists from M0) and a bug-report hint. If no C compiler is found, it says how to install one (`xcode-select --install` / `apt install build-essential`). Link errors on extern symbols become E0610 at the source line.

---

## 8. Milestones

Effort estimates are rough focused-solo weeks. From M1 on, every milestone keeps the legacy suite green, and nothing merges while it is red. At M0 the 89 ported cases are committed as expected failures, so M0 is green only in that expected-fail sense.

**M0 — "IT'S SHOWTIME": walking skeleton (~1.5 wk)**
- *Goal:* source to native executable on both platforms, with the test infrastructure in place from day one.
- *Deliverables:* Makefile; `util/*`; `Compiler` context; diagnostics engine (rendering, codes, JSON); `keywords.def` with all 32 legacy phrases plus the `WHAT THE FUCK DID I DO WRONG` banner; the pull lexer with per-word phrase spans and `--emit=tokens`, accepting CRLF, a UTF-8 BOM and a missing final newline; minimal parser for `IT'S SHOWTIME` / `TALK TO THE HAND "…"` / `YOU HAVE BEEN TERMINATED`; skeletal LIR and `emit_c`; `mangle.c` with the full injective scheme (§4.9) and round-trip unit tests; the embedded runtime and its cache (full cache key, atomic publish, macOS and Linux cache paths, plus a parallel cold-cache test); the `cc` driver, including the internal-compiler-error path (the generated `.c` is always kept when cc fails, §7) and output-path safety (CLI test: `arnoldc prog` with an extension-less `prog` writes `prog.out` and leaves the source intact); `tests/runner.c`; `tools/port_scala_tests.py` run once, with the 89 cases committed as `tests/legacy/<suite>/<slug>.{arnoldc,out,in,diag}` and marked xfail (expected outputs come straight from the Scala assertions); CI on macOS arm64 and Ubuntu x86-64 with gcc and clang, plus an ASan build. The Scala build moves to `legacy-jvm/`: `src/` (freeing the name for the C compiler), `build.sbt` and `project/` become `legacy-jvm/src/`, `legacy-jvm/build.sbt` and `legacy-jvm/project/`.
- *Exit:* `./arnoldc hello.arnoldc && ./hello` works in CI on both OSes. The lexer test tokenises every legacy file. The runner reports the 89 legacy cases with no crashes. The compiler builds with `-Werror` on clang and gcc.

**M1 — "I'LL BE BACK": full legacy parity (~3 wk)**
- *Goal:* the C compiler replaces the Scala one for every existing program.
- *Deliverables:*
  - `parse_legacy.c`: chains, space-separated calls with atom-list re-splitting (W0001) and negative-literal atoms (§4.1), soft `BULLSHIT`/`CHILL`, MARS, read-int; and the parenthesised statement call `DO IT NOW f(a, b)` with legacy atoms as arguments (full expressions arrive with the Pratt parser in M2), so W0001's fix-it compiles from the start.
  - `--emit=ast` (`ast_dump.c`) and `--emit=lir` (`lir_dump.c`), used by the front-end goldens from here on.
  - Sema with the legacy errors (duplicate variable, `1VAR`, undeclared variable or method, arity, void/non-void return misuse, unclosed blocks) plus E0203 duplicate function and E0204 multiple mains; the function-first lookup for legacy calls and W0205.
  - Legacy semantics: block scoping by default and function-wide scoping under `--std=t1`; true 32-bit literals with W0005, and 16-bit SIPUSH truncation under `--std=t1`; `return 1` plus W0502; int truthiness for conditions and for `KNOCK KNOCK`/`CONSIDER THAT A DIVORCE`; runtime wrapping of chains over literals.
  - Runtime: read-int with the exact grammar of §4.11, checked division, and panic exiting 1.
  - Legacy names that are C keywords or libc symbols, through the M0 mangler.
  - BlockStack recovery, multi-error output and phrase suggestions; `-run`, plus `-declaim` via `say`/`espeak-ng` with a `.txt` fallback.
  - `tests/gen/gen_legacy.c`, a self-checking generator that writes random legacy programs together with their expected output, computed while generating. It models SIPUSH truncation in t1 mode and keeps default-mode literals inside the 16-bit range.
  - **Frozen jar goldens (one-off).** `tools/freeze_jar_goldens.sh` runs several thousand `gen_legacy` programs through the released `ArnoldC.jar` on any machine with a JVM, deliberately including large literals, names that are C keywords or libc symbols, a variable and a method with the same name, `CHILL`/`BULLSHIT` and phrase-like atom lists, use-after-block programs (a variable declared in an `if` branch or a `while` body and read after the block, with the block both taken and skipped), and multi-read input. The outputs and exit statuses are committed under `tests/legacy/jar/`, so CI checks against real 1.x behaviour without a JVM.
  - `docs/MIGRATION.md`, covering every row of §1.1.
  - Tests: legacy programs using `int`, `double`, `default`, `main`, `exit` and `printf` as variable and method names; a variable and a method with the same name; `HEY CHRISTMAS TREE CHILL`, `TALK TO THE HAND BULLSHIT`, `DO IT NOW f GET UP`, `DO IT NOW f a -1`; t1 and default-mode tests for same-name declarations in both branches of an if and for a use after the declaring block; read-int on end of file, bad input, overflow and input without a trailing newline; CRLF, BOM, Latin-1 and no-final-newline sources.
- *Exit:* all 89 legacy tests pass on both platforms, in both the default dialect and `--std=t1`. Every frozen jar golden matches under `--std=t1`, except goldens exercising a §1.1 row whose `--std=t1` column is "Same as default" (multi-read programs among them), which are excluded in both dialects and checked only against their self-computed output. Under the default dialect, every golden matches except those exercising any §1.1 row. The t1 cell of the scoping row is updated to state what the use-after-block goldens showed. 10,000 freshly generated programs match their expected output. All generated C is clean under `-fsanitize=undefined`. `legacy-jvm/` (and with it the Scala `src/`, `build.sbt` and `project/`) is deleted and the README Quick Start points at the C compiler.

**M2 — "GET TO THE CHOPPER": expressions and scalar types (~3.5 wk, the largest milestone)**
- *Goal:* real expressions over typed integers and booleans.
- *Deliverables:* Pratt parser with the §4.4 table, generated from `keywords.def`; every operator phrase and its symbol alias, with the `-` lexing rule; parentheses; the ternary with its extent rule; E0402/E0405/W0406/W0407/E0408; one-line and compound assignment (arithmetic, bitwise and shift only; E0115, W0411), `IT'S TURBO TIME` and `HE'LL LIVE`; typed and same-line declarations with inference; integer types, `bool`, untyped constants (runtime wrapping, W0311, and E0310 for a single out-of-range constant converted to a typed target), the integer and bool rows of the conversion matrix, delimited casts, `@min`/`@max`; LIR evaluation order (left to right, and the address-then-value assignment order of §4.2, implemented here but not observable until calls arrive in M3 and indexing and dereference in M4, where it is tested), small-integer truncation and the unsigned shift helpers; hex, binary and char literals, escapes, `//` and `SHUT UP` comments; multi-argument `TALK TO THE HAND`, `WHISPER TO THE HAND`, stderr print; else-if; `tests/gen/gen_expr.c`, which generates random typed expressions (including shifts of negative values) as both ArnoldC (phrase and symbol spellings) and C with explicit casts.
- *Exit:* 100,000 generated expressions match clang `-fwrapv`. Fizzbuzz, gcd and Collatz goldens pass. Every cell of the integer and bool conversion matrix has a passing and a failing test. Token and AST goldens cover `a -1`, `a - 1`, `a-1`, `-2147483648`, ternary extent and cast parses.

**M3 — "TWO WEEKS": functions, floats, control flow (~3 wk)**
- *Goal:* a usable C subset for scalar programs.
- *Deliverables:* typed functions (compact and multi-line headers), calls in expressions, recursion; `f32`/`f64` with IEEE division, float `%` as `fmod`, saturating `ar_f2i_*` conversions and their conversion-matrix rows; shortest round-trip float printing in the runtime; `ICE TO SEE YOU` consts and scalar globals, with const-context folding and E0310; `TWO WEEKS` range loops with trip-count lowering (E0410, runtime zero-step panic) and the contextual-word rule, `STICK AROUND … ONE MORE REP`, do-while; `GET OUT`/continue, plain and labelled, with `LET'S PARTY` loop labels; switch, with loop exits lowered to explicit gotos; main with an exit code; `I WON'T BE BACK`; `flow.c` (E0501 missing return, unreachable-code warnings).
- *Exit:* Mandelbrot in ASCII using f64, a Newton square root and a state-machine example pass. Control-flow tests (60 or more) pass, including break and continue inside a switch inside every loop kind delivered so far (while, while-step, counting, do-while), and counting loops at the wraparound edges of `u8` and of `i32` near its maximum. Float printing goldens for `0.1`, `100.0`, `10.0`, `123456.0`, `1e16`, `1e21`, `1e300`, `-0.0`, NaN and inf pass on both platforms, `gen_expr` extended with side-effecting calls in operands and arguments matches explicitly sequenced C (left-to-right order), and float-to-int conversion of NaN and out-of-range values gives the same result on arm64 and x86-64. Golden tests use variables named `UNTIL`, `BY` and `IN`.

**M4 — "POINT BLANK": memory (~3.5 wk)**
- *Goal:* pointers, arrays, slices, strings and the heap.
- *Deliverables:* `*T`, `const`, `volatile`, address-of and dereference, pointer arithmetic, `@PLAIN ZERO`, pointer ↔ `usize`/`isize` casts, unchecked `p[lo:hi]` on pointers; `[N]T` arrays as named-typedef struct wrappers in C (E0321 for `[0]T`); array literals `{...}` and `@PLAIN ZERO` initialisers; global arrays; `[]T` slices and slicing; `str` with literal conversion rules; main with `args: []str`; `REMEMBER IT FOR YOU WHOLESALE`, `YOU'VE JUST BEEN ERASED`, `PUMPING IRON`; pointer printing; `-O0`/`-O1`/`-O2` together with `--checked` and `--unchecked` and their per-level defaults; the SIGSEGV handler.
- *Exit:* in-place quicksort over a slice, string reversal into a buffer, pointer swap, Game of Life on a heap grid, a sieve on a fixed global array, a program that echoes its `args`, an out-of-bounds panic reporting the correct file:line, two variables of the same array type assigned to each other, `gen_expr` assignment-order cases (side-effecting calls in index expressions, dereferences and right-hand sides) matching explicitly sequenced C, and the whole suite clean under ASan passed through to `cc`.

**M5 — "I'M A CYBERNETIC ORGANISM": aggregates (~3 wk)**
- *Goal:* user-defined data types with C layout.
- *Deliverables:* structs, unions, enums and typedefs; opaque records with the explicit `I'M A FRIEND OF SARAH CONNOR I'M A CYBERNETIC ORGANISM` form (E0322); composite struct literals; by-value copy, pass and return; recursive types through pointers; types emitted in topological order with E0320 for by-value cycles and E0321 for empty records; function-pointer types (mandatory return type) and functions as values; `fn` ↔ `*void` casts; `@packed` (through `AR_PACKED`, with E0323 on field addresses), `@align`, `@align_of`, `@offset_of`; `tests/gen/gen_layout.c`, which compares `PUMPING IRON` and `@offset_of` against C `sizeof` and `offsetof` for 500 random struct shapes. All generated C compiles cleanly under `-Wpedantic`.
- *Exit:* a binary search tree (insert, delete, traverse, free), a str-keyed hash map and a function-pointer dispatch table pass. Layout parity passes on arm64 and x86-64. AST goldens cover `I'M A COP YOU IDIOT(fn(i32) void, x)`, `I'M A COP YOU IDIOT(T, T{…})`, an opaque record followed directly by a global `HEY CHRISTMAS TREE` declaration, and an enum with members named `CHILL` and `BULLSHIT`.

**M6 — "I'M A FRIEND OF SARAH CONNOR": modules and FFI (~3.5 wk)**
- *Goal:* talk to C and split programs into modules. After this milestone ArnoldC is a usable C replacement.
- *Deliverables:* `COME WITH ME IF YOU WANT TO LIVE` imports, qualified names with the qualifier namespace (E0602, E0603), `AS`, `_private`, cycle-tolerant whole-program emission with module-path mangling; extern functions and variables; the distinct `c_*` types and their conversion-matrix rows; reserved extern names (E0623); E0622 for array parameters on externs; variadic calls with default promotions; variadic definitions (`@va_arg` with E0620, opaque `c_va_list` with E0621, `va_copy`); `@export`, `@link`, `-l`/`-L`/`-c`/`--main`/`--emit-header`/`--emit=c`/`--keep-c`/`-g`; `static` linkage for everything not exported; `libarnold_rt.a` in the cache and in `make install`, plus `--print-runtime`; compile-time top-level `if` with `@os`/`@arch`/`@debug`/`-D` through the per-module `comptime.c` pre-pass (E0412); link-error translation (E0610); `std/libc/*` and the stdout/stderr/errno shims (`std/libc/stdio`, `std/libc/errno`); the builtin-redeclaration flags and a deliberately mistyped extern test; header-conformance test; `tests/gen/gen_abi.c`, which writes paired C and ArnoldC callers and callees (mixed ints, floats, `c_long` vs `i64`, small and large structs, HFAs, varargs, `va_list` forwarding) and checksums the arguments in both directions.
- *Exit:* the §6 sample produces its expected output. qsort with an ArnoldC comparator, printf with mixed int/double/string arguments on Apple arm64, a `vprintf` wrapper written with `@va_rest()` on both platforms, sqrt from `-lm`, a C program calling an `@export`ed ArnoldC function through the `--emit-header` header, two ArnoldC objects linked into one C program without symbol clashes, and 1,000 random ABI signatures all pass on both platforms.

**M7 — "STANDARD ISSUE": defer, asserts, stdlib (~3 wk)**
- *Goal:* the remaining statements, plus a standard library written in ArnoldC.
- *Deliverables:* `REMEMBER WHEN I SAID I'D KILL YOU LAST` (expanded in `lower_defer.c` on block-end, return, break, continue and goto paths, and deliberately not on exit or panic); `TRUST ME`, both the runtime assert and the static top-level form; panic statement; `STAY HERE` statics; `TWO WEEKS x IN xs`; `SEE YOU AT THE PARTY` goto (labels already exist from M3); `lib/std/{io,str,mem,math,os,fs,vec,map,arena}` embedded in the binary, each with its own tests written in ArnoldC; W0409 for printing a C string pointer, whose suggestion `std/str.from_c` exists from here on.
- *Exit:* defer-ordering tests across nested scopes and every exit kind pass, break and continue inside a switch inside a `TWO WEEKS x IN xs` loop pass, and tests confirm that `I WON'T BE BACK` and panics skip pending defers. Static asserts on `PUMPING IRON` and `@offset_of` pass and fail as expected. `wc`, `cat` and `grep-lite` clones match the system tools on test files.

**M8 — "WHAT THE FUCK DID I DO WRONG": tooling and hardening (~2 wk)**
- *Goal:* make the language pleasant to use and robust.
- *Deliverables:* `arnoldc fmt`, `fmt --migrate`, `fmt --arnold`; `arnoldc explain` for every code; TextMate grammar and `docs/KEYWORDS.md` generated from `keywords.def`; `docs/LANGUAGE.md` (EBNF plus semantics), `DIAGNOSTICS.md`, `DEBUGGING.md`; a nightly libFuzzer job on lexer, parser and checker; a scripted gdb check of `#line` on Linux; the alias types and the `PHASED PLASMA RIFLE IN THE` N `WATT RANGE` array syntax.
- *Exit:* every diagnostic code has a test. One hour of fuzzing a night with no crashes or sanitizer reports. Every legacy test produces identical output after `fmt --migrate`. `fmt` is idempotent on the corpus.

**M9 — "JUDGMENT DAY": 1.0 (~4 wk)**
- *Goal:* prove ArnoldC is fully fledged, then freeze it.
- *Deliverables:* a self-hosting-grade checklist written in ArnoldC (a tagged-union AST via enum+union+struct, arena, vec, map, string builder, file I/O, process spawn); dogfood programs: a legacy-ArnoldC interpreter in ArnoldC 2, a JSON parser and pretty-printer, a Brainfuck-to-C compiler (each over 500 lines); a keyword quote audit; spec v1.0 with the keyword freeze; a Homebrew formula and release tarballs.
- *Exit:* the dogfood programs build from a clean checkout on both platforms in CI. The interpreter written in ArnoldC passes all 89 legacy goldens. The front end plus C emission handles 100k lines in under 1 second, excluding `cc`. The test suite has 800 or more cases with zero sanitizer findings. Tag 1.0.

**M10 (optional, after 1.0) — "T-1000"**: self-hosting, by rewriting `arnoldc` in ArnoldC and bootstrapping it from the C seed until stage 2 and stage 3 output are byte-identical. Also optional: a QBE backend behind `--backend=qbe`, built from LIR, so `cc` is needed only to assemble and link; libtcc in-memory `run`.

---

## 9. Testing strategy

1. **Ported legacy suite (the compatibility contract).** The 89 cases are ArithmeticTest 29, LogicalTest 25, MethodTest 21, BranchStatementTest 9, FeatureTest 4 and InputTest 1. Eight of them are `intercept[ParsingException]` error cases: 2 in Arithmetic, 1 in Logical, 5 in Method. A one-off script extracts them into `.arnoldc` files with `.out`, `.in` (`123` for InputTest) and `.diag` sidecars, taking expected values directly from the Scala assertions. The files are never edited afterwards. They run in both the default dialect and `--std=t1`, on every platform, forever. None of them uses a literal of five or more digits, a multi-read input or a duplicate name, which is why the frozen jar goldens (item 6) exist.
2. **Language tests** live in `tests/lang/<feature>/*.arnoldc` with inline directives: `// STDIN:`, `// ARGS:`, `// EXPECT-STDOUT:` block, `// EXPECT-EXIT n`, `// EXPECT-ERROR E0302 @14:52`, `// EXPECT-WARNING`. Each feature gets positive and negative cases in the milestone that introduces it.
3. **Diagnostic goldens** in `tests/diag/` are checked against the exact `--plain` rendering and the JSON output, so message quality is reviewed in pull requests.
4. **Front-end goldens** snapshot `--emit=tokens`, `--emit=ast` and `--emit=lir` for tricky parses: phrase longest-match, phrase re-splitting in atom lists, soft `BULLSHIT`/`CHILL`, contextual words (variables named `UNTIL`, `BY`, `IN`, `AS`), `-` spacing (`a -1`, `a - 1`, `a-1`, `DO IT NOW f a -1`), ternary extent, delimited casts, chain versus one-line precedence, compound assignment, defer lowering, switch-inside-loop exits, counting-loop trip counts, and evaluation order of arguments and assignments.
5. **Unit tests** in `tests/unit/*.c`, using a tiny assert macro and no framework, drive the compiler as a library through `Compiler`. They cover the trie (every pair of phrases sharing a prefix, plus identifier edge cases such as `VAR`, `GET`, `IT`), `lex_resplit` for each slot kind, CRLF, BOM, Latin-1 and no-final-newline input, mangling round-trips and injectivity (including `_`-heavy names and module paths with `-` and `.`), interning, maps, hash-consing, the conversion matrix and consteval.
6. **Differential and generative testing.**
   - `gen_legacy`: random legacy programs that carry their own expected output. Because it encodes our own reading of 1.x, it is backed by **frozen jar goldens**: a one-off M1 run of several thousand generated programs through the released jar (§8, M1), committed under `tests/legacy/jar/`. CI checks them under `--std=t1` (exact, except programs exercising a §1.1 row that t1 does not reproduce) and the default dialect (exact except programs exercising any §1.1 row) without needing a JVM (§8, M1 exit). Programs with more than one read-int are excluded in both dialects and checked only against their self-computed output, because the jar's Scanner behaviour there is the bug we deliberately do not reproduce.
   - `gen_expr`: ArnoldC against clang with `-fwrapv`, including float-to-int edge values, float `%`, shifts of negative values and assignment evaluation order.
   - `gen_layout`: `sizeof`/`offsetof` parity.
   - `gen_abi`: cross-calls in both directions.
   - `-O0 --checked` against `-O2 --unchecked` on the whole corpus, to catch undefined behaviour leaking into the generated C.
   - `fmt --migrate` output against original output for every legacy test.
7. **Header conformance.** A CI job compiles each `std/libc` binding's emitted prototypes in a TU that also `#include`s the real system headers. A mismatched prototype is a hard C error there.
8. **Sanitizers and hygiene.**
   - The compiler is built and the full suite run under ASan and UBSan.
   - Every test's generated C is compiled with `-Wall -Wextra -Wpedantic -Werror` on gcc and clang, minus intentional unused warnings and the builtin-redeclaration warnings that user-written externs may trigger (§4.10).
   - A nightly job runs every test program with `-fsanitize=address,undefined`.
9. **Fuzzing.** libFuzzer targets `fuzz_lex`, `fuzz_parse` and `fuzz_check` on Linux CI (Apple clang ships without libFuzzer). The seed corpus is every test file, and each crash becomes a regression test.
10. **CI matrix.** macos-14 arm64 (Apple clang) and ubuntu-latest x86-64 (gcc and clang), each with Debug and ASan builds, the examples job, and the nightly fuzz and sanitizer job. `make test` needs only a C compiler and make.

---

## 10. Risks and mitigations

| Risk | Mitigation |
|---|---|
| The generated C contains undefined behaviour or unspecified evaluation order, so behaviour differs between `-O0` and `-O2`, between gcc and clang, or between arm64 and x86-64 | LIR makes order explicit (arguments and assignments) and truncates narrow types. Always pass `-fwrapv -fno-strict-aliasing`. Division, modulo, shifts (computed unsigned) and float-to-int conversions (saturating) go through helpers, and locals are zero-initialised. Differential `-O0`/`-O2` runs and nightly UBSan cover the rest. |
| Extern prototypes clash with libc declarations | The user TU never includes libc headers. `const` and the distinct `c_*` types emit exact C spellings (`long`, not `int64_t`), builtin-redeclaration warnings are disabled for user externs, and the header-conformance test checks the std bindings. |
| Multi-word phrase lexing collides with ALL-CAPS legacy identifiers | No new single-word keywords; `BULLSHIT`/`CHILL` are soft. Phrase tokens keep per-word spans and are re-split in legacy atom lists (W0001). Contextual words are confined to one construct each. Frozen jar goldens with phrase-like identifiers, a pairwise phrase-prefix unit test, and a fuzzed lexer. |
| The two meanings of chains versus one-liners confuse users | The rule "one line is one expression" is documented. W0407 flags mixed-operator chain steps, and `fmt --migrate` adds explicit parentheses. |
| The old sbt build (Scala 2.11, FreeTTS over http) is dead, so there is no JVM oracle, and a self-checking generator shares our own misreadings of 1.x | Goldens come from the Scala assertions themselves. The released jar (no build needed) is run once in M1 on several thousand generated programs aimed at the known accidents (16-bit literals, name collisions, multi-read input), and its outputs are frozen under `tests/legacy/jar/`, so CI checks real 1.x behaviour without a JVM. |
| Scope creep (generics, threads, bitfields, `restrict`) | Scope is fixed through M9, and each milestone has hard exit criteria. Generics are an open decision for 2.0. |
| Hard dependency on a system `cc` | Probe several compilers and give a clear install message. `--cc` override. The QBE or libtcc path in M10 removes the dependency if it ever matters. |
| `cc` output differences between Apple clang and gcc | Conservative C11 only (no VLAs, no zero-length arrays or empty structs); the only extensions are the attributes behind `AR_*` macros (§2). `-Werror` on the generated C in a CI matrix covering both compilers. cc failures are reported as an internal compiler error with the kept `.c` file. |
| Phrase verbosity makes real code tiring to write | Symbols are accepted as aliases, `.` dereferences automatically, compound assignment and multi-argument print exist, and `fmt` helps. Dogfooding in M7 to M9 can rename quotes cheaply through `keywords.def` until the freeze. |
| Diagnostics cascade in a line-oriented grammar | BlockStack recovery from M1, synchronisation at newlines and closers, poison types, an error limit, and golden diagnostic tests. |
| Keyword bikeshedding blocks progress | One-line renames in `keywords.def`, `fmt` rewrites, freeze only at M9, and the quote audit is part of M9. |
| Debugging generated code is awkward | `#line` on every statement, readable mangled names (`a_3mod__1f`, `v_x`, `f_name`), a scripted gdb test, and `docs/DEBUGGING.md`. |

---

## 11. Open decisions for the user

1. **Symbolic operators.** Should `+ == && <<` and the rest stay accepted as silent aliases of the phrases? *Recommended default:* yes. Phrases are canonical, `fmt --arnold` converts symbols to phrases, and `-Wsymbols` is available for purists.
2. **Quote audit.** About a dozen phrases are paraphrases or invented, for example `WE'RE TWINS`/`SEPARATED AT BIRTH`, `ONE MORE REP`, `PUMPING IRON`, `GET OUT` and `WHISPER TO THE HAND`. *Recommended default:* ship them as listed, run a clip-verified audit in M9 so every keyword links to a scene as the README does today, and swap any weak ones before the freeze.
3. **Generics after 1.0.** *Recommended default:* none in 1.0, so containers use element size and `*void`, C-style. Revisit monomorphised generics for 2.0 once the M9 dogfood shows how painful the 1.0 approach is.
4. **Self-hosting and a native backend.** *Recommended default:* the C implementation is the product. Self-hosting and QBE are optional M10 work, started only if the M9 checklist goes smoothly.
5. **Platforms.** *Recommended default:* macOS arm64 and Linux x86-64 for 1.0. aarch64-linux and x86_64-darwin are likely to work for free and get CI after 1.0. Windows is out of scope until asked for.