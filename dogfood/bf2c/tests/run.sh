#!/bin/sh
# run.sh - the dogfood/bf2c test driver (M9 decision (d3)). Run by `make
# dogfood-bf2c` (and `make gen-bf`) from the repository root with
# DOGFOOD_BIN, DOGFOOD_WORK, CC, ... (mk/m9-tests.mk, tools/dogfood_lib.sh),
# plus GEN_BF (the tests/gen/gen_bf.c binary), BF2C_GEN_N (default 300) and
# BF2C_GEN_SEED (default 1).
#
# 1. Every hand-written program tests/progs/NAME.bf (stdin NAME.in, if any)
#    must print NAME.out on stdout and NAME.err on stderr (empty when
#    absent) and exit with NAME.exit (0 when absent) in each mode: --interp
#    (the reference), --interp -O2, --run (cc at -O2), and its C at -O0 and
#    at -O2 (a program with a compile error must report it the same way in
#    every mode and write no C).
# 2. The command line: usage errors exit 2, a missing file 1, -o FILE and
#    stdout give the same C, a failing or missing C compiler is reported,
#    $CC may be several words, --run leaves no temporary files behind, and
#    the loop idioms really are optimised at -O2 (and not at -O0).
# 3. Random programs: gen_bf writes BF2C_GEN_N programs with the results its
#    own reference interpreter expects; each must give exactly those with
#    --interp, --interp -O2 and as C at -O2 (and every other one as C at
#    -O0 too).
# The C of steps 1 and 3 is compiled in one batch, $CC -std=c11 -Wall
# -Wextra -Wpedantic -Werror -O1, one translation unit per program (its
# main renamed by a #define in a two-line wrapper), four compiler processes
# in parallel, and linked with tests/harness.c, which then runs every case
# of steps 1 and 3 and compares the results in one process (starting a
# process per comparison would cost more than the tests themselves).
# BF2C_ONLY_GEN=1 (make gen-bf) runs step 3 alone.
set -u
. tools/dogfood_lib.sh

BF=$DOGFOOD_BIN
W=$DOGFOOD_WORK
ROOT=`pwd`
D=dogfood/bf2c/tests
CC=${CC:-cc}
N=${BF2C_GEN_N:-300}
SEED=${BF2C_GEN_SEED:-1}
STRICT="-std=c11 -Wall -Wextra -Wpedantic -Werror"
TAB=`printf '\t'`

mkdir -p "$W/tmp" "$W/batch" "$W/gen" "$W/c" || exit 1
TMPDIR=$W/tmp
export TMPDIR
: >"$W/empty"
: >"$W/cases"
nc=0

# case NAME DIR STDIN WANT-OUT WANT-ERR WANT-STATUS K [ARG...]: one line of
# the harness's list (fields separated by tabs; tests/harness.c)
case_() {
    line=$1
    shift
    for f in "$@"; do line="$line$TAB$f"; done
    printf '%s\n' "$line" >>"$W/cases"
}

# c_case NAME C-FILE DIR STDIN WANT-OUT WANT-ERR WANT-STATUS: the C program
# C-FILE (absolute) joins the batch as number $nc
c_case() {
    {
        echo "#define main bf_main_$nc"
        echo "#include \"$2\""
    } >"$W/batch/u$nc.c"
    case_ "$1" "$3" "$4" "$5" "$6" "$7" "$nc"
    nc=$((nc + 1))
}

