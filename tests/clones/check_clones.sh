#!/bin/sh
# check_clones.sh - the M7 exit criterion "wc, cat and grep-lite clones
# written in ArnoldC match the system tools on test files" (decision (j);
# `make test-clones`).
#
# usage: check_clones.sh ARNOLDC OUTDIR [ARNOLDC FLAGS...]
#
# Builds examples/{cat,wc,grep_lite}.arnoldc with ARNOLDC (default flags
# -O2), writes the test files with make_data.sh, then compares against the
# SYSTEM tools (BSD on macOS, GNU coreutils / grep on Linux), everything
# under LC_ALL=C:
#   cat       byte-identical stdout and the same exit status, file by file,
#             all files at once, stdin (none and "-"), a missing file in the
#             middle, a leading "--", stdin that cannot be read (a
#             directory: status 1) (stderr not compared: the messages
#             differ);
#   grep_lite byte-identical stdout and the same exit status as `grep -F`
#             with the same flags, for every pattern x flag set over every
#             NUL-free file alone and over several files at once (the
#             "NAME:" prefixes), stdin, a missing file (status 2), no match
#             (status 1), the empty pattern (except -vc with it: GNU grep
#             prints nothing there), PATTERNs of several "\n"-separated
#             non-empty strings, stdin that cannot be read (status 2);
#   wc        the same NUMBERS (whitespace-normalised: BSD wc pads each
#             count to 8 columns, GNU wc to a common width) per file, for
#             all files with the total line, for -l / -w / -c / -lw / -wc,
#             and stdin (also unreadable stdin: status 1); the same exit
#             status (GNU wc runs with POSIXLY_CORRECT=1, see WC below).
# Exit status 0 iff every comparison matched (failures are listed with a
# diff excerpt).
set -u
ARNOLDC=$1
OUT=$2
shift 2
FLAGS=${*:--O2}
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
LC_ALL=C
export LC_ALL
GREP=$(command -v grep)
# GNU wc (coreutils 9) also splits words at the byte 0xA0 (a no-break space)
# unless POSIXLY_CORRECT is set; the clone follows POSIX (isspace in the C
# locale), as BSD wc does
WC="POSIXLY_CORRECT=1 $(command -v wc)"
CAT=$(command -v cat)

rm -rf "$OUT"
mkdir -p "$OUT/bin" || exit 2
fail=0
ncmp=0
for t in cat wc grep_lite; do
    # shellcheck disable=SC2086
    if ! "$ARNOLDC" "$ROOT/examples/$t.arnoldc" -o "$OUT/bin/$t" $FLAGS > "$OUT/build_$t.log" 2>&1; then
        echo "test-clones: FAIL building examples/$t.arnoldc"
        sed 's/^/  | /' "$OUT/build_$t.log" | head -20
        exit 1
    fi
done
sh "$HERE/make_data.sh" "$OUT/data" || exit 2
cd "$OUT/data" || exit 2
TEXT=$(tr "\n" " " < text.list)
ALL="$TEXT $(tr "\n" " " < binary.list)"
CMP=$OUT/cmp
mkdir -p "$CMP"

# same_bytes NAME CMD_A CMD_B: run both (stdin from $STDIN or /dev/null),
# compare stdout bytes and exit status
STDIN=/dev/null
same_bytes() {
    name=$1
    a=$2
    b=$3
    sh -c "$a" < "$STDIN" > "$CMP/a.out" 2> "$CMP/a.err"
    sa=$?
    sh -c "$b" < "$STDIN" > "$CMP/b.out" 2> "$CMP/b.err"
    sb=$?
    ncmp=$((ncmp + 1))
    if [ $sa -ne $sb ] || ! cmp -s "$CMP/a.out" "$CMP/b.out"; then
        echo "test-clones: FAIL $name"
        echo "  clone:  $a (exit $sa)"
        echo "  system: $b (exit $sb)"
        cmp "$CMP/a.out" "$CMP/b.out" 2>&1 | head -3 | sed 's/^/  | /'
        fail=1
    fi
}

