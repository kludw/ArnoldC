# tools/check_codes.sh (make check-codes) counts a doc example as a test
# only in the Markdown files `make test-docs` runs (DOC_TEST_FILES, passed
# as --docs): an EXPECT line in docs/REWRITE_PLAN.md, which no doc test
# runs, must not cover a code (review fix). Nor may a prose mention of
# `EXPECT-ERROR CODE` that is no runner directive, nor a tests/cli
# `# COVERS:` line whose script never asserts the code (review fixes).
# Runs the script on a tiny scratch tree; needs no compiler.
. "$CLI_SRC/tests/cli/lib/common.sh"

mkdir -p src/diag docs/diagnostics tests/cli examples tools
printf 'X(E0640, ERROR,   1, "",                   "unknown diagnostic code")\n' > src/diag/codes.def
cp "$CLI_SRC/tools/check_codes.sh" tools/
fence='```'
{
    echo "# plan"
    echo
    echo "${fence}arnoldc"
    echo "IT'S SHOWTIME"
    echo "YOU HAVE BEEN TERMINATED"
    echo "// EXPECT-ERROR E0640"
    echo "$fence"
} > docs/REWRITE_PLAN.md

status=0
sh tools/check_codes.sh > out.txt 2>&1 || status=$?
[ "$status" -eq 1 ] || { cat out.txt; fail "a block in docs/REWRITE_PLAN.md covered E0640 (status $status)"; }
grep -q 'UNCOVERED E0640' out.txt || { cat out.txt; fail "E0640 not reported as uncovered"; }

# the same block in a doc-tested file covers it
cp docs/REWRITE_PLAN.md docs/diagnostics/E0640.md
status=0
sh tools/check_codes.sh > out.txt 2>&1 || status=$?
[ "$status" -eq 0 ] || { cat out.txt; fail "docs/diagnostics/E0640.md did not cover E0640"; }

# --docs names the files exactly (as make check-codes passes DOC_TEST_FILES)
status=0
sh tools/check_codes.sh --docs="README.md docs/STD.md" > out.txt 2>&1 || status=$?
[ "$status" -eq 1 ] || { cat out.txt; fail "--docs without docs/diagnostics still covered E0640"; }
status=0
sh tools/check_codes.sh --docs="docs/diagnostics" > out.txt 2>&1 || status=$?
[ "$status" -eq 0 ] || { cat out.txt; fail "--docs=docs/diagnostics did not cover E0640"; }

# prose and string literals are not directives (runner files and doc blocks)
rm docs/diagnostics/E0640.md
mkdir -p tests/lang
{
    echo "// TODO (not checked any more): EXPECT-ERROR E0640 once a case is found"
    echo "IT'S SHOWTIME"
    echo "TALK TO THE HAND \"// EXPECT-ERROR E0640\""
    echo "YOU HAVE BEEN TERMINATED // EXPECT-WARNING E0640"
} > tests/lang/prose.arnoldc
{
    echo "# E0640"
    echo
    echo "${fence}arnoldc"
    echo "// see EXPECT-ERROR E0640"
    echo "IT'S SHOWTIME"
    echo "YOU HAVE BEEN TERMINATED"
    echo "$fence"
} > docs/diagnostics/E0640.md
status=0
sh tools/check_codes.sh > out.txt 2>&1 || status=$?
[ "$status" -eq 1 ] || { cat out.txt; fail "a prose EXPECT-ERROR mention covered E0640 (status $status)"; }
grep -q 'UNCOVERED E0640' out.txt || { cat out.txt; fail "E0640 not uncovered with only prose mentions"; }

# a real directive, `[mode]` prefix included, covers it
echo "    // [opt] EXPECT-ERROR: E0640 @2" >> tests/lang/prose.arnoldc
status=0
sh tools/check_codes.sh > out.txt 2>&1 || status=$?
[ "$status" -eq 0 ] || { cat out.txt; fail "a [mode] EXPECT-ERROR directive did not cover E0640"; }
rm tests/lang/prose.arnoldc docs/diagnostics/E0640.md

# a CLI COVERS line needs an assertion in the same script
{
    echo "# COVERS: E0640"
    echo "run_arnoldc explain banana"
} > tests/cli/fake.sh
status=0
sh tools/check_codes.sh > out.txt 2>&1 || status=$?
[ "$status" -eq 1 ] || { cat out.txt; fail "a COVERS line without an assertion covered E0640 (status $status)"; }
grep -q "tests/cli/fake.sh declares '# COVERS: E0640' but never asserts it" out.txt ||
    { cat out.txt; fail "the unasserted COVERS line was not reported"; }
echo "expect_diag error E0640 'unknown diagnostic code'" >> tests/cli/fake.sh
status=0
sh tools/check_codes.sh > out.txt 2>&1 || status=$?
[ "$status" -eq 0 ] || { cat out.txt; fail "an asserted COVERS line did not cover E0640"; }
exit 0
