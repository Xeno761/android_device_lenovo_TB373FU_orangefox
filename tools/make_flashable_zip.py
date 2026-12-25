#!/usr/bin/env python3
"""Package a validated TB373FU vendor_boot.img into a recovery-flashable ZIP.

Uses the official OrangeFox/AOSP shell update-binary format with Aphelion-style
device validation, A/B slot detection, SHA-256 verification, and VNDRBOOT v4
safety checks so a broken/raw AOSP vendor_boot can never be flashed.
"""

import argparse
import hashlib
import struct
import zipfile
from pathlib import Path

PARTITION_SIZE = 67108864
MIN_DRIVER_FRAG_BYTES = 10 * 1024 * 1024  # Refuse raw AOSP vendor_boot images


def verify_vendor_boot(data: bytes) -> dict:
    if len(data) != PARTITION_SIZE:
        raise ValueError(f"vendor_boot must be {PARTITION_SIZE} bytes, got {len(data)}")
    if data[:8] != b"VNDRBOOT" or struct.unpack_from("<I", data, 8)[0] != 4:
        raise ValueError("image is not a valid VNDRBOOT v4 image")
    page = struct.unpack_from("<I", data, 12)[0]
    header_size, dtb_size = struct.unpack_from("<II", data, 2096)
    ramdisk_size = struct.unpack_from("<I", data, 24)[0]
    table_size, count, entry_size, bootconfig_size = struct.unpack_from("<IIII", data, 2112)
    align = lambda v: (v + page - 1) // page * page
    rs = align(header_size)
    ds = align(rs + ramdisk_size)
    ts = align(ds + dtb_size)
    if entry_size != 108 or count * entry_size != table_size:
        raise ValueError("invalid vendor_boot ramdisk table")
    frag0_size = 0
    rec_found = False
    for i in range(count):
        raw = data[ts + i * entry_size : ts + (i + 1) * entry_size]
        sz, off, kind = struct.unpack_from("<III", raw)
        name = raw[12:44].split(b"\0", 1)[0].decode(errors="replace")
        if kind == 1:
            frag0_size += sz
        if kind == 2 and name == "recovery":
            frag = data[rs + off : rs + off + sz]
            if frag[:8] != b"\x00\x00\x00\x00\x28\xb5\x2f\xfd":
                raise ValueError("recovery fragment lacks 4-zero + Zstd header")
            rec_found = True
    if not rec_found:
        raise ValueError("missing named recovery fragment")
    if frag0_size < MIN_DRIVER_FRAG_BYTES:
        raise ValueError(
            f"platform/driver fragment too small ({frag0_size} bytes); refusing raw AOSP vendor_boot"
        )
    magic, major, _, orig_size, vb_off, vb_size = struct.unpack_from(
        ">4sIIQQQ28x", data, len(data) - 64
    )
    if magic != b"AVBf" or major != 1:
        raise ValueError("missing AVB footer")
    return {
        "sha256": hashlib.sha256(data).hexdigest(),
        "frag0_size": frag0_size,
        "orig_size": orig_size,
        "dtb_size": dtb_size,
    }


