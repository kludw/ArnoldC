#!/bin/sh
# tools/release.sh VERSION - prepare release VERSION of ArnoldC 2 (M9,
# decision (h)). It never tags, pushes or publishes anything: it checks,
# builds, writes the Homebrew formula and PRINTS the commands for you.
#
#   1. checks: a git checkout, run from anywhere inside it; HEAD is the
#      branch master (the Homebrew formula's `head` and README's
#      from-source instructions build master, so a release is tagged there:
#      merge the rewrite into master first); the work tree is clean (no
#      changes, no untracked files that .gitignore does not exclude);
#      VERSION is ARNOLDC_VERSION of src/compiler.h (the single source of
#      the version); CHANGELOG.md has a `## VERSION` section; the tag
#      vVERSION does not exist yet;
#   2. make distcheck with SOURCE_DATE_EPOCH = the time of HEAD's commit
#      (what `make dist` uses anyway in a clean tree): the tarball
#      dist/arnoldc-VERSION.tar.gz is built by tools/mkdist.c byte for byte
#      the same on every machine, so the CI release job, which builds it
#      again from the tag, uploads exactly this file;
#   3. writes VERSION's url and the tarball's sha256 into
#      packaging/homebrew/arnoldc.rb (checked with `ruby -c` when ruby is
#      installed) - the only file it changes;
#   4. prints the git tag / push / gh release commands to run, in order
#      (the CI release job attaches the same filled-in formula to the
#      release as arnoldc.rb; README's Homebrew instructions use it).
#
# Environment: MAKE (default make), JOBS (passed to make), RELEASE_SKIP_CLEAN=1
# skips the clean-tree check and RELEASE_ANY_BRANCH=1 the master check (to
# rehearse on a work in progress: the tarball then contains the uncommitted
# files, so never publish such a run).
# Exit status: 0 ready, 1 a check failed, 2 usage.
set -eu

die() {
    echo "release: $*" >&2
    exit 1
}

if [ $# -ne 1 ] || [ -z "$1" ]; then
    echo "usage: tools/release.sh VERSION    (e.g. tools/release.sh 2.0.0)" >&2
    exit 2
fi
version=$1
case $version in
    v*) die "give the version without the v: tools/release.sh ${version#v}" ;;
esac
if ! printf '%s\n' "$version" | grep -Eq '^[0-9]+\.[0-9]+\.[0-9]+(-[0-9A-Za-z.]+)?$'; then
    die "'$version' is not a version (MAJOR.MINOR.PATCH, optionally -PRERELEASE)"
fi
tag="v$version"
make=${MAKE:-make}

command -v git >/dev/null 2>&1 || die "needs git"
top=$(git rev-parse --show-toplevel 2>/dev/null) || die "not inside a git checkout"
cd "$top"
[ -f src/compiler.h ] && [ -f packaging/homebrew/arnoldc.rb ] || die "$top is not an ArnoldC 2 checkout"

# 1. checks ---------------------------------------------------------------------
src_version=$(sed -n 's/^#define ARNOLDC_VERSION "\([^"]*\)".*/\1/p' src/compiler.h)
[ "$src_version" = "$version" ] ||
    die "src/compiler.h says ARNOLDC_VERSION \"$src_version\", not \"$version\": set it there first (it is the only place) and commit"
grep -Eq "^## \\[?$(printf '%s' "$version" | sed 's/\./\\./g')\\]?( |$)" CHANGELOG.md ||
    die "CHANGELOG.md has no '## $version' section"
if git rev-parse -q --verify "refs/tags/$tag" >/dev/null; then
    die "the tag $tag already exists"
fi
if [ "${RELEASE_SKIP_CLEAN:-}" != 1 ]; then
    dirty=$(git status --porcelain)
    [ -z "$dirty" ] || die "the work tree is not clean (commit or stash first):
