#!/bin/sh
# run.sh - the dogfood/json test driver (M9 decision (d2); see
# dogfood/json/README.md "Tests"). Run by `make dogfood-json` from the
# repository root with DOGFOOD_BIN (the json binary), DOGFOOD_WORK (a fresh
# scratch directory), DOGFOOD_SAN and CC set (mk/m9-tests.mk,
# tools/dogfood_lib.sh). POSIX sh; python3 is optional.
#
#   1. accept/y_*.json (valid JSON, hand-written in the spirit of
#      JSONTestSuite): every case is valid and silent with --check (read
#      from stdin as "-"); its four layouts - pretty (the default --indent
#      4), compact, sorted2 (--sort-keys --indent 2) and indent0 (--indent
#      0) - match the goldens golden/{pretty,compact,sorted2,indent0}.txt
#      (one "== CASE" section per case); the printer is idempotent
#      (pretty(pretty(x)) == pretty(x), the same for compact and sorted2)
#      and the layouts round-trip through each other (compact(pretty(x)) ==
#      compact(x), pretty(compact(x)) == pretty(x), compact(indent0(x)) ==
#      compact(x), the last read from stdin without FILE).
#   2. reject/n_*.json (invalid JSON): status 1, nothing on stdout and one
#      line "FILE:LINE:COL: error: MESSAGE" on stderr, the same with
#      --check; the lines of all cases make golden/reject.txt.
#   3. the command line: options, usage errors (status 2), unreadable
#      files (status 1), errors on stdin, and the goldens cli/*.out.
#   4. with python3 (3.9 or later; skipped otherwise): a differential check
#      against Python's json.tool (`--no-ensure-ascii`; also with
#      --sort-keys --indent 2, --compact and --indent 0), byte for byte, on
#      every accept case except those of pydiff.skip (numbers Python
#      normalises, duplicate keys it merges); and on every accept case,
#      Python reads each of json's outputs back as the value it reads from
#      the input.
#   5. big input: gen_big.awk writes a 5 MiB document in the form `json
#      --compact` prints; json must reproduce it byte for byte, directly and
#      through the pretty layout, sort it idempotently, and parse plus
#      pretty-print it in under $JSON_BIG_LIMIT seconds (default 2; not
#      enforced under sanitizers).
#
# Regenerate the goldens after a deliberate change of the output with
#   JSON_UPDATE_GOLDENS=1 make dogfood-json
# and review the diff.
set -u
. tools/dogfood_lib.sh

LC_ALL=C
export LC_ALL
T=dogfood/json/tests
W=$DOGFOOD_WORK
J=$DOGFOOD_BIN
UPDATE=${JSON_UPDATE_GOLDENS:-}
BIG_LIMIT=${JSON_BIG_LIMIT:-2.0}

# Every accept and reject case, and every golden, is ONE counted case made
# of several checks: `same` and `ok` report a failing check at once (and
# set bad=1); case_done counts the case as passed when none failed. (A
# df_pass per check would cost a process each: df_pass runs expr.)
nchecks=0
bad=0
case_done() {
    [ "$bad" -eq 0 ] && df_pass
    bad=0
}

# same NAME FILE1 FILE2: the files are identical
same() {
    nchecks=$((nchecks + 1))
    cmp -s "$2" "$3" && return 0
    bad=1
    df_fail "$1" "$2 and $3 differ"
    diff "$2" "$3" | head -n 10 | sed 's/^/  | /'
    return 1
}

# ok NAME PREFIX CMD...: df_run that must exit 0 with an empty stderr
ok() {
    ok_name=$1
    shift
    nchecks=$((nchecks + 1))
    df_run "$@"
    if [ "$df_status" -ne 0 ] || [ -s "$1.err" ]; then
        bad=1
        [ "$df_status" -eq 99 ] && return 1
        df_fail "$ok_name" "exit status $df_status (expected 0)"
        sed 's/^/  | /' "$1.err" | head -n 5
        return 1
    fi
    return 0
}

