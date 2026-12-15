#!/bin/sh
# migrate_corpus.sh - `arnoldc fmt --migrate` over a directory of legacy
# programs, in place (M8 decision (d); make test-fmt on a copy of
# tests/legacy, make gen-migrate on fresh gen_legacy programs). Owner: P1.
#
#   sh tests/fmt/migrate_corpus.sh ARNOLDC FMT_CORPUS DIR
#
# Every DIR/**/X.arnoldc is rewritten by `ARNOLDC fmt --migrate`, except a
# compile-error case (an X.diag sidecar): fmt --migrate must refuse it
# (exit 1) with the first code its .diag names and leave it untouched, so
# the runner still sees the original fail with its legacy error. Then
# `FMT_CORPUS --migrated DIR` checks every migrated file: migrating again is
# a no-op, and the program has no error and none of the legacy warnings
# (W0001 W0002 W0005 W0407 W0502). The caller runs tests/runner.c on DIR
# afterwards: same stdout, same exit status. POSIX sh; deterministic.
set -u
ARNOLDC=$1
CORPUS=$2
DIR=$3
fail=0
list=$DIR/.migrate-list
: > "$list"
for f in `find "$DIR" -name '*.arnoldc' | LC_ALL=C sort`; do
    d=${f%.arnoldc}.diag
    if [ -f "$d" ]; then
        want=`grep -v '^#' "$d" | grep -o '^[EW][0-9][0-9][0-9][0-9]' | head -n 1`
        cp "$f" "$f.orig"
        "$ARNOLDC" fmt --migrate --plain "$f" 2> "$f.err"
        st=$?
        got=`grep -o '\[[EW][0-9][0-9][0-9][0-9]\]' "$f.err" | head -n 1 | tr -d '[]'`
        if [ $st -ne 1 ] || [ "$got" != "$want" ] || ! cmp -s "$f" "$f.orig"; then
            echo "FAIL $f: fmt --migrate should refuse it with $want (exit $st, first code ${got:-none})"
            fail=1
        fi
        rm -f "$f.orig" "$f.err"
    else
        echo "$f" >> "$list"
    fi
done
n=`wc -l < "$list" | tr -d ' '`
if [ "$n" -gt 0 ]; then
    if ! xargs "$ARNOLDC" fmt --migrate --plain < "$list"; then
        echo "FAIL: arnoldc fmt --migrate failed on some file (above)"
        fail=1
    fi
fi
rm -f "$list"
"$CORPUS" --migrated "$DIR" || fail=1
echo "migrate_corpus: $n file(s) migrated in $DIR"
exit $fail
