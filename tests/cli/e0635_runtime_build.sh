# E0635: the runtime (libarnold_rt.a) cannot be built: a C compiler that
# rejects arnold_rt.c, and an `ar` that fails. The runtime cache is cold
# (a private XDG_CACHE_HOME) so the runtime really is built; the fake
# toolchain is a wrapper around the real C compiler that fails only on
# the runtime (fake_cc in lib/common.sh).
# COVERS: E0635
. "$CLI_SRC/tests/cli/lib/common.sh"

write_prog ok.arnoldc hello
XDG_CACHE_HOME=$PWD/cache
export XDG_CACHE_HOME

mkdir tc1
fake_cc tc1/cc 'if [ $is_rt = 1 ]; then echo "arnold_rt.c:1:1: error: injected runtime failure" >&2; exit 1; fi'
ac --plain --cc="$PWD/tc1/cc" ok.arnoldc -o prog
expect_status 1
expect_diag error E0635 'runtime build failed:'
grep -F 'injected runtime failure' err.txt > /dev/null || fail "the C compiler's message is not shown"
expect_only_errors E0635
[ -e prog ] && fail "an executable was written"

ac --plain --cc="$PWD/tc1/cc" --print-runtime
expect_status 1
expect_diag error E0635 'runtime build failed:'

# ar is taken from next to the C compiler first
mkdir tc2
fake_cc tc2/cc ''
cat > tc2/ar <<'EOS'
#!/bin/sh
echo "ar: injected failure" >&2
exit 3
EOS
chmod +x tc2/ar
ac --plain --cc="$PWD/tc2/cc" ok.arnoldc -o prog
expect_status 1
expect_diag error E0635 'rcs` exited with status 3'
[ -e prog ] && fail "an executable was written"

# the same toolchain with a working ar builds fine (nothing stale cached)
rm tc2/ar
ac --plain --cc="$PWD/tc2/cc" ok.arnoldc -o prog
expect_status 0
[ "$(./prog)" = hello ] || fail "the program does not print hello"
exit 0
