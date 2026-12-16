# mk/m8-tests.mk - M8 targets ("WHAT THE FUCK DID I DO WRONG": tooling and
# hardening).
#
# Included by the Makefile (`include mk/m8-tests.mk`) after mk/m7-tests.mk,
# so it sees every variable defined there ($(BIN), $(ABS_BIN), $(RUNNER),
# $(ABS_RUNNER), $(CC), $(CFLAGS), $(ALL_CFLAGS), $(BUILD), $(JOBS), $(N),
# $(SEED), $(GEN_ENV), $(TIMEOUT), $(RUNNER_ARGS), $(LIB_OBJS), ...). Keep
# it GNU make 3.81 compatible, like the Makefile.
#
# ONE SECTION PER PACKAGE. Each package edits ONLY its own section (between
# its BEGIN / END markers), so the parallel packages never conflict here:
#   [contract]  shared variables, test-docs                (the M8 lead)
#   [P1]        fmt: test-fmt, gen-migrate
#   [P2]        explain core + code coverage: check-codes, test-cli,
#               test-explain
#   [P3]        fuzz + debug + CI: fuzz, fuzz-*, test-fuzz-regressions,
#               test-debug
#   [P4]        docs + generators: docs, check-docs, test-editors
#
# `make test` (Makefile) ends with `$(MAKE) $(M8_TEST_TARGETS)`: a package
# that adds a target to the default suite appends it in its own section
# with `M8_TEST_TARGETS += name`. Every such target must need only a C
# compiler, make and POSIX sh tools; one that needs python3 prints a
# "skipped: no python3" line and succeeds when python3 is absent.
#
#   make test-docs      the runner's --doc mode over the Markdown docs
#                       (DOC_TEST_FILES): every ```arnoldc block is a test
#   make check-codes    every code of src/diag/codes.def has a test
#                       (tools/check_codes.sh; ratchet list
#                       tools/check_codes.todo, empty at the M8 exit)
#   make docs           regenerate docs/KEYWORDS.md, docs/DIAGNOSTICS.md
#                       (and, P4, the editors/vscode files) with
#                       tools/gen_docs.c
#   make check-docs     regenerate into $(BUILD)/docs-check and fail if a
#                       committed generated file is stale
#
# Linux / gcc in the local container, as for M6/M7 (never pull images; an
# rsync copy of the tree without build, build-*, arnoldc, legacy-jvm, .git):
#   docker run --rm --network none --user 1000:1000 -e HOME=/tmp \
#     -v "$COPY:/w" python:3.11 sh -c 'cd /w && make -j8 && make test'

# ==== [contract] BEGIN ==========================================================
M8_TEST_TARGETS := test-docs check-codes check-docs

# The Markdown files whose ```arnoldc blocks are doc tests (decision (g));
# files that do not exist yet are left out. docs/diagnostics is a directory
# (every *.md below it).
DOC_TEST_FILES := $(wildcard README.md docs/LANGUAGE.md docs/DEBUGGING.md docs/STD.md docs/MIGRATION.md \
                             docs/KEYWORDS.md) docs/diagnostics
DOC_RUNNER_ARGS ?= --strict-c '$(CC)'

test-docs: $(BIN) $(RUNNER)
	$(ABS_RUNNER) --doc --timeout $(TIMEOUT) --arnoldc $(ABS_BIN) --jobs $(JOBS) $(DOC_RUNNER_ARGS) $(DOC_TEST_FILES)

.PHONY: test-docs
# ==== [contract] END ============================================================

