#!/bin/sh
# check_codes.sh - every diagnostic code has a test (M8 exit criterion,
# decision (f)). Run from the repository root: `make check-codes`.
#
# A code of src/diag/codes.def is COVERED when at least one of these
# asserts it:
#   1. a runner test (*.arnoldc under tests/ or examples/) with an
#      `EXPECT-ERROR CODE` / `EXPECT-WARNING CODE` directive (a `[mode]`
#      prefix is fine), or a legacy `.diag` sidecar line starting with CODE;
#      the directive must be what tests/runner.c obeys: a line that is a
#      `//` comment whose body starts with the directive (review fix: prose
#      such as `// TODO: EXPECT-ERROR E0132 once...` or a string literal
#      used to count);
#   2. a doc-tested example: an EXPECT-ERROR / EXPECT-WARNING CODE line
#      inside a fenced block tagged exactly `arnoldc` of a Markdown file
#      that `make test-docs` really runs, unless that block is skipped
#      (`<!-- doctest: skip (...) -->` on the last non-blank line before it).
#      The files are exactly mk/m8-tests.mk's DOC_TEST_FILES, which `make
#      check-codes` passes as --docs="..." (files, or directories meaning
#      every *.md below them); without --docs the same default list is used.
#      (Review fix: every *.md under docs/ used to count, so an example in
#      a file no doc test runs, such as REWRITE_PLAN.md, passed the gate.)
#   3. a CLI test tests/cli/*.sh declaring `# COVERS: CODE...` on a line of
#      its own AND asserting the code in the same script, with
#      `expect_diag error|warning CODE` or `grep -F '"CODE"'` (JSON output);
#      a COVERS line without such an assertion is reported as a problem and
#      does not cover the code (review fix: the bare line used to count).
# Tests listed in an XFAIL file still count (none should exist at M8).
#
# RATCHET. tools/check_codes.todo lists the codes that are known to be
# uncovered (one per line, `#` comments). The check fails when a code is
# uncovered and not listed (a new code needs a test) and when a listed code
# is covered (remove it from the list). The M8 exit is an EMPTY list.
#
# Output: one line per problem, then a summary. Exit status 0 or 1.
# POSIX sh + grep/sed/awk/sort/comm only (make test needs nothing else).

set -u
LC_ALL=C
export LC_ALL

todo_file=tools/check_codes.todo
verbose=0
# keep in step with DOC_TEST_FILES in mk/m8-tests.mk (make passes it)
doc_files="README.md docs/LANGUAGE.md docs/DEBUGGING.md docs/STD.md docs/MIGRATION.md docs/KEYWORDS.md docs/diagnostics"
for a in "$@"; do
    case $a in
    -v | --verbose) verbose=1 ;;
    --todo=*) todo_file=${a#--todo=} ;;
    --docs=*) doc_files=${a#--docs=} ;;
    *) echo "usage: sh tools/check_codes.sh [-v] [--todo=FILE] [--docs=\"FILE|DIR...\"]" >&2; exit 2 ;;
    esac
done

if [ ! -f src/diag/codes.def ]; then
    echo "check-codes: run from the repository root" >&2
    exit 2
fi

tmp=${TMPDIR:-/tmp}/check-codes.$$
mkdir "$tmp" || exit 2
trap 'rm -rf "$tmp"' EXIT HUP INT TERM

# A runner directive line (tests/runner.c comment_body + an optional
# `[mode]` prefix + EXPECT-ERROR/EXPECT-WARNING, optionally with `:`).
directive_re='^[[:space:]]*//[[:space:]]*(\[[A-Za-z0-9_-]+\][[:space:]]*)?EXPECT-(ERROR|WARNING):?[[:space:]]+[EW][0-9]{4}'

# every code, in codes.def order
sed -n 's/^X(\([EW][0-9][0-9][0-9][0-9]\),.*/\1/p' src/diag/codes.def > "$tmp/all"
sort -u "$tmp/all" > "$tmp/all.sorted"

# 1. runner tests and .diag sidecars
{
    find tests examples -name '*.arnoldc' -type f -exec \
        grep -hoE "$directive_re" {} + 2>/dev/null |
        sed -E 's/.*([EW][0-9]{4})$/\1/'
    find tests -name '*.diag' -type f -exec grep -hoE '^[ ]*[EW][0-9]{4}' {} + 2>/dev/null | tr -d ' '
} > "$tmp/runner"

# 2. doc-tested examples (fenced ```arnoldc / ~~~arnoldc blocks, not skipped)
# shellcheck disable=SC2086 # doc_files is a list of paths
for d in $doc_files; do
    if [ -d "$d" ]; then find "$d" -name '*.md' -type f; elif [ -f "$d" ]; then echo "$d"; fi
