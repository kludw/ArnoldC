#!/bin/sh
# check_debugger.sh - debuggers see ArnoldC source lines (M8, decision (k);
# REWRITE_PLAN.md §8 M8 "a scripted gdb check of #line on Linux").
#
#   ARNOLDC=./arnoldc CC=cc sh tests/debug/check_debugger.sh
#
# Builds a small two-function program with `arnoldc -g` in a scratch
# directory, then:
#   (a) gdb, when installed: `gdb -batch` breaks at prog.arnoldc:3 (inside
#       inner), runs, and checks that the stop location is prog.arnoldc:3,
#       that `bt` shows inner at prog.arnoldc:3 called from outer at
#       prog.arnoldc:7 (two nested ArnoldC functions), and that
#       `info locals` / `print` show the local `doubled` (C name v_doubled)
#       as 40;
#   (b) lldb, when installed: the same through `lldb --batch`;
#   (c) always: the DWARF line table maps the program's statements to
#       prog.arnoldc lines (2, 3, 7, 8 and 12) and to no line past the end
#       of the file: readelf / objdump decodedline on Linux, dwarfdump
#       --debug-line on the dSYM on macOS;
#   (d) with gdb and with lldb (no process needed): a breakpoint on the
#       first statement of IT'S SHOWTIME (line 12) has exactly ONE location
#       (review fix: the multi-line C main wrapper counted up from the IT'S
#       SHOWTIME line and claimed line 12 too, so the first stop was in C
#       main before any ArnoldC code ran).
# A debugger that is missing, or that cannot run the program here (no
# ptrace in a container, a sandbox without debugserver rights), is skipped
# with the reason, unless it is named in CHECK_DEBUGGER_REQUIRE (a space
# separated list of gdb, lldb, lines; CI sets gdb on Linux), which turns
# the skip into a failure. Exit status 0 when every check that ran passed.
#
# The program is not an .arnoldc file in tests/ (the runner would run it as
# a test): it is written by this script.

ARNOLDC=${ARNOLDC:-./arnoldc}
CC=${CC:-cc}
export CC
REQUIRE=${CHECK_DEBUGGER_REQUIRE:-}
# a debugger session is killed after this many seconds
DBG_TIMEOUT=${DBG_TIMEOUT:-120}

