#!/bin/sh
# freeze_jar_goldens.sh - one-off M1 tool (REWRITE_PLAN §8 M1 "Frozen jar
# goldens", §9 item 6): run legacy programs through the released 1.x
# ArnoldC.jar and freeze what it does - stdout bytes and exit status - as
# goldens under tests/legacy/jar/, so CI checks the C compiler against real
# 1.x behaviour without a JVM. It downloads nothing: bring the jar and a JVM.
#
# USAGE
#   tools/freeze_jar_goldens.sh --jar PATH/ArnoldC.jar [--java PATH]
#       [--count N] [--seed S] [--jobs J] [--out DIR] [--gen PATH] [--arnoldc PATH]
#       [--force] [--keep-work]
#
#   --jar PATH    the released 1.x jar (required)
#   --java PATH   the java launcher (default: $JAVA, else `java` on PATH)
#   --count N     generated programs in the main batch (default 3000); the
#                 --t1 batch gets N/2 and the multi-read batch N/10
#   --seed S      gen_legacy seed (default 1)
#   --jobs J      parallel JVM runs (default 4)
#   --out DIR     golden directory (default tests/legacy/jar); an existing,
#                 non-empty DIR is replaced only with --force
#   --gen PATH    gen_legacy binary (default build/tools/gen_legacy, built
#                 with `make build/tools/gen_legacy` when missing)
#   --arnoldc PATH  the C compiler, only asked for the error codes of a
#                 program the jar rejected with a parse error (default
#                 ./arnoldc, built with `make` when missing)
#   --keep-work   keep the scratch directory (class files, jar stderr)
#
# Run it from anywhere; paths are resolved against the repository root.
# Needs a POSIX shell, make + cc (for gen_legacy), and a JVM that can load
# Java 7 class files (any JDK from 7 on). GNU `timeout` or `gtimeout` is used
# when present (30 s per JVM run).
#
# WHAT IT RUNS (each program: `java -jar ArnoldC.jar NAME.arnoldc` in its own
# directory, then `java -cp . NAME < NAME.in`, as the 1.x README did)
#   gen/            gen_legacy --seed S --count N: default-dialect programs
#                   (16-bit literals, at most one read); programs of the
#                   --multi-read batch that read at most once land here too
#   gen-t1/         gen_legacy --t1: full-range literals (SIPUSH truncation)
#   gen-multiread/  gen_legacy --multi-read: several reads per program
#   edge/           tools/jar_edge/*.arnoldc, hand-written (INDEX.tsv): large
#                   literals, C-keyword/libc names, a variable and a method
#                   with one name, CHILL/BULLSHIT and phrase-like atom lists,
#                   use-after-block (taken and skipped, if and while),
#                   multi-read input, read edge cases, panics, probes of
#                   gen_legacy's jar-safety assumptions
#
# WHAT IT WRITES under DIR (the runner walks it: it is below tests/legacy,
# so `make test` runs it in both dialects)
#   <cat>/NAME.arnoldc + .in   the program and its stdin
#   <cat>/NAME.out + .exit     the jar's stdout and (if not 0) exit status
#   <cat>/NAME.diag            instead of .out: the jar rejected the program.
#                              tests/runner.c requires every .diag to assert
#                              an error code, so the jar's message is mapped
#                              to the arnoldc code that keeps its wording:
#                              DUPLICATE VARIABLE E0201, VARIABLE: x NOT
#                              DECLARED! E0202, METHOD: f NOT DECLARED! E0206,
#                              INVALID NUMBER OF ARGUMENTS E0207, CANNOT
#                              ASSIGN VALUE TO VARIABLE E0301, (NON) VOID
#                              METHOD ... RETURN E0503 (`CODE "message"`).
#                              A 1.x parse error has no such mapping: the
#                              codes `arnoldc check` reports for the program
#                              are recorded instead (or E0000, which fails,
#                              when arnoldc accepts it) and the program is
#                              listed in MISMATCHES.tsv for triage. The jar's
#                              first error line is kept in a comment.
#   <cat>/NAME.dialects        "t1": the program exercises a §1.1 row that
#                              only --std=t1 reproduces (16-bit literals,
#                              function-wide scoping), so the golden is
#                              checked under --std=t1 only (tests/runner.c)
#   gen-multiread/NAME.out/.exit   gen_legacy's self-computed expectation:
#                              §9 excludes multi-read programs from the jar
#                              differential in both dialects (1.x Scanner
#                              buffering); the jar's result is kept beside it
#                              as NAME.jar-stdout / NAME.jar-exit
#   edge-excluded/NAME.arnoldc-1x + .in + .jar-stdout + .jar-exit + .jar-stderr
#                              programs of a §1.1 row that is "Same as
#                              default" (duplicate methods, two mains,
#                              methods reading main's locals, Latin-1, read
#                              grouping, multi-read) and the gen_legacy
#                              probes: recorded for the record, not tests
#                              (not *.arnoldc, so the runner skips them)
#   INDEX.tsv                  one line per program: category, name, class,
#                              jar compile status, exit status, the JVM's
#                              exception or error class, if any
#   MISMATCHES.tsv             gen/ and gen-t1/ programs whose jar result
#                              differs from gen_legacy's own expectation: our
#                              reading of 1.x is wrong there (the jar result
#                              is the golden all the same) - triage each one
#   README.md                  provenance: date, jar SHA-256, java -version,
#                              the gen_legacy command lines
#
# AFTERWARDS (§8 M1 exit): run `make test-legacy`; update the --std=t1 cell
# of the §1.1 scoping row in docs/REWRITE_PLAN.md and docs/MIGRATION.md with
# what edge/use_after_* recorded; triage MISMATCHES.tsv; commit DIR.
#
# Internal: `freeze_jar_goldens.sh --one WORK JAVA JAR SRCDIR NAME` runs one
# program (used through xargs -P).