# ==== [P1] BEGIN (fmt) ===========================================================
# test-fmt (in `make test`), every check in process through
# tests/fmt/fmt_corpus.c (a host tool linked with the compiler library):
#   1. the goldens tests/fmt/X.arnoldc against X.expected / X.t1.expected /
#      X.arnold.expected / X.migrate.expected / X.fail (fmt_corpus --goldens;
#      `make update-fmt-goldens` rewrites the existing expected files: review
#      the diff);
#   2. the whole corpus (tests, examples, lib/std), in every dialect each
#      file parses in: plain fmt and fmt --arnold are idempotent and keep
#      the no-spans AST (in both dialects: a t1-valid file stays t1-valid),
#      --arnold leaves no -Wsymbols warning;
#   3. lib/std and examples are fmt-clean;
#   4. the 89 legacy programs: a copy of tests/legacy through
#      fmt --migrate (tests/fmt/migrate_corpus.sh: the 8 compile-error cases
#      must be refused with their legacy code; migrating again is a no-op;
#      no legacy warning left), then the runner on the copy in the default
#      dialect: byte-identical stdout, same exit status, and - below a
#      `legacy` directory - no warning at all.
# gen-migrate N= SEED=: N fresh gen_legacy programs (GEN_FLAGS, default
# --ext) through fmt --migrate, then the runner against their self-computed
# stdout and exit status (M8 exit: N=3000 on macOS, N=1000 in the gcc
# container).
FMT_CORPUS := $(BUILD)/tools/fmt_corpus
FMT_MIGRATE_DIR := $(BUILD)/fmt-migrate

$(FMT_CORPUS): tests/fmt/fmt_corpus.c $(LIB_OBJS)
	@mkdir -p $(dir $@)
	$(CC) $(ALL_CFLAGS) $(ALL_LDFLAGS) -o $@ tests/fmt/fmt_corpus.c $(LIB_OBJS) $(LDLIBS)

test-fmt: $(BIN) $(RUNNER) $(FMT_CORPUS)
	$(abspath $(FMT_CORPUS)) --goldens tests/fmt
	$(abspath $(FMT_CORPUS)) --arnold tests examples lib/std
	$(abspath $(FMT_CORPUS)) --clean lib/std examples
	@rm -rf $(FMT_MIGRATE_DIR) && mkdir -p $(FMT_MIGRATE_DIR) && cp -R tests/legacy $(FMT_MIGRATE_DIR)/legacy && \
	  rm -rf $(FMT_MIGRATE_DIR)/legacy/jar
	sh tests/fmt/migrate_corpus.sh $(ABS_BIN) $(abspath $(FMT_CORPUS)) $(FMT_MIGRATE_DIR)/legacy
	$(ABS_RUNNER) --timeout $(TIMEOUT) --arnoldc $(ABS_BIN) --jobs $(JOBS) --strict-c '$(CC)' --dialects default \
	  $(FMT_MIGRATE_DIR)/legacy

update-fmt-goldens: $(FMT_CORPUS)
	$(abspath $(FMT_CORPUS)) --goldens tests/fmt --update

gen-migrate: $(BIN) $(RUNNER) $(GEN_LEGACY) $(FMT_CORPUS)
	rm -rf $(GEN_DIR)/migrate
	$(abspath $(GEN_LEGACY)) --seed $(SEED) --count $(N) --out $(GEN_DIR)/migrate $(GEN_FLAGS)
	sh tests/fmt/migrate_corpus.sh $(ABS_BIN) $(abspath $(FMT_CORPUS)) $(GEN_DIR)/migrate
	$(GEN_ENV) $(ABS_RUNNER) --timeout $(TIMEOUT) --arnoldc $(ABS_BIN) --jobs $(JOBS) --strict-c '$(CC)' $(GEN_DIR)/migrate

M8_TEST_TARGETS += test-fmt

.PHONY: test-fmt update-fmt-goldens gen-migrate
# ==== [P1] END ===================================================================

# ==== [P2] BEGIN (explain core + code coverage) ==================================
# check-codes   every code of src/diag/codes.def has a test: a runner
#               EXPECT-ERROR/-WARNING, a .diag sidecar, a doc-tested
#               explanation example or a tests/cli `# COVERS:` line
#               (tools/check_codes.sh; ratchet tools/check_codes.todo)
# test-cli      tests/cli/*.sh through tests/cli/run.sh with the built
#               compiler, each in a scratch directory (driver and
#               environment codes: E0630-E0639, W0628, W0638, E0699 via
#               fault-injection hooks; explain / E0640). POSIX sh + $(CC).
# check-explain every code has docs/diagnostics/<CODE>.md, in the format of
#               docs/diagnostics/README.md (test_explain --require-all;
#               `make unit` runs the same checks on the files that exist)
check-codes:
	sh tools/check_codes.sh --docs="$(DOC_TEST_FILES)"