case "$ARNOLDC" in
/*) ;;
*) ARNOLDC=$(pwd)/$ARNOLDC ;;
esac
if [ ! -x "$ARNOLDC" ]; then
    echo "check_debugger: no compiler at $ARNOLDC (build it first: make)"
    exit 1
fi

tmp=$(mktemp -d "${TMPDIR:-/tmp}/arnoldc-debug.XXXXXX") || exit 1
trap 'rm -r "$tmp"' EXIT
trap 'exit 1' HUP INT TERM

fails=0
passes=0
skips=0
pass() {
    passes=$((passes + 1))
    echo "check_debugger: PASS $1"
}
fail() {
    fails=$((fails + 1))
    echo "check_debugger: FAIL $1"
    if [ -n "$2" ] && [ -f "$2" ]; then sed 's/^/  | /' "$2"; fi
}
required() {
    case " $REQUIRE " in *" $1 "*) return 0 ;; esac
    return 1
}
skip() { # skip NAME REASON
    if required "$1"; then
        fail "$1: required (CHECK_DEBUGGER_REQUIRE) but skipped: $2"
    else
        skips=$((skips + 1))
        echo "check_debugger: SKIP $1: $2"
    fi
}

# Run "$@" with output to $out, killed after DBG_TIMEOUT seconds; sets $st.
run_limited() {
    out=$1
    shift
    "$@" >"$out" 2>&1 &
    pid=$!
    n=0
    while kill -0 "$pid" 2>/dev/null; do
        if [ "$n" -ge "$DBG_TIMEOUT" ]; then
            kill -9 "$pid" 2>/dev/null
            echo "check_debugger: killed after ${DBG_TIMEOUT}s" >>"$out"
            break
        fi
        sleep 1
        n=$((n + 1))
    done
    wait "$pid"
    st=$?
}

cd "$tmp" || exit 1
cat >prog.arnoldc <<'EOF'
LISTEN TO ME VERY CAREFULLY inner(n: i32) GIVE THESE PEOPLE AIR i32
    HEY CHRISTMAS TREE doubled: i32 YOU SET US UP n YOU'RE FIRED 2
    I'LL BE BACK doubled GET UP 1
HASTA LA VISTA, BABY

LISTEN TO ME VERY CAREFULLY outer(n: i32) GIVE THESE PEOPLE AIR i32
    HEY CHRISTMAS TREE total: i32 YOU SET US UP inner(n) GET UP 100
    I'LL BE BACK total
HASTA LA VISTA, BABY

IT'S SHOWTIME
    TALK TO THE HAND outer(20)
YOU HAVE BEEN TERMINATED
EOF
STMT_LINES="2 3 7 8 12"
LAST_LINE=13

if ! "$ARNOLDC" -g -o prog prog.arnoldc >build.log 2>&1; then
    fail "arnoldc -g -o prog prog.arnoldc" build.log
    exit 1
fi
if [ "$(./prog)" != "141" ]; then
    fail "the program prints 141"
    exit 1
fi
pass "arnoldc -g builds the program"

# ---- (a) gdb (gdb prints the source's absolute path, lldb its basename) -----------------------------------------------------------------------
check_bt() { # check_bt NAME LOG STOPPATTERN
    if ! grep -q "$3" "$2"; then
        fail "$1: stops at prog.arnoldc:3" "$2"
        return
    fi
    pass "$1: stops at prog.arnoldc:3"
    if grep "5inner" "$2" | grep -q "prog\.arnoldc:3" && grep "5outer" "$2" | grep -q "prog\.arnoldc:7"; then
        pass "$1: bt shows inner (prog.arnoldc:3) called from outer (prog.arnoldc:7)"
    else
        fail "$1: bt shows inner (prog.arnoldc:3) called from outer (prog.arnoldc:7)" "$2"
    fi
}

if command -v gdb >/dev/null 2>&1; then
    run_limited gdb.log gdb -nx -batch \
        -iex 'set debuginfod enabled off' -iex 'set pagination off' \
        -ex 'break prog.arnoldc:3' -ex run -ex bt -ex 'info locals' -ex 'print v_doubled' -ex 'print v_n' \
        -ex kill ./prog
    if grep -q -e 'ptrace: Operation not permitted' -e "Couldn't get registers" -e 'Could not trace the inferior' \
        -e 'Cannot create process' gdb.log; then
        skip gdb "gdb cannot run the program here: $(grep -m1 -e ptrace -e registers -e trace -e 'Cannot create' gdb.log)"
    elif ! grep -q '^Breakpoint 1, ' gdb.log; then
        fail "gdb: stops at prog.arnoldc:3 (the breakpoint was never hit)" gdb.log
    else
        check_bt gdb gdb.log 'Breakpoint 1, .*5inner.* at [^ ]*prog\.arnoldc:3'
        if grep -q 'v_doubled = 40' gdb.log && grep -q '^\$1 = 40' gdb.log && grep -q '^\$2 = 20' gdb.log; then
            pass "gdb: info locals / print show doubled = 40 (v_doubled) and n = 20 (v_n)"
        else
            fail "gdb: info locals / print show doubled = 40 (v_doubled) and n = 20 (v_n)" gdb.log
        fi
    fi
else
    skip gdb "gdb is not installed"
fi

# ---- (b) lldb ----------------------------------------------------------------------
if command -v lldb >/dev/null 2>&1; then
    run_limited lldb.log lldb --no-lldbinit --batch \
        -o 'breakpoint set --file prog.arnoldc --line 3' -o run -o bt -o 'frame variable' \
        -o 'print v_doubled' -o kill -- ./prog
    if grep -q -e 'process launch failed' -e 'attach failed' -e 'Not allowed to attach' -e 'debugserver' \
        -e 'killed after' lldb.log && ! grep -q 'stop reason = breakpoint' lldb.log; then
        skip lldb "lldb cannot run the program here: $(grep -m1 -e 'launch failed' -e attach -e debugserver -e killed lldb.log)"
    elif ! grep -q 'stop reason = breakpoint' lldb.log; then
        fail "lldb: stops at prog.arnoldc:3 (the breakpoint was never hit)" lldb.log
    else
        check_bt lldb lldb.log 'frame #0: .*5inner.* at prog\.arnoldc:3'
        if grep -q 'v_doubled = 40' lldb.log; then
            pass "lldb: frame variable / print show doubled = 40 (v_doubled)"
        else
            fail "lldb: frame variable / print show doubled = 40 (v_doubled)" lldb.log
        fi
    fi
else
    skip lldb "lldb is not installed"
fi

# ---- (c) the DWARF line table ------------------------------------------------------
# Prints the line numbers the line table attributes to prog.arnoldc.
lines_of() {
    if [ -d prog.dSYM ] && command -v dwarfdump >/dev/null 2>&1; then
        tool="dwarfdump --debug-line prog.dSYM"
        dwarfdump --debug-line prog.dSYM >lines.log 2>&1 || return 1
        # per table: file_names[ i] name: "..." then rows
        # "0xADDR LINE COLUMN FILE ..."
        awk '
            /^debug_line\[/ { tbl++ }
            /^file_names\[/ { idx = $0; sub(/^file_names\[ */, "", idx); sub(/\].*/, "", idx) }
            /^ *name: / { nm = $0; sub(/^ *name: *"?/, "", nm); sub(/"$/, "", nm); file[tbl "," idx] = nm }
            /^0x[0-9a-fA-F]+ / { f = file[tbl "," $4]; if (f ~ /(^|\/)prog\.arnoldc$/) print $2 }
        ' lines.log
    elif command -v readelf >/dev/null 2>&1; then
        tool="readelf --debug-dump=decodedline prog"
        readelf -W --debug-dump=decodedline prog >lines.log 2>&1 || return 1
        awk '$1 ~ /(^|\/)prog\.arnoldc$/ && $2 ~ /^[0-9]+$/ { print $2 }' lines.log
    elif command -v objdump >/dev/null 2>&1 && objdump --dwarf=decodedline prog >lines.log 2>&1; then
        tool="objdump --dwarf=decodedline prog"
        awk '$1 ~ /(^|\/)prog\.arnoldc$/ && $2 ~ /^[0-9]+$/ { print $2 }' lines.log
    else
        return 2
    fi
}