set -eu

# ---- worker: one program ----------------------------------------------------
if [ "${1:-}" = "--one" ]; then
    [ $# -eq 6 ] || { echo "freeze_jar_goldens.sh: --one needs 5 arguments" >&2; exit 2; }
    work=$2 java=$3 jar=$4 srcdir=$5 name=$6
    d=$work/$name
    rm -rf "$d"
    mkdir -p "$d"
    cp "$srcdir/$name.arnoldc" "$d/"
    if [ -f "$srcdir/$name.in" ]; then cp "$srcdir/$name.in" "$d/"; fi
    tmo=
    if command -v timeout >/dev/null 2>&1; then tmo="timeout 30"
    elif command -v gtimeout >/dev/null 2>&1; then tmo="gtimeout 30"
    fi
    cd "$d"
    # 1.x names the class after the file (minus the extension), relative to
    # the working directory: compile in place with the bare file name.
    # shellcheck disable=SC2086 # $tmo is deliberately split into words
    if $tmo "$java" -jar "$jar" "$name.arnoldc" >compile.stdout 2>compile.stderr; then st=0; else st=$?; fi
    echo "$st" >compile.status
    if [ "$st" -eq 0 ] && [ -f "$name.class" ]; then
        if [ -f "$name.in" ]; then in=$name.in; else in=/dev/null; fi
        # shellcheck disable=SC2086
        if $tmo "$java" -cp . "$name" <"$in" >run.stdout 2>run.stderr; then st=0; else st=$?; fi
        echo "$st" >run.status
    fi
    exit 0
fi

# ---- options -----------------------------------------------------------------
die() {
    echo "freeze_jar_goldens.sh: $*" >&2
    exit 2
}

usage() {
    sed -n '8,27p' "$0" | sed 's/^# \{0,1\}//'
}

here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/.." && pwd)
self=$here/$(basename "$0")

jar='' java=${JAVA:-java} count=3000 seed=1 jobs=4 out=$root/tests/legacy/jar
gen=$root/build/tools/gen_legacy arnoldc=$root/arnoldc force=0 keep=0
while [ $# -gt 0 ]; do
    case $1 in
    --jar) [ $# -ge 2 ] || die "--jar needs a path"; jar=$2; shift 2 ;;
    --java) [ $# -ge 2 ] || die "--java needs a path"; java=$2; shift 2 ;;
    --count) [ $# -ge 2 ] || die "--count needs a number"; count=$2; shift 2 ;;
    --seed) [ $# -ge 2 ] || die "--seed needs a number"; seed=$2; shift 2 ;;
    --jobs) [ $# -ge 2 ] || die "--jobs needs a number"; jobs=$2; shift 2 ;;
    --out) [ $# -ge 2 ] || die "--out needs a directory"; out=$2; shift 2 ;;
    --gen) [ $# -ge 2 ] || die "--gen needs a path"; gen=$2; shift 2 ;;
    --arnoldc) [ $# -ge 2 ] || die "--arnoldc needs a path"; arnoldc=$2; shift 2 ;;
    --force) force=1; shift ;;
    --keep-work) keep=1; shift ;;
    -h | --help) usage; exit 0 ;;
    *) usage >&2; die "unknown argument: $1" ;;
    esac
