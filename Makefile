# ArnoldC 2 - single Makefile (GNU make 3.81 compatible; no cmake, no configure).
#
#   make            build ./arnoldc
#   make unit       build and run every tests/unit/test_*.c
#   make test       unit tests + test-lex + the end-to-end runner over tests/ and examples/
#                   + (M8) $(M8_TEST_TARGETS): mk/m8-tests.mk
#                   + (M9) $(M9_TEST_TARGETS): mk/m9-tests.mk (make dogfood ...)
#   make test-legacy  runner over tests/legacy only
#   make test-lex   --emit=tokens over every tests/legacy file (M0 exit criterion)
#   make asan|ubsan build into build-asan/ or build-ubsan/ and run the suite
#   make gen-test N=10000 [SEED=s]   N random legacy programs from tests/gen/gen_legacy.c,
#                   compiled with ./arnoldc and checked against their self-computed
#                   stdout and exit status (default dialect; GEN_FLAGS=--ext by default)
#   make gen-test-t1 N=10000         the same with --std=t1 programs (16-bit literals)
#   make gen-expr N=100000 [SEED=s]  N random typed expressions (tests/gen/gen_expr.c)
#                   compiled with ./arnoldc and checked against a C oracle built
#                   with $(CC) -fwrapv (M2 exit), then N assignment statements
#                   (gen-assign); gen-expr-self checks only the generator
#                   against its oracle (no ./arnoldc needed)
#   make gen-assign N=100000 [SEED=s]  M4: N random assignments to array, slice
#                   and pointer places (M5: and record fields, whole records)
#                   with side-effecting calls in their
#                   indexes, dereferences and right-hand sides, checked against
#                   an explicitly sequenced C oracle (gen_expr --assign)
#   make gen-layout N=500 [SEED=s]  M5: N random record shapes (tests/gen/gen_layout.c):
#                   PUMPING IRON / @align_of / @offset_of from ./arnoldc against
#                   C sizeof / _Alignof / offsetof on this host, and on x86-64
#                   through clang -target static assertions (LAYOUT_X86=clang;
#                   gen-layout-x86 requires it, gen-layout-self needs no ./arnoldc)
#   make test-asan-programs  M4 exit: the whole suite (tests/ and examples/)
#                   with every generated program and its runtime built with
#                   -fsanitize=$(PROG_SANITIZE) (ARNOLDC_SANITIZE; default
#                   address); a sanitizer report fails the test
#   make gen-conv-check  python3 tools/gen_conv_tests.py --check: the committed
#                   conversion-matrix corpus (tests/lang/m2/conv ... m5/conv)
#                   matches the generator and src/sema/conv.c's table
#   make update-goldens  rewrite every existing .tokens/.ast/.lir golden sidecar
#                   under tests/ from the current compiler (review the diff!)
#   make install    install arnoldc into $(DESTDIR)$(PREFIX)/bin and the runtime
#                   archive libarnold_rt.a into $(DESTDIR)$(PREFIX)/lib (M6: C hosts
#                   link -c objects with `-larnold_rt -lm`); make uninstall removes them
#   make dist       (M9) dist/arnoldc-VERSION.tar.gz + .sha256 from a git checkout;
#                   make distcheck builds, tests and installs it in a temp dir
#   make runtime-archive  build $(BUILD)/lib/libarnold_rt.a only
#   make clean
#
# Layout: objects under $(BUILD)/obj, generated sources under $(BUILD)/gen,
# host tools under $(BUILD)/tools, unit-test binaries under $(BUILD)/unit.

CC ?= cc
BUILD ?= build
PREFIX ?= /usr/local
JOBS ?= 8

WARN_CFLAGS := -std=c11 -Wall -Wextra -Wpedantic -Werror
CFLAGS ?= $(WARN_CFLAGS) -g -O1
# Extra flags for sanitizer builds (set by the asan/ubsan targets).
SAN_FLAGS ?=
ALL_CFLAGS = $(CFLAGS) -Isrc $(SAN_FLAGS) -MMD -MP
LDFLAGS ?=
ALL_LDFLAGS = $(LDFLAGS) $(SAN_FLAGS)
LDLIBS ?=

