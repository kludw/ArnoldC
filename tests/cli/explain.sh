# `arnoldc explain`: a code in any case (and pasted as `error[E0302]`),
# --list, --plain and the banner, and E0640 for an unknown or malformed
# code (exit 1) with its did-you-mean; usage errors exit 2 (E0637).
# COVERS: E0640
. "$CLI_SRC/tests/cli/lib/common.sh"

ac --plain explain e0302
expect_status 0
[ "$(head -n 1 out.txt)" = "E0302: mismatched types: no implicit conversion (cast with I'M A COP YOU IDIOT)" ] ||
    fail "explain --plain e0302 does not start with the title: $(head -n 1 out.txt)"
[ -s err.txt ] && fail "explain wrote to stderr"
grep -E '^    IT.S SHOWTIME$' out.txt > /dev/null || fail "the example is not indented code"
grep -E 'EXPECT-|^```|<!--' out.txt && fail "runner directives, fences or doctest comments were printed"

ac --plain explain 'error[E0302]'
expect_status 0
[ "$(head -n 1 out.txt)" = "E0302: mismatched types: no implicit conversion (cast with I'M A COP YOU IDIOT)" ] ||
    fail "error[E0302] is not accepted"

# without --plain: the banner first (no colour when stdout is not a TTY)
ac explain W0407
expect_status 0
[ "$(head -n 1 out.txt)" = "WHAT THE FUCK DID I DO WRONG" ] || fail "no banner without --plain"
grep -F "$(printf '\033')" out.txt > /dev/null && fail "colour on a pipe"
ac --color=always explain W0407
grep -F "$(printf '\033')[1m" out.txt > /dev/null || fail "no colour with --color=always"
ac --plain --color=always explain W0407
grep -F "$(printf '\033')" out.txt > /dev/null && fail "colour with --plain"

# --list: every code of codes.def, once, in order
ac explain --list
expect_status 0
sed -n 's/^X(\([EW][0-9]*\),.*/\1/p' "$CLI_SRC/src/diag/codes.def" > want.txt
cut -d' ' -f1 out.txt > got.txt
cmp -s want.txt got.txt || fail "explain --list does not list exactly the codes of codes.def"
grep -E '^W0407  warning  \[-Wchain-step-mix\] ' out.txt > /dev/null || fail "warning line format"
grep -E '^W0638  warning  \[-Wruntime-cache, off by default\] ' out.txt > /dev/null || fail "off-by-default format"
grep -E '^E0302  error    mismatched types' out.txt > /dev/null || fail "error line format"

# E0640 with did-you-mean
ac --plain explain W0302
expect_status 1
expect_diag error E0640 'unknown diagnostic code `W0302`'
grep -F 'did you mean `E0302`?' err.txt > /dev/null || fail "no did-you-mean for W0302"
[ -s out.txt ] && fail "something was printed on stdout"
ac --plain explain e302
expect_status 1
grep -F 'did you mean `E0302`?' err.txt > /dev/null || fail "no did-you-mean for e302"
ac --plain explain E0999
expect_status 1
grep -F 'did you mean `E0199`, `E0699`?' err.txt > /dev/null || fail "no did-you-mean for E0999"
ac --plain explain banana
expect_status 1
expect_diag error E0640 'unknown diagnostic code `banana`'
grep -F 'did you mean' err.txt > /dev/null && fail "a did-you-mean for banana"
ac --diag-format=json explain E9999
expect_status 1
grep -F '"E0640"' err.txt > /dev/null || fail "no E0640 in the JSON diagnostics"

# usage errors exit 2
ac --plain explain
expect_status 2
expect_diag error E0637
ac --plain explain E0302 W0407
expect_status 2
expect_diag error E0637
ac --plain explain --list E0302
expect_status 2
expect_diag error E0637
ac --plain explain -O2 E0302
expect_status 2
expect_diag error E0637
# an unknown option is ONE usage error, not also "needs a code" (review fix)
ac --plain explain --bogus
expect_status 2
expect_diag error E0637 'unknown option `--bogus`'
[ "$(grep -c 'error\[E0637\]' err.txt)" -eq 1 ] || { cat err.txt; fail "explain --bogus: more than one E0637"; }
ac --plain explain
expect_diag error E0637 'needs a code'
exit 0
