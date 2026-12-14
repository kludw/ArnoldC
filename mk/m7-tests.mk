# mk/m7-tests.mk - M7 test targets ("STANDARD ISSUE": defer, asserts, stdlib).
#
# Included by the Makefile (`include mk/m7-tests.mk`), so it sees every
# variable defined there ($(BIN), $(ABS_BIN), $(RUNNER), $(ABS_RUNNER),
# $(CC), $(CFLAGS), $(BUILD), $(JOBS), $(N), $(SEED), $(GEN_ENV),
# $(TIMEOUT), $(RUNNER_ARGS), ...) and the M6 targets of mk/m6-tests.mk.
# Owner: P4 (std, generators, corpus, docs); nobody else edits it, so the
# Makefile itself never changes for these targets. Keep it GNU make 3.81
# compatible, like the Makefile.
#
#   make gen-defer N= SEED=  tests/gen/gen_defer.c: N random functions
#                           (DEFER_PER_PROG per program, default 10) mixing
#                           nested blocks, if / else, while / counting /
#                           for-in loops, switches, labelled and plain GET
#                           OUT / DON'T DISTURB, legal forward and backward
#                           gotos (also to labelled loops), early returns,
#                           STAY HERE statics and defers that print (values
#                           at EXIT time) and mutate state, sometimes ending
#                           in I WON'T BE BACK, a panic or a failed TRUST
#                           ME; the expected stdout, exit status and panic
#                           position come from gen_defer's OWN interpreter
#                           of that model (an independent oracle). Every
#                           program runs at -O0 --checked AND -O2
#                           --unchecked (DEFER_MODES), and the C of the
#                           first mode is checked with --strict-c. N
#                           defaults to 1000 here; the M7 exit runs N=3000
#                           on macOS and N=1000 in the gcc container.
#   make gen-defer-self     write the programs and expectations only
#   make test-std           the runner over tests/std (`make test` covers it
#                           too: it walks tests/)
#   make test-m7-lang       the runner over tests/lang/m7
#   make test-clones        examples/wc, cat and grep_lite against the SYSTEM
#                           wc / cat / grep -F under LC_ALL=C on the files of
#                           tests/clones/make_data.sh: cat and grep-lite
#                           byte-identical, wc on the numbers (BSD and GNU wc
#                           pad differently); tests/clones/check_clones.sh
#   make test-m7            test-headers (std/libc/posix included) +
#                           test-std + test-m7-lang + test-clones +
#                           gen-defer
#
# Linux / gcc in the local container, as for M6 (never pull images; an rsync
# copy of the tree without build, build-*, arnoldc, legacy-jvm and .git):
#   docker run --rm --network none --user 1000:1000 -e HOME=/tmp \
#     -v "$COPY:/w" python:3.11 sh -c 'cd /w && make -j8 && make test-m7 N=1000'

GEN_DEFER := $(BUILD)/tools/gen_defer
GEN_DEFER_DIR := $(BUILD)/gen-defer
DEFER_PER_PROG ?= 10
DEFER_MODES ?= O0,O2
# N defaults to 1000 in the Makefile (gen-test), which is also this target's
# default.
GEN_DEFER_N = $(N)

$(GEN_DEFER): tests/gen/gen_defer.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -MMD -MP -o $@ tests/gen/gen_defer.c

gen-defer: $(BIN) $(GEN_DEFER)
	rm -rf $(GEN_DEFER_DIR)
	$(GEN_ENV) $(abspath $(GEN_DEFER)) --seed $(SEED) --count $(GEN_DEFER_N) --per-prog $(DEFER_PER_PROG) \
	  --jobs $(JOBS) --out $(abspath $(GEN_DEFER_DIR)) --arnoldc $(ABS_BIN) --cc '$(CC)' --strict-c \
	  --modes $(DEFER_MODES)

gen-defer-self: $(GEN_DEFER)
	rm -rf $(GEN_DEFER_DIR)-self
	$(abspath $(GEN_DEFER)) --seed $(SEED) --count $(GEN_DEFER_N) --per-prog $(DEFER_PER_PROG) \
	  --jobs $(JOBS) --out $(abspath $(GEN_DEFER_DIR))-self

test-std: $(BIN) $(RUNNER)
	$(ABS_RUNNER) --timeout $(TIMEOUT) --arnoldc $(ABS_BIN) --jobs $(JOBS) $(RUNNER_ARGS) tests/std

test-m7-lang: $(BIN) $(RUNNER)
	$(ABS_RUNNER) --timeout $(TIMEOUT) --arnoldc $(ABS_BIN) --jobs $(JOBS) $(RUNNER_ARGS) tests/lang/m7

test-clones: $(BIN)
	sh tests/clones/check_clones.sh $(ABS_BIN) $(abspath $(BUILD))/clones

test-m7: test-headers test-std test-m7-lang test-clones
	$(MAKE) gen-defer N=$(GEN_DEFER_N)

.PHONY: gen-defer gen-defer-self test-std test-m7-lang test-clones test-m7

-include $(GEN_DEFER).d
