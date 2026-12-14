#!/bin/sh
# make_data.sh DIR - write the clone test files (M7 decision (j)) into DIR.
# Deterministic, POSIX sh + awk + printf only (BSD and GNU userlands alike).
# Every file is listed in DIR/text.list (NUL-free: grep -F treats files
# with NUL bytes as binary and prints "Binary file ... matches", which
# grep_lite deliberately does not imitate) or DIR/binary.list (with NUL
# bytes: cat and wc only).
set -eu
LC_ALL=C
export LC_ALL
D=$1
rm -rf "$D"
mkdir -p "$D"
cd "$D"
: > empty.txt
printf 'I will be back\nhasta la vista\nno final newline' > no_newline.txt
printf 'GET TO THE CHOPPER\r\nget down\r\n\r\nCRLF ends here\r\n' > crlf.txt
printf '\n\n\n' > only_newlines.txt
printf '  leading and trailing  \n\tTabs\tand\vvertical\ftabs\f\n a  b   c    d \r\nend' > spaces.txt
printf 'Gr\303\274\303\237e aus \303\226sterreich\nna\303\257ve caf\303\251\n\342\202\254 100 \342\202\254\n\360\237\222\252 STRONG\n' > utf8.txt
# bytes 0x01..0xff except \n, eight per line, then the high bytes alone
awk 'BEGIN { for (i = 1; i < 256; i++) { if (i == 10) continue; printf "%c", i; if (++n % 8 == 0) printf "\n" } printf "\n" }' > highbytes.txt
printf 'x\200y \377z\nPLAIN line\n\201\202\203 back \376\n' > latin.txt
# NUL bytes (binary-ish): cat and wc only
printf 'a\000b\000\000c\nzero \000 words\n\000' > nul.bin
awk 'BEGIN { for (i = 0; i < 2048; i++) printf "%c", i % 256 }' > allbytes.bin
# long lines: 70 000, 140 000 and 300 000 bytes (> 64 KiB, std's block size)
awk 'BEGIN {
    for (i = 0; i < 70000; i++) printf "%c", 97 + i % 26; printf "\n"
    for (i = 0; i < 70000; i++) printf "ab"; printf " NEEDLE "; for (i = 0; i < 10; i++) printf "z"; printf "\n"
    printf "short\n"
    for (i = 0; i < 300000; i++) printf "%c", (i % 50 == 49) ? 32 : 65 + i % 26
}' > long_lines.txt
# many small files: a word list, numbers, a speech
awk 'BEGIN { split("get to the chopper hasta la vista baby i ll be back come with me if you want to live", w, " ");
    for (i = 1; i <= 400; i++) printf "%s %s\n", w[1 + i % 18], w[1 + (i * 7) % 18] }' > words.txt
awk 'BEGIN { for (i = 1; i <= 1000; i++) printf "%d\n", i * i }' > numbers.txt
for k in 1 2 3 4 5 6 7 8; do
    awk -v k=$k 'BEGIN { for (i = 0; i < k * 3; i++) printf "file %d line %d%s\n", k, i, (i % 3 == 0) ? " Back" : "" }' > many_$k.txt
done
cat > speech.txt <<'TXT'
Come with me if you want to live.
I'll be back.
Get to the chopper!
It's not a tumor!
Hasta la vista, baby.
Consider that a divorce.
You're fired.
Dillon! You son of a bitch!
TXT
ls *.txt | sort > text.list
ls *.bin | sort > binary.list
# a directory, as an unreadable stdin (in neither list)
mkdir adir
