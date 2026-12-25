#!/usr/bin/env bash
# Install the missing build tools on a GitHub-hosted Intel macOS runner
# (macos-26-intel: Xcode 26.6 + Homebrew llvm@20/22 preinstalled, no x86_64
# macOS bottles for most formulas). Installs into $1 (default $HOME/tools):
#   ipsw (prebuilt x86_64), dtc/fdtget/fdtput + fsck.erofs (Homebrew sonoma
#   x86_64 bottles with placeholder paths patched), mtools and lld-link
#   (built from source against Homebrew llvm@20 with Apple clang + SDK).
set -euo pipefail
TOOLS="${1:-$HOME/tools}"
LLVM_PREFIX="${LLVM_PREFIX:-/usr/local/opt/llvm@20}"
mkdir -p "$TOOLS/bin" "$TOOLS/lib" "$TOOLS/build"
cd "$TOOLS/build"

if [ ! -x "$TOOLS/bin/ipsw" ]; then
  echo "== ipsw (prebuilt x86_64)"
  curl -fsSL -o ipsw.tgz https://github.com/blacktop/ipsw/releases/download/v3.1.763/ipsw_3.1.763_macOS_x86_64_extras.tar.gz
  tar xzf ipsw.tgz
  cp ipsw "$TOOLS/bin/ipsw"
  chmod +x "$TOOLS/bin/ipsw"
  rm -f ipsw.tgz
fi

if [ ! -x "$TOOLS/bin/dtc" ] || [ ! -x "$TOOLS/bin/fdtget" ] || [ ! -x "$TOOLS/bin/fsck.erofs" ]; then
  echo "== dtc + erofs-utils (Homebrew sonoma x86_64 bottles)"
  curl -fsSL -H 'Authorization: Bearer QQ==' -o dtc.tgz \
    https://ghcr.io/v2/homebrew/core/dtc/blobs/sha256:12e87f7f007759ce7137f039520358afeb48aae1d8f52c4a4bfe5f1acfb4f31c
  curl -fsSL -H 'Authorization: Bearer QQ==' -o erofs.tgz \
    https://ghcr.io/v2/homebrew/core/erofs-utils/blobs/sha256:477efe0142e48843a22a67f19434952502f032e5ed9cf0a4a078249a10a423fc
  rm -rf dtc_b erofs_b
  mkdir -p dtc_b erofs_b
  tar xzf dtc.tgz -C dtc_b
  tar xzf erofs.tgz -C erofs_b
  cp "$(find dtc_b -name 'libfdt.1.dylib' | head -1)" "$TOOLS/lib/libfdt.1.dylib"
  for b in dtc fdtget fdtput fdtoverlay fdtdump fsck.erofs dump.erofs mkfs.erofs; do
    f="$(find dtc_b erofs_b -type f -name "$b" 2>/dev/null | head -1 || true)"
    [ -n "$f" ] || continue
    cp "$f" "$TOOLS/bin/$b"
    chmod +x "$TOOLS/bin/$b"
    otool -L "$TOOLS/bin/$b" | awk '/@@HOMEBREW_(PREFIX|CELLAR)@@/{gsub(/^[ \t]+/,"",$1); print $1}' | while read -r old; do
      if [[ "$old" == *"@@HOMEBREW_CELLAR@@/dtc/"* ]]; then
        new="$TOOLS/lib/$(basename "$old")"
      else
        new="${old/@@HOMEBREW_PREFIX@@//usr/local}"
        new="${new/@@HOMEBREW_CELLAR@@//usr/local/Cellar}"
      fi
      install_name_tool -change "$old" "$new" "$TOOLS/bin/$b" 2>/dev/null || true
    done
  done
  rm -rf dtc_b erofs_b dtc.tgz erofs.tgz
fi

if [ ! -x "$TOOLS/bin/glslangValidator" ]; then
  echo "== glslang 16.7.0 glslangValidator (source, ENABLE_OPT=OFF)"
  curl -fsSL -o glslang.tgz https://github.com/KhronosGroup/glslang/archive/refs/tags/16.7.0.tar.gz
  rm -rf glslang-16.7.0 glslang-build
  tar xzf glslang.tgz
  SYSROOT="$(xcrun --show-sdk-path)"
  cmake -S glslang-16.7.0 -B glslang-build -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DENABLE_OPT=OFF -DGLSLANG_TESTS=OFF -DBUILD_EXTERNAL=OFF \
    -DCMAKE_OSX_SYSROOT="$SYSROOT" -DCMAKE_C_COMPILER=/usr/bin/clang -DCMAKE_CXX_COMPILER=/usr/bin/clang++ \
    -DCMAKE_INSTALL_PREFIX="$TOOLS" >/dev/null
  ninja -C glslang-build glslang-standalone -j"$(sysctl -n hw.ncpu)" >/dev/null
  cp glslang-build/StandAlone/glslang "$TOOLS/bin/glslangValidator"
  cp glslang-build/StandAlone/glslang "$TOOLS/bin/glslang"
  chmod +x "$TOOLS/bin/glslangValidator" "$TOOLS/bin/glslang"
  rm -rf glslang-16.7.0 glslang-build glslang.tgz