# golden NAME: compare (or with JSON_UPDATE_GOLDENS=1 rewrite) a golden
golden() {
    if [ -n "$UPDATE" ]; then
        mkdir -p "$T/golden"
        cp "$W/$1" "$T/golden/$1"
        echo "dogfood-json: wrote $T/golden/$1"
    fi
    same "golden/$1" "$T/golden/$1" "$W/$1"
    case_done
}

# sections GOLDEN SUFFIX: the golden of one layout, the outputs $W/acc/
# CASE.SUFFIX of the accept cases in order, each as a section "== CASE.json"
# (one awk instead of a cat per case). The cases of NO_GOLDEN are left out:
# their indented layouts are a megabyte of indentation; their bytes are
# checked by the idempotency, round-trip and Python checks instead.
NO_GOLDEN=" y_deep_arrays_512.json "
sections() {
    s_files=
    for s_f in "$T"/accept/y_*.json; do
        s_b=${s_f##*/}
        case $NO_GOLDEN in *" $s_b "*) continue ;; esac
        s_files="$s_files $W/acc/${s_b%.json}.$2.out"
    done
    # shellcheck disable=SC2086
    awk -v sfx=".$2.out" '
        FNR == 1 { n = FILENAME; sub(/.*\//, "", n); print "== " substr(n, 1, length(n) - length(sfx)) ".json" }
        { print }' $s_files >"$W/$1"
}

# ---- 1. accept cases ---------------------------------------------------------
# Each case: valid and silent with --check (read from stdin as "-"); the
# four layouts (pretty: the default --indent 4, compact, sorted2: --sort-keys
# --indent 2, indent0: --indent 0) go to the goldens; then idempotency
# (pretty, compact, sorted2 of their own output) and round trips (compact
# of pretty and of indent0, read from stdin without FILE; pretty of compact).
mkdir -p "$W/acc"
naccept=0
for f in "$T"/accept/y_*.json; do
    b=${f##*/}
    o=$W/acc/${b%.json}
    naccept=$((naccept + 1))
    if ok "$b --check -" "$o.check" "$J" --check - <"$f" && [ -s "$o.check.out" ]; then
        bad=1
        df_fail "$b --check" "printed something"
    fi
    if ok "$b" "$o.p" "$J" "$f" &&
        ok "$b --compact" "$o.c" "$J" --compact "$f" &&
        ok "$b --sort-keys --indent 2" "$o.s" "$J" --sort-keys --indent 2 "$f" &&
        ok "$b --indent 0" "$o.z" "$J" --indent 0 "$f"; then
        ok "$b pretty twice" "$o.pp" "$J" "$o.p.out" &&
            same "$b: pretty(pretty(x)) == pretty(x)" "$o.p.out" "$o.pp.out"
        ok "$b compact twice" "$o.cc" "$J" --compact "$o.c.out" &&
            same "$b: compact(compact(x)) == compact(x)" "$o.c.out" "$o.cc.out"
        ok "$b sorted twice" "$o.ss" "$J" --sort-keys --indent 2 "$o.s.out" &&
            same "$b: sorted2(sorted2(x)) == sorted2(x)" "$o.s.out" "$o.ss.out"
        ok "$b compact of pretty" "$o.pc" "$J" --compact "$o.p.out" &&
            same "$b: compact(pretty(x)) == compact(x)" "$o.c.out" "$o.pc.out"
        ok "$b pretty of compact" "$o.cp" "$J" "$o.c.out" &&
            same "$b: pretty(compact(x)) == pretty(x)" "$o.p.out" "$o.cp.out"
        ok "$b compact of indent 0, stdin" "$o.zc" "$J" --compact <"$o.z.out" &&
            same "$b: compact(indent0(x)) == compact(x)" "$o.c.out" "$o.zc.out"
    fi
    case_done
done
sections pretty.txt p
sections compact.txt c
sections sorted2.txt s
sections indent0.txt z
golden pretty.txt
golden compact.txt
golden sorted2.txt
golden indent0.txt

# ---- 2. reject cases ---------------------------------------------------------
mkdir -p "$W/rej"
: >"$W/reject.txt"
nreject=0
for f in "$T"/reject/n_*.json; do
    b=${f##*/}
    o=$W/rej/${b%.json}
    nreject=$((nreject + 1))
    nchecks=$((nchecks + 2))
    df_run "$o" "$J" "$f"
    [ "$df_status" -eq 99 ] && continue
    msg=
    more=
    { IFS= read -r msg; IFS= read -r more && more=1; } <"$o.err"
    printf '%s\n' "$msg" >>"$W/reject.txt"
    if [ "$df_status" -ne 1 ]; then
        df_fail "$b" "exit status $df_status, expected 1"
    elif [ -s "$o.out" ]; then
        df_fail "$b" "printed something on stdout"
    elif [ -z "$msg" ] || [ -n "$more" ]; then
        df_fail "$b" "expected exactly one line on stderr"
        sed 's/^/  | /' "$o.err" | head -n 5
    else
        # the same with --check
        df_run "$o.check" "$J" --check "$f"
        [ "$df_status" -eq 99 ] && continue
        cmsg=
        { IFS= read -r cmsg; IFS= read -r more && more=1; } <"$o.check.err"
        if [ "$df_status" -eq 1 ] && [ ! -s "$o.check.out" ] && [ "$cmsg" = "$msg" ] && [ -z "$more" ]; then
            df_pass
        else
            df_fail "$b --check" "status $df_status, or output differs from the run without --check"
        fi
    fi
done
golden reject.txt
echo "dogfood-json: $naccept accept and $nreject reject cases"

# ---- 3. the command line -----------------------------------------------------
mkdir -p "$W/cli"
U='usage: json [--indent N | --compact] [--sort-keys] [--check] [FILE|-]'

# usage NAME STATUS FIRST-STDERR-LINE CMD...: an error with that first line
usage() {
    u_name=$1
    u_status=$2
    u_line=$3
    shift 3
    nchecks=$((nchecks + 1))
    df_run "$W/cli/$u_name" "$@" </dev/null
    [ "$df_status" -eq 99 ] && return 0
    if [ "$df_status" -ne "$u_status" ]; then
        df_fail "cli $u_name" "exit status $df_status, expected $u_status"
    elif [ -s "$W/cli/$u_name.out" ]; then
        df_fail "cli $u_name" "printed something on stdout"
    elif [ "$(sed -n 1p "$W/cli/$u_name.err")" != "$u_line" ]; then
        df_fail "cli $u_name" "stderr starts with:"
        sed 's/^/  | /' "$W/cli/$u_name.err" | head -n 3
        echo "  expected: $u_line"
    elif [ "$u_status" -eq 2 ] && [ "$(sed -n 2p "$W/cli/$u_name.err")" != "$U" ]; then
        df_fail "cli $u_name" "the usage line does not follow the error"
    else
        df_pass
    fi
}

usage unknown_option 2 'json: unknown option --pretty' "$J" --pretty
usage unknown_short 2 'json: unknown option -x' "$J" -x "$T/accept/y_lit_null.json"
usage indent_missing 2 'json: --indent needs a number' "$J" --indent
usage indent_word 2 'json: --indent takes a number of spaces from 0 to 64, not four' "$J" --indent four
usage indent_negative 2 'json: --indent takes a number of spaces from 0 to 64, not -1' "$J" --indent -1
usage indent_too_big 2 'json: --indent takes a number of spaces from 0 to 64, not 65' "$J" --indent 65
usage indent_and_compact 2 'json: --indent and --compact cannot be combined' "$J" --compact --indent 2
usage two_files 2 "json: only one FILE may be given; extra argument $T/accept/y_lit_true.json" \
    "$J" "$T/accept/y_lit_null.json" "$T/accept/y_lit_true.json"
usage missing_file 1 "json: $T/no_such_file.json: No such file or directory" "$J" "$T/no_such_file.json"
usage missing_file_check 1 "json: $T/no_such_file.json: No such file or directory" "$J" --check "$T/no_such_file.json"
usage stdin_error 1 "<stdin>:1:4: error: trailing comma before ']'" sh -c 'printf "[1,]" | "$1"' sh "$J"
usage stdin_dash_error 1 "<stdin>:2:1: error: unexpected end of input: expected a JSON value" \
    sh -c 'printf "\n" | "$1" --check -' sh "$J"
df_run "$W/cli/directory" "$J" "$T"
case `cat "$W/cli/directory.err"` in
"json: $T: "?*) [ "$df_status" -eq 1 ] && df_pass || df_fail "cli directory" "exit status $df_status, expected 1" ;;
*) df_fail "cli directory" "unexpected message: `cat "$W/cli/directory.err"`" ;;
esac

# expect NAME GOLDEN CMD...: status 0, stdout = cli/GOLDEN
expect() {
    e_name=$1
    e_golden=$2
    shift 2
    nchecks=$((nchecks + 1))
    df_run "$W/cli/$e_name" "$@"
    df_expect "cli $e_name" 0 "$T/cli/$e_golden" "$W/cli/$e_name"
}
printf '%s\n' "$U" >"$W/cli/usage.expected"
df_run "$W/cli/help" "$J" --help
df_expect "cli --help" 0 "$W/cli/usage.expected" "$W/cli/help"
df_run "$W/cli/h" "$J" -h --bogus
df_expect "cli -h" 0 "$W/cli/usage.expected" "$W/cli/h"
expect indent1_sorted indent1_sorted.out "$J" --indent 1 --sort-keys "$T/accept/y_doc_config.json"
expect options_after_file indent1_sorted.out "$J" "$T/accept/y_doc_config.json" --sort-keys --indent 1
expect indent8 indent8.out "$J" --indent 8 "$T/accept/y_doc_terminator.json"
expect indent_last_wins indent8.out "$J" --indent 3 --indent 8 "$T/accept/y_doc_terminator.json"
expect compact_sorted compact_sorted.out "$J" --sort-keys --compact "$T/accept/y_obj_keys_unicode_order.json"
expect double_dash compact_sorted.out "$J" --sort-keys --compact -- "$T/accept/y_obj_keys_unicode_order.json"
expect check_and_print_nothing empty.out "$J" --check --sort-keys --compact "$T/accept/y_doc_geo.json"

# ---- 4. differential check against python3 -m json.tool ----------------------
if ! command -v python3 >/dev/null 2>&1; then
    echo "dogfood-json: skipped: no python3 (differential check against json.tool)"
elif ! python3 -I -m json.tool --help 2>/dev/null | grep -q -e --no-ensure-ascii; then
    echo "dogfood-json: skipped: python3 json.tool has no --no-ensure-ascii (needs 3.9 or later)"
else
    mkdir -p "$W/py"
    skip=" "`sed -e 's/#.*//' "$T/pydiff.skip" | awk 'NF { printf "%s ", $1 }'`
    list=
    for f in "$T"/accept/y_*.json; do
        case $skip in
        *" ${f##*/} "*) ;;
        *) list="$list $f" ;;
        esac
    done
    # json.tool's own main(), once per case and layout, in ONE process (a
    # python3 start per case would take most of the time)
    # shellcheck disable=SC2086
    python3 -I - "$W/py" $list <<'EOF' || df_fail "json.tool" "python3 failed"