# The compiler binary: ./arnoldc for the default build, $(BUILD)/arnoldc otherwise.
ifeq ($(BUILD),build)
BIN ?= arnoldc
else
BIN ?= $(BUILD)/arnoldc
endif

SRCS := $(wildcard src/*.c src/*/*.c)
OBJS := $(patsubst src/%.c,$(BUILD)/obj/%.o,$(SRCS))
GEN_EMBED_C := $(BUILD)/gen/embedded.c
GEN_EMBED_O := $(BUILD)/gen/embedded.o
MAIN_OBJ := $(BUILD)/obj/main.o
# Everything except main.o: linked into every unit test.
LIB_OBJS := $(filter-out $(MAIN_OBJ),$(OBJS)) $(GEN_EMBED_O)

EMBED_TOOL := $(BUILD)/tools/embed
# Files embedded into the compiler (names are these repo-relative paths).
# M6: every std module under lib/std (importable as "std/..."; the loader
# looks up "lib/std/..."), in a fixed order so the binary is reproducible.
STD_SOURCES := $(shell find lib/std -name '*.arnoldc' 2>/dev/null | LC_ALL=C sort)
# M8: the `arnoldc explain` texts, docs/diagnostics/<CODE>.md (not the
# format spec docs/diagnostics/README.md), embedded under those names.
DIAG_DOCS := $(shell find docs/diagnostics -name '[EW][0-9][0-9][0-9][0-9].md' 2>/dev/null | LC_ALL=C sort)
EMBED_INPUTS := runtime/arnold_rt_api.h runtime/arnold_rt.c $(STD_SOURCES) $(DIAG_DOCS)
# The list itself is a prerequisite (rewritten only when it changes), so a
# removed or newly added std module or explanation re-embeds too.
EMBED_LIST := $(BUILD)/gen/embed.list

UNIT_SRCS := $(wildcard tests/unit/test_*.c)
UNIT_BINS := $(patsubst tests/unit/%.c,$(BUILD)/unit/%,$(UNIT_SRCS))

RUNNER := $(BUILD)/runner
# --strict-c: every test's generated C must also be clean under
# `$(CC) -std=c11 -Wall -Wextra -Wpedantic -Werror -O2 -c` (§9 item 8). The
# value is quoted so a multi-word CC ("ccache gcc", "cc -m64") stays one
# argument; the runner splits it into words.
# --dialects: the ported legacy cases run in the default dialect and under
# --std=t1 (§9 item 1).
RUNNER_ARGS ?= --strict-c '$(CC)' --dialects default,t1
# Per-compile and per-run limit in seconds. A test that fails after hitting
# it is rerun once at the end, alone, with twice the limit (a loaded host;
# tests/runner.c header), so raise this only for very slow machines.
TIMEOUT ?= 10

# Absolute paths of the build products, so that BUILD may be relative
# (default) or absolute (out-of-tree builds); recipes never prefix "./".
ABS_BIN = $(abspath $(BIN))
ABS_RUNNER = $(abspath $(RUNNER))

# M0 exit criterion: the lexer tokenises all LEGACY_COUNT legacy files. Only
# these two stop with a lexical error (`1VAR`: E0012, `RIGHT?`: E0006); every
# other file, including the other .diag cases, must lex with no diagnostics.
LEGACY_COUNT := 89
LEX_ERROR_CASES := tests/legacy/arithmetic/detect_faulty_variable_names.arnoldc \
                   tests/legacy/logical/detect_faulty_logical_operations.arnoldc

# tests/gen/gen_legacy.c: self-checking generator of legacy programs (§8 M1).
GEN_LEGACY := $(BUILD)/tools/gen_legacy
GEN_DIR := $(BUILD)/gen-test

DEPS := $(OBJS:.o=.d) $(GEN_EMBED_O:.o=.d) $(UNIT_BINS:=.d) $(RUNNER).d $(GEN_LEGACY).d

.PHONY: all unit test test-legacy test-lex asan ubsan fuzz install uninstall clean gen-test gen-test-t1 runtime-archive FORCE

all: $(BIN)

$(BIN): $(OBJS) $(GEN_EMBED_O)
	$(CC) $(ALL_LDFLAGS) -o $@ $(OBJS) $(GEN_EMBED_O) $(LDLIBS)

