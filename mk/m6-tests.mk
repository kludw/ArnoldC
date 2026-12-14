# mk/m6-tests.mk - M6 test targets ("I'M A FRIEND OF SARAH CONNOR").
#
# Included by the Makefile (`include mk/m6-tests.mk`), so it sees every
# variable defined there ($(BIN), $(ABS_BIN), $(RUNNER), $(CC), $(BUILD),
# $(JOBS), $(N), $(SEED), $(GEN_ENV), $(TIMEOUT), ...). Owner: P4 (std,
# generators, corpus). Keep it GNU make 3.81 compatible, like the Makefile.
#
#   make test-headers       header conformance (§9 item 7): every std/libc
#                           binding's emitted prototype, compiled after the
#                           REAL system header (-Werror, builtin
#                           redeclaration warnings NOT disabled), every
#                           binding linked, every constant compared with
#                           the header's (tests/ffi/headers/check_headers.sh);
#                           an --emit-header header compiled as C11 / C17 /
#                           C23 and C++11-20 (-Werror) with a linked C++ host
#                           (HEADERS_CXX=..., default from CC: clang++ / g++
#                           / c++), and the C23 / C++ keyword names (E0623)
#   make gen-abi N= SEED=   tests/gen/gen_abi.c: N random signatures
#                           (default 200 here; the M6 exit runs N=1000),
#                           ABI_PER_PROG per program, paired C and ArnoldC
#                           callers and callees through arnoldc -c and
#                           --emit-header, linked with libarnold_rt.a;
#                           x86-64 compile-only checks with ABI_X86 (a
#                           clang; default: clang when installed)
#   make gen-abi-self       write the programs only (no compiler needed)
#   make test-ffi           runner over tests/ffi (C hosts, -c objects, two
#                           objects in one program, --emit-header users);
#                           `make test` covers them too (it walks tests/)
#   make test-module-chain  CHAIN_N (default 10000) modules in one import
#                           cycle: builds, runs, and --emit=c is identical
#                           twice (tests/ffi/stress/module_chain.sh)
#   make test-m6            test-headers + test-ffi + test-module-chain +
#                           gen-abi (N=200)
#
# Linux / gcc (Linux arm64, c_char unsigned, AAPCS64 variadics, GNU ld) in
# the local container, from a scratch copy of the tree (never pull images):
#   docker run --network none --rm -v "$PWD:/src:ro" python:3.11 sh -c \
#     'cp -R /src /w && cd /w && make -j8 BUILD=/tmp/b && \
#      make BUILD=/tmp/b test test-headers gen-abi N=1000'
# The container runs as root, so the tests that need an unreadable file
# (REQUIRES: non-root) report "skipped" there; add `--user 1000:1000` and
# HOME=/tmp to run them too.

TEST_HEADERS_DIR := $(BUILD)/test-headers

test-headers: $(BIN)
	HEADERS_CXX='$(HEADERS_CXX)' sh tests/ffi/headers/check_headers.sh $(ABS_BIN) '$(CC)' $(abspath $(TEST_HEADERS_DIR)) $(abspath lib/std/libc)

GEN_ABI := $(BUILD)/tools/gen_abi
GEN_ABI_DIR := $(BUILD)/gen-abi
ABI_PER_PROG ?= 50
ABI_X86 ?= $(shell command -v clang 2>/dev/null)
# N defaults to 1000 in the Makefile (gen-test); gen-abi uses 200 unless N is
# given on the command line or in the environment.
GEN_ABI_N = $(if $(filter command line environment,$(origin N)),$(N),200)

$(GEN_ABI): tests/gen/gen_abi.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -MMD -MP -o $@ tests/gen/gen_abi.c

gen-abi: $(BIN) $(GEN_ABI)
	rm -rf $(GEN_ABI_DIR)
	@if [ -z '$(ABI_X86)' ]; then echo "gen-abi: no clang (ABI_X86): skipping the x86-64 compile-only checks"; fi
	$(GEN_ENV) $(abspath $(GEN_ABI)) --seed $(SEED) --count $(GEN_ABI_N) --per-prog $(ABI_PER_PROG) --jobs $(JOBS) \
	  --out $(GEN_ABI_DIR) --arnoldc $(ABS_BIN) --cc '$(CC)' --strict-c --x86 '$(ABI_X86)'

gen-abi-self: $(GEN_ABI)
	rm -rf $(GEN_ABI_DIR)-self
	$(abspath $(GEN_ABI)) --seed $(SEED) --count $(GEN_ABI_N) --per-prog $(ABI_PER_PROG) --jobs $(JOBS) \
	  --out $(GEN_ABI_DIR)-self

test-ffi: $(BIN) $(RUNNER)
	$(ABS_RUNNER) --timeout $(TIMEOUT) --arnoldc $(ABS_BIN) --jobs $(JOBS) $(RUNNER_ARGS) tests/ffi

CHAIN_N ?= 10000

test-module-chain: $(BIN)
	sh tests/ffi/stress/module_chain.sh $(ABS_BIN) $(abspath $(BUILD))/module-chain $(CHAIN_N)

test-m6: test-headers test-ffi test-module-chain
	$(MAKE) gen-abi N=$(GEN_ABI_N)

.PHONY: test-headers gen-abi gen-abi-self test-ffi test-module-chain test-m6

-include $(GEN_ABI).d
