#!/bin/sh
# run.sh - the dogfood/legacy_interp test driver (M9 decision (d1)). Run by
# `make dogfood-legacy_interp` from the repository root with DOGFOOD_BIN,
# DOGFOOD_WORK, ... set (mk/m9-tests.mk, tools/dogfood_lib.sh). POSIX sh.
#
#   1. tests/legacy: all 89 cases of the 1.x suite. The 81 run cases must
#      print exactly their .out (stdin: .in) and exit 0; the 8 compile-error
#      cases must exit 1 and report exactly the errors of their .diag
#      sidecar: the same codes at the same LINE:COL, each message holding
#      the sidecar's "TEXT", and no other error.
#   2. dogfood/legacy_interp/tests/cases/X.legacy: our own programs, with
#      goldens produced by `arnoldc --std=t1` (the interpreter must agree
#      with the compiler): X.in stdin, X.out stdout, X.exit status (0 when
#      absent), X.err a line stderr must contain (the panic line, with FILE
#      for the path), X.diag the expected compile errors (as in 1.), X.ast
#      the expected `--ast` output.
#   3. the command line: usage errors exit 2, a missing FILE 1, --check.
#   4. the nesting limit: 1000 nested loops run, 1001 are E0111 at the
#      1001st (as the compiler's MAX_BLOCK_DEPTH; generated, not stored).
#   5. when GEN_LEGACY_BIN is set (make passes tests/gen/gen_legacy):
#      generated 1.x programs through tests/gen.sh (fixed seeds, small N;
#      `make gen-interp N= SEED=` runs as many as you like).
set -u
. tools/dogfood_lib.sh

here=dogfood/legacy_interp/tests
out=$DOGFOOD_WORK/r

# expect_diag NAME DIAG_FILE: the last run reported exactly those errors
expect_diag() {
    if [ "$df_status" -eq 99 ]; then return 0; fi
    if [ "$df_status" -ne 1 ]; then
        df_fail "$1" "exit status $df_status, expected 1 (a compile error)"
        sed 's/^/  | /' "$out.err" | head -n 10
        return 0
    fi
    got=`grep -c ': error\[' "$out.err"`
    want=0
    bad=
    while read -r code pos text; do
        case $code in '' | '#'*) continue ;; esac
        want=`expr $want + 1`
        pos=${pos#@}
        text=`echo "$text" | sed 's/^"//; s/"$//'`
        line=`grep -F ":$pos: error[$code]" "$out.err" | head -n 1`
        if [ -z "$line" ]; then
            bad="$bad $code@$pos(missing)"
        elif [ -n "$text" ] && ! echo "$line" | grep -F -q -- "$text"; then
            bad="$bad $code@$pos(text)"
        fi
    done <"$2"
    if [ -n "$bad" ] || [ "$got" -ne "$want" ]; then
        df_fail "$1" "errors differ from $2:$bad ($got reported, $want expected)"
        sed 's/^/  | /' "$out.err" | head -n 10
    else
        df_pass
    fi
}

# run_case NAME SOURCE BASE: SOURCE with the sidecars BASE.{in,out,exit,err,diag}
run_case() {
    inp=/dev/null
    [ -f "$3.in" ] && inp=$3.in
    df_run "$out" "$DOGFOOD_BIN" "$2" <"$inp"
    if [ -f "$3.diag" ]; then
        expect_diag "$1" "$3.diag"
        return 0
    fi
    want=0
    [ -f "$3.exit" ] && want=`cat "$3.exit"`
    df_expect "$1" "$want" "$3.out" "$out"
    if [ -f "$3.err" ] && [ "$df_status" -ne 99 ]; then
        line=`sed "s|(FILE:|($2:|" "$3.err"`
        if grep -F -q -x -- "$line" "$out.err"; then df_pass; else
            df_fail "$1" "stderr lacks: $line"
            sed 's/^/  | /' "$out.err" | head -n 10
        fi
    fi
}

# 1. the 1.x suite
n=0
for f in tests/legacy/*/*.arnoldc; do
    run_case "$f" "$f" "${f%.arnoldc}"
    n=`expr $n + 1`
done
[ "$n" -eq 89 ] || df_fail tests/legacy "found $n programs, expected 89"
echo "legacy_interp: tests/legacy: $n programs"

# 2. our own cases
for f in $here/cases/*.legacy; do
    run_case "$f" "$f" "${f%.legacy}"
    if [ -f "${f%.legacy}.ast" ]; then
        df_run "$out" "$DOGFOOD_BIN" --ast "$f" </dev/null
        df_expect "$f --ast" 0 "${f%.legacy}.ast" "$out"
    fi
done

# 3. the command line
empty=$DOGFOOD_WORK/empty.out
: >"$empty"
for args in "" "--check" "--bogus x.arnoldc" "a.arnoldc b.arnoldc"; do
    # shellcheck disable=SC2086
    df_run "$out" "$DOGFOOD_BIN" $args </dev/null
    df_expect "usage: legacy_interp $args" 2 "$empty" "$out"
done
df_run "$out" "$DOGFOOD_BIN" "$DOGFOOD_WORK/missing.arnoldc" </dev/null
df_expect "a missing FILE" 1 "$empty" "$out"
df_run "$out" "$DOGFOOD_BIN" --check tests/legacy/feature/print_fibonacci_when_using_recursion.arnoldc </dev/null
df_expect "--check (a good program)" 0 "$empty" "$out"
df_run "$out" "$DOGFOOD_BIN" --check tests/legacy/method/detect_unclosed_methods.arnoldc </dev/null
df_expect "--check (a bad program)" 1 "$empty" "$out"

# 4. the nesting limit
for depth in 1000 1001; do
    awk -v n=$depth 'BEGIN {
        print "IT'"'"'S SHOWTIME"
        for (i = 0; i < n; i++) print "STICK AROUND 0"
        print "TALK TO THE HAND 7"
        for (i = 0; i < n; i++) print "CHILL"
        print "TALK TO THE HAND 8"
        print "YOU HAVE BEEN TERMINATED"
    }' >"$DOGFOOD_WORK/nest_$depth.arnoldc"
done
printf '8\n' >"$DOGFOOD_WORK/nest.out"
df_run "$out" "$DOGFOOD_BIN" "$DOGFOOD_WORK/nest_1000.arnoldc" </dev/null
df_expect "1000 nested loops" 0 "$DOGFOOD_WORK/nest.out" "$out"
printf 'E0111 @1002:1\n' >"$DOGFOOD_WORK/nest.diag"
df_run "$out" "$DOGFOOD_BIN" "$DOGFOOD_WORK/nest_1001.arnoldc" </dev/null
expect_diag "1001 nested loops" "$DOGFOOD_WORK/nest.diag"

# 5. generated programs
if [ -n "${GEN_LEGACY_BIN:-}" ]; then
    for spec in "1 --multi-read" "2 --t1"; do
        # shellcheck disable=SC2086
        set -- $spec
        if sh $here/gen.sh "$GEN_LEGACY_BIN" "$DOGFOOD_BIN" "$DOGFOOD_WORK/gen$1" 100 "$1" "$2"; then df_pass; else
            df_fail "generated programs (seed $1, $2)" "see above"
        fi
    done
fi

df_summary "dogfood-legacy_interp"