$(BUILD)/obj/%.o: src/%.c
	@mkdir -p $(dir $@)
	$(CC) $(ALL_CFLAGS) -c -o $@ $<

# ---- embedded runtime -------------------------------------------------------
# tools/embed.c is a host tool: built without sanitizers.
# Usage: embed OUT.c FILE...  -> defines embedded_files[] / embedded_files_count
$(EMBED_TOOL): tools/embed.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -o $@ tools/embed.c

$(EMBED_LIST): FORCE
	@mkdir -p $(dir $@)
	@t=$@.tmp.$$$$; echo '$(EMBED_INPUTS)' > $$t; if cmp -s $$t $@; then rm -f $$t; else mv $$t $@; fi

$(GEN_EMBED_C): $(EMBED_TOOL) $(EMBED_INPUTS) $(EMBED_LIST)
	@mkdir -p $(dir $@)
	$(EMBED_TOOL) $@ $(EMBED_INPUTS)

$(GEN_EMBED_O): $(GEN_EMBED_C)
	$(CC) $(ALL_CFLAGS) -c -o $@ $<

# ---- unit tests ---------------------------------------------------------------
$(BUILD)/unit/%: tests/unit/%.c $(LIB_OBJS)
	@mkdir -p $(dir $@)
	$(CC) $(ALL_CFLAGS) $(ALL_LDFLAGS) -o $@ $< $(LIB_OBJS) $(LDLIBS)

# $ARNOLDC lets test_driver exercise the real binary (CLI tests).
unit: $(UNIT_BINS) $(BIN)
	@set -e; for t in $(abspath $(UNIT_BINS)); do echo "== $$t"; ARNOLDC=$(ABS_BIN) $$t; done

# ---- end-to-end runner --------------------------------------------------------
# tests/runner.c: parallel test runner (fork/exec, diff, directives, --filter).
# Interface: runner --arnoldc PATH [--jobs N] [--filter SUBSTR] DIR...
$(RUNNER): tests/runner.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -MMD -MP -o $@ tests/runner.c

# M8: `make test` also runs $(M8_TEST_TARGETS) (mk/m8-tests.mk: doc tests,
# check-codes, check-docs, fmt, CLI tests, fuzz regressions ...).
# M9: then $(M9_TEST_TARGETS) (mk/m9-tests.mk: the dogfood programs, the
# keyword freeze ...).
test: $(BIN) unit test-lex $(RUNNER)
	$(ABS_RUNNER) --timeout $(TIMEOUT) --arnoldc $(ABS_BIN) --jobs $(JOBS) $(RUNNER_ARGS) tests examples
	$(MAKE) $(M8_TEST_TARGETS)
	$(MAKE) $(M9_TEST_TARGETS)

test-legacy: $(BIN) $(RUNNER)
	$(ABS_RUNNER) --timeout $(TIMEOUT) --arnoldc $(ABS_BIN) --jobs $(JOBS) $(RUNNER_ARGS) tests/legacy

# The lexer must tokenise every legacy file, and there must be exactly
# LEGACY_COUNT of them (the ported Scala cases; the frozen jar goldens under
# tests/legacy/jar/, written by tools/freeze_jar_goldens.sh, are not counted). Files outside LEX_ERROR_CASES must lex with no
# diagnostics at all (exit 0, empty stderr); the LEX_ERROR_CASES must stop with
# a clean lexical error (exit 1). Anything else - a signal, another status, an
# internal compiler error or a sanitizer report - fails the target.
test-lex: $(BIN)
	@n=0; bad=0; diag=0; err=$(abspath $(BUILD))/test-lex.err; \
	for f in `find tests/legacy -path tests/legacy/jar -prune -o -name '*.arnoldc' -print | sort`; do \
	  n=`expr $$n + 1`; \
	  $(ABS_BIN) --emit=tokens --plain --color=never "$$f" >/dev/null 2>$$err; st=$$?; \
	  if grep -q -e 'E0699' -e 'Sanitizer' -e 'runtime error:' $$err; then st=99; fi; \
	  case " $(LEX_ERROR_CASES) " in \
	    *" $$f "*) \
	      if [ $$st -eq 1 ] && [ -s $$err ]; then diag=`expr $$diag + 1`; continue; fi; \
	      bad=`expr $$bad + 1`; echo "test-lex: FAIL $$f (status $$st, expected a clean lexical error)"; \
	      sed 's/^/  | /' $$err; continue ;; \
	  esac; \
	  if [ $$st -ne 0 ] || [ -s $$err ]; then \
	    bad=`expr $$bad + 1`; echo "test-lex: FAIL $$f (status $$st)"; sed 's/^/  | /' $$err; \
	  fi; \
	done; \
	rm -f $$err; \
	echo "test-lex: $$n legacy files, `expr $$n - $$bad - $$diag` tokenised cleanly, $$diag expected lexical errors stopped cleanly, $$bad failures"; \
	if [ $$n -ne $(LEGACY_COUNT) ]; then echo "test-lex: FAIL expected $(LEGACY_COUNT) legacy files under tests/legacy, found $$n"; exit 1; fi; \
	if [ $$diag -ne $(words $(LEX_ERROR_CASES)) ]; then echo "test-lex: FAIL expected $(words $(LEX_ERROR_CASES)) lexical-error cases, found $$diag"; exit 1; fi; \
	test $$bad -eq 0