test-cli: $(BIN)
	sh tests/cli/run.sh $(ABS_BIN) '$(CC)'

check-explain: $(BUILD)/unit/test_explain
	$(abspath $(BUILD)/unit/test_explain) --require-all

M8_TEST_TARGETS += test-cli check-explain

.PHONY: check-codes test-cli check-explain
# ==== [P2] END ===================================================================

# ==== [P3] BEGIN (fuzz + debug + CI) =============================================
# Fuzzing (decision (j); tests/fuzz/fuzz_common.h, tests/fuzz/standalone.c).
#
#   make fuzz [FUZZ_TARGET=fuzz_parse] [FUZZ_TIME=900] [FUZZ_SEED=1]
#       one target for FUZZ_TIME seconds under
#       -fsanitize=address,undefined -fno-sanitize-recover=undefined, with
#       libFuzzer when `$(CC) -fsanitize=fuzzer` links (Linux clang, the
#       nightly CI job), else with tests/fuzz/standalone.c (Apple clang,
#       gcc), coverage-guided through -fsanitize-coverage=
#       inline-8bit-counters (clang) or trace-pc (gcc) when the compiler
#       has it. FUZZ_ENGINE=
#       libfuzzer|standalone skips the probe. The seed corpus is every
#       .arnoldc under tests/, examples/ and lib/std plus the regression
#       inputs; the fuzzer runs in an empty scratch directory with
#       ARNOLDC_STD / ARNOLDC_PATH unset (fuzz_check follows imports).
#       Findings go to $(FUZZ_ARTIFACTS) (crash-<sha1>, timeout-, oom-,
#       slow-unit-) and fail the target. FUZZ_FLAGS adds engine flags.
#   make fuzz-all        every target in turn, FUZZ_TIME each (do not run
#       several `make fuzz` in one BUILD at once: they share the generated
#       sources, e.g. the embed list; run the built binaries directly or
#       use one BUILD per campaign)
#   make test-fuzz-regressions  (part of make test) every input under
#       tests/fuzz/regressions/ through EVERY target once, with the
#       standalone driver in replay mode, built with this build's flags
#       (sanitizers only in make asan / ubsan); no fuzzing, no probe
#   make test-debug      tests/debug/check_debugger.sh: gdb / lldb on a -g
#       program and the DWARF line table point at .arnoldc lines (decision
#       (k)); not part of make test (debuggers may be missing or unable to
#       attach); CI runs it on ubuntu (gdb) and macOS (lldb)
#
# A crash found by fuzzing becomes tests/fuzz/regressions/<target>/<name>
# (libFuzzer's crash-<sha1> names; never *.arnoldc: the runner would treat
# it as a test) and is fixed at the root cause.
FUZZ_TARGETS := fuzz_lex fuzz_parse fuzz_check fuzz_fmt
FUZZ_TARGET ?= fuzz_parse
FUZZ_TIME ?= 900
FUZZ_SEED ?= 1
FUZZ_TIMEOUT ?= 25
FUZZ_FLAGS ?=
FUZZ_SAN ?= -fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer
FUZZ_ENGINE ?=
FUZZ_COV_KIND ?= none
FUZZ_ROOT := $(abspath $(BUILD))/fuzz
FUZZ_DIR = $(FUZZ_ROOT)/$(FUZZ_ENGINE)-$(FUZZ_COV_KIND)
FUZZ_WORK = $(FUZZ_ROOT)/work/$(FUZZ_TARGET)
FUZZ_ARTIFACTS ?= $(FUZZ_ROOT)/artifacts/$(FUZZ_TARGET)
FUZZ_REGRESSIONS := tests/fuzz/regressions
FUZZ_SEED_DIRS := tests examples lib/std
# libFuzzer mutates best on small inputs; the standalone driver's deep
# nesting and long-line generators need room, and its seed corpus holds
# tests/lang/m7/stress/deep_nested_defers.arnoldc (4998057 bytes: 900
# nested blocks of indentation), which a 4 MiB limit skipped. 8 MiB keeps
# every corpus file a seed (the largest by far; checked by
# test-fuzz-seed-sizes).
FUZZ_MAX_LEN = $(if $(filter libfuzzer,$(FUZZ_ENGINE)),65536,$(FUZZ_STANDALONE_MAX_LEN))
FUZZ_STANDALONE_MAX_LEN := 8388608
FUZZ_ENV = env -u ARNOLDC_STD -u ARNOLDC_PATH UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1

