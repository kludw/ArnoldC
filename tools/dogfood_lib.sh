# dogfood_lib.sh - helpers for the dogfood test drivers (M9 decision (d);
# sourced, not run: `. tools/dogfood_lib.sh` from dogfood/NAME/tests/run.sh).
# POSIX sh only. The make target (mk/m9-tests.mk) runs every driver from the
# repository root as
#
#   DOGFOOD_BIN=<abs binary> DOGFOOD_WORK=<abs fresh scratch dir>
#   DOGFOOD_ARNOLDC=<abs compiler> DOGFOOD_SAN=<"" or sanitizer list>
#   CC=<C compiler> sh dogfood/NAME/tests/run.sh
#
# and, when DOGFOOD_SAN is not empty, with ARNOLDC_SANITIZE, ASAN_OPTIONS and
# UBSAN_OPTIONS exported so that a sanitizer report exits 99 (never a status a
# test expects). A driver fails (exit 1) on any mismatch; it must write
# scratch files only below $DOGFOOD_WORK.
#
#   df_run PREFIX CMD [ARG...]   run CMD (stdin: the caller's), stdout to
#                     PREFIX.out, stderr to PREFIX.err, status in $df_status;
#                     a sanitizer report in PREFIX.err (or status 99) is
#                     recorded as a failure of PREFIX right away
#   df_pass NAME / df_fail NAME MESSAGE    count a case (df_fail prints it)
#   df_expect NAME WANT_STATUS WANT_STDOUT_FILE PREFIX
#                     compare a df_run result (status and stdout bytes)
#   df_summary LABEL  print "LABEL: P passed, F failed" and exit 0 / 1

: "${DOGFOOD_BIN:?dogfood_lib.sh: DOGFOOD_BIN is not set (run through make)}"
: "${DOGFOOD_WORK:?dogfood_lib.sh: DOGFOOD_WORK is not set (run through make)}"
DOGFOOD_SAN=${DOGFOOD_SAN:-}
df_npass=0
df_nfail=0

df_pass() {
    df_npass=`expr $df_npass + 1`
}

df_fail() {
    df_nfail=`expr $df_nfail + 1`
    echo "FAIL: $1: $2"
}

df_san_report() {
    grep -q -e 'Sanitizer' -e 'runtime error:' "$1" 2>/dev/null
}

df_run() {
    df_prefix=$1
    shift
    "$@" >"$df_prefix.out" 2>"$df_prefix.err"
    df_status=$?
    if [ $df_status -eq 99 ] || df_san_report "$df_prefix.err"; then
        df_fail "$df_prefix" "sanitizer report (status $df_status):"
        sed 's/^/  | /' "$df_prefix.err" | head -n 40
        df_status=99
    fi
    return 0
}

df_expect() {
    if [ "$df_status" -eq 99 ]; then return 0; fi
    if [ "$df_status" -ne "$2" ]; then
        df_fail "$1" "exit status $df_status, expected $2"
        sed 's/^/  | /' "$4.err" | head -n 20
    elif ! cmp -s "$3" "$4.out"; then
        df_fail "$1" "stdout differs from $3"
        diff "$3" "$4.out" | head -n 20 | sed 's/^/  | /'
    else
        df_pass
    fi
}

df_summary() {
    echo "$1: $df_npass passed, $df_nfail failed"
    [ "$df_nfail" -eq 0 ] || exit 1
    exit 0
}