# ---- generated legacy programs (§8 M1 exit: 10,000 must match) ------------------
# gen_legacy writes DIR/pNNNNNN.arnoldc with .out/.in/.exit sidecars, which the
# runner checks like any other test (plus the --strict-c hygiene compile).
# N programs (default 1000), SEED (default 1). GEN_FLAGS adds generator flags:
# the default --ext also exercises the default dialect's own forms
# (DO IT NOW f(a, b), declarations without YOU SET US UP, several reads, ...);
# GEN_FLAGS= keeps the programs pure 1.x. gen-test-t1 generates --t1 programs
# (full-range literals, SIPUSH truncation) and compiles them with --std=t1.
# The programs and their runtime are built with -fsanitize=$(GEN_SANITIZE)
# (ARNOLDC_SANITIZE; empty to skip) and halt on the first report, so a UBSan
# finding in generated C fails the test (M1 exit: UBSan-clean generated C).
N ?= 1000
SEED ?= 1
GEN_FLAGS ?= --ext
GEN_SANITIZE ?= undefined
GEN_ENV = ARNOLDC_SANITIZE='$(GEN_SANITIZE)' UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1

$(GEN_LEGACY): tests/gen/gen_legacy.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -MMD -MP -o $@ tests/gen/gen_legacy.c

gen-test: $(BIN) $(RUNNER) $(GEN_LEGACY)
	rm -rf $(GEN_DIR)/default
	$(abspath $(GEN_LEGACY)) --seed $(SEED) --count $(N) --out $(GEN_DIR)/default $(GEN_FLAGS)
	$(GEN_ENV) $(ABS_RUNNER) --timeout $(TIMEOUT) --arnoldc $(ABS_BIN) --jobs $(JOBS) --strict-c '$(CC)' $(GEN_DIR)/default

gen-test-t1: $(BIN) $(RUNNER) $(GEN_LEGACY)
	rm -rf $(GEN_DIR)/t1
	$(abspath $(GEN_LEGACY)) --seed $(SEED) --count $(N) --out $(GEN_DIR)/t1 --t1
	$(GEN_ENV) $(ABS_RUNNER) --timeout $(TIMEOUT) --arnoldc $(ABS_BIN) --jobs $(JOBS) --strict-c '$(CC)' --compiler-arg --std=t1 $(GEN_DIR)/t1

# ---- sanitizer builds -----------------------------------------------------------
asan:
	$(MAKE) BUILD=build-asan SAN_FLAGS="-fsanitize=address -fno-omit-frame-pointer" test

ubsan:
	$(MAKE) BUILD=build-ubsan SAN_FLAGS="-fsanitize=undefined -fno-sanitize-recover=undefined" test

# fuzz: M8, mk/m8-tests.mk (P3 section).