import sys
import json.tool
outdir = sys.argv[1]
for path in sys.argv[2:]:
    name = path.rsplit('/', 1)[-1]
    for tag, flags in (('p', []), ('s', ['--sort-keys', '--indent', '2']), ('c', ['--compact']), ('z', ['--indent', '0'])):
        sys.argv = ['json.tool', '--no-ensure-ascii'] + flags + [path, '%s/%s.%s' % (outdir, name, tag)]
        try:
            json.tool.main()
        except SystemExit as e:
            if e.code not in (None, 0):
                print('json.tool failed on %s: %s' % (path, e), file=sys.stderr)
EOF
    npy=0
    for f in $list; do
        b=${f##*/}
        o=$W/acc/${b%.json}
        same "$b: python json.tool" "$W/py/$b.p" "$o.p.out"
        same "$b: python json.tool --sort-keys --indent 2" "$W/py/$b.s" "$o.s.out"
        same "$b: python json.tool --compact" "$W/py/$b.c" "$o.c.out"
        same "$b: python json.tool --indent 0" "$W/py/$b.z" "$o.z.out"
        case_done
        npy=$((npy + 1))
    done
    # every accept case: Python reads each of our outputs as the value it
    # reads from the input
    for f in "$T"/accept/y_*.json; do
        o=$W/acc/${f##*/}
        o=${o%.json}
        printf '%s\t%s.p.out\n%s\t%s.c.out\n%s\t%s.s.out\n' "$f" "$o" "$f" "$o" "$f" "$o"
    done >"$W/py/pairs"
    python3 -I - >"$W/py/same" 2>&1 3<"$W/py/pairs" <<'EOF'
import json, os
with os.fdopen(3) as pairs:
    for line in pairs:
        src, out = line.rstrip('\n').split('\t')
        try:
            with open(src, encoding='utf-8') as f:
                a = json.load(f)
            with open(out, encoding='utf-8') as f:
                b = json.load(f)
            print('ok' if a == b else 'DIFFERENT %s %s' % (src, out))
        except Exception as e:
            print('ERROR %s %s: %s' % (src, out, e))
EOF
    nvalue=0
    while read -r verdict rest; do
        nvalue=$((nvalue + 1))
        [ "$verdict" = ok ] && continue
        bad=1
        df_fail "python json.load" "$verdict $rest"
    done <"$W/py/same"
    [ "$nvalue" -gt 0 ] || { bad=1; df_fail "python json.load" "no results"; }
    nchecks=$((nchecks + nvalue))
    case_done
    echo "dogfood-json: python3 differential: $npy cases byte for byte in 4 layouts, $nvalue outputs read back by value"
fi

# ---- 5. big input --------------------------------------------------------------
# CC may be several words (ccache cc), as in tools/dogfood.sh
# shellcheck disable=SC2086
${CC:-cc} -O2 -o "$W/elapsed" "$T/elapsed.c" || { bad=1; df_fail "elapsed.c" "does not compile"; }
awk -v n=16000 -f "$T/gen_big.awk" >"$W/big.json"
size=`wc -c <"$W/big.json" | tr -d ' '`
if [ "$size" -lt 5242880 ]; then
    bad=1
    df_fail "big input" "only $size bytes"
fi
if [ -x "$W/elapsed" ] && ok "big" "$W/big.p" "$W/elapsed" "$W/big.p.time" "$J" "$W/big.json"; then
    t=`cat "$W/big.p.time"`
    echo "dogfood-json: parse + pretty-print of $size bytes: ${t}s (limit ${BIG_LIMIT}s)"
    if [ -n "$DOGFOOD_SAN" ]; then
        echo "dogfood-json: time limit not enforced under sanitizers ($DOGFOOD_SAN)"
    elif awk -v t="$t" -v l="$BIG_LIMIT" 'BEGIN { exit !(t + 0 > l + 0) }'; then
        bad=1
        df_fail "big input" "took ${t}s, over the ${BIG_LIMIT}s limit"
    fi
    ok "big compact of pretty" "$W/big.pc" "$J" --compact "$W/big.p.out" &&
        same "big: compact(pretty(x)) == x" "$W/big.json" "$W/big.pc.out"
fi
ok "big --compact" "$W/big.c" "$J" --compact "$W/big.json" && same "big: compact(x) == x" "$W/big.json" "$W/big.c.out"
ok "big --check" "$W/big.k" "$J" --check "$W/big.json"
ok "big --sort-keys" "$W/big.s" "$J" --sort-keys "$W/big.json" &&
    ok "big --sort-keys twice" "$W/big.ss" "$J" --sort-keys "$W/big.s.out" &&
    same "big: sorted(sorted(x)) == sorted(x)" "$W/big.s.out" "$W/big.ss.out"
case_done

echo "dogfood-json: $nchecks checks"
df_summary "dogfood-json"