tool=
lines_of >found.txt
lst=$?
if [ $lst -eq 2 ]; then
    if [ "$(uname)" = Darwin ] && [ ! -d prog.dSYM ] && command -v dsymutil >/dev/null 2>&1; then
        fail "lines: arnoldc -g wrote no prog.dSYM although dsymutil is installed" build.log
    elif [ "$(uname)" = Darwin ] && [ ! -d prog.dSYM ]; then
        skip lines "no prog.dSYM (dsymutil is not installed: W0628)"
    else
        skip lines "no line-table tool (dwarfdump, readelf or objdump)"
    fi
elif [ $lst -ne 0 ]; then
    fail "lines: $tool" lines.log
else
    missing=
    for l in $STMT_LINES; do
        grep -qx "$l" found.txt || missing="$missing $l"
    done
    past=$(awk -v last="$LAST_LINE" '$1 + 0 > last + 0' found.txt | sort -un | tr '\n' ' ')
    if [ ! -s found.txt ]; then
        fail "lines: $tool lists no prog.arnoldc rows" lines.log
    elif [ -n "$missing" ]; then
        fail "lines: $tool maps statements to prog.arnoldc lines $STMT_LINES (missing:$missing)" lines.log
    elif [ -n "$past" ]; then
        fail "lines: $tool maps code to prog.arnoldc lines past its end ($LAST_LINE lines): $past" lines.log
    else
        pass "lines: $tool maps statements to prog.arnoldc lines $STMT_LINES, none past line $LAST_LINE"
    fi
fi

# ---- (d) one location for the first statement of IT'S SHOWTIME ---------------------
if command -v gdb >/dev/null 2>&1; then
    run_limited gdb-main.log gdb -nx -batch -iex 'set debuginfod enabled off' -ex 'break prog.arnoldc:12' ./prog
    if grep -q 'locations)' gdb-main.log; then
        fail "gdb: break prog.arnoldc:12 has one location (C main claims the line too)" gdb-main.log
    elif grep -q 'file [^ ,]*prog\.arnoldc, line 12\.' gdb-main.log; then
        pass "gdb: break prog.arnoldc:12 has one location"
    else
        fail "gdb: break prog.arnoldc:12 has one location (unexpected output)" gdb-main.log
    fi
fi
if command -v lldb >/dev/null 2>&1; then
    run_limited lldb-main.log lldb --no-lldbinit --batch -o 'breakpoint set --file prog.arnoldc --line 12' -- ./prog
    if grep -q 'Breakpoint 1: [0-9]* locations' lldb-main.log; then
        fail "lldb: breakpoint on prog.arnoldc:12 has one location (C main claims the line too)" lldb-main.log
    elif grep -q 'Breakpoint 1: where = .*a__showtime.* at prog\.arnoldc:12' lldb-main.log; then
        pass "lldb: breakpoint on prog.arnoldc:12 has one location, in IT'S SHOWTIME"
    elif grep -q -e 'error:' -e 'killed after' lldb-main.log; then
        skip lldb "lldb cannot load the program here: $(grep -m1 -e error: -e killed lldb-main.log)"
    else
        fail "lldb: breakpoint on prog.arnoldc:12 has one location (unexpected output)" lldb-main.log
    fi
fi

echo "check_debugger: $passes passed, $fails failed, $skips skipped"
test $fails -eq 0
