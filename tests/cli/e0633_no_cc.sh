# E0633: no usable C compiler: --cc naming a missing program, CC naming a
# missing path (as explicit as --cc: no fallback), --cc naming a program
# that is neither clang nor gcc. `check` needs no C compiler.
# COVERS: E0633
. "$CLI_SRC/tests/cli/lib/common.sh"

write_prog ok.arnoldc hello

ac --plain --cc=/nonexistent/cc ok.arnoldc -o prog
expect_status 1
expect_diag error E0633 'no usable C compiler found (tried `/nonexistent/cc` from --cc)'
expect_only_errors E0633
[ -e prog ] && fail "an executable was written"

status=0
CC=/nonexistent/cc "$ARNOLDC" --plain run ok.arnoldc > out.txt 2> err.txt || status=$?
expect_status 1
expect_diag error E0633 'from the CC environment variable'
[ -s out.txt ] && fail "the program ran"

# a program that answers --version but is no C compiler
cat > notcc <<'EOS'
#!/bin/sh
echo "notcc 1.0 (definitely not a C compiler)"
exit 0
EOS
chmod +x notcc
ac --plain --cc="$PWD/notcc" ok.arnoldc -o prog
expect_status 1
expect_diag error E0633 "notcc"

# check, fmt and the dumps never need one
ac --plain --cc=/nonexistent/cc check ok.arnoldc
expect_status 0
ac --plain --cc=/nonexistent/cc --emit=c ok.arnoldc -o ok.c
expect_status 0
[ -s ok.c ] || fail "--emit=c wrote nothing"
exit 0
