# E0631: an output path cannot be written: -o in a missing directory, -o
# naming a directory, --emit=c / --emit-header into a missing directory,
# and `arnoldc fmt` on a write-protected file (review fix: the rename over
# it used to replace it silently). The C compiler is never reached
# (checked before it runs).
# COVERS: E0631
. "$CLI_SRC/tests/cli/lib/common.sh"

write_prog ok.arnoldc hello
mkdir adir

ac --plain ok.arnoldc -o nodir/prog
expect_status 1
expect_diag error E0631 'cannot write `nodir/prog`: directory `nodir` does not exist'
expect_only_errors E0631

ac --plain ok.arnoldc -o adir
expect_status 1
expect_diag error E0631 'output `adir` is a directory'

ac --plain --emit=c ok.arnoldc -o nodir/ok.c
expect_status 1
expect_diag error E0631 'cannot write `nodir/ok.c`'

ac --plain --emit-header=nodir/ok.h ok.arnoldc
expect_status 1
expect_diag error E0631 'cannot write `nodir/ok.h`'

[ -e nodir ] && fail "nodir was created"

# fmt never rewrites a read-only file. Whether mode 444 makes it read-only
# is probed, not assumed from the uid: root can write anything, and some file
# systems ignore modes (a docker virtiofs bind mount); fmt asks access(2)
# too, so where the file is still writable that part is skipped.
printf "IT'S SHOWTIME\n        TALK TO THE HAND 1\nYOU HAVE BEEN TERMINATED\n" > ro.arnoldc
cp ro.arnoldc ro.orig
chmod 444 ro.arnoldc
if [ -w ro.arnoldc ]; then
    echo "note: ro.arnoldc is still writable after chmod 444 (root, or modes not enforced): read-only part skipped"
    chmod 644 ro.arnoldc
else
    ac --plain fmt ro.arnoldc
    expect_status 1

    expect_diag error E0631 "the file is read-only"
    cmp -s ro.arnoldc ro.orig || fail "the read-only file was rewritten"
    ls -l ro.arnoldc | grep -q '^-r--r--r--' || fail "the mode changed"
    ac --plain fmt --stdout ro.arnoldc
    expect_status 0
    chmod 644 ro.arnoldc
fi
exit 0