# same_status NAME CMD_A CMD_B: only the exit statuses must agree (where
# the tools' stdout differs between BSD and GNU)
same_status() {
    name=$1
    sh -c "$2" < "$STDIN" > "$CMP/a.out" 2> "$CMP/a.err"
    sa=$?
    sh -c "$3" < "$STDIN" > "$CMP/b.out" 2> "$CMP/b.err"
    sb=$?
    ncmp=$((ncmp + 1))
    if [ $sa -ne $sb ]; then
        echo "test-clones: FAIL $name"
        echo "  clone:  $2 (exit $sa)"
        echo "  system: $3 (exit $sb)"
        fail=1
    fi
}

# clone_status NAME CMD STATUS: the clone alone must exit with STATUS and
# print nothing on stdout (where a system tool deviates from POSIX)
clone_status() {
    sh -c "$2" < "$STDIN" > "$CMP/a.out" 2> "$CMP/a.err"
    sa=$?
    ncmp=$((ncmp + 1))
    if [ $sa -ne "$3" ] || [ -s "$CMP/a.out" ] || [ ! -s "$CMP/a.err" ]; then
        echo "test-clones: FAIL $1"
        echo "  clone:  $2 (exit $sa, expected $3 with a message on stderr only)"
        fail=1
    fi
}

# same_numbers NAME CMD_A CMD_B: as same_bytes, on whitespace-normalised
# output (each run of blanks one space, no leading blanks)
same_numbers() {
    name=$1
    a=$2
    b=$3
    sh -c "$a" < "$STDIN" 2> "$CMP/a.err" | tr -s ' \t' '  ' | sed 's/^ //' > "$CMP/a.out"
    sa=$(sh -c "$a > /dev/null 2>&1; echo \$?" < "$STDIN")
    sh -c "$b" < "$STDIN" 2> "$CMP/b.err" | tr -s ' \t' '  ' | sed 's/^ //' > "$CMP/b.out"
    sb=$(sh -c "$b > /dev/null 2>&1; echo \$?" < "$STDIN")
    ncmp=$((ncmp + 1))
    if [ "$sa" != "$sb" ] || ! cmp -s "$CMP/a.out" "$CMP/b.out"; then
        echo "test-clones: FAIL $name"
        echo "  clone:  $a (exit $sa)"
        echo "  system: $b (exit $sb)"
        diff "$CMP/a.out" "$CMP/b.out" 2>&1 | head -6 | sed 's/^/  | /'
        fail=1
    fi
}

C=$OUT/bin
# negative control: the harness must notice a difference (grep_lite -i
# against grep without -i on a file with "Back" and "back")
same_bytes "control" "$C/grep_lite -i back many_3.txt speech.txt" "$GREP -F back many_3.txt speech.txt" > /dev/null
if [ $fail -ne 1 ]; then
    echo "test-clones: FAIL the comparison did not notice a deliberate difference"
    exit 1
fi
fail=0
ncmp=0

# ---- cat ----
for f in $ALL; do
    same_bytes "cat $f" "$C/cat $f" "$CAT $f"
done
same_bytes "cat (all files)" "$C/cat $ALL" "$CAT $ALL"
same_bytes "cat missing file in the middle" "$C/cat speech.txt no_such_file.txt crlf.txt" "$CAT speech.txt no_such_file.txt crlf.txt"
STDIN=long_lines.txt
same_bytes "cat < long_lines.txt" "$C/cat" "$CAT"
STDIN=allbytes.bin
same_bytes "cat - nul.bin - (stdin twice)" "$C/cat - nul.bin -" "$CAT - nul.bin -"
same_bytes "cat -- (end of options)" "$C/cat -- crlf.txt - speech.txt" "$CAT -- crlf.txt - speech.txt"
# stdin that cannot be read (a directory): status 1, nothing on stdout
STDIN=adir
same_bytes "cat < directory" "$C/cat" "$CAT"
same_bytes "cat speech.txt - < directory" "$C/cat speech.txt -" "$CAT speech.txt -"
STDIN=/dev/null

# ---- grep -F ----
# one pattern per line (the last one empty: it matches every line)
while IFS= read -r p; do
    for fl in "" -i -v -n -c -in -vc -ivn -nc; do
        # GNU grep 3 prints no counts at all for -v -c with the empty
        # pattern (it knows no line can be selected and stops early); BSD
        # grep and grep_lite print 0 per file
        if [ -z "$p" ] && [ "$fl" = -vc ]; then continue; fi
        for f in $TEXT; do
            same_bytes "grep $fl '$p' $f" "$C/grep_lite $fl '$p' $f" "$GREP -F $fl '$p' $f"
        done
        same_bytes "grep $fl '$p' (all text files)" "$C/grep_lite $fl '$p' $TEXT" "$GREP -F $fl '$p' $TEXT"
    done
