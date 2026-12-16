# Homebrew formula for ArnoldC 2 (M9, decision (h)).
#
# tools/release.sh VERSION rewrites the url and the sha256 below for the
# release it prepares (the sha256 of dist/arnoldc-VERSION.tar.gz, which
# `make dist` builds byte for byte the same on every machine for one
# commit); never edit them by hand. The copy of this file at a release tag
# and inside its tarball still has the previous (or placeholder) sha256: a
# tarball cannot contain its own checksum, so the formula commit follows the
# tag. To use the formula, take the one attached to the GitHub release
# (arnoldc.rb, filled in by the CI release job) or this file on master after
# the release commit, and copy it into a tap (`brew tap-new USER/arnoldc`,
# then Formula/arnoldc.rb there; README.md "Install").
#
# The compiler needs nothing but a C compiler at run time (it hands the C it
# generates to the system `cc`), so the formula depends on nothing: on macOS
# the Command Line Tools provide cc, on Linux the system's cc or gcc.
class Arnoldc < Formula
  desc "Compiler for ArnoldC 2, the Arnold Schwarzenegger systems language"
  homepage "https://github.com/kludw/ArnoldC"
  url "https://github.com/kludw/ArnoldC/releases/download/v2.0.0/arnoldc-2.0.0.tar.gz"
  sha256 "0000000000000000000000000000000000000000000000000000000000000000"
  license "Apache-2.0"
  head "https://github.com/kludw/ArnoldC.git", branch: "master"

  def install
    system "make", "install", "PREFIX=#{prefix}"
  end

  test do
    (testpath/"hello.arnoldc").write <<~EOS
      IT'S SHOWTIME
      TALK TO THE HAND "hello world"
      YOU HAVE BEEN TERMINATED
    EOS
    system bin/"arnoldc", "hello.arnoldc"
    assert_equal "hello world\n", shell_output("./hello")
    assert_match "arnoldc #{version}", shell_output("#{bin}/arnoldc --version")
  end
end