# ---- the instrumented build (only meaningful in the sub-make of `fuzz`)
FUZZ_INSTR_libfuzzer := -fsanitize=fuzzer-no-link
FUZZ_INSTR_inline8 := -fsanitize-coverage=inline-8bit-counters
FUZZ_INSTR_pcguard := -fsanitize-coverage=trace-pc-guard
FUZZ_INSTR_pc := -fsanitize-coverage=trace-pc
FUZZ_INSTR_none :=
FUZZ_DEFS_inline8 := -DFUZZ_COV_INLINE8
FUZZ_DEFS_pcguard := -DFUZZ_COV_PCGUARD
FUZZ_DEFS_pc := -DFUZZ_COV_PC
FUZZ_BASE_CFLAGS = $(CFLAGS) -Isrc -Itests/fuzz $(FUZZ_SAN) -MMD -MP
FUZZ_INSTR = $(FUZZ_INSTR_$(FUZZ_COV_KIND))
FUZZ_LIB_OBJS = $(patsubst src/%.c,$(FUZZ_DIR)/obj/%.o,$(filter-out src/main.c,$(SRCS))) $(FUZZ_DIR)/obj/embedded.o
FUZZ_DRIVER_OBJ = $(if $(filter libfuzzer,$(FUZZ_ENGINE)),,$(FUZZ_DIR)/obj/standalone.o)
FUZZ_LINK = $(if $(filter libfuzzer,$(FUZZ_ENGINE)),-fsanitize=fuzzer)

ifneq ($(FUZZ_ENGINE),)
$(FUZZ_DIR)/obj/%.o: src/%.c
	@mkdir -p $(dir $@)
	$(CC) $(FUZZ_BASE_CFLAGS) $(FUZZ_INSTR) -c -o $@ $<

$(FUZZ_DIR)/obj/embedded.o: $(GEN_EMBED_C)
	@mkdir -p $(dir $@)
	$(CC) $(FUZZ_BASE_CFLAGS) -c -o $@ $<

$(FUZZ_DIR)/obj/standalone.o: tests/fuzz/standalone.c
	@mkdir -p $(dir $@)
	$(CC) $(FUZZ_BASE_CFLAGS) -DFUZZ_SANITIZERS $(FUZZ_DEFS_$(FUZZ_COV_KIND)) -c -o $@ $<

$(FUZZ_DIR)/obj/target/%.o: tests/fuzz/%.c
	@mkdir -p $(dir $@)
	$(CC) $(FUZZ_BASE_CFLAGS) $(FUZZ_INSTR) -c -o $@ $<

$(FUZZ_DIR)/bin/%: $(FUZZ_DIR)/obj/target/%.o $(FUZZ_LIB_OBJS) $(FUZZ_DRIVER_OBJ)
	@mkdir -p $(dir $@)
	$(CC) $(FUZZ_SAN) $(FUZZ_LINK) $(LDFLAGS) -o $@ $^ $(LDLIBS)

$(FUZZ_DIR)/print_dict: tests/fuzz/print_dict.c tests/fuzz/fuzz_dict.h src/front/keywords.def
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -Isrc -o $@ tests/fuzz/print_dict.c

# keep the objects (they are intermediate files of the bin/% rule)
.SECONDARY: $(FUZZ_LIB_OBJS) $(FUZZ_DRIVER_OBJ) $(patsubst %,$(FUZZ_DIR)/obj/target/%.o,$(FUZZ_TARGETS))

-include $(wildcard $(FUZZ_DIR)/obj/*.d $(FUZZ_DIR)/obj/*/*.d)
endif

