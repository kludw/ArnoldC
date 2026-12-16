#!/bin/sh
# check_headers.sh - header conformance of the std/libc bindings
# (REWRITE_PLAN §9 item 7, M6 decision (m); `make test-headers`).
#
# usage: check_headers.sh ARNOLDC CC OUTDIR [LIBDIR]
#   ARNOLDC  the compiler; CC the C compiler (may be several words);
#   OUTDIR   scratch directory (recreated); LIBDIR the std/libc sources
#            (default: lib/std/libc next to this script's repository).
#
# For every module M of std/libc (stdio, stdlib, string, math, errno and,
# M7, posix):
#   1. a program use_M.arnoldc imports "std/libc/M" and takes EVERY function
#      the module binds as a fn value (so every extern prototype is emitted
#      and linked), and prints every c_int constant of the module;
#   2. `arnoldc --emit=c use_M.arnoldc` gives the exact C arnoldc emits;
#   3. conf_M.c = the REAL system header(s) of M, then `#undef` of every
#      bound name (C11 7.1.4: a library function may also be a macro, e.g.
#      the _FORTIFY_SOURCE memcpy), then that generated C, with each opaque
#      std record mapped to its real C type through the table below (FILE).
#      It must compile with `CC -std=c11 -Wall -Wextra -Wpedantic -Werror
#      -fsyntax-only` - the builtin-redeclaration warnings are NOT disabled
#      here, and a prototype that differs from the system's is a hard
#      "conflicting types" error anyway;
#   4. use_M is built and run (every symbol links, @link("m") included), and
#      its constants must equal the ones a C program prints from the real
#      headers (errno numbers differ between macOS and glibc: the module
#      picks them with a compile-time if on @os).
# Then (M6 review) the --emit-header header in C11 / C17 / C23 and C++11-20
# with a linked C++ host ($HEADERS_CXX, default derived from CC), and the
# C23 / C++ keyword names (E0623); see the sections below.
# Exit status 0 iff every module conforms.
set -u
ARNOLDC=$1
CC=$2
OUT=$3
HERE=$(cd "$(dirname "$0")" && pwd)
LIBDIR=${4:-$HERE/../../../lib/std/libc}

rm -rf "$OUT"
mkdir -p "$OUT" || exit 2
fail=0
nfun=0
ncon=0

# module -> real headers
headers_for() {
    case $1 in
    stdio) echo "stdio.h" ;;
    stdlib) echo "stdlib.h" ;;
    string) echo "string.h" ;;
    math) echo "math.h" ;;
    errno) echo "errno.h" ;;
    posix) echo "spawn.h sys/wait.h time.h unistd.h" ;;
    esac
}

# M7: feature-test macros a module's headers need to declare what it binds
# (glibc hides the POSIX functions under strict -std=c11 without them)
defines_for() {
    case $1 in
    posix) echo "#define _POSIX_C_SOURCE 200809L" ;;
    esac
}

# M7: the constant types a module's constants use besides c_int (each is
# printed as (int) by both sides)
const_types_for() {
    case $1 in
    posix) echo "c_int clockid" ;;
    *) echo "c_int" ;;
    esac
}

# RECORD TABLE: module -> "record real-C-type kind" triples, kind `opaque`
# (an opaque std record, always present), `opaque?` (an opaque record only
# some @os arms declare: mapped when the generated C has it) or `record`
# (M7: a record WITH a body, e.g. timespec: mapped to the real struct, and
# the generated layout assertions - sizeof, _Alignof and offsetof of every
# field - are checked against the REAL struct, the f_ field prefix dropped).
# The real type is one or two words ("struct timespec": written with `+`).
opaque_map() {
    case $1 in
    stdio) echo "FILE FILE opaque" ;;
    posix) echo "timespec struct+timespec record posix_spawn_file_actions_t posix_spawn_file_actions_t opaque? posix_spawnattr_t posix_spawnattr_t opaque?" ;;
    esac
}

# The mangled name segment of a record name (REWRITE_PLAN §4.9: `_` doubled,
# then prefixed with the encoded length): posix_spawnattr_t ->
# 19posix__spawnattr__t. The std record names are [A-Za-z0-9_] only.
mangled_seg() {
    enc=$(echo "$1" | sed 's/_/__/g')
    echo "${#enc}$enc"
}