# ---- runtime archive (M6, §4.10) -------------------------------------------------
# The installed libarnold_rt.a: runtime/arnold_rt.c compiled with the same
# code-generation flags arnoldc uses for its cached runtime (rtcache.c), at
# -O2, without sanitizers. (arnoldc itself links programs against the
# archive in its cache, built on demand: `arnoldc --print-runtime`.)
AR ?= ar
RT_ARCHIVE := $(BUILD)/lib/libarnold_rt.a
RT_CFLAGS := -std=c11 -fwrapv -fno-strict-aliasing -ffp-contract=off -frounding-math \
             -fno-delete-null-pointer-checks -O2

$(BUILD)/lib/arnold_rt.o: runtime/arnold_rt.c runtime/arnold_rt_api.h
	@mkdir -p $(dir $@)
	$(CC) $(RT_CFLAGS) -c -o $@ runtime/arnold_rt.c

$(RT_ARCHIVE): $(BUILD)/lib/arnold_rt.o
	rm -f $@
	$(AR) rcs $@ $(BUILD)/lib/arnold_rt.o

runtime-archive: $(RT_ARCHIVE)

# ---- install / uninstall / clean -------------------------------------------------
# Two files are installed; nothing else is needed at run time: the std
# library, the runtime source (compiled into the per-user runtime cache on
# first use) and the `arnoldc explain` texts are embedded in the binary.
# libarnold_rt.a is for C hosts linking -c objects (`-larnold_rt -lm`).
# M9: `make uninstall` removes exactly these two files (PREFIX and DESTDIR
# as for install; the directories stay). make dist / distcheck:
# mk/m9-tests.mk.
install: $(BIN) $(RT_ARCHIVE)
	install -d "$(DESTDIR)$(PREFIX)/bin"
	install -m 755 "$(BIN)" "$(DESTDIR)$(PREFIX)/bin/arnoldc"
	install -d "$(DESTDIR)$(PREFIX)/lib"
	install -m 644 "$(RT_ARCHIVE)" "$(DESTDIR)$(PREFIX)/lib/libarnold_rt.a"

uninstall:
	rm -f "$(DESTDIR)$(PREFIX)/bin/arnoldc" "$(DESTDIR)$(PREFIX)/lib/libarnold_rt.a"

clean:
	rm -rf build build-asan build-ubsan arnoldc arnoldc.dSYM dist

# ---- M2: differential expression testing and front-end goldens -----------------
# tests/gen/gen_expr.c generates N random typed expressions (PER_PROG per
# program, so N=100000 is 200 programs), each both as ArnoldC (phrase and
# symbol spellings) and as an explicit C oracle, compiles the oracle with
# $(CC) -fwrapv and the ArnoldC with ./arnoldc (programs built with
# -fsanitize=$(GEN_SANITIZE); --strict-c re-checks the generated C with
# -Wall -Wextra -Wpedantic -Werror -O2), and compares stdout and stderr. On a
# mismatch it prints the failing expression's ArnoldC and C text and the
# command that regenerates that one program; a quarter of the programs end in a
# deliberate division by zero whose panic line (file:line:col) must match.
# M3: programs also define typed helper functions with side effects (calls in
# operands and arguments, checked against explicitly sequenced C) and f64 /
# f32 expressions (IEEE arithmetic at each operation's type, constant trees
# computed at their target type, float helper calls, shortest round-trip
# printing, saturating float -> integer casts). GEN_EXPR_FLAGS: --no-untyped-sub, --no-panics,
# --no-stmts, --no-ctrl, --no-calls, --no-floats, --keep, --max-show M
# (--no-calls --no-floats generates the M2 programs exactly).
GEN_EXPR := $(BUILD)/tools/gen_expr
GEN_EXPR_DIR := $(BUILD)/gen-expr
PER_PROG ?= 500
GEN_EXPR_FLAGS ?=

$(GEN_EXPR): tests/gen/gen_expr.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -MMD -MP -o $@ tests/gen/gen_expr.c

gen-expr: $(BIN) $(GEN_EXPR)
	rm -rf $(GEN_EXPR_DIR)
	$(GEN_ENV) $(abspath $(GEN_EXPR)) --seed $(SEED) --count $(N) --per-prog $(PER_PROG) --jobs $(JOBS) \
	  --out $(GEN_EXPR_DIR) --arnoldc $(ABS_BIN) --cc '$(CC)' --strict-c $(GEN_EXPR_FLAGS)
	$(MAKE) gen-assign

