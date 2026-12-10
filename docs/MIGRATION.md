# Migrating from ArnoldC 1.x (the JVM jar) to ArnoldC 2

ArnoldC 2 replaces the Scala/parboiled/ASM toolchain (`ArnoldC.jar`) with `arnoldc`, a C11 compiler that emits C and calls the system `cc`. **Every program the jar ran compiles unchanged** and prints the same bytes with the same exit status, except in the few places where the JVM build behaved by accident. Those places are listed below; each one is either diagnosed at compile time, reproduced exactly under `--std=t1`, or fixed in both dialects. The design behind this is in [REWRITE_PLAN.md](REWRITE_PLAN.md) §1.1.

## Command line

| ArnoldC 1.x | ArnoldC 2 |
|---|---|
| `java -jar ArnoldC.jar hello.arnoldc` writes `hello.class` | `arnoldc hello.arnoldc` writes a native executable `./hello` |
| `java hello` | `./hello` |
| `java -jar ArnoldC.jar -run hello.arnoldc` | `arnoldc -run hello.arnoldc`, or `arnoldc run hello.arnoldc [-- args]`; the exit status is the program's |
| `java -jar ArnoldC.jar -declaim hello.arnoldc` (FreeTTS WAV) | `arnoldc -declaim hello.arnoldc`, or `arnoldc declaim hello.arnoldc`: `hello.aiff` via `say` (macOS), `hello.wav` via `espeak-ng` (Linux), else the speech as `hello.txt`. `ARNOLDC_DECLAIM=say\|espeak-ng\|espeak\|txt` picks one |
| Needs a JVM | Needs a C compiler (clang or gcc, found as `--cc`, `$CC`, `cc`, `clang`, `gcc`) |
| The class was named after the file path minus its extension, so the input had to be in the current directory | Any path works. The output is the input minus `.arnoldc` (`dir/x.arnoldc` gives `dir/x`), `<input>.out` when there is no `.arnoldc` extension, or `-o OUT`. The compiler never overwrites its own source |
| Errors were a `ParsingException` stack trace | Diagnostics with codes, source lines and suggestions (`WHAT THE FUCK DID I DO WRONG` is still the banner); `--plain` for CI logs, `--diag-format=json`, `--error-limit=N`, `-W<name>` / `-Wno-<name>` / `-Werror`. Several errors are reported per run |
| Runtime failures printed a Java stack trace and exited with 1 | Still exit status 1, with one line on stderr, e.g. `WHAT THE FUCK DID I DO WRONG: HE HAD TO SPLIT BY ZERO (prog.arnoldc:12:5)` (`I LET HIM GO BY ZERO` for a modulo by zero). The position is the line and column of the failing operator (in a legacy chain, the step's phrase); before M2 it was the line only. stdout is flushed first, as it was |

New options: `arnoldc check FILE` (front end only), `--emit=tokens|ast|lir|c`, `--keep-c`, `-O0`/`-O1`/`-O2`, `-g` (`#line` directives map debugger locations back to the `.arnoldc` file), `--std=t1`, `--list-keywords`. `ARNOLDC_SANITIZE=undefined` (or any `-fsanitize=` list) builds the program and its runtime with sanitizers. See `arnoldc --help`.

## `--std=t1`

`--std=t1` is the 1.x-strict dialect. It accepts only the 1.x language: these forms, which 1.x rejected at compile time, are error E0109 there (the default dialect accepts them):

- `DO IT NOW f(a, b)`;
- `HEY CHRISTMAS TREE x` without `YOU SET US UP`;
- a read-int without `GET YOUR ASS TO MARS` (1.x: `VARIABLE:  NOT DECLARED!`);
- `I'LL BE BACK` inside `IT'S SHOWTIME` (1.x looked the return up against a method named after the file: `METHOD: <file> NOT DECLARED!`);
- every ArnoldC 2 form added since (see [New in ArnoldC 2](#new-in-arnoldc-2-m2-expressions-and-scalar-types) below): typed and same-line declarations, one-line expressions with operators other than a chain's, symbol operators, the ternary, casts, compound assignment, `IT'S TURBO TIME` / `HE'LL LIVE`, else-if, `WHISPER TO THE HAND`, `DILLON! YOU SON OF A BITCH`, several arguments to `TALK TO THE HAND`, `SHUT UP` comments, hex / binary / `_` / char literals, escape sequences in strings (1.x's string rule excluded the backslash) and `@min` / `@max`;

and a method named `main` next to `IT'S SHOWTIME` is `DUPLICATE METHOD: main` (E0203, row 9). It reproduces the JVM accidents that can be reproduced: 16-bit literals, function-wide variable scoping, and the programs whose class the JVM refused to load or start (rows 4, 8 and 9), which exit with status 1 before running. It exists for differential testing against the jar and as an escape hatch for a program that depends on one of those accidents. Without it you get the default dialect described in each row below.

## Divergences (REWRITE_PLAN §1.1)

### 1. Integer literals were truncated to 16 bits

1.x pushed every number with `SIPUSH`, and ASM kept only the low 16 bits, so `YOU SET US UP 100000` stored -31072 and `TALK TO THE HAND 65536` printed 0.

- **Default:** literals are true 32-bit values. A literal outside [-32768, 32767] gets warning **W0005**, which shows the value the jar would have used:
  ```
  warning[W0005]: integer literal 100000 does not fit in 16 bits: ArnoldC 1.x (and --std=t1) uses -31072 here
  ```
  Silence it with `-Wno-legacy-literal-range`.
- **`--std=t1`:** every literal is truncated exactly as the jar did, `(int16_t)(value & 0xFFFF)`, in every position (declarations, chain operands, conditions, prints, call arguments, return values). Arithmetic at run time still wraps at 32 bits, as it did on the JVM.
- To keep the old value in the default dialect, write the truncated literal yourself (the W0005 message tells you which).

### 2. `-2147483648` crashed the compiler

1.x parsed the digits and then negated them, so `2147483648` overflowed with a `NumberFormatException`.

- **Both dialects:** the minus sign is folded into the literal before the range check, so `-2147483648` is a valid `int`. It gets no W0005 and is not truncated under `--std=t1`, because there was never a 1.x value to reproduce. Literals outside [-2147483648, 2147483647] are error E0008.

### 3. Read-int lost input after the first read

Every `I WANT TO ASK YOU A BUNCH OF QUESTIONS AND I WANT TO HAVE THEM ANSWERED IMMEDIATELY` created a new `java.util.Scanner`, which buffers up to 1 KB, so with piped or file input the second read usually found nothing and the program died with `NoSuchElementException` (exit 1). `Scanner.nextInt` also accepted locale grouping such as `1,234`.

- **Both dialects:** every read continues exactly where the previous one stopped. A read skips ASCII whitespace, then takes an optional `+` or `-` and one or more ASCII digits, ending at whitespace or end of file; the delimiter is not consumed, and input without a trailing newline works. Anything else - `12x`, `1,234`, a value outside `int`, end of input before a digit - stops the program with `bad numeric input` and exit status 1, as the jar's `InputMismatchException` / `NoSuchElementException` did.
- Programs with more than one read are excluded from the jar differential (their 1.x output depended on buffering).
- New: a read without `GET YOUR ASS TO MARS` reads and discards one value (1.x rejected it with `VARIABLE:  NOT DECLARED!`).

### 4. One symbol table per method

In 1.x a declaration inside a `BECAUSE I'M GOING TO SAY PLEASE` or `STICK AROUND` body belonged to the whole method: declaring the same name in both branches of an if was `DUPLICATE VARIABLE`, and a name declared in a block could be used after it.

- **Default:** C-style block scoping. Each then-branch, else-branch and loop body is a scope, so declaring `x` in both branches compiles, and using `x` after its block is `VARIABLE: x NOT DECLARED!` (E0202). Redeclaring a name in the *same* scope (including a method's top level against one of its parameters) is `DUPLICATE VARIABLE` (E0201), as it was in 1.x. Redeclaring, inside a nested block, a name that is visible from an enclosing block of the same function or is a parameter **shadows** it, with warning **W0209** (`-Wno-shadow` silences it): inside the block the name means the new variable, after the block the outer one again. (M1 made that case E0201 too; 1.x rejected it as `DUPLICATE VARIABLE`, so no 1.x program changes meaning.) Sibling blocks may reuse a name.
- **`--std=t1`:** one scope per function with the legacy `DUPLICATE VARIABLE` rule, and a use after the declaring block compiles. But the jar wrote Java 7 classes with hand-made stack-map frames, and every frame listed *all* the variables declared so far in the method as ints, so most programs that declare a variable inside a block never loaded: the JVM verifier rejected the class before `main` ran (no output, exit status 1). `--std=t1` replays 1.x's code generation and the verifier's rules and reproduces that: warning **W0506** at compile time, and the executable prints the reason on stderr and exits 1 before running anything. In particular:
  - **any** declaration inside a `BECAUSE I'M GOING TO SAY PLEASE` then-branch (at any depth), even one never used afterwards: the frame at the end of the branch lists it, and the jump past the branch reaches that frame without it;
  - a declaration in an else branch or a `STICK AROUND` body that is read after the block, or that a later frame lists (any later if, loop, comparison or logical operator in the method);
  - `STICK AROUND` directly after the end of an if or a loop, first in an else branch, or right after `I'LL BE BACK`: two frames at the same bytecode offset, which ASM 3.3.1 refused (the jar crashed while compiling);
  - an `I'LL BE BACK` inside a branch of a method that declares variables before any frame was written (the frame after the return repeats the method's initial frame).
  The whole class is verified, so this applies to methods the program never calls too. Declaring every variable at the top of its method, before its first if or loop, avoids all of it.
- **Not yet confirmed against the jar:** this is our reading of the Scala code generator and of the JVM verifier (and the same model `tests/gen/gen_legacy.c` uses to generate jar-safe programs). The frozen jar goldens (`tools/freeze_jar_goldens.sh`, programs `use_after_*`, `decl_in_branch_then_label` and the `probe_*` programs) record what really happened; if they disagree, `--std=t1` follows them and this entry is updated.

### 5. Duplicate methods and several `IT'S SHOWTIME` blocks

1.x parsed them and wrote a class file that failed when loaded (exit 1).

- **Both dialects:** compile errors **E0203** `DUPLICATE METHOD: f` and **E0204** `MORE THAN ONE IT'S SHOWTIME`.

### 6. Methods could read main's locals

1.x gave every method a symbol table whose parent was main's, so a method could name one of main's variables and read whatever was in the same JVM slot of its own frame.

- **Both dialects:** compile error `VARIABLE: x NOT DECLARED!` (E0202). Methods see only their own parameters and variables.

### 7. Source bytes went through the platform charset

The jar decoded the source with the JVM's default charset, so a Latin-1 file printed whatever that decoder made of it.

- **Both dialects:** string literal bytes are copied to the output unchanged. Invalid UTF-8 in a string or comment is warning W0004, never an error; a non-ASCII byte anywhere else is error E0003.

The next two rows are not in REWRITE_PLAN §1.1; they were found while reviewing M1.

### 8. Programs without `IT'S SHOWTIME`

1.x compiled them: the grammar is "one or more methods". Every method named `main` got the JVM signature `main(String[])`, so a void method `main` was the program's entry point and `java X` (or `-run`) ran it. Without one, `java X` failed with "Main method not found" (exit 1, no output); a method `main` with `GIVE THESE PEOPLE AIR` was a `VerifyError` at load (exit 1).

- **Both dialects:** a void method named `main` is the entry point, with warning **W0505** (its parameters, if any, start at 0; 1.x could not have read them).
- **Default:** otherwise warning **W0504**, and the executable does nothing and exits with status **0** (REWRITE_PLAN §4.6: a program with no main compiles to an executable that does nothing).
- **`--std=t1`:** otherwise W0504, and the executable exits with status 1 before running, as `java X` did.

### 9. A method named `main` next to `IT'S SHOWTIME`

1.x compiled `IT'S SHOWTIME` and the method into two JVM methods `main(String[])`, a duplicate the JVM rejected when loading the class (exit 1, no output). `DO IT NOW main` was a `VerifyError` as well (the call passed no `String[]`).

- **Default:** `main` is an ordinary method name, mangled like any other (`DO IT NOW main` calls it).
- **`--std=t1`:** `DUPLICATE METHOD: main` (E0203), like any duplicate method (row 5). Without `IT'S SHOWTIME` (row 8) a call to `main` makes the program exit 1 before running (W0506).

## New in ArnoldC 2 (M2: expressions and scalar types)

M2 adds real expressions over typed integers and `bool` (REWRITE_PLAN §4.2 to §4.4). None of it changes what a 1.x program means; this section lists the places where an old program could meet the new rules.

- **One line is one expression.** `GET TO THE CHOPPER x HERE IS MY INVITATION a GET UP b YOU'RE FIRED c` uses C precedence (`a + b * c`), but the legacy chain on separate lines still folds strictly top to bottom (`(a + b) * c`). 1.x only had the chain, so old programs keep their meaning. In the default dialect a chain step may now be a whole expression; a step that mixes operators gets warning **W0407**, which shows the grouping with the chain's value so far written out (`(b GET UP 1) YOU'RE FIRED (c GET UP 1)`). `--std=t1` takes single operands only. The right-hand side of a compound assignment is one expression too (`GET TO THE CHOPPER x YOU'RE FIRED c GET UP 1` is `x * (c + 1)`): warning **W0411** points that out when the right-hand side's operator binds less tightly than the compound one, and also when it binds equally but does not re-associate (`GET TO THE CHOPPER x GET DOWN 3 GET DOWN 1` is `x - (3 - 1)`, not `(x - 3) - 1`).
- **New phrases.** The M2 keywords are `BULLSHIT BECAUSE I'M GOING TO SAY PLEASE` (else-if), `IT'S TURBO TIME`, `HE'LL LIVE`, `WHISPER TO THE HAND`, `DILLON! YOU SON OF A BITCH`, `SHUT UP`, `IT'S NOT A TUMOR`, `YOU HIT LIKE A VEGETARIAN`, `I'M AN OBSOLETE DESIGN`, `I'M OLD NOT OBSOLETE`, `THEY WERE ALL BAD`, `COOL PARTY`, `ONLY THEIR MOTHER CAN TELL THEM APART`, `WHAT A HOTHEAD`, `EVERYBODY CHILL`, `NOT TO BE`, `TONIGHT HELL FREEZES OVER`, `IF IT BLEEDS`, `WE CAN KILL IT`, `I'M A COP YOU IDIOT` and the type aliases `MILK IS FOR BABIES`, `YOU'RE ONE UGLY MOTHERFUCKER`, `BIG MISTAKE`, `TRUE LIES`. Every one has at least two words and no single word was reserved, so a 1.x variable or method name never becomes a keyword. The only 1.x position where two names can stand next to each other is a `DO IT NOW` argument list, and there a new phrase is split back into names exactly like the legacy ones, with warning **W0001**: `DO IT NOW f TRUE LIES` still passes the variables `TRUE` and `LIES`, `DO IT NOW f NOT TO BE` passes three, `DO IT NOW f SHUT UP x` passes `SHUT`, `UP` and `x`. (Phrases containing a word that is not a name, such as `IT'S NOT A TUMOR` or `HE'LL LIVE`, could not appear there in 1.x either.) `BULLSHIT` and `CHILL` stay soft keywords, and `BULLSHIT` alone on its line is still the else; `EVERYBODY CHILL` and the else-if phrase only form when all their words are on one line.
- **Literals keep their 1.x rules in 1.x statement forms** (decision (d)). A literal that is the whole operand of a 1.x slot (a chain operand, the two-line `YOU SET US UP`, a single `TALK TO THE HAND` argument, a `DO IT NOW` atom, a condition) is still a 32-bit `int` with warning W0005 outside 16 bits, truncated under `--std=t1`. Such a literal must therefore still fit in `int` (E0008 otherwise), even when the target is wider: `TALK TO THE HAND 3000000000` and a chain step `GET UP 5000000000` into an `i64` are E0008, while `(3000000000)` - an expression, not a 1.x slot - is an untyped constant that prints as an `i64`. The new forms check constants against their type instead: `HEY CHRISTMAS TREE b: u8 YOU SET US UP 300` is error **E0310**, and an expression made only of constants wraps at its target type with warning **W0311** (`HEY CHRISTMAS TREE b: u8 YOU SET US UP 200 GET UP 100` stores 44). A chain into a variable of any type other than `int` is folded step by step and gets W0311 at the first step that wraps; a chain into an `int` keeps wrapping silently, exactly as on the JVM. A constant shift whose count is outside `0` to width-1 gets W0311 naming the masked count (`1 << 9` at `u8` shifts by 1). Where nothing gives a constant expression a type - a print argument, a condition, the operands of a comparison of two constants - it takes the first of `int`, `i64`, `u64` that holds all its literals, so `TALK TO THE HAND 2147483648 == 2147483648` prints 1 and whether such an expression compiles never depends on its operator; a declaration by inference (`HEY CHRISTMAS TREE x YOU SET US UP 3000000000`) still makes it `int` (E0310).
- **Types.** Every legacy variable, parameter and method result is `int` (`i32`), so legacy arithmetic is unchanged. Comparisons and the logical operators now produce `bool`, which converts to `int` (0 / 1) wherever a legacy program stores or prints it, and conditions still accept any integer. As §4.2 says for every implicit conversion, binary operators apply `bool` -> integer to their operands too: next to an integer a `bool` widens to it (`a + (x < y)` with `a: i8` is an `i8`; next to a constant, to `int`: `(x < y) GET UP 1`), so one-line expressions agree with the 1.x chain `HERE IS MY INVITATION a` / `LET OFF SOME STEAM BENNET b` / `GET UP 1`. Arithmetic, ordering and shifts on bools alone (`b GET UP b`) are still error E0303.
- **Names of types are not keywords.** `int`, `bool`, `i8` ... `usize` live in an outer scope, so the 1.x programs with variables or methods named `int` keep working.
- **Panics report a column**: `(prog.arnoldc:12:5)` instead of `(prog.arnoldc:12)`; see the command-line table.
- **Shadowing** in nested blocks is allowed with W0209 (row 4).
- **New lexical forms** that 1.x rejected: `0xFF`, `0b1010`, `1_000_000`, `'A'` (a `u8`, printed as 65), C escapes in strings, adjacent string literals (`"a" "b"`), `//` and `SHUT UP` comments, `@min(T)` / `@max(T)`, and the C symbols `+ - * / % & | ^ ~ ! == != < <= > >= << >> && ||` as aliases of the phrases. `-` is always an operator token; only in a `DO IT NOW` argument list is `a -1` two arguments, as in 1.x.

## Deliberately preserved

- `int` is 32-bit and wraps on overflow (`30000 YOU'RE FIRED 30000 YOU'RE FIRED 30000` is 1835577344).
- `GET TO THE CHOPPER` chains fold strictly top to bottom: `HERE IS MY INVITATION 2 / GET UP 3 / YOU'RE FIRED 4` is 20.
- `HE HAD TO SPLIT` and `I LET HIM GO` truncate toward zero and `%` takes the dividend's sign; `INT_MIN / -1` is `INT_MIN` and `INT_MIN % -1` is 0. Division or modulo by zero stops the program with exit status 1.
- `YOU ARE NOT YOU YOU ARE ME`, `LET OFF SOME STEAM BENNET`, `KNOCK KNOCK` and `CONSIDER THAT A DIVORCE` yield 0 or 1; conditions and the logical operators take int truthiness (any non-zero value is true).
- A method with `GIVE THESE PEOPLE AIR` that reaches `HASTA LA VISTA, BABY` returns 1 (the JVM's `ICONST_1/IRETURN`). It now gets warning **W0502**.
- Methods and variables live in separate namespaces: `DO IT NOW square 7` calls the method `square` even when a variable `square` exists (warning **W0205** points out the shared name).
- `BULLSHIT` and `CHILL` are keywords only at the start of a statement, so they keep working as variable names. Any other phrase in a `DO IT NOW` argument list is split back into names: `DO IT NOW f GET UP` passes the variables `GET` and `UP` (warning **W0001**). `DO IT NOW f a -1` is still two arguments.
- Variables and methods named like C keywords or libc functions (`int`, `double`, `default`, `exit`, `printf`, ...) work; they are renamed in the generated C. So do variables named `main`; a *method* named `main` is rows 8 and 9.
- A string literal that spans lines keeps its line break as written: in a CRLF file it prints `\r\n`, as 1.x did (CRLF is otherwise just a line break).
- Unbounded recursion still ends with exit status 1 (the JVM's `StackOverflowError`), at every `-O` level (programs are compiled without tail-call optimisation, so a self-call never becomes an endless loop), and so does any other runtime failure.
- The legacy error classes are still compile errors, with their 1.x wording inside the new messages: `DUPLICATE VARIABLE: x` (E0201), `VARIABLE: x NOT DECLARED!` (E0202), `METHOD: f NOT DECLARED!` (E0206), `INVALID NUMBER OF ARGUMENTS WHEN CALLING METHOD: f` (E0207), `CANNOT ASSIGN VALUE TO VARIABLE r, METHOD f IS A TYPE OF VOID` (E0301), `NON VOID METHOD: f MUST RETURN AN ARGUMENT` / `VOID METHOD: f CANNOT RETURN AN ARGUMENT` (E0503), malformed names such as `1VAR` (E0012), and unclosed blocks (E0103).

## Other differences you might notice

- `HEY CHRISTMAS TREE x` / `YOU SET US UP x` is now `VARIABLE: x NOT DECLARED!`: the initialiser is checked before `x` exists. (1.x compiled it into a read of an unassigned slot, which the JVM verifier rejected at load time.)
- Programs 1.x rejected at compile time that now compile in the default dialect: `DO IT NOW f(a, b)` with simple arguments, `HEY CHRISTMAS TREE x` without `YOU SET US UP` (the variable starts at 0), a read-int without `GET YOUR ASS TO MARS` (reads and discards a number), `I'LL BE BACK` in `IT'S SHOWTIME` (ends the program, status 0), `//` comments, and everything in [New in ArnoldC 2](#new-in-arnoldc-2-m2-expressions-and-scalar-types). `--std=t1` rejects all of these except `//` comments with E0109. (A program without `IT'S SHOWTIME` is not in this list: 1.x compiled it, see row 8.)
- Misspelt phrases get a suggestion: `GET TO THE CHOPPA` is error E0110 with "did you mean `GET TO THE CHOPPER`?"; so are the one-word closers (`CHIL`, `BULLSHT`), which then still close the loop or start the else branch.
- A legacy argument list with re-split phrases gets one warning W0001 per call (however many phrases). Its fix-it, the parenthesised `DO IT NOW f(a, b)`, is offered only when that form would call the same method: it looks `f` up as a variable first, so with a variable named `f` in scope there is no fix-it (a note says why).
- More than 1000 nested `BECAUSE I'M GOING TO SAY PLEASE` / `STICK AROUND` blocks in one method are error E0111, and so is an expression nested more than 1000 levels deep (parentheses, prefix operators, or a run of 1000 infix operators on one line). An else-if chain is not nesting: `BULLSHIT BECAUSE I'M GOING TO SAY PLEASE` arms do not count, however many there are.
- The declaimer speaks `@NO PROBLEMO` / `@I LIED` as "NO PROBLEMO" / "I LIED" (1.x said 1 / 0), and says declaration values and the first operand of a chain as written (1.x read out Scala object names there).