# map_records MODULE < generated.c > conformance-body.c
# For a `record`, the generated `struct t_..__Nname { TYPE f_x; ... };` (whose
# tag stays, unused) also yields one assertion per field that the REAL
# member has exactly that C type: _Generic(((t_..__Nname *)0)->x, TYPE: 1,
# default: 0), so {c_int, c_long} vs {long, long} is caught even where the
# padding makes the offsets agree.
map_records() {
    script=""
    recs=""
    set -- $(opaque_map "$1")
    while [ $# -ge 3 ]; do
        real=$(echo "$2" | tr '+' ' ')
        seg=$(mangled_seg "$1")
        script="$script
s/^typedef struct \(t_[A-Za-z0-9_]*__$seg\) \1;/typedef $real \1; \/* std record -> the real C type *\//"
        if [ "$3" = record ]; then
            script="$script
/^_Static_assert(offsetof(t_[A-Za-z0-9_]*__$seg, f_/s/, f_/, /"
            recs="$recs $seg"
        fi
        shift 3
    done
    tmp_gen=$(cat)
    printf '%s\n' "$tmp_gen" | sed "$script"
    for r in $recs; do
        printf '%s\n' "$tmp_gen" | awk -v r="$r" '
            $0 ~ "^struct t_[A-Za-z0-9_]*__" r " {$" { name = $2; inside = 1; next }
            inside && /^};/ { inside = 0; next }
            inside && /^    .* f_[A-Za-z0-9_]*;$/ {
                line = $0; sub(/^    /, "", line); sub(/;$/, "", line)
                field = line; sub(/.* f_/, "", field)
                type = line; sub(/ f_[A-Za-z0-9_]*$/, "", type)
                printf "_Static_assert(_Generic(((%s *)0)->%s, %s: 1, default: 0), \"%s.%s has C type %s\");\n", name, field, type, name, field, type
                n++
            }
            END { if (n == 0) print "#error no fields found for record " r }'
    done
}

for m in stdio stdlib string math errno posix; do
    src=$LIBDIR/$m.arnoldc
    if [ ! -r "$src" ]; then
        echo "test-headers: FAIL $m: cannot read $src"
        fail=1
        continue
    fi
    # bound function names, constants (c_int IT CAN'T BE BARGAINED WITH lines)
    funs=$(sed -n "s/^[[:space:]]*I'M A FRIEND OF SARAH CONNOR \([A-Za-z_][A-Za-z0-9_]*\)(.*/\1/p" "$src")
    cons=$(for ty in $(const_types_for $m); do
        sed -n "s/^[[:space:]]*IT CAN'T BE BARGAINED WITH \([A-Za-z_][A-Za-z0-9_]*\): $ty .*/\1/p" "$src"
    done | sort -u)
    vfuns=$(sed -n "s/^[[:space:]]*I'M A FRIEND OF SARAH CONNOR \([A-Za-z_][A-Za-z0-9_]*\)(.*c_va_list.*/\1/p" "$src")
    prog=$OUT/use_$m.arnoldc
    {
        echo "// generated by tests/ffi/headers/check_headers.sh"
        echo "COME WITH ME IF YOU WANT TO LIVE \"std/libc/$m\""
        echo "IT'S SHOWTIME"
        echo "HEY CHRISTMAS TREE never: bool"
        echo "BECAUSE I'M GOING TO SAY PLEASE never"
        echo "    DO IT NOW forward(\"\")"
        echo "YOU HAVE NO RESPECT FOR LOGIC"
        i=0
        for f in $funs; do
            if [ -n "$(echo "$vfuns" | grep -x "$f")" ]; then
                echo "TALK TO THE HAND \"$f \", 1"
                continue
            fi
            echo "HEY CHRISTMAS TREE f$i YOU SET US UP $m.$f"
            echo "TALK TO THE HAND \"$f \", f$i != @PLAIN ZERO"
            i=$((i + 1))
        done
        for k in $cons; do
            echo "TALK TO THE HAND \"$k \", $m.$k"
        done
        echo "YOU HAVE BEEN TERMINATED"
        # externs taking a c_va_list cannot be fn values (E0621): call each
        # once with @va_rest() from a variadic function that never runs
        # (pointers are passed through a *void local, not as null
        # constants, so gcc's -Wnonnull has nothing to say)
        echo "LISTEN TO ME VERY CAREFULLY forward(fmt: *const c_char, ...)"
        echo "    HEY CHRISTMAS TREE p_v: *void"
        sed -n "s/^[[:space:]]*I'M A FRIEND OF SARAH CONNOR \([A-Za-z_][A-Za-z0-9_]*\)(\(.*c_va_list.*\)).*/\1|\2/p" "$src" |
            awk -F'|' -v m="$m" -v cop="I'M A COP YOU IDIOT(" '{
                n = split($2, ps, ", "); args = ""
                for (k = 1; k <= n; k++) {
                    t = ps[k]; sub(/^[^:]*: /, "", t)
                    gsub(/\*FILE/, "*" m ".FILE", t)
                    a = (t == "c_va_list") ? "@va_rest()" : (t == "*const c_char") ? "fmt" : \
                        (t ~ /^\*/ || t ~ /^fn\(/) ? cop t ", p_v)" : "0"
                    args = args (k > 1 ? ", " : "") a
                }
                printf "    DO IT NOW %s.%s(%s)\n", m, $1, args
            }'
        echo "HASTA LA VISTA, BABY"
    } > "$prog"
    # 2. the generated C
    if ! "$ARNOLDC" --emit=c "$prog" -o "$OUT/use_$m.gen.c" > "$OUT/use_$m.emit.log" 2>&1; then
        echo "test-headers: FAIL $m: arnoldc --emit=c failed"
        sed 's/^/  | /' "$OUT/use_$m.emit.log" | head -30
        fail=1
        continue
    fi
    # 3. the conformance TU
    conf=$OUT/conf_$m.c
    {
        echo "/* conf_$m.c: the real <$(headers_for $m)>, then arnoldc's own prototypes */"
        defines_for $m
        for h in $(headers_for $m); do echo "#include <$h>"; done
        echo "#include <stdarg.h>"
        for f in $funs; do echo "#undef $f"; done
        # typedef struct t_..4FILE t_..4FILE;  ->  typedef FILE t_..4FILE;
        map_records $m < "$OUT/use_$m.gen.c"
    } > "$conf"
    missing=""
    set -- $(opaque_map $m)
    while [ $# -ge 3 ]; do
        if [ "$3" != "opaque?" ] && ! grep -q "^typedef $(echo "$2" | tr '+' ' ') t_[A-Za-z0-9_]*__$(mangled_seg "$1"); /\* std record" "$conf"; then
            missing="$missing $1"
        fi
        shift 3
    done
    if [ -n "$missing" ]; then
        echo "test-headers: FAIL $m: no record typedef to map in the generated C for:$missing (table: $(opaque_map $m))"
        fail=1
        continue
    fi
    # shellcheck disable=SC2086
    if ! $CC -std=c11 -Wall -Wextra -Wpedantic -Werror -fsyntax-only "$conf" > "$OUT/conf_$m.log" 2>&1; then
        echo "test-headers: FAIL $m: arnoldc's prototypes do not match the system's <$(headers_for $m)>"
        sed 's/^/  | /' "$OUT/conf_$m.log" | head -40
        fail=1
        continue
    fi
    # 4. link, run, constants
    if ! "$ARNOLDC" "$prog" -o "$OUT/use_$m" > "$OUT/use_$m.build.log" 2>&1; then
        echo "test-headers: FAIL $m: building use_$m failed"
        sed 's/^/  | /' "$OUT/use_$m.build.log" | head -30
        fail=1
        continue
    fi
    if ! "$OUT/use_$m" > "$OUT/use_$m.out" 2> "$OUT/use_$m.err"; then
        echo "test-headers: FAIL $m: use_$m exited with an error"
        sed 's/^/  | /' "$OUT/use_$m.err" | head -10
        fail=1
        continue
    fi
    if [ -n "$cons" ]; then
        cprog=$OUT/consts_$m.c
        {
            defines_for $m
            for h in $(headers_for $m); do echo "#include <$h>"; done
            echo "#include <stdio.h>"
            echo "int main(void) {"
            for k in $cons; do printf '    printf("%s %%d\\n", (int)(%s));\n' "$k" "$k"; done
            echo "    return 0;"
            echo "}"
        } > "$cprog"
        # shellcheck disable=SC2086
        if ! $CC -std=c11 -o "$OUT/consts_$m" "$cprog" > "$OUT/consts_$m.log" 2>&1; then
            echo "test-headers: FAIL $m: the C constants program does not compile"
            sed 's/^/  | /' "$OUT/consts_$m.log" | head -20
            fail=1
            continue
        fi
        "$OUT/consts_$m" > "$OUT/consts_$m.out"
        for k in $cons; do grep "^$k " "$OUT/use_$m.out"; done > "$OUT/use_$m.consts"
        if ! cmp -s "$OUT/use_$m.consts" "$OUT/consts_$m.out"; then
            echo "test-headers: FAIL $m: constants differ from the system headers (< std/libc, > C):"
            diff "$OUT/use_$m.consts" "$OUT/consts_$m.out" | sed 's/^/  | /'
            fail=1
            continue
        fi
    fi
    nf=$(echo $funs | wc -w | tr -d ' ')
    nc=$(echo $cons | wc -w | tr -d ' ')
    nfun=$((nfun + nf))
    ncon=$((ncon + nc))
    echo "test-headers: ok $m ($nf functions, $nc constants)"
done
# RESERVED NAMES (E0623, decision (e)): every macro the C compiler
# predefines in -std=c11, every macro or typedef name the user TU's
# freestanding headers (<stdint.h> <stddef.h> <stdbool.h> <stdarg.h>, the
# only ones arnold_rt_api.h includes) bring in, and the runtime header's own
# macros, as the name of an extern variable: arnoldc must either reject it
# with a precise error on its line, or accept it and generate C that
# compiles (`#undef` of a `_name` header macro) - never an internal compiler
# error. Pass 1 finds the rejected names; pass 2 compiles a program USING
# every accepted one to an object.
rn=$OUT/reserved
mkdir -p "$rn"
printf '#include <stdint.h>\n#include <stddef.h>\n#include <stdbool.h>\n#include <stdarg.h>\n' > "$rn/tu.c"
# shellcheck disable=SC2086
if ! $CC -std=c11 -dM -E "$rn/tu.c" > "$rn/macros.txt" 2> "$rn/cc.log" ||
   ! $CC -std=c11 -E -P "$rn/tu.c" > "$rn/pp.txt" 2>> "$rn/cc.log"; then
    echo "test-headers: FAIL reserved names: the C compiler failed on the freestanding headers"
    sed 's/^/  | /' "$rn/cc.log" | head -10
    fail=1
else
    {
        sed -n 's/^#define \([A-Za-z_][A-Za-z0-9_]*\).*/\1/p' "$rn/macros.txt"
        tr ';' '\n' < "$rn/pp.txt" | grep 'typedef' | sed -n 's/.*[^A-Za-z0-9_]\([A-Za-z_][A-Za-z0-9_]*\)[] []*$/\1/p'
        sed -n 's/^# *define \([A-Za-z_][A-Za-z0-9_]*\).*/\1/p' "$HERE/../../../runtime/arnold_rt_api.h"
        echo ARNOLD_RT_API_H # the include guard's spelling before M6 (findable by users of old outputs)
    } | sort -u > "$rn/names.txt"
    : > "$rn/prog.arnoldc"
    while IFS= read -r name; do
        echo "I'M A FRIEND OF SARAH CONNOR $name: c_int" >> "$rn/prog.arnoldc"
    done < "$rn/names.txt"
    printf "IT'S SHOWTIME\nYOU HAVE BEEN TERMINATED\n" >> "$rn/prog.arnoldc"
    "$ARNOLDC" --emit=c --error-limit=0 --diag-format=json "$rn/prog.arnoldc" > /dev/null 2> "$rn/diags.json"
    sed -n 's/^{"code":"\(E[0-9]*\)","severity":"error","file":"[^"]*","line":\([0-9]*\),.*/\2/p' "$rn/diags.json" |
        sort -u > "$rn/error_lines.txt"
    : > "$rn/accepted.txt"
    k=0
    nrej=0
    while IFS= read -r name; do
        k=$((k + 1))
        if grep -qx "$k" "$rn/error_lines.txt"; then nrej=$((nrej + 1)); else echo "$name" >> "$rn/accepted.txt"; fi
    done < "$rn/names.txt"
    {
        while IFS= read -r name; do echo "I'M A FRIEND OF SARAH CONNOR $name: c_int"; done < "$rn/accepted.txt"
        echo "IT'S SHOWTIME"
        while IFS= read -r name; do echo "TALK TO THE HAND $name"; done < "$rn/accepted.txt"
        echo "YOU HAVE BEEN TERMINATED"
    } > "$rn/accepted.arnoldc"
    nacc=$(wc -l < "$rn/accepted.txt" | tr -d ' ')
    if grep -q '"E0699"' "$rn/diags.json"; then
        echo "test-headers: FAIL reserved names: internal compiler error in pass 1"
        grep '"E0699"' "$rn/diags.json" | head -3 | sed 's/^/  | /'
        fail=1
    elif ! "$ARNOLDC" -c --cc="$(echo $CC | cut -d' ' -f1)" "$rn/accepted.arnoldc" -o "$rn/accepted.o" > "$rn/accepted.log" 2>&1; then
        echo "test-headers: FAIL reserved names: accepted as extern names, but the generated C does not compile:"
        sed 's/^/  | /' "$rn/accepted.log" | head -20
        fail=1
    else
        echo "test-headers: ok reserved names ($nrej compiler / freestanding-header names rejected, $nacc accepted and compiled)"
    fi
fi
# THE --emit-header HEADER IN C AND C++ (M6 review: C++ hosts, C23): the
# header of cxx_api.arnoldc (copied as api.arnoldc, so its names are
# t_3api__...) must compile with `-Wall -Wextra -Wpedantic -Werror` as C11,
# C17 and C23 (each -std the C compiler knows), and as C++11, 14, 17 and 20
# with the C++ compiler ($HEADERS_CXX, else derived from CC: clang ->
# clang++, gcc -> g++, cc -> c++); cxx_host.cpp, a C++ host, links with the
# object and the runtime and must print what the ArnoldC side computed.
# c_host.c (M9 review), a C host in each C standard, ends non-void
# functions with calls to the @noreturn exports under -Wreturn-type.
hx=$OUT/header-langs
mkdir -p "$hx"
cp "$HERE/cxx_api.arnoldc" "$hx/api.arnoldc"
cc1=$(echo $CC | cut -d' ' -f1)
if [ -n "${HEADERS_CXX:-}" ]; then
    CXX=$HEADERS_CXX
else
    case $cc1 in
    *clang*) CXX=$(echo "$cc1" | sed 's/clang\([^/]*\)$/clang++\1/') ;;
    *gcc*) CXX=$(echo "$cc1" | sed 's/gcc\([^/]*\)$/g++\1/') ;;
    *) CXX=$(echo "$cc1" | sed 's/cc$/c++/') ;;
    esac