done <<'PATTERNS'
back
BACK
chopper
a
e
line
 
file 3
NEEDLE
zzzz-absent
ab

PATTERNS
same_bytes "grep high bytes" "$C/grep_lite \"\$(printf '\\200y')\" latin.txt highbytes.txt" \
    "$GREP -F \"\$(printf '\\200y')\" latin.txt highbytes.txt"
same_bytes "grep -i UTF-8 bytes (ASCII folding only)" "$C/grep_lite -i \"\$(printf 'GR\\303\\274')\" utf8.txt" \
    "$GREP -F -i \"\$(printf 'GR\\303\\274')\" utf8.txt"
same_bytes "grep CR inside a line" "$C/grep_lite -c \"\$(printf 'CHOPPER\\r')\" crlf.txt" \
    "$GREP -F -c \"\$(printf 'CHOPPER\\r')\" crlf.txt"
same_bytes "grep missing file (status 2)" "$C/grep_lite back speech.txt no_such_file.txt" "$GREP -F back speech.txt no_such_file.txt"
same_bytes "grep -c missing file" "$C/grep_lite -c back no_such_file.txt words.txt" "$GREP -F -c back no_such_file.txt words.txt"
same_bytes "grep -- -dash" "$C/grep_lite -- -x speech.txt" "$GREP -F -- -x speech.txt"
# several fixed strings in one PATTERN, one per line (non-empty parts only:
# an empty part matches every line for GNU grep and POSIX, but macOS's
# ugrep-based grep drops a final empty one)
for fl in "" -i -v -n -c -vc -in; do
    same_bytes "grep $fl 'back<NL>chopper' (all text files)" "$C/grep_lite $fl \"\$(printf 'back\\nchopper')\" $TEXT" \
        "$GREP -F $fl \"\$(printf 'back\\nchopper')\" $TEXT"
    same_bytes "grep $fl 'CHOPPER<NL>get' crlf.txt" "$C/grep_lite $fl \"\$(printf 'CHOPPER\\nget')\" crlf.txt" \
        "$GREP -F $fl \"\$(printf 'CHOPPER\\nget')\" crlf.txt"
done
# an unreadable stdin is an error (status 2) for POSIX and GNU grep; macOS's
# ugrep-based grep exits 1 there, so the clone is checked on its own
STDIN=adir
clone_status "grep < directory (status 2)" "$C/grep_lite back" 2
if "$GREP" --version 2> /dev/null | head -1 | grep -q '(GNU grep)'; then
    same_bytes "grep < directory (GNU)" "$C/grep_lite back" "$GREP -F back"
fi
STDIN=speech.txt
same_bytes "grep stdin" "$C/grep_lite -n o" "$GREP -F -n o"
same_bytes "grep stdin and a file" "$C/grep_lite -n you - words.txt" "$GREP -F -n you - words.txt"
STDIN=/dev/null

# ---- wc ----
for f in $ALL; do
    same_numbers "wc $f" "$C/wc $f" "$WC $f"
done
for fl in -l -w -c -lw -wc -lwc; do
    same_numbers "wc $fl (all files)" "$C/wc $fl $ALL" "$WC $fl $ALL"
done
same_numbers "wc missing file" "$C/wc speech.txt no_such_file.txt" "$WC speech.txt no_such_file.txt"
STDIN=long_lines.txt
same_numbers "wc < long_lines.txt" "$C/wc" "$WC"
STDIN=nul.bin
same_numbers "wc -w < nul.bin" "$C/wc -w" "$WC -w"
# unreadable stdin: status 1 everywhere; GNU wc also prints zero counts,
# BSD wc (and the clone) none
STDIN=adir
same_status "wc < directory (status 1)" "$C/wc" "$WC"
clone_status "wc < directory (no counts)" "$C/wc" 1
STDIN=/dev/null

if [ $fail -ne 0 ]; then
    echo "test-clones: FAILED"
    exit 1
fi
echo "test-clones: OK: $ncmp comparisons of cat, grep_lite and wc against $CAT, $GREP -F and $WC ($(uname -s), LC_ALL=C)"
