# E0699, the internal compiler error, two ways:
#  1. the test hook ARNOLDC_INTERNAL_TEST=ice (compiled into every build,
#     docs/DEBUGGING.md): an ICE reported right after lowering;
#  2. the C compiler REJECTS the generated code (an error, not a crash):
#     arnoldc's fault by definition, so E0699 with the kept .c file.
# COVERS: E0699
. "$CLI_SRC/tests/cli/lib/common.sh"

write_prog victim.arnoldc hello

for cmd in build run check; do
    status=0
    ARNOLDC_INTERNAL_TEST=ice "$ARNOLDC" --plain $cmd victim.arnoldc > out.txt 2> err.txt || status=$?
    expect_status 1
    expect_diag error E0699 "I'M A CYBORG, NOT PERFECT: internal compiler error"
    expect_diag error E0699 'ARNOLDC_INTERNAL_TEST=ice'
    expect_only_errors E0699
    [ -s out.txt ] && fail "$cmd: something was printed on stdout"
    [ -e victim ] && fail "$cmd: an executable was written"
done
status=0
ARNOLDC_INTERNAL_TEST=ice "$ARNOLDC" --plain --emit=c victim.arnoldc -o victim.c > out.txt 2> err.txt || status=$?
expect_status 1
expect_diag error E0699
[ -e victim.c ] && fail "--emit=c wrote C after an ICE"

# any other value is ignored
status=0
ARNOLDC_INTERNAL_TEST=nope "$ARNOLDC" --plain check victim.arnoldc > out.txt 2> err.txt || status=$?
expect_status 0

# the JSON format carries the code too
status=0
ARNOLDC_INTERNAL_TEST=ice "$ARNOLDC" --diag-format=json check victim.arnoldc > out.txt 2> err.txt || status=$?
expect_status 1
grep -F '"E0699"' err.txt > /dev/null || fail "no E0699 in the JSON diagnostics"

# 2. the C compiler rejects the program's C
mkdir tc
fake_cc tc/cc 'case "$*" in *victim.c*) echo "victim.c:3:1: error: injected rejection" >&2; exit 1 ;; esac'
ac --plain --cc="$PWD/tc/cc" victim.arnoldc -o prog
expect_status 1
expect_diag error E0699 'the C compiler rejected the generated code (exit status 1)'
grep -F 'injected rejection' err.txt > /dev/null || fail "cc's stderr is not shown"
grep -F 'the generated C was kept: ' err.txt > /dev/null || fail "the kept C file is not named"
expect_only_errors E0699
[ -e prog ] && fail "an executable was written"
exit 0