fi
if ! "$ARNOLDC" -c --cc="$cc1" "$hx/api.arnoldc" -o "$hx/api.o" --emit-header="$hx/api.h" > "$hx/api.log" 2>&1; then
    echo "test-headers: FAIL header languages: arnoldc -c --emit-header failed"
    sed 's/^/  | /' "$hx/api.log" | head -20
    fail=1
else
    nlang=0
    rt=$("$ARNOLDC" --cc="$cc1" --print-runtime)
    : > "$hx/empty.c"
    for std in c11 c17 c2x c23; do
        # shellcheck disable=SC2086
        $CC -std=$std -fsyntax-only "$hx/empty.c" > /dev/null 2>&1 || continue
        # shellcheck disable=SC2086
        if ! $CC -std=$std -Wall -Wextra -Wpedantic -Werror -fsyntax-only -x c "$hx/api.h" > "$hx/c_$std.log" 2>&1; then
            echo "test-headers: FAIL header languages: the header is not valid -std=$std"
            sed 's/^/  | /' "$hx/c_$std.log" | head -20
            fail=1
        # M9 review: a C host whose non-void functions end in a call to a
        # @noreturn export (-Wreturn-type), linked and run: it prints "C 1"
        # and exits 3 through api_die's exported wrapper
        # shellcheck disable=SC2086
        elif ! $CC -std=$std -Wall -Wextra -Wpedantic -Werror -I "$hx" "$HERE/c_host.c" "$hx/api.o" "$rt" -lm \
            -o "$hx/c_host_$std" > "$hx/c_host_$std.log" 2>&1; then
            echo "test-headers: FAIL header languages: the C host does not compile as -std=$std (noreturn exports)"
            sed 's/^/  | /' "$hx/c_host_$std.log" | head -20
            fail=1
        else
            "$hx/c_host_$std" > "$hx/c_host_$std.out" 2>&1
            st=$?
            if [ $st -ne 3 ] || [ "$(cat "$hx/c_host_$std.out")" != "C 1" ]; then
                echo "test-headers: FAIL header languages: the -std=$std C host exited $st (want 3) and printed:"
                sed 's/^/  | /' "$hx/c_host_$std.out" | head -5
                fail=1
            fi
        fi
        nlang=$((nlang + 1))
    done
    if ! command -v "$CXX" > /dev/null 2>&1; then
        echo "test-headers: note: no C++ compiler ($CXX): the C++ header checks are skipped"
    else
        : > "$hx/empty.cpp"
        for std in c++11 c++14 c++17 c++20; do
            "$CXX" -std=$std -fsyntax-only "$hx/empty.cpp" > /dev/null 2>&1 || continue
            if ! "$CXX" -std=$std -Wall -Wextra -Wpedantic -Werror -I "$hx" "$HERE/cxx_host.cpp" "$hx/api.o" "$rt" -lm \
                -o "$hx/host_$std" > "$hx/cxx_$std.log" 2>&1; then
                echo "test-headers: FAIL header languages: the header does not compile as $std ($CXX)"
                sed 's/^/  | /' "$hx/cxx_$std.log" | head -20
                fail=1
            elif [ "$("$hx/host_$std")" != "$(printf 'api_sum 125\nC++ 125 5 7 9 16')" ]; then
                echo "test-headers: FAIL header languages: the $std host printed:"
                "$hx/host_$std" 2>&1 | sed 's/^/  | /' | head -5
                fail=1
            fi
            nlang=$((nlang + 1))
        done
    fi
    echo "test-headers: ok header languages ($nlang C / C++ standards: $($CC --version 2>&1 | head -1); C++: $CXX)"