# ---- 1. the hand-written programs ----------------------------------------
hand_written() {
    nprog=0
    for bf in $D/progs/*.bf; do
        base=${bf%.bf}
        name=`basename "$base"`
        nprog=$((nprog + 1))
        in=$W/empty
        [ -f "$base.in" ] && in=$ROOT/$base.in
        out=$W/empty
        [ -f "$base.out" ] && out=$ROOT/$base.out
        err=$W/empty
        [ -f "$base.err" ] && err=$ROOT/$base.err
        st=0
        [ -f "$base.exit" ] && st=`cat "$base.exit"`
        case_ "$name [interp]" "$ROOT" "$in" "$out" "$err" "$st" -1 "$BF" --interp "$bf"
        case_ "$name [interp -O2]" "$ROOT" "$in" "$out" "$err" "$st" -1 "$BF" --interp -O2 "$bf"
        case_ "$name [run]" "$ROOT" "$in" "$out" "$err" "$st" -1 "$BF" --run "$bf"
        if [ "$st" -ne 0 ] && ! grep -q 'tape pointer' "$err"; then
            # a compile error: the same message, and no C
            case_ "$name [emit -O0]" "$ROOT" "$in" "$W/empty" "$err" 1 -1 "$BF" -O0 -o "$W/c/$name.c" "$bf"
            continue
        fi
        for level in -O0 -O2; do
            if "$BF" $level -o "$W/c/$name$level.c" "$bf"; then
                c_case "$name [C $level]" "$W/c/$name$level.c" "$ROOT" "$in" "$out" "$err" "$st"
            else
                df_fail "$name [emit $level]" "bf2c failed"
            fi
        done
    done
    [ "$nprog" -ge 12 ] || df_fail progs "only $nprog hand-written programs (at least 12 expected)"
    echo "dogfood-bf2c: $nprog hand-written programs"
}

# ---- 2. the command line -------------------------------------------------
cli() {
    hello=$D/progs/hello.bf
    df_run "$W/cli.none" "$BF" </dev/null
    df_expect "no arguments" 2 "$W/empty" "$W/cli.none"
    grep -q '^usage: bf2c' "$W/cli.none.err" || df_fail "no arguments" "no usage text"
    for bad in "--bogus $hello" "-O3 $hello" "-o" "--run -o $W/x.c $hello" "--interp -o $W/x.c $hello" "$hello $hello" "''"; do
        eval "df_run \"\$W/cli.bad\" \"\$BF\" $bad </dev/null"
        df_expect "usage error: bf2c $bad" 2 "$W/empty" "$W/cli.bad"
        grep -q '^usage: bf2c' "$W/cli.bad.err" || df_fail "usage error: bf2c $bad" "no usage text"
    done
    df_run "$W/cli.help" "$BF" --help </dev/null
    df_expect "--help" 0 "$W/cli.help.out" "$W/cli.help"
    grep -q '^usage: bf2c' "$W/cli.help.out" || df_fail "--help" "no usage text"

    df_run "$W/cli.missing" "$BF" --interp "$W/missing.bf" </dev/null
    df_expect "missing file" 1 "$W/empty" "$W/cli.missing"
    grep -q "^bf2c: cannot read $W/missing.bf: " "$W/cli.missing.err" || df_fail "missing file" "message"

    df_run "$W/cli.stdout" "$BF" "$hello"
    df_run "$W/cli.dash" "$BF" -o - "$hello"
    df_run "$W/cli.file" "$BF" -O2 -o "$W/cli.hello.c" "$hello"
    df_run "$W/cli.again" "$BF" -o "$W/cli.hello2.c" "$hello"
    if cmp -s "$W/cli.stdout.out" "$W/cli.dash.out" && cmp -s "$W/cli.stdout.out" "$W/cli.hello.c" &&
        cmp -s "$W/cli.hello.c" "$W/cli.hello2.c" && [ -s "$W/cli.hello.c" ]; then
        df_pass
    else
        df_fail "-o FILE, -o - and stdout" "the C differs (or is empty)"
    fi
    df_run "$W/cli.unwritable" "$BF" -o "$W/no/such/dir/x.c" "$hello"
    if [ "$df_status" -eq 1 ] && grep -q "^bf2c: cannot write $W/no/such/dir/x.c: " "$W/cli.unwritable.err"; then
        df_pass
    else
        df_fail "-o into a missing directory" "status $df_status"
    fi

    # the idioms are optimised at -O2 and not at -O0
    if "$BF" -O2 "$D/progs/multiply.bf" >"$W/mult2.c" && "$BF" -O0 "$D/progs/multiply.bf" >"$W/mult0.c" &&
        "$BF" -O2 "$D/progs/scan.bf" >"$W/scan2.c" && "$BF" -O2 "$D/progs/wrap.bf" >"$W/wrap2.c" &&
        grep -q 'unsigned n = t\[p\];' "$W/mult2.c" && grep -q 'unsigned n = 256u - t\[p\];' "$W/mult2.c" &&
        grep -q '\] += 3u \* n;' "$W/mult2.c" && ! grep -q 'unsigned n' "$W/mult0.c" &&
        grep -q 'memchr' "$W/scan2.c" && grep -q 'while (t\[p\]) {' "$W/scan2.c" &&
        grep -q '^ *t\[p\] = 0;$' "$W/wrap2.c"; then
        df_pass
    else
        df_fail "-O2 idioms" "a multiply, scan or clear loop was not optimised"
    fi

    # $CC: several words, a failing compiler, a missing one
    df_run "$W/cli.ccwords" env CC="$CC -DBF2C_TEST_WORDS=1" "$BF" --run "$hello" </dev/null
    df_expect "CC with several words" 0 "$D/progs/hello.out" "$W/cli.ccwords"
    df_run "$W/cli.ccfalse" env CC=false "$BF" --run "$hello" </dev/null
    df_expect "CC=false" 1 "$W/empty" "$W/cli.ccfalse"
    grep -q "^bf2c: the C compiler failed: false" "$W/cli.ccfalse.err" || df_fail "CC=false" "message"
    df_run "$W/cli.ccmissing" env CC="$W/no-such-cc" "$BF" --run "$hello" </dev/null
    df_expect "CC missing" 1 "$W/empty" "$W/cli.ccmissing"
    grep -q "^bf2c: the C compiler failed: $W/no-such-cc" "$W/cli.ccmissing.err" || df_fail "CC missing" "message"
    # TMPDIR with a trailing slash; a run-time error inside --run -O1
    df_run "$W/cli.runerr" env TMPDIR="$W/tmp/" "$BF" --run -O1 "$D/progs/oob_right.bf" </dev/null
    df_expect "--run -O1 run-time error" 1 "$W/empty" "$W/cli.runerr"
    cmp -s "$W/cli.runerr.err" "$D/progs/oob_right.err" || df_fail "--run -O1 run-time error" "stderr"
    # a TMPDIR where no directory can be made: reported, nothing run
    df_run "$W/cli.notmp" env TMPDIR="$W/no/such/dir" "$BF" --run "$hello" </dev/null
    df_expect "--run with an unusable TMPDIR" 1 "$W/empty" "$W/cli.notmp"
    grep -q "^bf2c: cannot create a temporary directory in $W/no/such/dir: " "$W/cli.notmp.err" ||
        df_fail "--run with an unusable TMPDIR" "message"
    # a path holding `*/` and `/*` (M9 review: it once ended the comment at
    # the top of the C, which then did not compile)
    weird="$W/weird*/*dir"
    mkdir -p "$weird" && cp "$hello" "$weird/hello.bf" || exit 1
    df_run "$W/cli.weird" "$BF" --run "$weird/hello.bf" </dev/null
    df_expect "--run FILE in a directory named like a comment" 0 "$D/progs/hello.out" "$W/cli.weird"
    if "$BF" -o "$W/weird.c" "$weird/hello.bf" && $CC $STRICT -c -o "$W/weird.o" "$W/weird.c"; then
        df_pass
    else
        df_fail "-o FILE from a directory named like a comment" "the C does not compile"
    fi
}