done 2>/dev/null | sort -u | while read -r md; do
    awk '
    function trim(s) { sub(/^[ \t]+/, "", s); sub(/[ \t\r]+$/, "", s); return s }
    {
        line = $0; sub(/\r$/, "", line)
        if (infence) {
            t = trim(line)
            if (index(t, fch) == 1) {
                n = 0; while (substr(t, n + 1, 1) == fch) n++
                if (n >= flen && trim(substr(t, n + 1)) == "") { infence = 0; next }
            }
            if (run && match(line, /^[ \t]*\/\/[ \t]*(\[[A-Za-z0-9_-]+\][ \t]*)?EXPECT-(ERROR|WARNING):?[ \t]+[EW][0-9][0-9][0-9][0-9]/)) {
                s = substr(line, RSTART, RLENGTH); print substr(s, length(s) - 4)
            }
            next
        }
        t = line; ind = 0
        while (ind < 4 && substr(t, 1, 1) == " ") { t = substr(t, 2); ind++ }
        c = substr(t, 1, 1)
        if (ind <= 3 && (c == "`" || c == "~")) {
            n = 0; while (substr(t, n + 1, 1) == c) n++
            if (n >= 3) {
                info = trim(substr(t, n + 1)); split(info, w, /[ \t]/)
                infence = 1; fch = c; flen = n
                run = (w[1] == "arnoldc") && !skip
                skip = 0
                next
            }
        }
        if (trim(line) == "") next
        skip = (index(trim(line), "<!-- doctest: skip (") == 1)
    }' "$md"
done > "$tmp/docs"

# 3. CLI tests: a `# COVERS:` code counts only if the script asserts it
: > "$tmp/cli"
: > "$tmp/cli.problems"
if [ -d tests/cli ]; then
    for sh_test in $(find tests/cli -name '*.sh' -type f | sort); do
        for code in $(grep -h '^# COVERS:' "$sh_test" | sed 's/^# COVERS://' | tr ' \t' '\n\n' |
            grep -E '^[EW][0-9]{4}$'); do
            if grep -E "expect_diag[[:space:]]+(error|warning)[[:space:]]+$code([^0-9]|\$)" "$sh_test" > /dev/null ||
                grep -F "grep -F '\"$code\"'" "$sh_test" > /dev/null; then
                echo "$code" >> "$tmp/cli"
            else
                echo "check-codes: $sh_test declares '# COVERS: $code' but never asserts it (expect_diag error|warning $code, or grep -F '\"$code\"')" >> "$tmp/cli.problems"
            fi
        done
    done
fi

cat "$tmp/runner" "$tmp/docs" "$tmp/cli" | sort -u > "$tmp/covered.all"
comm -12 "$tmp/all.sorted" "$tmp/covered.all" > "$tmp/covered"
comm -23 "$tmp/all.sorted" "$tmp/covered" > "$tmp/uncovered"
comm -13 "$tmp/all.sorted" "$tmp/covered.all" > "$tmp/unknown"

if [ -f "$todo_file" ]; then
    sed 's/#.*//' "$todo_file" | tr ' \t' '\n\n' | grep -E '^[EW][0-9]{4}$' | sort -u > "$tmp/todo"
else
    : > "$tmp/todo"
fi

status=0
if [ -s "$tmp/cli.problems" ]; then
    cat "$tmp/cli.problems"
    status=1
fi
short() { # CODE -> "severity: short text"
    sed -n "s/^X($1, *\([A-Z]*\), *[01], *\"[^\"]*\", *\"\(.*\)\")\$/\1: \2/p" src/diag/codes.def | head -n 1
}
for code in $(comm -23 "$tmp/uncovered" "$tmp/todo"); do
    echo "check-codes: UNCOVERED $code ($(short "$code")): add a runner test (EXPECT-ERROR/EXPECT-WARNING), a doc-tested example in docs/diagnostics/$code.md, or a tests/cli/*.sh test with '# COVERS: $code'"
    status=1
done
for code in $(comm -12 "$tmp/covered" "$tmp/todo"); do
    echo "check-codes: $code is covered now: remove it from $todo_file"
    status=1
done
for code in $(comm -13 "$tmp/all.sorted" "$tmp/todo"); do
    echo "check-codes: $todo_file lists $code, which is not in src/diag/codes.def"
    status=1
done
for code in $(cat "$tmp/unknown"); do
    echo "check-codes: a test expects $code, which is not in src/diag/codes.def"
    status=1
done
if [ $verbose -eq 1 ]; then
    for code in $(comm -12 "$tmp/uncovered" "$tmp/todo"); do
        echo "check-codes: todo $code ($(short "$code"))"
    done
fi

ntotal=$(wc -l < "$tmp/all" | tr -d ' ')
ncov=$(wc -l < "$tmp/covered" | tr -d ' ')
ntodo=$(comm -12 "$tmp/uncovered" "$tmp/todo" | wc -l | tr -d ' ')
echo "check-codes: $ntotal codes, $ncov covered by a test, $ntodo still listed in $todo_file$([ "$ntodo" -gt 0 ] && echo ' (the M8 exit needs 0; -v lists them)')"
exit $status
