#!/bin/sh
# module_chain.sh - loader / sema / emit stress for deep module graphs
# (M6 hard rule: no recursion over import chains; decision (b):
# deterministic output). `make test-module-chain` (part of `make test-m6`).
#
# usage: module_chain.sh ARNOLDC OUTDIR [N]
#   Writes OUTDIR/main.arnoldc and N modules m0 .. m(N-1) (default 10000):
#   main imports m0, m_i imports m_(i+1), and the last one imports m0 back
#   (one N-long cycle). Each m_i has a constant, a record and a function
#   that calls the next module's, so name resolution, constant folding,
#   types and calls all cross every edge. The program must build and print
#   "N 16" (the chain walked through N calls back to m0, whose K is 0; a
#   Node is 16 bytes); `--emit=c` run twice must give
#   byte-identical C (no hash-order dependence).
set -u
ARNOLDC=$1
OUT=$2
N=${3:-10000}
rm -rf "$OUT"
mkdir -p "$OUT" || exit 2
awk -v n="$N" -v out="$OUT" 'BEGIN {
    for (i = 0; i < n; i++) {
        f = out "/m" i ".arnoldc"
        nx = (i + 1) % n
        printf "COME WITH ME IF YOU WANT TO LIVE \"m%d\"\n", nx > f
        printf "IT CAN\047T BE BARGAINED WITH K: i32 YOU SET US UP %d\n", (i == n - 1 ? 1 : 0) > f
        printf "I'\''M A CYBERNETIC ORGANISM Node\n    HEY CHRISTMAS TREE next: *m%d.Node\n    HEY CHRISTMAS TREE depth: i32\nLIVING TISSUE OVER A METAL ENDOSKELETON\n", nx > f
        printf "LISTEN TO ME VERY CAREFULLY walk(steps: i32) GIVE THESE PEOPLE AIR i32\n" > f
        printf "    BECAUSE I'\''M GOING TO SAY PLEASE steps == 0\n        I'\''LL BE BACK K\n    YOU HAVE NO RESPECT FOR LOGIC\n" > f
        printf "    I'\''LL BE BACK 1 + m%d.walk(steps - 1)\nHASTA LA VISTA, BABY\n", nx > f
        close(f)
    }
    f = out "/main.arnoldc"
    printf "COME WITH ME IF YOU WANT TO LIVE \"m0\"\nIT'\''S SHOWTIME\n" > f
    printf "HEY CHRISTMAS TREE n: m0.Node\n" > f
    printf "TALK TO THE HAND m0.walk(%d), \" \", PUMPING IRON(m0.Node)\nYOU HAVE BEEN TERMINATED\n", n > f
    close(f)
}'
start=$(date +%s)
if ! "$ARNOLDC" "$OUT/main.arnoldc" -o "$OUT/main" > "$OUT/build.log" 2>&1; then
    echo "module-chain: FAIL: building a $N-module chain failed"
    head -30 "$OUT/build.log" | sed 's/^/  | /'
    exit 1
fi
built=$(date +%s)
got=$("$OUT/main")
if [ "$got" != "$N 16" ]; then
    echo "module-chain: FAIL: printed '$got', expected '$N 16'"
    exit 1
fi
"$ARNOLDC" --emit=c "$OUT/main.arnoldc" -o "$OUT/a.c" > /dev/null 2>&1 &&
    "$ARNOLDC" --emit=c "$OUT/main.arnoldc" -o "$OUT/b.c" > /dev/null 2>&1
if ! cmp -s "$OUT/a.c" "$OUT/b.c"; then
    echo "module-chain: FAIL: --emit=c differs between two runs"
    exit 1
fi
echo "module-chain: OK: $N modules in one import cycle built in $((built - start)) s, ran, and emitted identical C twice"