gen-expr-self: $(GEN_EXPR)
	rm -rf $(GEN_EXPR_DIR)-self
	$(abspath $(GEN_EXPR)) --seed $(SEED) --count $(N) --per-prog $(PER_PROG) --jobs $(JOBS) \
	  --out $(GEN_EXPR_DIR)-self --cc '$(CC)' $(GEN_EXPR_FLAGS)
	$(MAKE) gen-assign-self

# Front-end goldens are .tokens/.ast/.lir sidecars next to a test (tests/runner.c);
# `touch tests/lang/m2/golden/x.ast` creates a new one for this target to fill.
update-goldens: $(BIN) $(RUNNER)
	$(ABS_RUNNER) --timeout $(TIMEOUT) --arnoldc $(ABS_BIN) --jobs $(JOBS) --update-goldens tests/lang

# The conversion-matrix corpus is generated by tools/gen_conv_tests.py (Python 3,
# standard library only; not needed by `make test`, which runs the committed files).
gen-conv-check:
	python3 tools/gen_conv_tests.py --check

# M4: assignment evaluation order (§4.2, decision (n); §8 M4 exit). N counts
# statements, ASSIGN_PER_PROG per program; a fifth of the programs end in a
# deliberate out-of-range target index whose panic (file:line:col, before
# the right-hand side runs) must match. `make gen-expr` runs both modes.
ASSIGN_PER_PROG ?= 250
GEN_ASSIGN_DIR := $(BUILD)/gen-assign

gen-assign: $(BIN) $(GEN_EXPR)
	rm -rf $(GEN_ASSIGN_DIR)
	$(GEN_ENV) $(abspath $(GEN_EXPR)) --assign --seed $(SEED) --count $(N) --per-prog $(ASSIGN_PER_PROG) --jobs $(JOBS) \
	  --out $(GEN_ASSIGN_DIR) --arnoldc $(ABS_BIN) --cc '$(CC)' --strict-c $(GEN_EXPR_FLAGS)

gen-assign-self: $(GEN_EXPR)
	rm -rf $(GEN_ASSIGN_DIR)-self
	$(abspath $(GEN_EXPR)) --assign --seed $(SEED) --count $(N) --per-prog $(ASSIGN_PER_PROG) --jobs $(JOBS) \
	  --out $(GEN_ASSIGN_DIR)-self --cc '$(CC)' $(GEN_EXPR_FLAGS)

# M5: layout parity (§8 M5 exit, decision (k)). tests/gen/gen_layout.c writes
# N random record shapes (LAYOUT_PER_PROG per program: structs, unions,
# anonymous members, @packed / @align records and fields, arrays, slices,
# str, pointers, fn types, enums of every base, aliases, records by value)
# as an ArnoldC program printing PUMPING IRON / @align_of / @offset_of and as
# an independent C oracle printing sizeof / _Alignof / offsetof; the
# generator's own layout model must match the oracle, and ./arnoldc's
# program (built with -fsanitize=$(GEN_SANITIZE); --strict-c re-checks its C)
# must print the oracle's values on this host (arm64 here, or x86-64).
# x86-64 is proved at compile time (an arm64 Mac cannot run x86-64 code):
# with LAYOUT_X86 (a clang; default: clang when installed) every printed
# value becomes a _Static_assert in a copy of the oracle's type section,
# and that file and arnoldc's generated C (its emit_types layout asserts)
# must compile with `-target x86_64-linux-gnu` and `-target
# x86_64-apple-macos11` -std=c11 -fsyntax-only -Werror. gen-layout-x86
# insists on that check (fails without clang); gen-layout-self checks only
# the generator's model against the oracle (no ./arnoldc needed).
GEN_LAYOUT := $(BUILD)/tools/gen_layout
GEN_LAYOUT_DIR := $(BUILD)/gen-layout
LAYOUT_PER_PROG ?= 50
LAYOUT_X86 ?= $(shell command -v clang 2>/dev/null)

$(GEN_LAYOUT): tests/gen/gen_layout.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -MMD -MP -o $@ tests/gen/gen_layout.c

