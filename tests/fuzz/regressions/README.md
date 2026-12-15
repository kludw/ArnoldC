# Fuzz regression inputs

Every input a fuzz target crashed on (or that tripped a sanitizer, a
timeout or a target's property check) goes here once its cause is fixed:

    tests/fuzz/regressions/<target>/crash-<sha1>

`<target>` is the fuzzer that found it (`fuzz_lex`, `fuzz_parse`,
`fuzz_check`, `fuzz_fmt`). Keep libFuzzer's artifact name, and never use
the `.arnoldc` extension: the test runner would pick the file up as a test.

`hand/` holds hand-written robustness inputs in the same spirit: nesting
just past the parser's limits (E0111: 1000 blocks, expressions 1000 deep),
deep type constructors, a long legacy chain, a huge literal and a long
argument list. Each must give clean diagnostics (or compile) quickly,
without a crash, a sanitizer report or a stack overflow. Two of them guard
blowups found after the M8 review: `legacy-chain-20000-migrate` (a valid
20000-step legacy chain: `fmt --migrate` used to build its one-line form
step by step, quadratic in time and memory) and `shut-up-atoms-20000` (a
legacy atom list of 20000 `SHUT UP`s: the lexer re-read and copied the
rest of the line for each one). `stray-closer-indented-999` guards a
blowup `make fuzz FUZZ_TARGET=fuzz_fmt` found in the final review run: a
stray closer 999 blocks deep followed by deeply indented lines. The
mismatched-closer recovery scan (own_closer_follows in parse.c) skipped
each line's blanks again for every enclosing block's closer, O(lines x
indentation x depth): 1.6 s for this ~1 MB input in a plain build, a 25 s
timeout under ASan for the 2.8 MB mutant. It now tests each distinct
closer once and skips the blanks once per line.

`make test` runs `make test-fuzz-regressions`, which replays EVERY file
below this directory through EVERY target once (tests/fuzz/standalone.c
in replay mode, from an empty scratch directory, built with the flags of
the current build: plain for `make test`, sanitized for `make asan` and
`make ubsan`), with a 30 s timeout per input and a 1 GiB RSS limit, so a
blowup that comes back fails the suite. `make fuzz` also seeds its corpus with these files.

To reproduce one by hand:

    make test-fuzz-regressions          # builds $(BUILD)/fuzz-replay/bin/*
    build/fuzz-replay/bin/fuzz_check tests/fuzz/regressions/fuzz_check/crash-...