done

case $count in '' | *[!0-9]*) die "--count must be a number" ;; esac
case $seed in '' | *[!0-9]*) die "--seed must be a number" ;; esac
case $jobs in '' | *[!0-9]* | 0) die "--jobs must be a positive number" ;; esac
[ -n "$jar" ] || { usage >&2; die "--jar is required"; }
[ -f "$jar" ] || die "no such jar: $jar"
jar=$(cd "$(dirname "$jar")" && pwd)/$(basename "$jar")
case $java in
*/*) java=$(cd "$(dirname "$java")" && pwd)/$(basename "$java") ;;
esac
"$java" -version >/dev/null 2>&1 || die "cannot run '$java -version' (pass --java or set JAVA)"

if [ ! -x "$gen" ]; then
    echo "freeze_jar_goldens.sh: building gen_legacy" >&2
    make -C "$root" build/tools/gen_legacy >&2 || die "cannot build gen_legacy"
    gen=$root/build/tools/gen_legacy
fi
[ -x "$gen" ] || die "gen_legacy not found: $gen"
if [ ! -x "$arnoldc" ]; then
    echo "freeze_jar_goldens.sh: building arnoldc" >&2
    make -C "$root" >&2 || die "cannot build arnoldc"
    arnoldc=$root/arnoldc
fi
[ -x "$arnoldc" ] || die "arnoldc not found: $arnoldc"

if [ -d "$out" ] && [ -n "$(ls -A "$out" 2>/dev/null)" ] && [ "$force" -ne 1 ]; then
    die "$out is not empty (pass --force to replace it)"
fi

sha256() {
    if command -v sha256sum >/dev/null 2>&1; then sha256sum "$1" | cut -d' ' -f1
    elif command -v shasum >/dev/null 2>&1; then shasum -a 256 "$1" | cut -d' ' -f1
    else echo unknown
    fi
}

work=$(mktemp -d "${TMPDIR:-/tmp}/freeze_jar.XXXXXX") || die "cannot create a scratch directory"
work=$(cd "$work" && pwd)
cleanup() {
    if [ "$keep" -eq 1 ]; then echo "freeze_jar_goldens.sh: scratch kept in $work" >&2; else rm -rf "$work"; fi
}
trap cleanup EXIT
trap 'exit 130' INT TERM HUP

# ---- generate ----------------------------------------------------------------
src=$work/src
mkdir -p "$src/edge"
t1count=$((count / 2))
mrcount=$((count / 10))
[ "$mrcount" -ge 1 ] || mrcount=1
"$gen" --seed "$seed" --count "$count" --prefix g --quiet --out "$src/gen"
if [ "$t1count" -ge 1 ]; then
    "$gen" --seed "$seed" --count "$t1count" --prefix t --t1 --quiet --out "$src/gen-t1"
fi
"$gen" --seed "$seed" --count "$mrcount" --prefix m --multi-read --quiet --out "$src/gen-multiread"
cp "$root"/tools/jar_edge/*.arnoldc "$src/edge/"
for f in "$root"/tools/jar_edge/*.in; do
    [ -f "$f" ] && cp "$f" "$src/edge/"
done

# ---- run everything through the jar -------------------------------------------
for cat in gen gen-t1 gen-multiread edge; do
    [ -d "$src/$cat" ] || continue
    n=$(find "$src/$cat" -name '*.arnoldc' | wc -l | tr -d ' ')
    echo "freeze_jar_goldens.sh: $cat: $n programs through the jar ($jobs at a time)" >&2
    mkdir -p "$work/run/$cat"
    find "$src/$cat" -name '*.arnoldc' | sed 's|.*/||; s|\.arnoldc$||' | sort |
        xargs -I{} -P "$jobs" "$self" --one "$work/run/$cat" "$java" "$jar" "$src/$cat" {}
done

# ---- collect -------------------------------------------------------------------
mkdir -p "$out"
for cat in gen gen-t1 gen-multiread edge edge-excluded; do rm -rf "${out:?}/$cat"; done
rm -f "$out/INDEX.tsv" "$out/MISMATCHES.tsv" "$out/README.md"
{
    printf '# tests/legacy/jar/INDEX.tsv - written by tools/freeze_jar_goldens.sh; do not edit.\n'
    printf '# category\tname\tclass\tjar_compile_status\tjar_exit_status\tjvm_error\n'
} >"$out/INDEX.tsv"
printf '# programs whose jar result differs from gen_legacy'"'"'s expectation (triage each)\n# category\tname\twhat\n' \
    >"$out/MISMATCHES.tsv"