fi

if [ ! -x "$TOOLS/bin/bison" ]; then
  echo "== bison 3.8.2 (source; /usr/bin/bison 2.3 is too old for Mesa IR3)"
  curl -fsSL -o bison.tar.xz https://ftp.gnu.org/gnu/bison/bison-3.8.2.tar.xz
  rm -rf bison-3.8.2
  tar xJf bison.tar.xz
  M4_BIN="$(command -v m4 || true)"
  [ -x /usr/local/opt/m4/bin/m4 ] && M4_BIN=/usr/local/opt/m4/bin/m4
  (
    cd bison-3.8.2
    M4="$M4_BIN" ./configure --prefix="$TOOLS" >/dev/null
    MAKEINFO=true M4="$M4_BIN" make -j"$(sysctl -n hw.ncpu)" >/dev/null
    MAKEINFO=true make install >/dev/null
  )
  rm -rf bison-3.8.2 bison.tar.xz
fi

if [ ! -x "$TOOLS/bin/mformat" ]; then
  echo "== mtools 4.0.50 (source)"
  curl -fsSL -o mtools.tgz https://ftp.gnu.org/gnu/mtools/mtools-4.0.50.tar.gz
  rm -rf mtools-4.0.50
  tar xzf mtools.tgz
  (
    cd mtools-4.0.50
    ./configure --prefix="$TOOLS" >/dev/null
    MAKEINFO=true make -j4 >/dev/null
    MAKEINFO=true make install >/dev/null
  )
  rm -rf mtools-4.0.50 mtools.tgz
fi

if [ ! -x "$TOOLS/bin/lld" ]; then
  echo "== lld 20.1.8 (source against Homebrew llvm@20, Apple clang + SDK sysroot)"
  curl -fsSL -o lld.tar.xz https://github.com/llvm/llvm-project/releases/download/llvmorg-20.1.8/lld-20.1.8.src.tar.xz
  curl -fsSL -o cmake-src.tar.xz https://github.com/llvm/llvm-project/releases/download/llvmorg-20.1.8/cmake-20.1.8.src.tar.xz
  rm -rf lld-20.1.8.src cmake cmake-20.1.8.src lld-build
  tar xJf lld.tar.xz
  tar xJf cmake-src.tar.xz
  mv cmake-20.1.8.src cmake
  SYSROOT="$(xcrun --show-sdk-path)"
  cmake -S lld-20.1.8.src -B lld-build -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DLLVM_DIR="$LLVM_PREFIX/lib/cmake/llvm" -DLLVM_INCLUDE_TESTS=OFF -DLLVM_INCLUDE_EXAMPLES=OFF \
    -DCMAKE_OSX_SYSROOT="$SYSROOT" -DCMAKE_C_COMPILER=/usr/bin/clang -DCMAKE_CXX_COMPILER=/usr/bin/clang++ \
    -DCMAKE_INSTALL_PREFIX="$TOOLS" >/dev/null
  ninja -C lld-build lld -j"$(sysctl -n hw.ncpu)"
  cp lld-build/bin/lld "$TOOLS/bin/lld"
  chmod +x "$TOOLS/bin/lld"
  rm -rf lld-20.1.8.src cmake lld-build lld.tar.xz cmake-src.tar.xz
fi

ln -sf lld "$TOOLS/bin/lld-link"
ln -sf lld "$TOOLS/bin/ld.lld"
ln -sf "$LLVM_PREFIX/bin/llvm-objcopy" "$TOOLS/bin/llvm-objcopy"
ln -sf "$LLVM_PREFIX/bin/llvm-nm" "$TOOLS/bin/llvm-nm"

# Homebrew on the Intel image has versioned llvm@20/llvm@22 only, while scripts
# resolve `brew --prefix llvm` (unversioned opt path) and /usr/local/opt/lld/bin.
if [ -d /usr/local/opt/llvm@20 ] && [ ! -e /usr/local/opt/llvm ]; then
  sudo -n ln -sfn /usr/local/opt/llvm@20 /usr/local/opt/llvm 2>/dev/null || ln -sfn /usr/local/opt/llvm@20 /usr/local/opt/llvm || true
fi
if [ ! -e /usr/local/opt/lld ]; then
  sudo -n ln -sfn "$TOOLS" /usr/local/opt/lld 2>/dev/null || ln -sfn "$TOOLS" /usr/local/opt/lld || true
fi
"$TOOLS/bin/ipsw" version | head -1
"$TOOLS/bin/dtc" --version | head -1
"$TOOLS/bin/fsck.erofs" --version 2>&1 | head -1 || true
"$TOOLS/bin/mformat" --version | head -1
"$TOOLS/bin/bison" --version | head -1
"$TOOLS/bin/glslangValidator" --version | head -1
"$TOOLS/bin/ld.lld" --version | head -1
