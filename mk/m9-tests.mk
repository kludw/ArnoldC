# mk/m9-tests.mk - M9 targets ("JUDGMENT DAY": dogfood programs, @inline /
# @noreturn, performance, keyword freeze and release).
#
# Included by the Makefile (`include mk/m9-tests.mk`) after mk/m8-tests.mk,
# so it sees every variable defined there and before ($(BIN), $(ABS_BIN),
# $(RUNNER), $(ABS_RUNNER), $(CC), $(CFLAGS), $(ALL_CFLAGS), $(BUILD),
# $(JOBS), $(N), $(SEED), $(GEN_ENV), $(TIMEOUT), $(RUNNER_ARGS),
# $(LIB_OBJS), $(GEN_LEGACY), $(FMT_CORPUS), $(DOC_TEST_FILES), ...). Keep
# it GNU make 3.81 compatible, like the Makefile.
#
# ONE SECTION PER PACKAGE. Each package edits ONLY its own section (between
# its BEGIN / END markers), so the parallel packages never conflict here:
#   [contract]  shared variables, the dogfood build convention, dogfood,
#               dogfood-loc                                  (the M9 lead)
#   [P1]        attrs + perf: bench
#   [P2]        legacy_interp: dogfood-legacy_interp, gen-interp
#   [P3]        json: dogfood-json
#   [P4]        bf2c + selfhost: dogfood-bf2c, gen-bf, selfhost
#   [P6]        release + spec: dist, distcheck, uninstall,
#               check-keyword-freeze, freeze-keywords
#
# `make test` (Makefile) ends with `$(MAKE) $(M9_TEST_TARGETS)` after the M8
# targets: a package that adds a target to the default suite appends it in
# its own section with `M9_TEST_TARGETS += name`. Every such target must
# need only a C compiler, make and POSIX sh tools; one that needs python3
# prints a "skipped: no python3" line and succeeds when python3 is absent.
#
# THE DOGFOOD CONVENTION (decision (d)). A program NAME lives in
# dogfood/NAME/: its main module dogfood/NAME/NAME.arnoldc, its other
# modules next to it (imported by bare name, `COME WITH ME IF YOU WANT TO
# LIVE "lexer"`, which resolves relative to the importing file: no -I), a
# README.md, and dogfood/NAME/tests/ (inputs, expected outputs and the
# driver tests/run.sh; no *.arnoldc files there). `make dogfood-NAME`:
#   1. sh tools/dogfood.sh build NAME     $(DOGFOOD_ENV) set: compiles
#        $(DOGFOOD_COMPILER) -O2 -Wall -Werror --keep-c \
#          dogfood/NAME/NAME.arnoldc -o $(DOGFOOD_OUT)/NAME/NAME
#      and checks $(DOGFOOD_OUT)/NAME/NAME.c with the runner's --strict-c
#      compile ($(CC) -std=c11 -Wall -Wextra -Wpedantic -Werror -O2 ...);
#   2. a fresh scratch directory $(DOGFOOD_OUT)/NAME/work;
#   3. sh dogfood/NAME/tests/run.sh, from the repository root, with
#      DOGFOOD_BIN=$(DOGFOOD_OUT)/NAME/NAME DOGFOOD_WORK=<the work dir> and
#      $(DOGFOOD_ENV) (tools/dogfood_lib.sh has the helpers: df_run,
#      df_expect, df_summary; a sanitizer report fails the case).
# `make dogfood` (part of make test): every dogfood/*.arnoldc is fmt-clean
# and stable under fmt --arnold (tests/fmt/fmt_corpus.c), prints the line
# counts and fails when one is not over 500 (dogfood-loc; DOGFOOD_LOC_MIN,
# default 501, is the smallest count allowed; 0 only prints), then runs
# every $(DOGFOOD_TARGETS) in turn.
# Sanitizers: with DOGFOOD_SAN=LIST (default: address,undefined inside
# `make asan`, undefined inside `make ubsan`, nothing otherwise;
# test-asan-programs passes address,undefined) the programs and their
# runtime are built with ARNOLDC_SANITIZE=LIST into $(BUILD)/dogfood-san,
# and ASAN_OPTIONS / UBSAN_OPTIONS make a report exit 99.
# A frozen compiler: `make dogfood-json DOGFOOD_ARNOLDC=/abs/arnoldc` uses
# that binary and does not rebuild $(BIN) (the packages that do not own
# src/ use this while P1 edits the compiler).

