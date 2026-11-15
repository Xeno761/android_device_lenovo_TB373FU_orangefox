#!/bin/bash
set -eo pipefail

WORKSPACE=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
ROOT=${FOX_SOURCE_ROOT:-/root/fox_14.1}
TREE=$WORKSPACE
export FOX_SOURCE_ROOT="$ROOT"
test -d "$WORKSPACE"
export RECOVERY_OUTPUT="${RECOVERY_OUTPUT:-$WORKSPACE/OrangeFox-TB373FU-AdaptiveDecrypt-v1.0.7.img}"
test ! -e "$RECOVERY_OUTPUT" || { echo "Refusing to overwrite existing image: $RECOVERY_OUTPUT" >&2; exit 1; }

echo "=========================================="
echo "OrangeFox R12.1 Local Build TB373FU"
echo "Started at: $(date)"
echo "=========================================="

export USE_CCACHE=1
export CCACHE_EXEC=/usr/bin/ccache
export CCACHE_DIR="${CCACHE_DIR:-$ROOT/out/.ccache}"
mkdir -p "$CCACHE_DIR"
ccache --max-size=50G
ccache --set-config=compression=true
export MALLOC_ARENA_MAX=2
export BUILD_BROKEN_DISABLE_BAZEL=true
export BUILD_BROKEN_SRC_DIR_IS_WRITABLE=true
export ALLOW_MISSING_DEPENDENCIES=true
export LC_ALL=C
export RECOVERY_BUILD_EPOCH=${RECOVERY_BUILD_EPOCH:-1825632000}
export BUILD_DATETIME=$RECOVERY_BUILD_EPOCH
export SOURCE_DATE_EPOCH=$RECOVERY_BUILD_EPOCH
BUILD_JOBS=${FOX_BUILD_JOBS:-2}

require_revision() {
    local path=$1 expected=$2 actual
    actual=$(git -C "$path" rev-parse HEAD)
    test "$actual" = "$expected" || {
        echo "Unexpected source revision at $path: $actual (expected $expected)" >&2
        exit 1
    }
}

