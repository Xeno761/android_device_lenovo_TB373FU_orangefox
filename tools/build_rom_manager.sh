#!/usr/bin/env bash
set -euo pipefail
TREE=$(cd -- "$(dirname -- "$0")/.." && pwd)
SOURCE=${FOX_SOURCE_ROOT:-/root/fox_14.1}
NDK=${ANDROID_NDK_HOME:-/root/toolchains/android-ndk-r29}
CLANG_HEADERS=${FOX_CLANG_HEADERS:-/root/toolchains/clang-r487747c/include/c++/v1}
LIBS="$TREE/out/recovery-libs"
mkdir -p "$TREE/out"
"$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin/aarch64-linux-android34-clang++" \
  -std=c++17 -O2 -Wall -Wextra -Wno-deprecated-declarations -fPIE -pie \
  -nostdinc++ -isystem "$CLANG_HEADERS" -nostdlib++ \
  -I"$SOURCE/system/libbase/include" -I"$SOURCE/system/core/fs_mgr/libfiemap/include" \
  -I"$SOURCE/system/core/fs_mgr/liblp/include" -I"$SOURCE/external/boringssl/src/include" \
  "$TREE/recovery/rom_manager/main.cpp" -L"$LIBS" -Wl,-rpath-link,"$LIBS" \
  -Wl,--allow-shlib-undefined -lfs_mgr -llp -lbase -lcrypto -lc++ -llog \
  -o "$TREE/out/fox_rom_manager"
"$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin/llvm-strip" "$TREE/out/fox_rom_manager"
ls -lh "$TREE/out/fox_rom_manager"
