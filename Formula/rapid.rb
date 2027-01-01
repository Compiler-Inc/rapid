class Rapid < Formula
  desc "Unified Swift compiler, build driver, linker, and SDK manager written in C23"
  homepage "https://github.com/Compiler-Inc/rapid"
  url "https://github.com/Compiler-Inc/rapid/releases/download/v1.0.0/rapid-1.0.0-macos-arm64.tar.gz"
  sha256 "6bfac90dda83b4920d2012cb1d1d3c57d06fb472e3c86f2bfb62d1ac0a0718ed"
  version "1.0.0"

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