fi
# C23 AND C++ KEYWORDS (E0623): the full C23 keyword list (and the names
# C23's <stddef.h> / <stdint.h> add) as extern variables and as @export
# names, and every C++20 keyword as an @export name, are each rejected on
# their own line; arnoldc never emits a header that a C23 or C++ compiler
# rejects for a symbol's name.
kw=$OUT/keywords
mkdir -p "$kw"
c23="alignas alignof auto bool break case char const constexpr continue default do double else enum extern false
float for goto if inline int long nullptr register restrict return short signed sizeof static static_assert struct
switch thread_local true typedef typeof typeof_unqual union unsigned void volatile while _Alignas _Alignof _Atomic
_BitInt _Bool _Complex _Decimal128 _Decimal32 _Decimal64 _Generic _Imaginary _Noreturn _Static_assert _Thread_local
nullptr_t unreachable INT8_WIDTH INT64_WIDTH UINT32_WIDTH INTPTR_WIDTH SIZE_WIDTH PTRDIFF_WIDTH WCHAR_WIDTH"
cxx="alignas alignof and and_eq asm auto bitand bitor bool break case catch char char8_t char16_t char32_t class
compl concept const consteval constexpr constinit const_cast continue co_await co_return co_yield decltype default
delete do double dynamic_cast else enum explicit export extern false float for friend goto if inline int long
mutable namespace new noexcept not not_eq nullptr operator or or_eq private protected public register
reinterpret_cast requires return short signed sizeof static static_assert static_cast struct switch template this
thread_local throw true try typedef typeid typename union unsigned using virtual void volatile wchar_t while xor
xor_eq"
{
    for n in $c23; do echo "I'M A FRIEND OF SARAH CONNOR $n: c_int"; done
    k=0
    for n in $c23 $cxx; do
        echo "@export(\"$n\")"
        echo "LISTEN TO ME VERY CAREFULLY f$k() GIVE THESE PEOPLE AIR i32"
        echo "    I'LL BE BACK $k"
        echo "HASTA LA VISTA, BABY"
        k=$((k + 1))
    done
} > "$kw/prog.arnoldc"
"$ARNOLDC" -c --error-limit=0 --diag-format=json "$kw/prog.arnoldc" -o "$kw/prog.o" > /dev/null 2> "$kw/diags.json"
sed -n 's/^{"code":"E0623","severity":"error","file":"[^"]*","line":\([0-9]*\),.*/\1/p' "$kw/diags.json" | sort -un > "$kw/got.txt"
{
    k=0
    for n in $c23; do k=$((k + 1)); echo $k; done
    for n in $c23 $cxx; do k=$((k + 1)); echo $k; k=$((k + 3)); done
} | sort -un > "$kw/want.txt"
nkw=$(wc -l < "$kw/want.txt" | tr -d ' ')
if ! cmp -s "$kw/got.txt" "$kw/want.txt"; then
    echo "test-headers: FAIL C23 / C++ keywords: not every name is E0623 on its line (< got, > want):"
    diff "$kw/got.txt" "$kw/want.txt" | head -20 | sed 's/^/  | /'
    fail=1
