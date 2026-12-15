# E0636: `arnoldc run` built the program but cannot start it. The fake C
# compiler links normally and then removes the execute permission of the
# executable, so the spawn fails with EACCES (also for root).
# COVERS: E0636
. "$CLI_SRC/tests/cli/lib/common.sh"

write_prog ok.arnoldc hello
mkdir tc
fake_cc tc/cc 'if [ $is_link = 1 ] && [ -n "$out" ]; then real "$@" || exit $?; chmod a-x "$out"; exit 0; fi'

ac --plain --cc="$PWD/tc/cc" run ok.arnoldc
expect_status 1
expect_diag error E0636 'cannot run `'
expect_diag error E0636 'Permission denied'
expect_only_errors E0636
[ -s out.txt ] && fail "the program printed something"

ac --plain --cc="$PWD/tc/cc" run ok.arnoldc -o prog
expect_status 1
expect_diag error E0636 'cannot run `prog`'

# the same wrapper without the chmod runs the program
fake_cc tc/cc ''
ac --plain --cc="$PWD/tc/cc" run ok.arnoldc
expect_status 0
[ "$(cat out.txt)" = hello ] || fail "the program did not print hello"
exit 0
