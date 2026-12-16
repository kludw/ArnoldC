# ARNOLDC_TIME_PHASES=1 under `arnoldc run` (M9 review, docs/DEBUGGING.md
# "Phase timer"): the report is the compilation's. It goes out before the
# program starts, and its `total` does not include the run: the program
# below busy-waits for two seconds, the report's total stays below that,
# and the report comes before the program's own stderr line.
. "$CLI_SRC/tests/cli/lib/common.sh"

cat > wait.arnoldc <<'ARNOLD'
COME WITH ME IF YOU WANT TO LIVE "std/os"

IT'S SHOWTIME
    HEY CHRISTMAS TREE start: i64 YOU SET US UP os.now_ns()
    STICK AROUND os.now_ns() - start < 2000000000
    CHILL
    DILLON YOU SON OF A BITCH "program done"
YOU HAVE BEEN TERMINATED
ARNOLD

status=0
ARNOLDC_TIME_PHASES=1 "$ARNOLDC" run wait.arnoldc > out.txt 2> err.txt || status=$?
expect_status 0
total=$(awk '$1 == "total" { print $2; exit }' err.txt)
[ -n "$total" ] || { cat err.txt; fail "no total line in the phase report"; }
awk -v t="$total" 'BEGIN { exit !(t + 0 < 2000) }' || {
    cat err.txt
    fail "the phase report's total ($total ms) includes the 2 s run of the program"
}
tline=$(grep -n '^  total ' err.txt | head -n 1 | cut -d: -f1)
pline=$(grep -n '^program done$' err.txt | head -n 1 | cut -d: -f1)
[ -n "$pline" ] || { cat err.txt; fail "the program did not run"; }
[ "$tline" -lt "$pline" ] || { cat err.txt; fail "the phase report came after the program's output"; }
[ "$(grep -c '^arnoldc: phase times' err.txt)" -eq 1 ] || { cat err.txt; fail "not exactly one phase report"; }

# a build still reports once, after the compilation
status=0
ARNOLDC_TIME_PHASES=1 "$ARNOLDC" wait.arnoldc -o wait > out.txt 2> err.txt || status=$?
expect_status 0
[ "$(grep -c '^arnoldc: phase times' err.txt)" -eq 1 ] || { cat err.txt; fail "build: not exactly one phase report"; }
grep -E '^  cc ' err.txt > /dev/null || { cat err.txt; fail "build: no cc phase"; }
