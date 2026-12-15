#!/bin/sh
# tests/cli/run.sh - the driver of the CLI tests (`make test-cli`).
#
#   sh tests/cli/run.sh ARNOLDC [CC] [TEST.sh...]
#
# Runs every tests/cli/*.sh (but itself), or the given scripts, one at a
# time, each in a fresh empty scratch directory with the environment of
# tests/cli/lib/common.sh. A script passes with exit 0, is skipped with 77
# (its SKIP line is shown) and fails otherwise (its output is shown).
# Exit status: 0 when nothing failed, 1 otherwise, 2 on usage errors.
# Must run from the repository root. POSIX sh.

set -u
LC_ALL=C
export LC_ALL

if [ $# -lt 1 ] || [ ! -f tests/cli/lib/common.sh ]; then
    echo "usage (from the repository root): sh tests/cli/run.sh ARNOLDC [CC] [TEST.sh...]" >&2
    exit 2
fi
case $1 in
/*) ARNOLDC=$1 ;;
*) ARNOLDC=$(pwd)/$1 ;;
esac
shift
CLI_CC=${1:-${CC:-cc}}
[ $# -gt 0 ] && shift
if [ ! -x "$ARNOLDC" ]; then
    echo "test-cli: $ARNOLDC is not an executable (build it first)" >&2
    exit 2
fi
CLI_SRC=$(pwd)

root=$(mktemp -d "${TMPDIR:-/tmp}/arnoldc-cli.XXXXXX") || exit 2
trap 'chmod -R u+rwx "$root" 2>/dev/null; rm -rf "$root"' EXIT HUP INT TERM
mkdir "$root/cache"

if [ $# -gt 0 ]; then
    tests="$*"
else
    tests=$(ls tests/cli/*.sh | grep -v '^tests/cli/run\.sh$')
fi

npass=0 nfail=0 nskip=0 failed=
for t in $tests; do
    name=$(basename "$t" .sh)
    dir=$root/t/$name
    mkdir -p "$dir/work" "$dir/tmp"
    st=0
    (
        cd "$dir/work" || exit 2
        CC=$CLI_CC
        XDG_CACHE_HOME=$root/cache
        TMPDIR=$dir/tmp
        NO_COLOR=1
        export ARNOLDC CLI_CC CC CLI_SRC XDG_CACHE_HOME TMPDIR NO_COLOR
        unset ARNOLDC_INTERNAL_TEST ARNOLDC_SANITIZE ARNOLDC_PATH ARNOLDC_STD CFLAGS
        exec sh "$CLI_SRC/$t"
    ) > "$dir/log" 2>&1 || st=$?
    case $st in
    0)
        npass=$((npass + 1))
        echo "PASS  $t"
        ;;
    77)
        nskip=$((nskip + 1))
        echo "SKIP  $t: $(grep '^SKIP: ' "$dir/log" | head -n 1 | sed 's/^SKIP: //')"
        ;;
    *)
        nfail=$((nfail + 1))
        failed="$failed $t"
        echo "FAIL  $t (exit status $st)"
        sed 's/^/    | /' "$dir/log"
        ;;
    esac
done

echo "test-cli: $npass passed, $nskip skipped, $nfail failed"
if [ $nfail -gt 0 ]; then
    echo "test-cli: failed:$failed"
    exit 1
fi
exit 0