$dirty"
fi
commit=$(git rev-parse HEAD)
branch=$(git rev-parse --abbrev-ref HEAD)
if [ "${RELEASE_ANY_BRANCH:-}" != 1 ] && [ "$branch" != master ]; then
    die "HEAD is '$branch', not master: a release is tagged on master, which the Homebrew formula's head and README's
'git clone ... && make' build (merge the branch into master and run this there; RELEASE_ANY_BRANCH=1 rehearses anyway)"
fi
SOURCE_DATE_EPOCH=$(git log -1 --format=%ct HEAD)
export SOURCE_DATE_EPOCH

# 2. the tarball, checked from scratch --------------------------------------------
echo "release: $make distcheck for $tag ($commit, SOURCE_DATE_EPOCH=$SOURCE_DATE_EPOCH)"
if [ -n "${JOBS:-}" ]; then
    "$make" distcheck JOBS="$JOBS"
else
    "$make" distcheck
fi
tarball="dist/arnoldc-$version.tar.gz"
[ -f "$tarball" ] && [ -f "$tarball.sha256" ] || die "make distcheck did not leave $tarball and $tarball.sha256"
sha=$(cut -d ' ' -f 1 "$tarball.sha256")
printf '%s\n' "$sha" | grep -Eq '^[0-9a-f]{64}$' || die "unexpected $tarball.sha256 contents"

# 3. the Homebrew formula -----------------------------------------------------------
formula=packaging/homebrew/arnoldc.rb
url="https://github.com/kludw/ArnoldC/releases/download/$tag/arnoldc-$version.tar.gz"
tmp="$formula.tmp.$$"
sed -e "s|^  url \".*\"$|  url \"$url\"|" -e "s|^  sha256 \"[0-9a-f]*\"$|  sha256 \"$sha\"|" "$formula" > "$tmp"
if ! grep -q "^  url \"$url\"$" "$tmp" || ! grep -q "^  sha256 \"$sha\"$" "$tmp"; then
    rm -f "$tmp"
    die "could not find the url / sha256 lines in $formula"
fi
mv "$tmp" "$formula"
if command -v ruby >/dev/null 2>&1; then
    ruby -c "$formula" >/dev/null || die "$formula does not parse after the update"
fi

# 4. what to run -------------------------------------------------------------------
notes="dist/RELEASE_NOTES-$version.md"
awk -v v="$version" '
    /^## / { if (on) exit; on = ($2 == v || $2 == "[" v "]") ; next }
    on { print }
' CHANGELOG.md > "$notes"

cat <<EOF

release: $tarball is ready
  sha256 $sha
  written into $formula (url and sha256)
  release notes (from CHANGELOG.md) in $notes

Run these yourself, in this order:

  # 1. tag the commit that was checked (not the formula commit below)
  git tag -a $tag -m "ArnoldC $version" $commit
  git push origin $tag

  # 2. the CI release job (.github/workflows/ci.yml, job "release") builds
  #    the same tarball from the tag, runs make distcheck on Ubuntu and
  #    creates the GitHub release with the tarball, its .sha256 and the
  #    formula with this url and sha256 (arnoldc.rb). Check that it
  #    uploaded exactly these files:
  gh release download $tag --repo kludw/ArnoldC -p 'arnoldc-$version.tar.gz.sha256' -O - | diff - $tarball.sha256 && echo same
  gh release download $tag --repo kludw/ArnoldC -p arnoldc.rb -O - | diff - $formula && echo same

  #    (without CI, publish this tarball and the formula yourself instead:)
  #    gh release create $tag --repo kludw/ArnoldC --verify-tag --title "ArnoldC $version" \\
  #      --notes-file $notes $tarball $tarball.sha256 $formula

  # 3. commit the formula: README tells Homebrew users to take it from the
  #    release or from master after this commit (the copy at the tag and in
  #    the tarball keeps the placeholder sha256)
  git add $formula
  git commit -m "Homebrew formula: arnoldc $version"
  git push origin $branch
EOF