def make_update_binary(version: str, expected_sha256: str) -> str:
    return f"""#!/sbin/sh
# OrangeFox Recovery Installer for Lenovo Idea Tab Pro (TB373FU / TB375FC)
OUTFD="$2"
ZIPFILE="$3"

ui_print() {{
    echo "ui_print $1" > "/proc/self/fd/$OUTFD"
    echo "ui_print" > "/proc/self/fd/$OUTFD"
}}

abort() {{
    ui_print "! ERROR: $1"
    ui_print "! Aborting — nothing was written to vendor_boot."
    cleanup
    exit 1
}}

TMPDIR=/tmp/ofox_flash
cleanup() {{
    rm -rf "$TMPDIR"
}}

ui_print "=========================================="
ui_print "  OrangeFox Recovery ({version})"
ui_print "  Lenovo Idea Tab Pro (TB373FU / TB375FC)"
ui_print "=========================================="

# Device check (Aphelion-style safety guard)
DEV="$(getprop ro.product.device)"
PROD="$(getprop ro.build.product)"
MODEL="$(getprop ro.product.model)"
case "$DEV:$PROD:$MODEL" in
    *TB373FU*|*TB375FC*)
        ui_print "- Device verified: $DEV ($MODEL)"
        ;;
    *)
        abort "Unsupported device: $DEV / $PROD / $MODEL"
        ;;
esac

# A/B slot detection
SLOT="$(getprop ro.boot.slot_suffix)"
if [ -z "$SLOT" ]; then
    SLOT="$(getprop ro.boot.slot)"
    [ -n "$SLOT" ] && [ "$SLOT" != "_a" ] && [ "$SLOT" != "_b" ] && SLOT="_$SLOT"
fi
case "$SLOT" in
    _a|_b)
        ui_print "- Active A/B slot: $SLOT"
        ;;
    *)
        abort "Could not determine active A/B slot (got: '$SLOT')"
        ;;
esac

TARGET=""
for p in \\
    "/dev/block/by-name/vendor_boot${{SLOT}}" \\
    "/dev/block/bootdevice/by-name/vendor_boot${{SLOT}}" \\
    "/dev/block/platform/soc/112b0000.ufshci/by-name/vendor_boot${{SLOT}}"; do
    if [ -e "$p" ]; then
        TARGET="$p"
        break
    fi
done
[ -n "$TARGET" ] || abort "vendor_boot${{SLOT}} block device not found"
ui_print "- Target partition: $TARGET"

cleanup
mkdir -p "$TMPDIR" || abort "Failed to create $TMPDIR"

ui_print "- Extracting vendor_boot.img..."
unzip -o "$ZIPFILE" vendor_boot.img -d "$TMPDIR" >/dev/null 2>&1 || abort "Failed to extract vendor_boot.img"
IMG="$TMPDIR/vendor_boot.img"
[ -f "$IMG" ] || abort "vendor_boot.img missing inside ZIP"

# Size check (64 MiB)
SIZE="$(wc -c < "$IMG" | tr -d ' ')"
[ "$SIZE" = "{PARTITION_SIZE}" ] || abort "Invalid image size: $SIZE (expected {PARTITION_SIZE})"

# Magic check (VNDRBOOT)
MAGIC="$(dd if="$IMG" bs=1 count=8 2>/dev/null)"
[ "$MAGIC" = "VNDRBOOT" ] || abort "Invalid image magic (expected VNDRBOOT)"

# SHA-256 integrity check
ui_print "- Verifying SHA-256 checksum..."
ACTUAL="$(sha256sum "$IMG" | cut -d' ' -f1)"
[ "$ACTUAL" = "{expected_sha256}" ] || abort "SHA-256 mismatch! Got $ACTUAL"
ui_print "- SHA-256 OK"

ui_print "- Flashing vendor_boot${{SLOT}}..."
dd if="$IMG" of="$TARGET" bs=4096 conv=fsync 2>/dev/null || abort "dd failed writing $TARGET"
sync

cleanup
ui_print "=========================================="
ui_print "  OrangeFox flashed to vendor_boot${{SLOT}}!"
ui_print "  Reboot to Recovery to use the new build."
ui_print "=========================================="
exit 0
"""


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--image", required=True, help="Validated repacked vendor_boot.img")
    parser.add_argument("--output", required=True, help="Output flashable ZIP path")
    parser.add_argument("--version", default="R12.0_3", help="Version label for banner")
    args = parser.parse_args()

    img_path = Path(args.image)
    out_path = Path(args.output)
    data = img_path.read_bytes()
    info = verify_vendor_boot(data)
    print(f"Verified vendor_boot: sha256={info['sha256']} frag0={info['frag0_size']} dtb={info['dtb_size']}")

    update_binary = make_update_binary(args.version, info["sha256"])
    out_path.parent.mkdir(parents=True, exist_ok=True)
    with zipfile.ZipFile(out_path, "w", compression=zipfile.ZIP_DEFLATED, compresslevel=6) as zf:
        zi_ub = zipfile.ZipInfo("META-INF/com/google/android/update-binary")
        zi_ub.external_attr = 0o755 << 16
        zf.writestr(zi_ub, update_binary.encode("utf-8"))
        zf.writestr(
            "META-INF/com/google/android/updater-script",
            "# Dummy file; real installer is update-binary\n",
        )
        zf.writestr("vendor_boot.img", data, compress_type=zipfile.ZIP_STORED)

    zhash = hashlib.sha256(out_path.read_bytes()).hexdigest()
    print(f"Wrote {out_path} ({out_path.stat().st_size} bytes, sha256={zhash})")


if __name__ == "__main__":
    main()