# ---- 3. random programs --------------------------------------------------
generated() {
    if [ -z "${GEN_BF:-}" ] || [ ! -x "${GEN_BF:-}" ]; then
        echo "dogfood-bf2c: random programs skipped: GEN_BF (the gen_bf binary) is not set"
        return 0
    fi
    rm -rf "$W/gen"
    mkdir -p "$W/gen"
    if ! "$GEN_BF" --seed "$SEED" --count "$N" --out "$W/gen"; then
        df_fail gen_bf "the generator failed"
        return 0
    fi
    echo "dogfood-bf2c: $N random programs (gen_bf --seed $SEED)"
    # bf2c runs inside the directory: the expected messages name the bare
    # file, as the C emitted from there does
    cd "$W/gen" || exit 1
    for bf in p*.bf; do
        base=${bf%.bf}
        g=$W/gen/$base
        st=`cat "$base.exit"`
        case_ "$base [interp]" "$W/gen" "$g.in" "$g.out" "$g.err" "$st" -1 "$BF" --interp "$bf"
        case_ "$base [interp -O2]" "$W/gen" "$g.in" "$g.out" "$g.err" "$st" -1 "$BF" --interp -O2 "$bf"
        # the C at -O2 for every program, at -O0 for every other one
        levels=-O2
        case $base in *[13579]) levels="-O0 -O2" ;; esac
        for level in $levels; do
            if "$BF" $level -o "$base$level.c" "$bf"; then
                c_case "$base [C $level]" "$g$level.c" "$W/gen" "$g.in" "$g.out" "$g.err" "$st"
            else
                df_fail "$base [emit $level]" "bf2c failed"
            fi
        done
    done
    cd "$ROOT" || exit 1
}

