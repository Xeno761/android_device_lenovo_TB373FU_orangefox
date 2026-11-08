#!/usr/bin/env bash
# Fast iteration helper: repack ONLY the recovery ramdisk fragment from the
# already-built AOSP out/ tree, without re-running the full Android build.
# Use after editing device-tree files under recovery/root or twres.
set -euo pipefail

WORKSPACE=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
FOX=${FOX_SOURCE_ROOT:-/root/fox_14.1}
TREE=$WORKSPACE
PROD=$FOX/out/target/product/TB373FU
IMG=${RECOVERY_OUTPUT:-$WORKSPACE/OrangeFox-TB373FU-Adaptive.img}
BASE=${VENDOR_BOOT_BASE:?Set VENDOR_BOOT_BASE to the approved driver vendor_boot image}
INIT_BOOT=${VALIDATION_INIT_BOOT:?Set VALIDATION_INIT_BOOT to the matching installed init_boot image}
PROFILE=${RECOVERY_PROFILE:-$WORKSPACE/recovery/bootchain.conf}
test -d "$(dirname "$IMG")"
test -f "$BASE"
test -f "$INIT_BOOT"
test -f "$PROFILE"
test -z "$(git -C "$TREE" status --porcelain)" || {
  echo "Refusing to package from a dirty device tree." >&2
  exit 1
}

echo "[1/6] Syncing device-tree recovery/root overlay"
cp -a "$TREE"/recovery/root/. "$PROD/recovery/root/"
RELEASE_EPOCH=${RECOVERY_BUILD_EPOCH:-1825632000}
RELEASE_DATE=$(date -u -d "@$RELEASE_EPOCH" '+%a %b %e %H:%M:%S UTC %Y')
sed -i "s|^FOX_BUILD_DATE=.*|FOX_BUILD_DATE=\"$RELEASE_DATE\"|" \
  "$PROD/recovery/root/system/etc/fox.cfg"
sed -i -E "s#^(ro\.build\.date\.utc_fox|ro\.bootimage\.build\.date\.utc_fox)=.*#\1=$RELEASE_EPOCH#" \
  "$PROD/recovery/root/system/etc/fox.cfg"
sed -i -E \
  -e "s|^([^=]*build\.date)=.*$|\1=$RELEASE_DATE|" \
  -e "s|^([^=]*build\.date\.utc[^=]*)=.*$|\1=$RELEASE_EPOCH|" \
  "$PROD/recovery/root/prop.default"
# Never carry an image-specific checksum list across repacks. The previous
# TouchFix artifact retained a stale helper hash even though AVB was valid.
rm -f "$PROD/recovery/root/ramdisk-files.sha256sum"
# Make installs this backend in system/, but recovery loads its private copy.
# A successful rebuild must not leave the old display/input library in the image.
test -f "$PROD/system/lib64/libminuitwrp.so"
cp -a "$PROD/system/lib64/libminuitwrp.so" "$PROD/recovery/root/system/lib64/libminuitwrp.so"
test -f "$PROD/system/bin/tb373fu_crypto_profile"
cp -a "$PROD/system/bin/tb373fu_crypto_profile" "$PROD/recovery/root/system/bin/tb373fu_crypto_profile"
cp -a "$FOX/vendor/recovery/FoxExtras/sbin/foxstart.sh" "$PROD/recovery/root/sbin/foxstart.sh"
# Theme XML is data, not compiled code. Sync the final 0.25 cm Files sort
# adjustment without forcing an otherwise identical Android rebuild.
cp -a "$TREE/components/recovery/gui/theme/landscape_hdpi/pages/files.xml" \
  "$PROD/recovery/root/twres/pages/files.xml"
cp -a "$TREE/components/recovery/gui/theme/landscape_hdpi/resources/vars.xml" \
  "$PROD/recovery/root/twres/resources/vars.xml"

echo "[2/6] Enforcing /etc -> /system/etc symlink"
if [ ! -L "$PROD/recovery/root/etc" ]; then
    rm -rf "$PROD/recovery/root/etc"
    ln -s /system/etc "$PROD/recovery/root/etc"
fi

# Unknown profiles remain gated rather than using a hardcoded release/SPL.
echo "[3/6] Enabling runtime crypto-profile gating"
PROP="$PROD/recovery/root/prop.default"
if grep -q '^ro\.recovery\.crypto_profile=' "$PROP"; then
    sed -i 's|^ro\.recovery\.crypto_profile=.*|ro.recovery.crypto_profile=adaptive|' "$PROP"
else
    printf '%s\n' 'ro.recovery.crypto_profile=adaptive' >> "$PROP"
fi
grep '^ro.recovery.crypto_profile=' "$PROP"

DEVICE_REV=$(git -C "$TREE" rev-parse HEAD)
BASE_HASH=$(sha256sum "$BASE" | cut -d' ' -f1)
INIT_HASH=$(sha256sum "$INIT_BOOT" | cut -d' ' -f1)
PROFILE_HASH=$(sha256sum "$PROFILE" | cut -d' ' -f1)
MANIFEST_HASH=$(sha256sum "$TREE/manifests/fox_14.1.xml" | cut -d' ' -f1)
printf '%s\n' \
  "device_tree=$DEVICE_REV" \
  "bootable_recovery=$(git -C "$FOX/bootable/recovery" rev-parse HEAD)" \
  "system_vold=$(git -C "$FOX/system/vold" rev-parse HEAD)" \
  "vendor_recovery=$(git -C "$FOX/vendor/recovery" rev-parse HEAD)" \
  "source_manifest_sha256=$MANIFEST_HASH" \
  "compatibility_profile_sha256=$PROFILE_HASH" \
  "vendor_boot_base_sha256=$BASE_HASH" \
  "init_boot_sha256=$INIT_HASH" \
  > "$PROD/recovery/root/system/etc/tb373fu-build-provenance.txt"

echo "[4/6] Building recovery.cpio.lz4"
"$FOX"/out/host/linux-x86/bin/mkbootfs -d "$PROD/system" "$PROD/recovery/root" \
  | lz4 -l -12 --favor-decSpeed -f > "$PROD/obj/PACKAGING/vendor_ramdisk_fragments_intermediates/recovery.cpio.lz4"

echo "[5/6] Replacing recovery only in the approved improved-driver base"
REPACK_ARGS=(
  --base "$BASE"
  --profile "$PROFILE"
  --recovery-ramdisk "$PROD/obj/PACKAGING/vendor_ramdisk_fragments_intermediates/recovery.cpio.lz4"
  --init-boot "$INIT_BOOT"
  --output "$IMG"
)
python3 -B "$WORKSPACE/tools/repack_current_vendor_boot.py" "${REPACK_ARGS[@]}"

echo "[6/6] Full selected-stream and AVB validation complete"
python3 -B "$WORKSPACE/tools/validate_recovery_image.py" "$IMG" --expect-adaptive

ls -lh "$IMG"
sha256sum "$IMG"
