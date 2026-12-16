#!/bin/sh
# gen.sh GEN_LEGACY BIN DIR N SEED [GEN-FLAG...] - runs the legacy_interp
# binary BIN over N programs that tests/gen/gen_legacy writes into DIR
# (seed SEED; flags such as --t1 or --multi-read) and compares each
# program's stdout and exit status with the generator's .out / .exit (the
# generator's reference interpreter, the same model the compiler's tests
# use). Prints one line per failure and a summary; exit 1 on any failure.
# Used by `make gen-interp` and by tests/run.sh. POSIX sh.
set -u
[ $# -ge 5 ] || { echo "usage: sh gen.sh GEN_LEGACY BIN DIR N SEED [GEN-FLAG...]" >&2; exit 2; }
gen=$1 bin=$2 dir=$3 n=$4 seed=$5
shift 5
rm -rf "$dir"
mkdir -p "$dir" || exit 1
"$gen" --seed "$seed" --count "$n" --out "$dir" --quiet "$@" || exit 1
pass=0
fail=0
for f in "$dir"/*.arnoldc; do
    b=${f%.arnoldc}
    inp=/dev/null
    [ -f "$b.in" ] && inp=$b.in
    want=0
    [ -f "$b.exit" ] && want=`cat "$b.exit"`
    "$bin" "$f" <"$inp" >"$dir/run.out" 2>"$dir/run.err"
    st=$?
    if [ "$st" -eq "$want" ] && cmp -s "$b.out" "$dir/run.out" &&
        ! grep -q -e 'Sanitizer' -e 'runtime error:' "$dir/run.err"; then
        pass=`expr $pass + 1`
    else
        fail=`expr $fail + 1`
        idx=`expr "${b##*/p}" + 0`
        echo "gen-interp: FAIL $f (exit status $st, expected $want; reproduce: $gen --seed $seed --start $idx --count 1 --out DIR $*)"
        sed 's/^/  | /' "$dir/run.err" | head -n 5
    fi
done
echo "gen-interp: seed $seed${*:+ $*}: $pass of $n generated programs passed, $fail failed"
[ "$fail" -eq 0 ]
