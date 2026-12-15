# E0634: the temporary directory cannot be created. The hook is the usual
# TMPDIR variable: arnoldc creates TMPDIR/arnoldc-XXXXXX (default /tmp).
# A missing directory and a regular file both fail, also for root.
# COVERS: E0634
. "$CLI_SRC/tests/cli/lib/common.sh"

write_prog ok.arnoldc hello
: > afile

for t in "$PWD/missing" "$PWD/afile"; do
    for cmd in build run; do
        status=0
        TMPDIR=$t "$ARNOLDC" --plain $cmd ok.arnoldc -o prog > out.txt 2> err.txt || status=$?
        expect_status 1
        expect_diag error E0634 "cannot create a temporary directory in \`$t\`"
        grep -F 'set TMPDIR to a writable directory' err.txt > /dev/null || fail "no TMPDIR help"
        expect_only_errors E0634
        [ -e prog ] && fail "an executable was written"
        [ -s out.txt ] && fail "the program ran"
    done
done

# check needs no temp dir
status=0
TMPDIR=$PWD/missing "$ARNOLDC" --plain check ok.arnoldc > out.txt 2> err.txt || status=$?
expect_status 0
exit 0
