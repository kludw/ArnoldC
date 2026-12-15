# W0638 (off by default, -Wruntime-cache): no writable runtime cache
# directory, so the runtime is built in the temp dir. The hook is the
# cache location itself: XDG_CACHE_HOME naming a regular file (the cache
# would be XDG_CACHE_HOME/arnoldc, which cannot be created, also by root).
# COVERS: W0638
. "$CLI_SRC/tests/cli/lib/common.sh"

write_prog ok.arnoldc hello
: > notadir
XDG_CACHE_HOME=$PWD/notadir
export XDG_CACHE_HOME

# off by default: silent, and the build works
ac --plain ok.arnoldc -o prog
expect_status 0
expect_no_diag W0638
[ "$(./prog)" = hello ] || fail "the program does not print hello"
rm -f prog

ac --plain -Wruntime-cache run ok.arnoldc
expect_status 0
expect_diag warning W0638 'no writable runtime cache directory; building the runtime in the temp dir'
[ "$(cat out.txt)" = hello ] || fail "the program did not print hello"

# promoted by -Werror: an error, and no executable is left behind
ac --plain -Wruntime-cache -Werror ok.arnoldc -o prog
expect_status 1
expect_diag error W0638
[ -e prog ] && fail "an executable was written under -Werror"

# with a writable cache the warning goes away
XDG_CACHE_HOME=$PWD/cache
ac --plain -Wruntime-cache ok.arnoldc -o prog
expect_status 0
expect_no_diag W0638
exit 0
