# ArnoldC 2 - single Makefile (GNU make 3.81 compatible; no cmake, no configure).
#
#   make            build ./arnoldc
#   make unit       build and run every tests/unit/test_*.c
#   make test       unit tests + test-lex + the end-to-end runner over tests/ and examples/
#   make test-legacy  runner over tests/legacy only
#   make test-lex   --emit=tokens over every tests/legacy file (M0 exit criterion)
#   make asan|ubsan build into build-asan/ or build-ubsan/ and run the suite
#   make gen-test N=10000 [SEED=s]   N random legacy programs from tests/gen/gen_legacy.c,
#                   compiled with ./arnoldc and checked against their self-computed
#                   stdout and exit status (default dialect; GEN_FLAGS=--ext by default)
#   make gen-test-t1 N=10000         the same with --std=t1 programs (16-bit literals)
#   make install    install arnoldc into $(DESTDIR)$(PREFIX)/bin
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
EMBED_INPUTS := runtime/arnold_rt_api.h runtime/arnold_rt.c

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

.PHONY: all unit test test-legacy test-lex asan ubsan fuzz install clean gen-test gen-test-t1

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

$(GEN_EMBED_C): $(EMBED_TOOL) $(EMBED_INPUTS)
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

test: $(BIN) unit test-lex $(RUNNER)
	$(ABS_RUNNER) --arnoldc $(ABS_BIN) --jobs $(JOBS) $(RUNNER_ARGS) tests examples

test-legacy: $(BIN) $(RUNNER)
	$(ABS_RUNNER) --arnoldc $(ABS_BIN) --jobs $(JOBS) $(RUNNER_ARGS) tests/legacy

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
	$(GEN_ENV) $(ABS_RUNNER) --arnoldc $(ABS_BIN) --jobs $(JOBS) --strict-c '$(CC)' $(GEN_DIR)/default

gen-test-t1: $(BIN) $(RUNNER) $(GEN_LEGACY)
	rm -rf $(GEN_DIR)/t1
	$(abspath $(GEN_LEGACY)) --seed $(SEED) --count $(N) --out $(GEN_DIR)/t1 --t1
	$(GEN_ENV) $(ABS_RUNNER) --arnoldc $(ABS_BIN) --jobs $(JOBS) --strict-c '$(CC)' --compiler-arg --std=t1 $(GEN_DIR)/t1

# ---- sanitizer builds -----------------------------------------------------------
asan:
	$(MAKE) BUILD=build-asan SAN_FLAGS="-fsanitize=address -fno-omit-frame-pointer" test

ubsan:
	$(MAKE) BUILD=build-ubsan SAN_FLAGS="-fsanitize=undefined -fno-sanitize-recover=undefined" test

fuzz:
	@echo "fuzz: libFuzzer targets (tests/fuzz/*.c) run on Linux CI only (Apple clang ships without libFuzzer)."

# ---- install / clean --------------------------------------------------------------
install: $(BIN)
	install -d $(DESTDIR)$(PREFIX)/bin
	install -m 755 $(BIN) $(DESTDIR)$(PREFIX)/bin/arnoldc

clean:
	rm -rf build build-asan build-ubsan arnoldc arnoldc.dSYM

-include $(DEPS)