# Pick the engine (and the coverage flavour of the standalone driver),
# then run FUZZ_TARGET in a sub-make that knows it.
fuzz:
	@set -e; engine='$(FUZZ_ENGINE)'; cov='$(FUZZ_COV_KIND)'; \
	if [ -z "$$engine" ]; then \
	  mkdir -p '$(FUZZ_ROOT)'; p='$(FUZZ_ROOT)/probe'; \
	  printf '#include <stddef.h>\n#include <stdint.h>\nint LLVMFuzzerTestOneInput(const uint8_t *d, size_t n);\nint LLVMFuzzerTestOneInput(const uint8_t *d, size_t n) { (void)d; (void)n; return 0; }\n' > "$$p.c"; \
	  if $(CC) -fsanitize=fuzzer "$$p.c" -o "$$p.bin" >/dev/null 2>&1; then engine=libfuzzer; cov=libfuzzer; \
	  else \
	    engine=standalone; cov=none; \
	    if $(CC) -fsanitize-coverage=inline-8bit-counters -c "$$p.c" -o "$$p.o" >/dev/null 2>&1; then cov=inline8; \
	    elif $(CC) -fsanitize-coverage=trace-pc-guard -c "$$p.c" -o "$$p.o" >/dev/null 2>&1; then cov=pcguard; \
	    elif $(CC) -fsanitize-coverage=trace-pc -c "$$p.c" -o "$$p.o" >/dev/null 2>&1; then cov=pc; fi; \
	  fi; \
	elif [ "$$engine" = libfuzzer ]; then cov=libfuzzer; fi; \
	echo "fuzz: $(FUZZ_TARGET) with $$engine (coverage: $$cov) for $(FUZZ_TIME)s, seed $(FUZZ_SEED)"; \
	$(MAKE) --no-print-directory FUZZ_ENGINE=$$engine FUZZ_COV_KIND=$$cov fuzz-run

# The work directory is recreated per run (seeds, libFuzzer's corpus, the
# empty cwd); findings accumulate in FUZZ_ARTIFACTS until removed by hand.
fuzz-run: $(FUZZ_DIR)/bin/$(FUZZ_TARGET) $(FUZZ_DIR)/print_dict
	@test -n '$(FUZZ_ENGINE)' && test -n '$(FUZZ_TARGET)' || { echo "fuzz-run: use make fuzz"; exit 2; }
	@if [ -d '$(FUZZ_WORK)' ]; then rm -r '$(FUZZ_WORK)'; fi
	@mkdir -p '$(FUZZ_WORK)/seeds' '$(FUZZ_WORK)/corpus' '$(FUZZ_WORK)/cwd' '$(FUZZ_ARTIFACTS)'
	@for f in `find $(FUZZ_SEED_DIRS) -name '*.arnoldc' -type f | LC_ALL=C sort` \
	          `find $(FUZZ_REGRESSIONS) -type f ! -name 'README*' ! -name '.*' 2>/dev/null | LC_ALL=C sort`; do \
	  cp "$$f" '$(FUZZ_WORK)/seeds/'`echo "$$f" | tr / _`; done
	@'$(FUZZ_DIR)/print_dict' > '$(FUZZ_WORK)/arnoldc.dict'
	cd '$(FUZZ_WORK)/cwd' && $(FUZZ_ENV) '$(FUZZ_DIR)/bin/$(FUZZ_TARGET)' \
	  -seed=$(FUZZ_SEED) -max_total_time=$(FUZZ_TIME) -timeout=$(FUZZ_TIMEOUT) -max_len=$(FUZZ_MAX_LEN) \
	  -rss_limit_mb=4096 -artifact_prefix='$(FUZZ_ARTIFACTS)/' \
	  $(if $(filter libfuzzer,$(FUZZ_ENGINE)),-dict='$(FUZZ_WORK)/arnoldc.dict' -print_final_stats=1 '$(FUZZ_WORK)/corpus',) \
	  $(FUZZ_FLAGS) '$(FUZZ_WORK)/seeds'
	@n=`find '$(FUZZ_ARTIFACTS)' -type f \( -name 'crash-*' -o -name 'timeout-*' -o -name 'oom-*' \) | wc -l`; \
	s=`find '$(FUZZ_ARTIFACTS)' -type f -name 'slow-unit-*' | wc -l`; \
	echo "fuzz: $(FUZZ_TARGET) done; findings in $(FUZZ_ARTIFACTS): $$n (slow inputs: $$s)"; test $$n -eq 0

fuzz-all:
	@set -e; for t in $(FUZZ_TARGETS); do $(MAKE) --no-print-directory fuzz FUZZ_TARGET=$$t; done