# first line naming a Java exception or error, e.g. java.lang.VerifyError
jvm_error() {
    if [ -f "$1" ]; then
        grep -o 'java\.[A-Za-z.]*\(Error\|Exception\)' "$1" 2>/dev/null | head -n 1 || true
    fi
}

# The .diag body for a program the jar rejected: $1 = the jar's first error
# line, $2 = the program, $3 = its golden class (t1: checked under --std=t1).
# Prints `CODE "legacy message"` lines; returns 1 when the jar's message has
# no arnoldc code (a parse error) and the codes came from arnoldc itself.
jar_diag_body() {
    msg=
    case $1 in *ParsingException:*) msg=${1##*ParsingException: } ;; esac
    code=
    case $msg in
    "DUPLICATE VARIABLE: "*) code=E0201 ;;
    "VARIABLE: "*" NOT DECLARED!") code=E0202 ;;
    "METHOD: "*" NOT DECLARED!") code=E0206 ;;
    "INVALID NUMBER OF ARGUMENTS WHEN CALLING METHOD: "*) code=E0207 ;;
    "CANNOT ASSIGN VALUE TO VARIABLE "*) code=E0301 ;;
    "NON VOID METHOD: "* | "VOID METHOD: "*) code=E0503 ;;
    esac
    if [ -n "$code" ]; then
        # the runner's quoted text may not hold `"`, `\` or `#`
        case $msg in
        *'"'* | *\\* | *'#'*) printf '%s\n' "$code" ;;
        *) printf '%s "%s"\n' "$code" "$msg" ;;
        esac
        return 0
    fi
    std=
    [ "$3" = t1 ] && std=--std=t1
    # shellcheck disable=SC2086 # $std is empty or one word
    codes=$("$arnoldc" check $std --diag-format=json "$2" 2>&1 >/dev/null |
        grep '"severity": *"error"' | sed -n 's/.*"code": *"\([EW][0-9]*\)".*/\1/p' | sort -u) || true
    if [ -n "$codes" ]; then
        printf '# TRIAGE: 1.x parse error; the codes below are what arnoldc reports\n'
        printf '%s\n' "$codes"
    else
        printf '# TRIAGE: 1.x rejected this program but arnoldc accepts it (E0000 never matches)\n'
        printf 'E0000\n'
    fi
    return 1
}

# manifest column of a generated program (3 = reads, 5 = wide_literal)
manifest() {
    awk -F'\t' -v n="$2" -v c="$3" '$1 == n { print $c }' "$1"
}

edge_class() {
    awk -F'\t' -v n="$1" '$1 == n { print $2 }' "$root/tools/jar_edge/INDEX.tsv"
}

