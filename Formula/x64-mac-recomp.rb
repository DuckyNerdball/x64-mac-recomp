class X64MacRecomp < Formula
  desc "Static x86/x86-64 to Apple Silicon ARM64 recompiler for Windows & Linux binaries"
  homepage "https://github.com/Zertrox123/x64-mac-recomp"
  url "https://github.com/Zertrox123/x64-mac-recomp/archive/refs/tags/v0.2.0.tar.gz"
  head "https://github.com/Zertrox123/x64-mac-recomp.git", branch: "main"
  license "MIT"

  depends_on :macos
  depends_on arch: :arm64
  depends_on "cairo"
  depends_on "lld"
  depends_on "molten-vk"
  depends_on "pango"
  depends_on "sdl2"
  depends_on "vulkan-headers"

  def install
    libexec.install "tools", "runtime", "bin", "Makefile"
    system "python3", libexec/"tools/gen_vulkan64.py", "-o", libexec/"runtime/vulkan64_gen.inc"
    system "python3", libexec/"tools/gen_opengl64.py", "-o", libexec/"runtime/opengl64_gen.inc"
    chmod 0755, libexec/"bin/x64-mac-recomp"
    bin.install_symlink libexec/"bin/x64-mac-recomp"
  end

  def caveats
    <<~EOS
      Run the interactive launcher:
        x64-mac-recomp

      Or recompile a Windows executable directly into a macOS .dmg:
        x64-mac-recomp /path/to/Game.exe

      Optional: install .NET 9 ARM64 for Godot C# games:
        brew install dotnet@9
    EOS
  end

  test do
    assert_match "x64-mac-recomp", shell_output("#{bin}/x64-mac-recomp --help")
  end
end