sync_overlay() {
    local source=$1 destination=$2 file relative
    tar -C "$source" -cf - . | tar -C "$destination" -xf -
    while IFS= read -r -d '' file; do
        relative=${file#"$source"/}
        touch "$destination/$relative"
    done < <(find "$source" -type f -print0)
}

# OrangeFox Build Flags
export FOX_BUILD_TYPE="Unofficial"
export OF_MAINTAINER="XenoOP"
export FOX_MAINTAINER_PATCH_VERSION=3
export OF_DEVICE_WITHOUT_RECOVERY=1
export FOX_VIRTUAL_AB_DEVICE=1
export OF_SCREEN_W=2944
export OF_SCREEN_H=1840
export OF_STATUS_H=100
export OF_STATUS_INDENT_LEFT=48
export OF_STATUS_INDENT_RIGHT=48
export OF_CLOCK_POS=1
export OF_ALLOW_DISABLE_NAVBAR=0
export OF_USE_MAGISKBOOT=1
export OF_USE_NEW_MAGISKBOOT=1
export OF_NO_TREBLE_COMPATIBILITY_CHECK=1
export OF_NO_RELOAD_AFTER_DEC=1
export OF_SKIP_MULTIUSER_FOLDERS_BACKUP=1
export OF_RUN_POST_FORMAT_PROCESS=1
# Firmware build metadata is not a substitute for the installed ROM's crypto
# profile. Runtime discovery supplies OS/vendor bindings before KeyMint starts.
export BOOT_SECURITY_PATCH=2026-05-05
export VENDOR_SECURITY_PATCH=2026-05-05

test -d "$ROOT/bootable/recovery"
test -d "$ROOT/system/vold"
if [[ ${FOX_SKIP_REVISION_CHECK:-0} != 1 ]]; then
    test -d "$ROOT/vendor/recovery/FoxExtras"
    require_revision "$ROOT/bootable/recovery" bcff7d6e9ee6f80387d1b036c0f9e58216053b69
    require_revision "$ROOT/system/vold" b865130d263a84d86440f6b8b9e1f08c6938d6a5
    require_revision "$ROOT/vendor/recovery" 428b7583b2a94df82d4031ebcc4729f847b684b5
    CURRENT_MANIFEST=$(mktemp /tmp/fox-manifest.XXXXXX)
    trap 'rm -f "$CURRENT_MANIFEST"' EXIT
    (cd "$ROOT" && repo manifest -r -o "$CURRENT_MANIFEST" >/dev/null)
    diff -q -w -B "$CURRENT_MANIFEST" "$WORKSPACE/manifests/fox_14.1.xml" >/dev/null || {
        echo "The resolved OrangeFox manifest differs from the pinned offline manifest." >&2
        exit 1
    }
fi
# Apply direct source components; no patch files or Git history are required.
sync_overlay "$WORKSPACE/components/recovery" "$ROOT/bootable/recovery"
sync_overlay "$WORKSPACE/components/vold" "$ROOT/system/vold"
sync_overlay "$WORKSPACE/components/foxextras" "$ROOT/vendor/recovery/FoxExtras"
python3 -B "$WORKSPACE/tools/make_landscape_theme.py" "$ROOT"
cd "$ROOT"

# Sync verified device tree into build tree
rm -rf device/lenovo/TB373FU
mkdir -p device/lenovo/TB373FU
tar -C "$TREE" --exclude=.git --exclude=./components --exclude=./tools \
    --exclude=./build_fox.sh --exclude=./quick_repack.sh -cf - . | tar -C device/lenovo/TB373FU -xf -

echo "[1/4] Setting up build environment..."
source build/envsetup.sh

echo "[2/4] Selecting target fox_TB373FU-ap2a-eng..."
lunch fox_TB373FU-ap2a-eng

# Force the selected built-in resources to replace any stale portrait staging.
rm -rf out/target/product/TB373FU/recovery/root/twres

echo "[3/4] Compiling adbd and vendorbootimage..."
m adbd tb373fu_crypto_profile vendorbootimage -j"$BUILD_JOBS"

# Ensure compiled recovery binaries are staged into recovery ramdisk root
test -f "out/target/product/TB373FU/system/bin/tb373fu_crypto_profile" &&     cp -a "out/target/product/TB373FU/system/bin/tb373fu_crypto_profile" "out/target/product/TB373FU/recovery/root/system/bin/tb373fu_crypto_profile"
test -f "out/target/product/TB373FU/system/lib64/libminuitwrp.so" &&     cp -a "out/target/product/TB373FU/system/lib64/libminuitwrp.so" "out/target/product/TB373FU/recovery/root/system/lib64/libminuitwrp.so"

if [[ ${FOX_SKIP_REPACK:-0} == 1 ]]; then
    echo "Build completed; skipping external vendor_boot repack as requested."
    exit 0
fi

echo "[4/4] Packing and validating the built-in horizontal recovery..."
bash "$WORKSPACE/quick_repack.sh"
python3 -B "$WORKSPACE/tools/validate_recovery_image.py" "$RECOVERY_OUTPUT" \
    --expect-adaptive-crypto \
    --expect-theme-width 2944 --expect-mtp \
    --expect-built-in-ui "$ROOT/bootable/recovery/gui/theme/landscape_hdpi" \
    --expect-minui "$ROOT/out/target/product/TB373FU/system/lib64/libminuitwrp.so" \
    --expect-crypto-detector "$ROOT/out/target/product/TB373FU/system/bin/tb373fu_crypto_profile"

echo "=========================================="
echo "ORANGEFOX BUILD COMPLETE!"
ls -lh "$RECOVERY_OUTPUT"
sha256sum "$RECOVERY_OUTPUT"
echo "=========================================="