# ---- the batch and the harness -------------------------------------------
batch() {
    echo "dogfood-bf2c: compiling $nc C programs ($CC $STRICT -O1) and running `wc -l <"$W/cases" | tr -d ' '` cases"
    {
        k=0
        while [ "$k" -lt "$nc" ]; do
            echo "int bf_main_$k(void);"
            k=$((k + 1))
        done
        echo "int (*const bf_programs[])(void) = {"
        k=0
        while [ "$k" -lt "$nc" ]; do
            echo "    bf_main_$k,"
            k=$((k + 1))
        done
        echo "    0"
        echo "};"
        echo "extern const int bf_program_count;"
        echo "const int bf_program_count = $nc;"
    } >"$W/batch/table.c"
    jobs=4
    j=0
    while [ "$j" -lt "$jobs" ]; do
        rm -rf "$W/batch/j$j"
        mkdir -p "$W/batch/j$j"
        files=
        k=$j
        while [ "$k" -lt "$nc" ]; do
            files="$files ../u$k.c"
            k=$((k + jobs))
        done
        if [ -n "$files" ]; then
            # shellcheck disable=SC2086
            (cd "$W/batch/j$j" && $CC $STRICT -O1 -c $files >../cc$j.log 2>&1; echo $? >../cc$j.status) &
        else
            echo 0 >"$W/batch/cc$j.status"
        fi
        j=$((j + 1))
    done
    wait
    objs=
    bad=0
    j=0
    while [ "$j" -lt "$jobs" ]; do
        if [ "`cat "$W/batch/cc$j.status"`" -ne 0 ]; then
            bad=1
            df_fail "batch compile $j" "the generated C is not clean under $STRICT:"
            head -n 30 "$W/batch/cc$j.log" | sed 's/^/  | /'
        fi
        j=$((j + 1))
    done
    if [ $bad -eq 0 ]; then
        objs=`ls "$W"/batch/j*/u*.o 2>/dev/null`
    else
        # an empty table: the interpreter cases still run, the C ones fail
        echo "int (*const bf_programs[])(void) = {0}; const int bf_program_count = 0;" >"$W/batch/table.c"
    fi
    # shellcheck disable=SC2086
    if ! $CC $STRICT -O1 -o "$W/batch/harness" "$D/harness.c" "$W/batch/table.c" $objs >"$W/batch/link.log" 2>&1; then
        # an empty table, so the interpreter cases still run
        echo "int (*const bf_programs[])(void) = {0}; const int bf_program_count = 0;" >"$W/batch/table.c"
        df_fail "batch link" "failed:"
        head -n 30 "$W/batch/link.log" | sed 's/^/  | /'
        $CC $STRICT -O1 -o "$W/batch/harness" "$D/harness.c" "$W/batch/table.c" || {
            df_fail harness "does not build"
            return 0
        }
    fi
    if "$W/batch/harness" "$W/cases"; then df_pass; else df_fail harness "failed cases (above)"; fi
}

if [ "${BF2C_ONLY_GEN:-}" != 1 ]; then
    hand_written
    cli
fi
generated
batch
if [ "${BF2C_ONLY_GEN:-}" != 1 ] && [ -n "`ls -A "$W/tmp"`" ]; then
    df_fail "--run" "temporary files left in \$TMPDIR: `ls -A "$W/tmp" | head -n 5 | tr '\n' ' '`"
fi
df_summary "dogfood-bf2c"
