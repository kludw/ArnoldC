# E0639: the C compiler crashed on the generated code (rather than
# rejecting it): killed by a signal, or reporting gcc's "internal compiler
# error". The fake C compiler (a wrapper around the real one) crashes only
# on the program's own C file; the runtime builds normally. The generated
# C is kept and named.
# COVERS: E0639
. "$CLI_SRC/tests/cli/lib/common.sh"

write_prog victim.arnoldc hello
mkdir tc

# killed by SIGKILL
fake_cc tc/cc 'case "$*" in *victim.c*) kill -s KILL $$ ;; esac'
ac --plain --cc="$PWD/tc/cc" victim.arnoldc -o prog
expect_status 1
expect_diag error E0639 'crashed on the generated code (killed by signal 9)'
grep -F 'the generated C was kept: ' err.txt > /dev/null || fail "the kept C file is not named"
expect_only_errors E0639
[ -e prog ] && fail "an executable was written"
kept=$(sed -n 's/.*the generated C was kept: //p' err.txt | head -n 1)
[ -f "$kept" ] || fail "the kept C file $kept does not exist"

# a crash report of gcc's driver
fake_cc tc/cc 'case "$*" in *victim.c*) echo "victim.c:1:1: internal compiler error: Segmentation fault" >&2; exit 4 ;; esac'
ac --plain --cc="$PWD/tc/cc" victim.arnoldc -o prog
expect_status 1
expect_diag error E0639 'crashed on the generated code (exit status 4)'
grep -F 'internal compiler error: Segmentation fault' err.txt > /dev/null || fail "cc's stderr is not shown"
exit 0
