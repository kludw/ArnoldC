# W0628 (macOS only): -g, but dsymutil could not write OUT.dSYM. The hook:
# arnoldc runs the dsymutil next to the C compiler first, so a toolchain
# directory with a wrapper `cc` and a failing `dsymutil` triggers it. The
# executable itself is fine and runs; -Werror turns it into an error that
# removes the executable.
# COVERS: W0628
. "$CLI_SRC/tests/cli/lib/common.sh"

[ "$(uname -s)" = Darwin ] || skip "W0628 is about dsymutil and .dSYM bundles, which exist only on macOS"

write_prog ok.arnoldc hello
mkdir tc
fake_cc tc/cc ''
cat > tc/dsymutil <<'EOS'
#!/bin/sh
echo "error: injected dsymutil failure" >&2
exit 2
EOS
chmod +x tc/dsymutil

ac --plain -g --cc="$PWD/tc/cc" ok.arnoldc -o prog
expect_status 0
expect_diag warning W0628 'no debug symbols for `prog`'
grep -F 'injected dsymutil failure' err.txt > /dev/null || fail "dsymutil's message is not shown"
[ "$(./prog)" = hello ] || fail "the program does not print hello"
rm -rf prog prog.dSYM

ac --plain -g -Wno-debug-symbols --cc="$PWD/tc/cc" ok.arnoldc -o prog
expect_status 0
expect_no_diag W0628
rm -rf prog prog.dSYM

ac --plain -g -Werror --cc="$PWD/tc/cc" ok.arnoldc -o prog
expect_status 1
expect_diag error W0628
[ -e prog ] && fail "an executable was left behind under -Werror"

# without -g dsymutil is never run
ac --plain --cc="$PWD/tc/cc" ok.arnoldc -o prog
expect_status 0
expect_no_diag W0628
exit 0