gen-layout: $(BIN) $(GEN_LAYOUT)
	rm -rf $(GEN_LAYOUT_DIR)
	@if [ -z '$(LAYOUT_X86)' ]; then echo "gen-layout: no clang (LAYOUT_X86): skipping the x86-64 static-assert check (make gen-layout-x86 needs one)"; fi
	$(GEN_ENV) $(abspath $(GEN_LAYOUT)) --seed $(SEED) --count $(N) --per-prog $(LAYOUT_PER_PROG) --jobs $(JOBS) \
	  --out $(GEN_LAYOUT_DIR) --arnoldc $(ABS_BIN) --cc '$(CC)' --strict-c --x86 '$(LAYOUT_X86)'

gen-layout-x86: $(BIN) $(GEN_LAYOUT)
	@if [ -z '$(LAYOUT_X86)' ]; then echo "gen-layout-x86: needs clang (set LAYOUT_X86=/path/to/clang)"; exit 1; fi
	rm -rf $(GEN_LAYOUT_DIR)-x86
	$(GEN_ENV) $(abspath $(GEN_LAYOUT)) --seed $(SEED) --count $(N) --per-prog $(LAYOUT_PER_PROG) --jobs $(JOBS) \
	  --out $(GEN_LAYOUT_DIR)-x86 --arnoldc $(ABS_BIN) --cc '$(CC)' --x86 '$(LAYOUT_X86)'

gen-layout-self: $(GEN_LAYOUT)
	rm -rf $(GEN_LAYOUT_DIR)-self
	$(abspath $(GEN_LAYOUT)) --seed $(SEED) --count $(N) --per-prog $(LAYOUT_PER_PROG) --jobs $(JOBS) \
	  --out $(GEN_LAYOUT_DIR)-self --cc '$(CC)' --x86 '$(LAYOUT_X86)'

.PHONY: gen-layout gen-layout-x86 gen-layout-self

# M4 exit: "the whole suite clean under ASan passed through to cc". Every
# test program (tests/legacy in both dialects, tests/lang, examples) and its
# runtime are built with -fsanitize=$(PROG_SANITIZE); the runner fails a
# test whose program prints a sanitizer report even when its output and
# exit status match. Leak detection is off (detect_leaks=0): programs may
# exit without freeing, and main's []str lives until exit by design; on
# macOS LeakSanitizer does not exist anyway. Tests that rely on the
# runtime's own SIGSEGV handler (stack overflow, unchecked null
# dereference), which the runtime does not install under sanitizers, carry
# `// NO-SANITIZE` and are compiled without ARNOLDC_SANITIZE.
# PROG_SANITIZE=address,undefined adds UBSan.
PROG_SANITIZE ?= address
PROG_SAN_ENV = ARNOLDC_SANITIZE='$(PROG_SANITIZE)' ASAN_OPTIONS=detect_leaks=0 \
  UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1

# M9: the dogfood programs too, under ASan + UBSan (mk/m9-tests.mk).
test-asan-programs: $(BIN) $(RUNNER)
	$(PROG_SAN_ENV) $(ABS_RUNNER) --timeout $(TIMEOUT) --arnoldc $(ABS_BIN) --jobs $(JOBS) $(RUNNER_ARGS) tests examples
	$(MAKE) dogfood DOGFOOD_SAN=$(DOGFOOD_SAN_ALL)

.PHONY: gen-expr gen-expr-self update-goldens gen-conv-check gen-assign gen-assign-self test-asan-programs

# M6: the ffi / ABI / header-conformance targets live in their own file (P4).
include mk/m6-tests.mk
# M7: gen-defer, test-clones and the std targets (P4 owns mk/m7-tests.mk).
include mk/m7-tests.mk
# M8: doc tests, check-codes, docs generation, fmt, explain, CLI, fuzz and
# debugger targets (one section per package; see the file's header).
include mk/m8-tests.mk
# M9: the dogfood programs, @inline / @noreturn, bench, keyword freeze and
# release targets (one section per package; see the file's header).
include mk/m9-tests.mk

# An always-out-of-date prerequisite (the embed list, written through a
# per-process temp file so concurrent make runs in one tree, e.g. several
# `make fuzz` targets at once, do not race on it); defined last so it
# never becomes the default goal.
FORCE:

-include $(DEPS) $(GEN_EXPR).d $(GEN_LAYOUT).d
