#!/usr/bin/env bash
set -eo pipefail
cd "${FOX_SOURCE_ROOT:-/root/fox_14.1}"
export ALLOW_MISSING_DEPENDENCIES=true BUILD_BROKEN_DISABLE_BAZEL=true
export LLVM_PREBUILTS_VERSION=clang-r487747c LLVM_RELEASE_VERSION=17
export LLVM_BINDGEN_PREBUILTS_VERSION=clang-r487747c
export THINLTO_USE_MLGO=false
export NINJA_ARGS="${NINJA_ARGS:--k 0}"
export OF_MAINTAINER=XenoOP FOX_BUILD_TYPE=Unofficial
source build/envsetup.sh >/dev/null
lunch fox_TB373FU-ap2a-eng >/dev/null
m recovery -j"${FOX_BUILD_JOBS:-4}"
