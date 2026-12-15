# E0630: the input file cannot be read (missing, a directory), in every
# command that reads one. Exit status 1, nothing written.
# COVERS: E0630
. "$CLI_SRC/tests/cli/lib/common.sh"

mkdir adir
for cmd in "" check run; do
    ac --plain $cmd missing.arnoldc
    expect_status 1
    expect_diag error E0630 'cannot read `missing.arnoldc`: No such file or directory'
    expect_only_errors E0630
done

ac --plain --emit=tokens missing.arnoldc
expect_status 1
expect_diag error E0630 'cannot read `missing.arnoldc`'

ac --plain adir
expect_status 1
expect_diag error E0630 'cannot read `adir`'
[ -e missing ] && fail "an output was written for a missing input"
exit 0