# ==== [contract] BEGIN ==========================================================
M9_TEST_TARGETS := dogfood

# Doc tests (decision (d), (c)): the dogfood READMEs and the self-hosting
# checklist, when they exist.
DOC_TEST_FILES += $(wildcard docs/CHECKLIST.md dogfood/*/README.md)
# The fuzzers' seed corpus includes the dogfood programs.
FUZZ_SEED_DIRS += dogfood

DOGFOOD_TARGETS :=
DOGFOOD_ARNOLDC ?=
DOGFOOD_COMPILER = $(if $(DOGFOOD_ARNOLDC),$(DOGFOOD_ARNOLDC),$(ABS_BIN))
DOGFOOD_DEPS := $(if $(DOGFOOD_ARNOLDC),,$(BIN))
DOGFOOD_SAN_ALL := address,undefined
DOGFOOD_SAN ?= $(if $(findstring address,$(SAN_FLAGS)),$(DOGFOOD_SAN_ALL),$(if $(findstring undefined,$(SAN_FLAGS)),undefined))
DOGFOOD_OUT = $(abspath $(BUILD))/dogfood$(if $(DOGFOOD_SAN),-san)
DOGFOOD_LOC_MIN ?= 501
DOGFOOD_ENV = CC='$(CC)' DOGFOOD_ARNOLDC='$(DOGFOOD_COMPILER)' DOGFOOD_OUT='$(DOGFOOD_OUT)' \
  DOGFOOD_SAN='$(DOGFOOD_SAN)' \
  $(if $(DOGFOOD_SAN),ARNOLDC_SANITIZE='$(DOGFOOD_SAN)' ASAN_OPTIONS=detect_leaks=0:abort_on_error=0:exitcode=99 \
  UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1:exitcode=99)

# $(call DOGFOOD_WORKDIR,NAME): a fresh, empty $(DOGFOOD_OUT)/NAME/work
DOGFOOD_WORKDIR = rm -rf '$(DOGFOOD_OUT)/$(1)/work' && mkdir -p '$(DOGFOOD_OUT)/$(1)/work'

dogfood: $(DOGFOOD_DEPS) $(FMT_CORPUS)
	$(abspath $(FMT_CORPUS)) --clean dogfood
	$(abspath $(FMT_CORPUS)) --arnold dogfood
	sh tools/dogfood.sh loc $(DOGFOOD_LOC_MIN)
	@set -e; for t in $(DOGFOOD_TARGETS); do $(MAKE) --no-print-directory $$t; done

dogfood-loc:
	sh tools/dogfood.sh loc $(DOGFOOD_LOC_MIN)

.PHONY: dogfood dogfood-loc
# ==== [contract] END ============================================================

# ==== [P1] BEGIN (attrs + perf) =================================================
# bench (decision (g)): the performance gate. Not part of make test (CI
# runs `make bench BENCH_LIMIT=2.0`).
#   1. tests/gen/gen_bench.c writes a deterministic, realistic program of
#      BENCH_LINES (100000) lines - a root and five modules - into
#      $(BUILD)/bench (seed BENCH_SEED);
#   2. one ARNOLDC_TIME_PHASES=1 compile prints the time of every phase and
#      the peak RSS (docs/DEBUGGING.md "Phase timer");
#   3. `arnoldc --emit=c` (lexing, parsing, sema, lowering and C emission:
#      no C compiler) runs BENCH_RUNS (5) times, wall clock, through
#      gen_bench --time; the best run must take at most BENCH_LIMIT seconds
#      (default 1.0);
#   4. with BENCH_RUN=1 (the default) the program is also built with cc and
#      run: it must exit 0 and print `bench ok`.
# The compiler timed is $(BIN), the default build (-O1, the flags `make`
# and `make install` use: the release build); BENCH_ARNOLDC=/abs/arnoldc
# times another binary (e.g. one built with CFLAGS='-std=c11 -O2').
# check-same-c ARNOLDC_OLD=/abs/old/arnoldc: the C that $(BIN) emits for
# every program of the corpus (tests, examples, lib/std, dogfood; both
# dialects for tests/legacy) and for the bench program is byte-identical
# to ARNOLDC_OLD's (the check behind every optimisation: build the old
# compiler with the same ARNOLDC_VERSION, since line 1 of the C names it).
GEN_BENCH := $(BUILD)/tools/gen_bench
BENCH_DIR := $(BUILD)/bench
BENCH_LIMIT ?= 1.0
BENCH_SEED ?= 1
BENCH_LINES ?= 100000
BENCH_RUNS ?= 5
BENCH_RUN ?= 1
BENCH_ARNOLDC ?=
BENCH_COMPILER = $(if $(BENCH_ARNOLDC),$(BENCH_ARNOLDC),$(ABS_BIN))

$(GEN_BENCH): tests/gen/gen_bench.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -MMD -MP -o $@ tests/gen/gen_bench.c

bench: $(if $(BENCH_ARNOLDC),,$(BIN)) $(GEN_BENCH)
	@rm -rf $(BENCH_DIR) && mkdir -p $(BENCH_DIR)
	@printf 'bench: %s lines (gen_bench --seed %s) in %s\n' \
	  "`$(abspath $(GEN_BENCH)) --seed $(BENCH_SEED) --lines $(BENCH_LINES) --out $(abspath $(BENCH_DIR))`" \
	  $(BENCH_SEED) $(BENCH_DIR)
	cd $(BENCH_DIR) && ARNOLDC_TIME_PHASES=1 $(BENCH_COMPILER) --emit=c bench.arnoldc -o bench.c
	cd $(BENCH_DIR) && $(abspath $(GEN_BENCH)) --time --runs $(BENCH_RUNS) --limit $(BENCH_LIMIT) -- \
	  $(BENCH_COMPILER) --emit=c bench.arnoldc -o bench.c
	@if [ '$(BENCH_RUN)' = 1 ]; then \
	  echo "bench: building and running the program (cc)"; \
	  cd $(BENCH_DIR) && $(BENCH_COMPILER) bench.arnoldc -o bench && ./bench > bench.out && cat bench.out && \
	  grep -q '^bench ok$$' bench.out || { echo "bench: FAIL: the bench program did not build or run"; exit 1; }; \
	fi

CHECK_SAME_C_DIR := $(BUILD)/check-same-c
check-same-c: $(BIN) $(GEN_BENCH)
	@if [ -z '$(ARNOLDC_OLD)' ]; then echo "check-same-c: set ARNOLDC_OLD=/abs/path/to/the/old/arnoldc"; exit 2; fi
	@rm -rf $(CHECK_SAME_C_DIR) && mkdir -p $(CHECK_SAME_C_DIR)/bench
	@$(abspath $(GEN_BENCH)) --seed $(BENCH_SEED) --lines $(BENCH_LINES) --out $(abspath $(CHECK_SAME_C_DIR))/bench >/dev/null
	@n=0; same=0; diff=0; d='$(abspath $(CHECK_SAME_C_DIR))'; \
	for f in `find tests examples lib/std dogfood -name '*.arnoldc' 2>/dev/null | sort` $$d/bench/bench.arnoldc; do \
	  case $$f in tests/legacy/*) dialects="default t1";; *) dialects=default;; esac; \
	  for dl in $$dialects; do \
	    if [ $$dl = t1 ]; then fl=--std=t1; else fl=; fi; \
	    n=`expr $$n + 1`; \
	    $(ARNOLDC_OLD) $$fl --emit=c "$$f" -o $$d/old.c >/dev/null 2>&1; so=$$?; \
	    $(ABS_BIN) $$fl --emit=c "$$f" -o $$d/new.c >/dev/null 2>&1; sn=$$?; \
	    if [ $$so -ne $$sn ]; then diff=`expr $$diff + 1`; echo "check-same-c: DIFF $$f [$$dl]: status $$so -> $$sn"; \
	    elif [ $$so -ne 0 ]; then same=`expr $$same + 1`; \
	    elif cmp -s $$d/old.c $$d/new.c; then same=`expr $$same + 1`; \
	    else diff=`expr $$diff + 1`; echo "check-same-c: DIFF $$f [$$dl]"; fi; \
	    rm -f $$d/old.c $$d/new.c; \
	  done; \
	done; \
	echo "check-same-c: $$n compiles, $$same identical, $$diff different"; test $$diff -eq 0

.PHONY: bench check-same-c
# ==== [P1] END ==================================================================

# ==== [P2] BEGIN (legacy_interp) ================================================
# dogfood-legacy_interp (decision (d1)): the ArnoldC 1.x interpreter written
# in ArnoldC 2 (dogfood/legacy_interp). Its driver runs all 89 tests/legacy
# cases (stdout and exit status; the 8 compile-error cases against their
# .diag sidecars), the programs of dogfood/legacy_interp/tests/cases (goldens
# from `arnoldc --std=t1`), the command line, and 2 x 100 generated programs
# (tests/gen/gen_legacy, fixed seeds: --multi-read and --t1).
# gen-interp N= SEED=: N generated programs of each kind (--multi-read, the
# 16-bit --t1 dialect) through the interpreter, compared with the
# generator's expected output (N=1000 is the M9 exit check; DOGFOOD_SAN as
# for dogfood). Uses $(DOGFOOD_OUT)/legacy_interp/legacy_interp, which it
# builds first.
dogfood-legacy_interp: $(DOGFOOD_DEPS) $(GEN_LEGACY)
	$(DOGFOOD_ENV) sh tools/dogfood.sh build legacy_interp
	@$(call DOGFOOD_WORKDIR,legacy_interp)
	$(DOGFOOD_ENV) DOGFOOD_BIN='$(DOGFOOD_OUT)/legacy_interp/legacy_interp' \
	  DOGFOOD_WORK='$(DOGFOOD_OUT)/legacy_interp/work' GEN_LEGACY_BIN='$(abspath $(GEN_LEGACY))' \
	  sh dogfood/legacy_interp/tests/run.sh

gen-interp: $(DOGFOOD_DEPS) $(GEN_LEGACY)
	$(DOGFOOD_ENV) sh tools/dogfood.sh build legacy_interp
	@$(call DOGFOOD_WORKDIR,legacy_interp)
	$(DOGFOOD_ENV) sh dogfood/legacy_interp/tests/gen.sh '$(abspath $(GEN_LEGACY))' \
	  '$(DOGFOOD_OUT)/legacy_interp/legacy_interp' '$(DOGFOOD_OUT)/legacy_interp/work/gen-multi' $(N) $(SEED) --multi-read
	$(DOGFOOD_ENV) sh dogfood/legacy_interp/tests/gen.sh '$(abspath $(GEN_LEGACY))' \
	  '$(DOGFOOD_OUT)/legacy_interp/legacy_interp' '$(DOGFOOD_OUT)/legacy_interp/work/gen-t1' $(N) $(SEED) --t1

DOGFOOD_TARGETS += dogfood-legacy_interp

.PHONY: dogfood-legacy_interp gen-interp
# ==== [P2] END ==================================================================

# ==== [P3] BEGIN (json) =========================================================
# dogfood-json (decision (d2)): the strict RFC 8259 validator and
# pretty-printer dogfood/json (dogfood/json/README.md). Builds it by the
# convention and runs dogfood/json/tests/run.sh: 87 accept and 111 reject
# cases against goldens, idempotency and round trips, the command line, a
# differential check against python3's json.tool (skipped without python3
# 3.9+) and a 5 MiB document in under 2 s (JSON_BIG_LIMIT=SECONDS changes
# the limit; not enforced under sanitizers). JSON_UPDATE_GOLDENS=1
# rewrites dogfood/json/tests/golden/*.txt (review the diff).
dogfood-json: $(DOGFOOD_DEPS)
	$(DOGFOOD_ENV) sh tools/dogfood.sh build json
	@$(call DOGFOOD_WORKDIR,json)
	$(DOGFOOD_ENV) DOGFOOD_BIN='$(DOGFOOD_OUT)/json/json' \
	  DOGFOOD_WORK='$(DOGFOOD_OUT)/json/work' sh dogfood/json/tests/run.sh

DOGFOOD_TARGETS += dogfood-json

.PHONY: dogfood-json
# ==== [P3] END ==================================================================

# ==== [P4] BEGIN (bf2c + selfhost) ==============================================
# dogfood-bf2c (decision (d3)): builds dogfood/bf2c and runs
# dogfood/bf2c/tests/run.sh: the hand-written programs in every mode, the
# command line, and BF2C_GEN_N random programs from tests/gen/gen_bf.c
# (default 300 as decision (d3) asks, seed 1: a fixed seed keeps make test
# reproducible; well under 20 s in all on macOS arm64).
# gen-bf N= SEED=: the random-program differential alone, N programs (default
# 1000) from SEED (default 1): --interp, --interp -O2 and the C at -O0 / -O2
# (every other program) against gen_bf's own reference interpreter.
# selfhost: the runner over tests/selfhost alone (make test runs it with the
# rest of tests/).
GEN_BF := $(BUILD)/tools/gen_bf
BF2C_GEN_N ?= 300
BF2C_GEN_SEED ?= 1

$(GEN_BF): tests/gen/gen_bf.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -MMD -MP -o $@ tests/gen/gen_bf.c

-include $(GEN_BF).d

dogfood-bf2c: $(DOGFOOD_DEPS) $(GEN_BF)
	$(DOGFOOD_ENV) sh tools/dogfood.sh build bf2c
	@$(call DOGFOOD_WORKDIR,bf2c)
	$(DOGFOOD_ENV) DOGFOOD_BIN='$(DOGFOOD_OUT)/bf2c/bf2c' \
	  DOGFOOD_WORK='$(DOGFOOD_OUT)/bf2c/work' GEN_BF='$(abspath $(GEN_BF))' \
	  BF2C_GEN_N='$(BF2C_GEN_N)' BF2C_GEN_SEED='$(BF2C_GEN_SEED)' sh dogfood/bf2c/tests/run.sh

gen-bf: $(DOGFOOD_DEPS) $(GEN_BF)
	$(DOGFOOD_ENV) sh tools/dogfood.sh build bf2c
	@$(call DOGFOOD_WORKDIR,bf2c)
	$(DOGFOOD_ENV) DOGFOOD_BIN='$(DOGFOOD_OUT)/bf2c/bf2c' \
	  DOGFOOD_WORK='$(DOGFOOD_OUT)/bf2c/work' GEN_BF='$(abspath $(GEN_BF))' \
	  BF2C_GEN_N='$(N)' BF2C_GEN_SEED='$(SEED)' BF2C_ONLY_GEN=1 sh dogfood/bf2c/tests/run.sh

selfhost: $(BIN) $(RUNNER)
	$(ABS_RUNNER) --timeout $(TIMEOUT) --arnoldc $(ABS_BIN) --jobs $(JOBS) $(RUNNER_ARGS) tests/selfhost

DOGFOOD_TARGETS += dogfood-bf2c

.PHONY: dogfood-bf2c gen-bf selfhost
# ==== [P4] END ==================================================================

# ==== [P6] BEGIN (release + spec) ===============================================
# Release (decision (h)) and the language freeze (decision (f)).
#
#   make dist        dist/arnoldc-$(VERSION).tar.gz and its .sha256: the
#                    files of the git checkout (`git ls-files`, plus files
#                    not yet added that .gitignore does not exclude, with a
#                    warning) minus $(DIST_EXCLUDE), under the directory
#                    arnoldc-$(VERSION)/, written by tools/mkdist.c (ustar +
#                    gzip written byte by byte: the same tarball on macOS,
#                    Linux and CI for one commit; mtime $SOURCE_DATE_EPOCH or
#                    the last commit's time, owner 0, modes 0644 / 0755, no
#                    extended attributes). Needs a git checkout: anywhere
#                    else it stops with a message (VERSION comes from
#                    src/compiler.h, never written twice)
#   make distcheck   make dist, then in a fresh temp directory: unpack it,
#                    make && make test (in a clean environment, env -i with
#                    PATH, HOME, TMPDIR and CC only: nothing of this make's
#                    command line, BUILD=... say, leaks into the check),
#                    make install DESTDIR=... (the
#                    installed compiler builds and runs a program from
#                    another directory), make uninstall (nothing left), and
#                    make dist refuses (no .git). DISTCHECK_TARBALL=FILE
#                    checks an existing tarball instead of making one (the
#                    Linux container has no .git: check the macOS tarball);
#                    DISTCHECK_TEST= other targets than `test` (quick runs)
#   make install / uninstall   (Makefile) PREFIX, DESTDIR
#   make check-keyword-freeze  (part of make test) tools/keywords.lock
#                    against keywords.def, operators.def and codes.def:
#                    fails if a phrase, intrinsic or code it records was
#                    removed or changed; additions pass (and are listed).
#                    A new statement/block phrase also needs its concept
#                    group in GROUP_OF (tools/gen_docs.c), else the check
#                    fails with "has no concept group"; operator, type,
#                    @-literal and comment phrases are grouped by class
#   make freeze-keywords   rewrite tools/keywords.lock, recording the
#                    additions; refuses removals and changes. Before the
#                    2.0.0 tag only (the quote-audit renames), the one
#                    command that accepts them:
#                      make freeze-keywords FREEZE_ALLOW_BREAKING=yes
VERSION := $(shell sed -n 's/^\#define ARNOLDC_VERSION "\([^"]*\)".*/\1/p' src/compiler.h)
DIST_NAME = arnoldc-$(VERSION)
DIST_DIR := dist
DIST_TARBALL = $(DIST_DIR)/$(DIST_NAME).tar.gz
DIST_EXCLUDE := legacy-jvm/ .github/
DIST_LIST = $(abspath $(BUILD))/dist-files
MKDIST := $(BUILD)/tools/mkdist
DISTCHECK_TARBALL ?=
DISTCHECK_TEST ?= test
KEYWORDS_LOCK := tools/keywords.lock
FREEZE_ALLOW_BREAKING ?=

# sha256 of $(1) in the current directory, in `sha256sum` format
SHA256_CMD = if command -v sha256sum >/dev/null 2>&1; then sha256sum $(1); \
  elif command -v shasum >/dev/null 2>&1; then shasum -a 256 $(1); \
  else echo "dist: needs sha256sum or shasum" >&2; exit 1; fi
SHA256_CHECK = if command -v sha256sum >/dev/null 2>&1; then sha256sum -c $(1); \
  elif command -v shasum >/dev/null 2>&1; then shasum -a 256 -c $(1); \
  else echo "distcheck: needs sha256sum or shasum" >&2; exit 1; fi

$(MKDIST): tools/mkdist.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -o $@ tools/mkdist.c

dist: $(MKDIST)
	@set -e; \
	test -n '$(VERSION)' || { echo "dist: cannot read ARNOLDC_VERSION from src/compiler.h"; exit 1; }; \
	top=`git rev-parse --show-toplevel 2>/dev/null || true`; \
	if [ -z "$$top" ] || [ "`cd "$$top" && pwd -P`" != "`pwd -P`" ]; then \
	  echo "dist: this is not a git checkout of ArnoldC (no .git here): make dist takes its file list from"; \
	  echo "dist: 'git ls-files', so run it in a clone. An unpacked tarball is checked with"; \
	  echo "dist: make distcheck DISTCHECK_TARBALL=/path/to/$(DIST_NAME).tar.gz"; \
	  exit 1; \
	fi; \
	mtime="$${SOURCE_DATE_EPOCH:-`git log -1 --format=%ct`}"; \
	mkdir -p '$(DIST_DIR)' '$(abspath $(BUILD))'; \
	git ls-files -z -c -o --exclude-standard | tr '\0' '\n' | LC_ALL=C sort -u > '$(DIST_LIST).all'; \
	git ls-files -z -d | tr '\0' '\n' > '$(DIST_LIST).deleted'; \
	git ls-files -z -o --exclude-standard | tr '\0' '\n' > '$(DIST_LIST).untracked'; \
	awk -v ex='$(DIST_EXCLUDE)' 'BEGIN { n = split(ex, e, " ") } \
	  FILENAME == ARGV[1] { del[$$0] = 1; next } \
	  { for (i = 1; i <= n; i++) if (index($$0, e[i]) == 1) next } \
	  !($$0 in del)' '$(DIST_LIST).deleted' '$(DIST_LIST).all' > '$(DIST_LIST)'; \
	u=`grep -c . '$(DIST_LIST).untracked' || true`; \
	if [ "$$u" -gt 0 ]; then \
	  echo "dist: WARNING: $$u file(s) not added to git yet are included (a release is made from a clean tree):"; \
	  sed 's/^/  /' '$(DIST_LIST).untracked' | head -n 20; \
	fi; \
	$(abspath $(MKDIST)) --prefix '$(DIST_NAME)' --mtime "$$mtime" --out '$(DIST_TARBALL)' '$(DIST_LIST)'; \
	rm -f '$(DIST_LIST).all' '$(DIST_LIST).deleted' '$(DIST_LIST).untracked'; \
	cd '$(DIST_DIR)' && { $(call SHA256_CMD,$(DIST_NAME).tar.gz); } > '$(DIST_NAME).tar.gz.sha256.tmp' && \
	  mv '$(DIST_NAME).tar.gz.sha256.tmp' '$(DIST_NAME).tar.gz.sha256'; \
	echo "dist: $(DIST_TARBALL) (mtime $$mtime)"; \
	cat '$(DIST_NAME).tar.gz.sha256'

distcheck:
	@set -e; \
	if [ -n '$(DISTCHECK_TARBALL)' ]; then tb='$(DISTCHECK_TARBALL)'; else $(MAKE) --no-print-directory dist; tb='$(DIST_TARBALL)'; fi; \
	case "$$tb" in /*) ;; *) tb="`pwd`/$$tb" ;; esac; \
	test -f "$$tb" || { echo "distcheck: no tarball $$tb"; exit 1; }; \
	name=`basename "$$tb" .tar.gz`; ver=`echo "$$name" | sed 's/^arnoldc-//'`; \
	if [ -f "$$tb.sha256" ]; then \
	  (cd "`dirname "$$tb"`" && { $(call SHA256_CHECK,"$$name.tar.gz.sha256"); }); \
	else echo "distcheck: no $$tb.sha256 next to the tarball: checksum not verified"; fi; \
	tmp=`mktemp -d "$${TMPDIR:-/tmp}/arnoldc-distcheck.XXXXXX"`; \
	trap 'echo "distcheck: FAILED; the unpacked tree is in $$tmp"' EXIT; \
	echo "distcheck: unpacking $$tb into $$tmp"; \
	gzip -dc "$$tb" | (cd "$$tmp" && tar -xf -); \
	test -f "$$tmp/$$name/Makefile" || { echo "distcheck: the tarball has no $$name/Makefile"; exit 1; }; \
	for x in $(DIST_EXCLUDE) .git; do \
	  if [ -e "$$tmp/$$name/$$x" ]; then echo "distcheck: the tarball contains $$x"; exit 1; fi; done; \
	extra=`ls -A "$$tmp" | grep -v -x "$$name" || true`; \
	if [ -n "$$extra" ]; then echo "distcheck: the tarball has entries outside $$name/: $$extra"; exit 1; fi; \
	cd "$$tmp/$$name"; \
	tmpdir="$${TMPDIR:-/tmp}"; \
	sub() { env -i PATH="$$PATH" HOME="$$HOME" TMPDIR="$$tmpdir" $(MAKE) --no-print-directory CC='$(CC)' "$$@"; }; \
	echo "distcheck: make && make $(DISTCHECK_TEST) in $$tmp/$$name"; \
	sub -j$(JOBS); \
	sub $(DISTCHECK_TEST) JOBS=$(JOBS); \
	echo "distcheck: make install DESTDIR=$$tmp/destdir PREFIX=/opt/arnoldc"; \
	sub install DESTDIR="$$tmp/destdir" PREFIX=/opt/arnoldc; \
	inst="$$tmp/destdir/opt/arnoldc"; \
	test -x "$$inst/bin/arnoldc" && test -f "$$inst/lib/libarnold_rt.a" || { echo "distcheck: install is incomplete"; exit 1; }; \
	v=`"$$inst/bin/arnoldc" --version`; \
	test "$$v" = "arnoldc $$ver" || { echo "distcheck: installed --version says '$$v', expected 'arnoldc $$ver'"; exit 1; }; \
	mkdir "$$tmp/hello"; \
	printf "IT'S SHOWTIME\nTALK TO THE HAND \"hello world\"\nYOU HAVE BEEN TERMINATED\n" > "$$tmp/hello/hello.arnoldc"; \
	out=`unset ARNOLDC_STD ARNOLDC_PATH; cd "$$tmp/hello" && "$$inst/bin/arnoldc" hello.arnoldc && ./hello`; \
	test "$$out" = "hello world" || { echo "distcheck: the installed compiler's hello world printed '$$out'"; exit 1; }; \
	sub uninstall DESTDIR="$$tmp/destdir" PREFIX=/opt/arnoldc; \
	left=`find "$$tmp/destdir" -type f | head -n 5`; \
	test -z "$$left" || { echo "distcheck: make uninstall left $$left"; exit 1; }; \
	if sub dist > "$$tmp/dist.log" 2>&1; then echo "distcheck: make dist succeeded without .git"; exit 1; fi; \
	grep -q 'not a git checkout' "$$tmp/dist.log" || { echo "distcheck: make dist without .git did not explain itself:"; cat "$$tmp/dist.log"; exit 1; }; \
	cd /; trap - EXIT; \
	case "$$tmp" in */arnoldc-distcheck.*) rm -rf "$$tmp" ;; esac; \
	echo "distcheck: $$name.tar.gz is ready for release"