for cat in gen gen-t1 gen-multiread edge; do
    [ -d "$work/run/$cat" ] || continue
    for d in "$work/run/$cat"/*/; do
        [ -d "$d" ] || continue
        d=${d%/}
        name=$(basename "$d")
        cst=$(cat "$d/compile.status")
        rst=
        [ -f "$d/run.status" ] && rst=$(cat "$d/run.status")
        err=$(jvm_error "$d/run.stderr")
        [ -n "$err" ] || err=$(jvm_error "$d/compile.stderr")

        # classify
        dest=$cat class=both
        case $cat in
        gen) ;;
        gen-t1)
            if [ "$(manifest "$src/gen-t1/MANIFEST.tsv" "$name" 5)" = 1 ]; then class=t1; else dest=gen; fi ;;
        gen-multiread)
            if [ "$(manifest "$src/gen-multiread/MANIFEST.tsv" "$name" 3)" -gt 1 ]; then class=self; else dest=gen; fi ;;
        edge)
            class=$(edge_class "$name")
            [ -n "$class" ] || class=both
            [ "$class" = excluded ] && dest=edge-excluded ;;
        esac
        printf '%s\t%s\t%s\t%s\t%s\t%s\n' "$dest" "$name" "$class" "$cst" "${rst:--}" "${err:--}" >>"$out/INDEX.tsv"

        o=$out/$dest
        mkdir -p "$o"
        if [ "$class" = excluded ]; then
            cp "$d/$name.arnoldc" "$o/$name.arnoldc-1x"
            [ -f "$d/$name.in" ] && cp "$d/$name.in" "$o/$name.in"
            if [ -f "$d/run.stdout" ]; then cp "$d/run.stdout" "$o/$name.jar-stdout"; else : >"$o/$name.jar-stdout"; fi
            if [ -n "$rst" ]; then echo "$rst" >"$o/$name.jar-exit"; else echo "compile error ($cst)" >"$o/$name.jar-exit"; fi
            cat "$d/compile.stderr" "$d/run.stderr" 2>/dev/null | head -n 20 >"$o/$name.jar-stderr" || true
            continue
        fi

        cp "$d/$name.arnoldc" "$o/"
        [ -f "$d/$name.in" ] && cp "$d/$name.in" "$o/"
        [ "$class" = t1 ] && echo t1 >"$o/$name.dialects"

        if [ "$class" = self ]; then
            # multi-read: the expectation is gen_legacy's own; keep the jar's beside it
            cp "$src/$cat/$name.out" "$o/$name.out"
            [ -f "$src/$cat/$name.exit" ] && cp "$src/$cat/$name.exit" "$o/$name.exit"
            if [ -f "$d/run.stdout" ]; then cp "$d/run.stdout" "$o/$name.jar-stdout"; else : >"$o/$name.jar-stdout"; fi
            echo "${rst:-compile error ($cst)}" >"$o/$name.jar-exit"
            continue
        fi

        if [ "$cst" -ne 0 ] || [ -z "$rst" ]; then
            first=$(grep -v '^[[:space:]]*at ' "$d/compile.stderr" 2>/dev/null | head -n 1 | tr -d '\r') || true
            mapped=1
            {
                printf '# the 1.x jar rejected this program (exit %s): %s\n' "$cst" "$(printf '%s' "$first" | tr '#' ' ')"
                jar_diag_body "$first" "$d/$name.arnoldc" "$class" || mapped=0
            } >"$o/$name.diag"
            [ "$mapped" -eq 1 ] || printf '%s\t%s\tjar parse error, codes from arnoldc: %s\n' "$dest" "$name" "$first" \
                >>"$out/MISMATCHES.tsv"
            case $cat in gen | gen-t1 | gen-multiread)
                printf '%s\t%s\tjar compile failed: %s\n' "$dest" "$name" "$first" >>"$out/MISMATCHES.tsv" ;;
            esac
            continue
        fi
        cp "$d/run.stdout" "$o/$name.out"
        [ "$rst" -ne 0 ] && echo "$rst" >"$o/$name.exit"

        case $cat in gen | gen-t1 | gen-multiread)
            want_exit=0
            [ -f "$src/$cat/$name.exit" ] && want_exit=$(cat "$src/$cat/$name.exit")
            if ! cmp -s "$d/run.stdout" "$src/$cat/$name.out"; then
                printf '%s\t%s\tstdout differs (jar exit %s%s)\n' "$dest" "$name" "$rst" "${err:+, $err}" >>"$out/MISMATCHES.tsv"
            elif [ "$rst" -ne "$want_exit" ]; then
                printf '%s\t%s\texit %s, expected %s%s\n' "$dest" "$name" "$rst" "$want_exit" "${err:+ ($err)}" >>"$out/MISMATCHES.tsv"
            fi ;;
        esac
    done
done

# ---- provenance ------------------------------------------------------------------
{
    echo "# Frozen ArnoldC 1.x jar goldens"
    echo
    echo "Written by \`tools/freeze_jar_goldens.sh\` (REWRITE_PLAN §8 M1, §9 item 6); do not edit by hand."
    echo
    echo "- date: $(date -u +%Y-%m-%dT%H:%M:%SZ)"
    echo "- jar: $(basename "$jar"), SHA-256 $(sha256 "$jar")"
    echo "- java: $("$java" -version 2>&1 | head -n 1)"
    echo "- generators: \`gen_legacy --seed $seed\` with \`--count $count\`, \`--count $t1count --t1\` and \`--count $mrcount --multi-read\`"
    echo "- programs: $(($(wc -l <"$out/INDEX.tsv") - 2)); mismatches with gen_legacy: $(($(wc -l <"$out/MISMATCHES.tsv") - 2))"
    echo
    echo "See the header of tools/freeze_jar_goldens.sh for the layout and INDEX.tsv for every program."
} >"$out/README.md"

echo "freeze_jar_goldens.sh: wrote $out ($(($(wc -l <"$out/INDEX.tsv") - 2)) programs, $(($(wc -l <"$out/MISMATCHES.tsv") - 2)) mismatches)" >&2
