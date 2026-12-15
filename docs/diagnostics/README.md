# Writing an explanation (`docs/diagnostics/<CODE>.md`)

`arnoldc explain CODE` prints the file `docs/diagnostics/<CODE>.md`, which
is embedded into the compiler at build time (`tools/embed.c`, exactly like
the std modules). There is one file per code of `src/diag/codes.def`,
named after the code (`E0302.md`, `W0407.md`). This README is the format
specification; it is not embedded and explains no code.

Every file is also a test: `make test` runs the doc tests (`runner --doc`)
over this directory, so each example must really trigger its code and each
fix must really compile (and run) without it. `make check-codes` counts a
doc-tested example as a test of its code. `docs/DIAGNOSTICS.md` links to
every file (it is generated: `make docs`).

## The format

~~~~markdown
# E0302: mismatched types: no implicit conversion (cast with I'M A COP YOU IDIOT)

One to three paragraphs. WHAT is wrong (in terms of the user's program),
WHY ArnoldC rejects or warns about it (the design reasoning in plain words:
the plan's decision, the C trap it avoids, the 1.x behaviour it keeps; the
meme tone is welcome, the facts must be precise) and, when the code
carries the 1.x wording (`DUPLICATE VARIABLE`, `VARIABLE: x NOT
DECLARED!`, ...), that wording and what 1.x did.

## Example

```arnoldc
IT'S SHOWTIME
HEY CHRISTMAS TREE score: i64 YOU SET US UP 0
GET TO THE CHOPPER score HERE IS MY INVITATION "42"
TALK TO THE HAND score
YOU HAVE BEEN TERMINATED
// EXPECT-ERROR E0302 @3:48
```

## Fix

```arnoldc
IT'S SHOWTIME
HEY CHRISTMAS TREE score: i64 YOU SET US UP 42
TALK TO THE HAND score
YOU HAVE BEEN TERMINATED
// EXPECT-STDOUT: 42
// EXPECT-NO-OTHER-WARNINGS
```

## Notes

Optional: the -W flag (`-Wno-<name>`), related codes, dialect remarks.
~~~~

The rules, in order:

1. **Line 1** is `# <CODE>: <short text>`, the short text copied EXACTLY
   from `codes.def` (a test compares them). Line 2 is blank.
2. **One to three paragraphs** of explanation, then the headings
   `## Example` and `## Fix`, in that order, each followed (after optional
   prose) by exactly one fenced code block: the first fenced block after
   the heading is THE example / THE fix. Then optionally `## Notes`. No
   other `##` headings.
3. **The example** is a complete program in a block tagged exactly
   `arnoldc`, with the runner directives of `tests/runner.c` as `//`
   comments: `// EXPECT-ERROR <CODE> @L:C` (or `// EXPECT-WARNING
   <CODE> @L:C`), plus `// ARGS:`, `// FLAGS:`, `// ENV:`, `// STDIN:`,
   `// EXPECT-STDOUT:` ... where needed. Positions count from the block's
   first line (the line after the opening fence), i.e. as the reader sees
   the example. Put the directives AFTER the program, so its lines are
   numbered 1, 2, 3 ... from the top. Assert the position (`@L:C`), not
   just the code. An error example must fail with that error and no other
   error; a warning example compiles and runs, so give its output
   (`EXPECT-STDOUT`) if it prints, and its exit status if not 0.
4. **The fix** is the corrected program in an `arnoldc` block. It must
   compile without that code: end it with `// EXPECT-NO-OTHER-WARNINGS`
   (then any warning fails the test), and give `// EXPECT-STDOUT:` lines if
   it prints. Keep it minimal and idiomatic ArnoldC 2 (or 1.x where the code
   is about legacy programs).
5. **Codes that no single source file can trigger** (driver and
   environment failures: E0630-E0639, E0699, W0628 dsymutil, W0638 cache,
   ...) use a block tagged `text` showing the command line and its output
   (from `--plain`), with the line
   `<!-- doctest: skip (REASON) -->` directly before its opening fence (the
   last non-blank line before it). Such a code needs a test elsewhere:
   a `tests/cli/*.sh` script with `# COVERS: <CODE>`. The fix may be a
   `text` block too (the corrected command). `E0633.md` is the model.
6. Other code blocks (in `## Notes` or the prose) are tagged
   `arnoldc-fragment` (not run) unless they are complete tested programs
   (`arnoldc`). Never leave a block untagged.
7. Plain Markdown only: no HTML other than the doctest comment, no tables
   wider than a terminal, lines of at most about 76 characters (`explain`
   prints the file to a terminal; it drops the directive lines and the
   doctest comments from what it prints).

## Running the doc tests

    make test-docs                                  # every doc, as make test does
    build/runner --doc --arnoldc ./arnoldc --strict-c cc docs/diagnostics/E0302.md
    build/runner --doc --arnoldc ./arnoldc -v --filter E0302.md:20 docs/diagnostics

Tests are named `FILE.md:LINE` (the line of the opening fence). The
program of a block is written to `<stem>.arnoldc` in a scratch directory,
so a panic in `E0302.md` reports `E0302.arnoldc:LINE:COL`. A block with no
`EXPECT-STDOUT` may print anything (unlike a test file); everything else
behaves exactly like a test file under `tests/`.