# ---- regression replay (make test): this build's flags, no instrumentation
FUZZ_REPLAY_DIR := $(BUILD)/fuzz-replay
FUZZ_REPLAY_BINS := $(patsubst %,$(FUZZ_REPLAY_DIR)/bin/%,$(FUZZ_TARGETS))

$(FUZZ_REPLAY_DIR)/obj/standalone.o: tests/fuzz/standalone.c
	@mkdir -p $(dir $@)
	$(CC) $(ALL_CFLAGS) -Itests/fuzz $(if $(SAN_FLAGS),-DFUZZ_SANITIZERS) -c -o $@ $<

$(FUZZ_REPLAY_DIR)/obj/%.o: tests/fuzz/%.c
	@mkdir -p $(dir $@)
	$(CC) $(ALL_CFLAGS) -Itests/fuzz -c -o $@ $<

$(FUZZ_REPLAY_DIR)/bin/%: $(FUZZ_REPLAY_DIR)/obj/%.o $(FUZZ_REPLAY_DIR)/obj/standalone.o $(LIB_OBJS)
	@mkdir -p $(dir $@)
	$(CC) $(ALL_LDFLAGS) -o $@ $^ $(LDLIBS)

.SECONDARY: $(FUZZ_REPLAY_DIR)/obj/standalone.o $(patsubst %,$(FUZZ_REPLAY_DIR)/obj/%.o,$(FUZZ_TARGETS))

