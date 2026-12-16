#!/bin/sh
# dogfood.sh - the M9 dogfood build convention (decision (d); mk/m9-tests.mk
# [contract]). Run from the repository root; POSIX sh only.
#
#   sh tools/dogfood.sh build NAME [ARNOLDC-FLAG...]
#       Builds the program dogfood/NAME (its main module is
#       dogfood/NAME/NAME.arnoldc; sibling modules are imported by bare
#       name, `COME WITH ME IF YOU WANT TO LIVE "lexer"`, and resolve
#       relative to the importing file, so no -I is needed) into
#       $DOGFOOD_OUT/NAME/NAME with
#           $DOGFOOD_ARNOLDC -O2 -Wall -Werror --keep-c [FLAGS] \
#               dogfood/NAME/NAME.arnoldc -o $DOGFOOD_OUT/NAME/NAME
#       and then checks the kept C ($DOGFOOD_OUT/NAME/NAME.c) the way the
#       runner's --strict-c does: $CC -std=c11 -Wall -Wextra -Wpedantic
#       -Werror -O2 -fwrapv -fno-strict-aliasing -c (with the builtin
#       redeclaration warning of the compiler family off, as in
#       tests/runner.c). ARNOLDC_SANITIZE in the environment (set by the
#       make targets when DOGFOOD_SAN is not empty) builds the program and
#       its runtime with sanitizers.
#   sh tools/dogfood.sh loc [MIN]
#       Prints the non-blank, non-comment line count of every program
#       dogfood/*/ (its *.arnoldc files, tests/ excluded; a comment line
#       starts with `//` or `SHUT UP` after optional blanks) and fails
#       when MIN is given and a program has at most MIN - 1 lines, i.e.
#       `loc 501` enforces "over 500".
#
# Environment (build): DOGFOOD_ARNOLDC (absolute path of the compiler),
# DOGFOOD_OUT (absolute output root), CC (default cc; may be several words).

set -u

usage() {
    echo "usage: sh tools/dogfood.sh build NAME [ARNOLDC-FLAG...] | loc [MIN]" >&2
    exit 2
}

[ $# -ge 1 ] || usage
[ -d dogfood ] || { echo "dogfood.sh: run from the repository root" >&2; exit 2; }

cmd=$1
shift

case $cmd in
build)
    [ $# -ge 1 ] || usage
    name=$1
    shift
    : "${DOGFOOD_ARNOLDC:?dogfood.sh: DOGFOOD_ARNOLDC is not set}"
    : "${DOGFOOD_OUT:?dogfood.sh: DOGFOOD_OUT is not set}"
    cc=${CC:-cc}
    src=dogfood/$name/$name.arnoldc
    out=$DOGFOOD_OUT/$name/$name
    [ -f "$src" ] || { echo "dogfood.sh: $src not found (the main module is dogfood/NAME/NAME.arnoldc)" >&2; exit 2; }
    mkdir -p "$DOGFOOD_OUT/$name" || exit 1
    rm -f "$out" "$out.c"
    echo "dogfood: build $name${ARNOLDC_SANITIZE:+ (ARNOLDC_SANITIZE=$ARNOLDC_SANITIZE)}"
    "$DOGFOOD_ARNOLDC" -O2 -Wall -Werror --keep-c "$@" "$src" -o "$out" || {
        echo "dogfood: FAIL $name: arnoldc -O2 -Wall -Werror failed" >&2
        exit 1
    }
    # --strict-c, as tests/runner.c does it (CC split into words on purpose)
    nobuiltin=
    ver=`$cc --version 2>/dev/null`
    case $ver in
    *clang*) nobuiltin=-Wno-incompatible-library-redeclaration ;;
    *gcc* | *GCC* | *"Free Software Foundation"*) nobuiltin=-Wno-builtin-declaration-mismatch ;;
    esac
    # shellcheck disable=SC2086
    $cc -std=c11 -Wall -Wextra -Wpedantic -Werror -O2 -fwrapv -fno-strict-aliasing $nobuiltin \
        -c -o "$DOGFOOD_OUT/$name/strict.o" "$out.c" || {
        echo "dogfood: FAIL $name: the generated C is not clean under -Wall -Wextra -Wpedantic -Werror -O2 ($cc)" >&2
        exit 1
    }
    rm -f "$DOGFOOD_OUT/$name/strict.o"
    ;;
loc)
    min=${1:-0}
    fail=0
    found=0
    for d in dogfood/*/; do
        d=${d%/}
        name=${d#dogfood/}
        files=`find "$d" -name '*.arnoldc' -type f ! -path "$d/tests/*" | LC_ALL=C sort`
        [ -n "$files" ] || continue
        found=1
        # shellcheck disable=SC2086
        n=`cat $files | awk '
            { sub(/^[ \t]+/, ""); sub(/[ \t\r]+$/, "") }
            $0 == "" { next }
            /^\/\// { next }
            /^SHUT UP([ \t]|$)/ { next }
            { n++ }
            END { print n + 0 }'`
        if [ "$min" -gt 0 ] && [ "$n" -lt "$min" ]; then
            echo "dogfood-loc: $name $n (FAIL: needs at least $min)"
            fail=1
        else
            echo "dogfood-loc: $name $n"
        fi
    done
    [ $found -eq 1 ] || echo "dogfood-loc: no programs under dogfood/"
    exit $fail
    ;;
*)
    usage
    ;;
esac