# The real check, then the checker's own test on doctored copies of the
# lock: a missing line is an addition (passes), a changed or an extra
# line is a removal or a change (fails).
KEYWORD_FREEZE_TMP = $(abspath $(BUILD))/keyword-freeze
check-keyword-freeze: $(GEN_DOCS)
	$(abspath $(GEN_DOCS)) --check-lock $(KEYWORDS_LOCK)
	@set -e; g='$(abspath $(GEN_DOCS))'; t='$(KEYWORD_FREEZE_TMP)'; mkdir -p "$$t"; \
	awk '/^phrase	/ && !done { done = 1; next } { print }' $(KEYWORDS_LOCK) > "$$t/added.lock"; \
	awk '/^phrase	.*	KC_TYPE	/ && !done { sub(/type:.*$$/, "type:u0"); done = 1 } { print }' $(KEYWORDS_LOCK) > "$$t/changed.lock"; \
	{ cat $(KEYWORDS_LOCK); printf 'code\tE0999\terror\t-\n'; } > "$$t/removed.lock"; \
	! cmp -s "$$t/changed.lock" $(KEYWORDS_LOCK) || { echo "check-keyword-freeze: self-test could not doctor the lock"; exit 1; }; \
	"$$g" --check-lock "$$t/added.lock" > "$$t/out" 2>&1 || { cat "$$t/out"; echo "check-keyword-freeze: self-test: an addition failed the check"; exit 1; }; \
	for k in changed removed; do \
	  if "$$g" --check-lock "$$t/$$k.lock" > "$$t/out" 2>&1; then echo "check-keyword-freeze: self-test: a $$k entry passed the check"; exit 1; fi; \
	  grep -q 'FAIL' "$$t/out" || { cat "$$t/out"; exit 1; }; \
	done; \
	echo "check-keyword-freeze: self-test OK (an addition passes, a change and a removal fail)"