-include $(wildcard $(FUZZ_REPLAY_DIR)/obj/*.d)

# Each target replays the whole regressions directory from a fresh empty
# directory (mktemp), which is removed afterwards. The time and RSS limits
# are the guard against blowups coming back (the inputs need well under a
# second and 100 MiB each; the quadratic --migrate chain and SHUT UP atom
# list fixed after the M8 review needed seconds and gigabytes).
test-fuzz-regressions: $(FUZZ_REPLAY_BINS)
	@n=`find $(FUZZ_REGRESSIONS) -type f ! -name 'README*' ! -name '.*' 2>/dev/null | wc -l`; \
	if [ $$n -eq 0 ]; then echo "test-fuzz-regressions: no inputs under $(FUZZ_REGRESSIONS)"; exit 0; fi; \
	tmp=`mktemp -d "$${TMPDIR:-/tmp}/arnoldc-fuzz.XXXXXX"` || exit 1; fail=0; \
	for t in $(FUZZ_TARGETS); do \
	  (cd "$$tmp" && $(FUZZ_ENV) '$(abspath $(FUZZ_REPLAY_DIR))/bin/'$$t -replay=1 -timeout=30 -slow=0 \
	     -rss_limit_mb=1024 -artifact_prefix="$$tmp/" '$(abspath $(FUZZ_REGRESSIONS))') || { fail=1; echo "test-fuzz-regressions: FAIL $$t"; }; \
	done; \
	rm -r "$$tmp"; \
	echo "test-fuzz-regressions: $$n input(s) x $(words $(FUZZ_TARGETS)) targets: `test $$fail -eq 0 && echo OK || echo FAILED`"; \
	test $$fail -eq 0

M8_TEST_TARGETS += test-fuzz-regressions

# Every seed file must fit the standalone driver's -max_len, or `make fuzz`
# silently loses it as a seed (the M8 exit audit found the 4.8 MiB
# deep_nested_defers stress program skipped by a 4 MiB limit).
test-fuzz-seed-sizes:
	@big=`find $(FUZZ_SEED_DIRS) $(FUZZ_REGRESSIONS) -type f -name '*.arnoldc' -size +$(FUZZ_STANDALONE_MAX_LEN)c 2>/dev/null`; \
	if [ -n "$$big" ]; then echo "test-fuzz-seed-sizes: larger than -max_len=$(FUZZ_STANDALONE_MAX_LEN) (raise FUZZ_STANDALONE_MAX_LEN in mk/m8-tests.mk):"; echo "$$big"; exit 1; fi; \
	echo "test-fuzz-seed-sizes: every seed fits -max_len=$(FUZZ_STANDALONE_MAX_LEN): OK"

M8_TEST_TARGETS += test-fuzz-seed-sizes

# ---- debugger check (decision (k))
test-debug: $(BIN)
	ARNOLDC='$(ABS_BIN)' CC='$(CC)' sh tests/debug/check_debugger.sh

.PHONY: fuzz fuzz-run fuzz-all test-fuzz-regressions test-fuzz-seed-sizes test-debug
# ==== [P3] END ===================================================================

# ==== [P4] BEGIN (docs + generators) =============================================
# tools/gen_docs.c writes every file derived from keywords.def,
# operators.def and codes.def (`gen_docs --list`): docs/KEYWORDS.md,
# docs/DIAGNOSTICS.md (from docs/DIAGNOSTICS.md.in), the generated regions
# of docs/LANGUAGE.md and the VS Code extension under editors/vscode.
#   make docs           regenerate them in the tree (commit the result)
#   make check-docs     regenerate into $(BUILD)/docs-check, fail if stale;
#                       then gen_docs --check-quotes: docs/QUOTES.md's
#                       verdicts and counts match keywords.def's CONF_*
#   make test-editors   tests/editors/check_grammar.py (python3 -I; skipped
#                       with a message when python3 is absent)
#   make check-ebnf     tools/check_ebnf.py: the LANGUAGE.md grammar is
#                       closed (python3 -I; skipped likewise)
GEN_DOCS := $(BUILD)/tools/gen_docs
DOCS_CHECK_DIR := $(BUILD)/docs-check
GEN_DOCS_DEPS := tools/gen_docs.c src/front/keywords.def src/front/operators.def src/diag/codes.def \
                 $(wildcard src/*.h src/front/*.h src/util/*.h src/diag/*.h)

$(GEN_DOCS): $(GEN_DOCS_DEPS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -Isrc -o $@ tools/gen_docs.c

docs: $(GEN_DOCS)
	$(abspath $(GEN_DOCS)) --out .

check-docs: $(GEN_DOCS)
	@rm -rf $(DOCS_CHECK_DIR)
	@$(abspath $(GEN_DOCS)) --out $(DOCS_CHECK_DIR)
	@stale=0; for f in `$(abspath $(GEN_DOCS)) --list`; do \
	  if ! cmp -s "$(DOCS_CHECK_DIR)/$$f" "$$f"; then echo "check-docs: $$f is stale (run make docs and commit it)"; stale=1; fi; \
	done; \
	if [ $$stale -eq 0 ]; then echo "check-docs: every generated file is up to date"; fi; \
	test $$stale -eq 0
	@$(abspath $(GEN_DOCS)) --check-quotes docs/QUOTES.md
	@awk '!done && /^\| `/ && sub(/ \| VERIFIED \| /, " | INVENTED | ") { done = 1 } { print }' docs/QUOTES.md \
	  > $(DOCS_CHECK_DIR)/QUOTES.doctored.md
	@if cmp -s docs/QUOTES.md $(DOCS_CHECK_DIR)/QUOTES.doctored.md || \
	  $(abspath $(GEN_DOCS)) --check-quotes $(DOCS_CHECK_DIR)/QUOTES.doctored.md > /dev/null 2>&1; then \
	  echo "check-quotes: self-test FAILED: a changed verdict was not caught"; exit 1; \
	else echo "check-quotes: self-test OK (a changed verdict fails)"; fi

test-editors:
	@if command -v python3 >/dev/null 2>&1; then \
	  python3 -I tests/editors/check_grammar.py; \
	else \
	  echo "test-editors: skipped: no python3 (tests/editors/check_grammar.py needs it)"; \
	fi

M8_TEST_TARGETS += test-editors

# check-ebnf: every rule used in the ```ebnf blocks of docs/LANGUAGE.md is
# defined exactly once and every comment is closed (review fix; python3 -I,
# skipped with a message when python3 is absent)
check-ebnf:
	@if command -v python3 >/dev/null 2>&1; then \
	  python3 -I tools/check_ebnf.py docs/LANGUAGE.md; \
	else \
	  echo "check-ebnf: skipped: no python3 (tools/check_ebnf.py needs it)"; \
	fi

M8_TEST_TARGETS += check-ebnf

.PHONY: docs check-docs test-editors check-ebnf
# ==== [P4] END ===================================================================
