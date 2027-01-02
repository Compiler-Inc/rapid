class Rapid < Formula
  desc "Unified Swift compiler, build driver, linker, and SDK manager written in C23"
  homepage "https://github.com/Compiler-Inc/rapid"
  url "__RAPID_URL__"
  sha256 "REPLACE_WITH_RELEASE_SHA256"
  version "__RAPID_VERSION__"

  depends_on :macos
  depends_on arch: :arm64
  depends_on xcode: :build

  def install
    system "make", "-j#{ENV.make_jobs}", "rapid"
    bin.install "rapid"
  end

  def caveats
    <<~EOS
      Initialize a local binary SDK image before compiling:
        rapid sdk init
    EOS
  end

  test do
    assert_match "rapid #{version}", shell_output("#{bin}/rapid --version")
  end
end