# The release tarball writer, without git (part of make test): pack a few
# files (a long path among them) with tools/mkdist.c, unpack them with the
# system tar and compare, and round-trip the largest corpus file through
# its gzip writer with the system gzip.
MKDIST_TEST_TMP = $(abspath $(BUILD))/test-mkdist
MKDIST_TEST_FILES := Makefile tools/mkdist.c tools/release.sh src/front/keywords.def \
  tests/legacy/method/evalute_multiple_return_statemenents_in_void_calls_with_unreachable_code.arnoldc \
  tests/lang/m7/stress/deep_nested_defers.arnoldc
test-mkdist: $(MKDIST)
	@set -e; t='$(MKDIST_TEST_TMP)'; m='$(abspath $(MKDIST))'; \
	if [ -d "$$t" ]; then rm -r "$$t"; fi; mkdir -p "$$t/x"; \
	for f in $(MKDIST_TEST_FILES); do echo "$$f"; done > "$$t/list"; \
	"$$m" --prefix 'arnoldc-test' --mtime 1000000000 --out "$$t/a.tar.gz" "$$t/list" 2> "$$t/log"; \
	"$$m" --prefix 'arnoldc-test' --mtime 1000000000 --out "$$t/b.tar.gz" "$$t/list" 2> "$$t/log"; \
	cmp -s "$$t/a.tar.gz" "$$t/b.tar.gz" || { echo "test-mkdist: two runs differ"; exit 1; }; \
	gzip -dc "$$t/a.tar.gz" | (cd "$$t/x" && tar -xf -); \
	for f in $(MKDIST_TEST_FILES); do \
	  cmp -s "$$f" "$$t/x/arnoldc-test/$$f" || { echo "test-mkdist: $$f differs after the round trip"; exit 1; }; \
	  if [ -x "$$f" ] && [ ! -x "$$t/x/arnoldc-test/$$f" ]; then echo "test-mkdist: $$f lost its executable bit"; exit 1; fi; \
	done; \
	"$$m" --gzip tests/lang/m7/stress/deep_nested_defers.arnoldc "$$t/big.gz"; \
	gzip -dc "$$t/big.gz" | cmp -s - tests/lang/m7/stress/deep_nested_defers.arnoldc || { echo "test-mkdist: gzip round trip failed"; exit 1; }; \
	"$$m" --gzip src/front/parse.c "$$t/parse.gz"; \
	gzip -dc "$$t/parse.gz" | cmp -s - src/front/parse.c || { echo "test-mkdist: gzip round trip failed"; exit 1; }; \
	rm -r "$$t"; \
	echo "test-mkdist: $(words $(MKDIST_TEST_FILES)) files through ustar + gzip and back, reproducibly: OK"

M9_TEST_TARGETS += test-mkdist

freeze-keywords: $(GEN_DOCS)
	$(abspath $(GEN_DOCS)) --freeze-lock $(KEYWORDS_LOCK) $(if $(filter yes,$(FREEZE_ALLOW_BREAKING)),--allow-breaking)

M9_TEST_TARGETS += check-keyword-freeze

.PHONY: dist distcheck freeze-keywords check-keyword-freeze test-mkdist
# ==== [P6] END ==================================================================