elif grep -q '"E0699"' "$kw/diags.json"; then
    echo "test-headers: FAIL C23 / C++ keywords: internal compiler error"
    fail=1
else
    echo "test-headers: ok C23 / C++ keywords ($nkw extern / @export names rejected with E0623)"
fi
# THE HEADER'S OWN NAMES (E0623): every name the --emit-header header of
# cxx_api.arnoldc itself defines - each `#define` (include guard,
# ARNOLDC_DEF_<type> guards, the ARNOLDC_H_* compatibility macros, enum
# member macros) and each type name (t_..., ar_str...) - is rejected as an
# @export name, so no export can collide with the header around it.
if [ -f "$hx/api.h" ]; then
    hn=$OUT/header-names
    mkdir -p "$hn"
    {
        sed -n 's/^#define \([A-Za-z_][A-Za-z0-9_]*\).*/\1/p' "$hx/api.h"
        grep -o '\(t_\|ar_\)[A-Za-z0-9_]*' "$hx/api.h"
    } | sort -u > "$hn/names.txt"
    {
        k=0
        while read -r n; do
            echo "@export(\"$n\")"
            echo "LISTEN TO ME VERY CAREFULLY f$k() GIVE THESE PEOPLE AIR i32"
            echo "    I'LL BE BACK $k"
            echo "HASTA LA VISTA, BABY"
            k=$((k + 1))
        done < "$hn/names.txt"
    } > "$hn/prog.arnoldc"
    "$ARNOLDC" -c --error-limit=0 --diag-format=json "$hn/prog.arnoldc" -o "$hn/prog.o" > /dev/null 2> "$hn/diags.json"
    sed -n 's/^{"code":"E0623","severity":"error","file":"[^"]*","line":\([0-9]*\),.*/\1/p' "$hn/diags.json" \
        | sort -un > "$hn/got.txt"
    awk '{ print 4 * (NR - 1) + 1 }' "$hn/names.txt" | sort -un > "$hn/want.txt"
    nhn=$(wc -l < "$hn/want.txt" | tr -d ' ')
    if [ "$nhn" -lt 10 ] || ! grep -q '^ARNOLDC_H_ASSERT_$' "$hn/names.txt"; then
        echo "test-headers: FAIL header names: found only $nhn names in the header (the scan is broken)"
        fail=1
    elif ! cmp -s "$hn/got.txt" "$hn/want.txt"; then
        echo "test-headers: FAIL header names: an @export may take a name the header defines (< got, > want lines):"
        diff "$hn/got.txt" "$hn/want.txt" | head -20 | sed 's/^/  | /'
        fail=1
    else
        echo "test-headers: ok header names ($nhn names the header defines rejected as @export names)"
    fi
fi
if [ $fail -ne 0 ]; then
    echo "test-headers: FAILED"
    exit 1
fi
echo "test-headers: OK: $nfun bound functions and $ncon constants match the system headers ($($CC --version 2>&1 | head -1))"
