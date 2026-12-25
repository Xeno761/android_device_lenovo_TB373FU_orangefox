#!/usr/bin/env python3
"""Extract/patch recovery CPIO from a CI build and optionally repack into a
working TB373FU vendor_boot v4 base image (updating the unsigned AVB0 footer).

Never outputs a raw AOSP vendor_boot.img.
"""

import argparse
import hashlib
import struct
import subprocess
try:
    from compression import zstd as _stdlib_zstd
except ImportError:
    _stdlib_zstd = None
from pathlib import Path

PARTITION_SIZE = 67108864
MIN_DRIVER_FRAG_BYTES = 10 * 1024 * 1024


def layout(data: bytes):
    if data[:8] != b"VNDRBOOT" or struct.unpack_from("<I", data, 8)[0] != 4:
        raise ValueError("image must be vendor_boot v4")
    page = struct.unpack_from("<I", data, 12)[0]
    header_size, dtb_size = struct.unpack_from("<II", data, 2096)
    ramdisk_size = struct.unpack_from("<I", data, 24)[0]
    table_size, count, entry_size, bootconfig_size = struct.unpack_from("<IIII", data, 2112)
    align = lambda v: (v + page - 1) // page * page
    rs = align(header_size)
    ds = align(rs + ramdisk_size)
    ts = align(ds + dtb_size)
    bs = align(ts + table_size)
    entries = []
    for i in range(count):
        raw = bytearray(data[ts + i * entry_size : ts + (i + 1) * entry_size])
        sz, off, kind = struct.unpack_from("<III", raw)
        name = raw[12:44].split(b"\0", 1)[0].decode(errors="replace")
        entries.append((raw, kind, name, data[rs + off : rs + off + sz]))
    return page, data[:header_size], data[ds : ds + dtb_size], entries, data[bs : bs + bootconfig_size]


def decode_ramdisk(fragment: bytes) -> bytes:
    fragment = fragment.lstrip(b"\0")
    if fragment[:4] == b"\x28\xb5\x2f\xfd":
        if _stdlib_zstd is not None:
            dec = _stdlib_zstd.ZstdDecompressor()
            out = dec.decompress(fragment)
            if not dec.eof:
                raise ValueError("invalid zstd recovery fragment")
            return out
        return subprocess.run(
            ["zstd", "-d", "-c"], input=fragment, stdout=subprocess.PIPE, stderr=subprocess.PIPE, check=True
        ).stdout
    return subprocess.run(
        ["lz4", "-d", "-c"], input=fragment, stdout=subprocess.PIPE, stderr=subprocess.PIPE, check=True
    ).stdout


def parse_newc(buf: bytes):
    pos = 0
    entries = {}
    trailer_pos = None
    max_ino = 0
    while pos + 110 <= len(buf):
        magic = buf[pos : pos + 6]
        if magic not in (b"070701", b"070702"):
            raise ValueError(f"bad CPIO magic at {pos}: {magic!r}")
        hdr = buf[pos : pos + 110]
        ino = int(hdr[6:14], 16)
        mode = int(hdr[14:22], 16)
        filesize = int(hdr[54:62], 16)
        namesize = int(hdr[94:102], 16)
        max_ino = max(max_ino, ino)
        ns = pos + 110
        fname = buf[ns : ns + namesize].rstrip(b"\0").decode("utf-8", errors="replace")
        ds = (ns + namesize + 3) & ~3
        de = ds + filesize
        if fname == "TRAILER!!!":
            trailer_pos = pos
            break
        entries[fname] = (pos, ds, de, mode, buf[ds:de])
        pos = (de + 3) & ~3
    if trailer_pos is None:
        raise ValueError("CPIO trailer not found")
    return entries, trailer_pos, max_ino


def make_newc_entry(name: str, data: bytes, ino: int, mode: int = 0o100755) -> bytes:
    nb = name.encode("utf-8") + b"\0"
    hdr = (
        f"070701{ino:08x}{mode:08x}{0:08x}{0:08x}{1:08x}{1825632000:08x}"
        f"{len(data):08x}{0:08x}{0:08x}{0:08x}{0:08x}{len(nb):08x}{0:08x}"
    ).encode("ascii")
    rec = bytearray(hdr) + nb
    rec += b"\0" * (-len(rec) % 4)
    rec += data
    rec += b"\0" * (-len(rec) % 4)
    return bytes(rec)


def ensure_binaries_and_prop(cpio: bytes, crypto_bin: Path | None, minui_bin: Path | None) -> bytes:
    entries, trailer_pos, max_ino = parse_newc(cpio)
    out = bytearray(cpio[:trailer_pos])
    extra = bytearray()

    for name, src, mode in (
        ("system/bin/tb373fu_crypto_profile", crypto_bin, 0o100755),
        ("system/lib64/libminuitwrp.so", minui_bin, 0o100644),
    ):
        if src is None or not src.exists():
            continue
        blob = src.read_bytes()
        if name not in entries:
            max_ino += 1
            extra += make_newc_entry(name, blob, max_ino, mode=mode)
            print(f"Injected missing {name} ({len(blob)} B)")
        elif entries[name][4] != blob:
            pos, ds, de, old_mode, _ = entries[name]
            next_pos = (de + 3) & ~3
            # Rebuild entry via append override? Remove cleanly and re-parse below
            cpio = cpio[:pos] + cpio[next_pos:]
            return ensure_binaries_and_prop(cpio, crypto_bin, minui_bin)

    if "prop.default" in entries:
        prop_text = entries["prop.default"][4].decode("utf-8", errors="replace")
        if "ro.recovery.crypto_profile=adaptive" not in prop_text:
            pos, ds, de, old_mode, _ = entries["prop.default"]
            next_pos = (de + 3) & ~3
            new_prop = (prop_text.rstrip("\n") + "\nro.recovery.crypto_profile=adaptive\n").encode("utf-8")
            max_ino += 1
            out = bytearray(cpio[:pos]) + bytearray(cpio[next_pos:trailer_pos])
            extra += make_newc_entry("prop.default", new_prop, max_ino, mode=old_mode)
            print("Added ro.recovery.crypto_profile=adaptive to prop.default")

    out += extra
    out += cpio[trailer_pos:]
    return bytes(out)


def repack_into_base(base: bytes, zstd_payload: bytes) -> bytes:
    if len(base) != PARTITION_SIZE:
        raise ValueError(f"base must be {PARTITION_SIZE} bytes")
    page, header, dtb, entries, bootconfig = layout(base)
    header_ba = bytearray(header)
    frag0_size = sum(len(p) for _, kind, _, p in entries if kind == 1)
    if frag0_size < MIN_DRIVER_FRAG_BYTES:
        raise ValueError(f"base platform/driver fragment too small ({frag0_size} B)")

    payloads = bytearray()
    table = bytearray()
    replaced = 0
    for raw, kind, name, payload in entries:
        if kind == 2 and name == "recovery":
            payload = b"\0" * 4 + zstd_payload
            payload += b"\0" * (-(len(payloads) + len(payload)) % 4)
            replaced += 1
        struct.pack_into("<II", raw, 0, len(payload), len(payloads))
        table.extend(raw)
        payloads.extend(payload)
    if replaced != 1:
        raise ValueError("expected exactly one named recovery fragment in base")

    struct.pack_into("<I", header_ba, 24, len(payloads))
    output = bytearray(header_ba)
    for section in (payloads, dtb, table, bootconfig):
        output.extend(b"\0" * (-len(output) % page))
        output.extend(section)
    output.extend(b"\0" * (-len(output) % page))
    orig_size = len(output)
    if orig_size > PARTITION_SIZE - 8192:
        raise ValueError(f"repacked image exceeds partition limit: {orig_size}")

    magic, major, minor, _, base_vb_off, base_vb_size = struct.unpack_from(
        ">4sIIQQQ28x", base, PARTITION_SIZE - 64
    )
    if magic != b"AVBf" or major != 1:
        raise ValueError("base lacks valid AVB footer")
    vbmeta = bytearray(base[base_vb_off : base_vb_off + base_vb_size])
    if vbmeta[:4] != b"AVB0":
        raise ValueError("base lacks AVB0 vbmeta header")
    auth_size, _, algorithm = struct.unpack_from(">QQI", vbmeta, 12)
    if algorithm != 0 or auth_size != 0:
        raise ValueError("expected unsigned NONE AVB profile")
    desc_off, desc_size = struct.unpack_from(">QQ", vbmeta, 96)
    d = 256 + auth_size + desc_off
    d_end = d + desc_size
    updated = False
    while d < d_end:
        tag, following = struct.unpack_from(">QQ", vbmeta, d)
        if tag == 2:
            struct.pack_into(">Q", vbmeta, d + 16, orig_size)
            ns, ss, ds, _ = struct.unpack_from(">IIII", vbmeta, d + 56)
            salt = bytes(vbmeta[d + 132 + ns : d + 132 + ns + ss])
            digest = hashlib.sha256(salt + bytes(output)).digest()
            vbmeta[d + 132 + ns + ss : d + 132 + ns + ss + ds] = digest
            updated = True
        d += 16 + following
    if not updated:
        raise ValueError("AVB hash descriptor not found")

    final = bytearray(PARTITION_SIZE)
    final[:orig_size] = output
    final[orig_size : orig_size + len(vbmeta)] = vbmeta
    struct.pack_into(
        ">4sIIQQQ28x", final, PARTITION_SIZE - 64, b"AVBf", major, minor, orig_size, orig_size, len(vbmeta)
    )

    # Verify invariants against base
    _, new_dtb, new_entries, new_bc = layout(bytes(final))[1:]
    if new_dtb != dtb or new_bc != bootconfig:
        raise ValueError("DTB or bootconfig changed unexpectedly")
    for orig_e, new_e in zip(entries, new_entries):
        if orig_e[1] != 2 and orig_e[3] != new_e[3]:
            raise ValueError("platform/driver fragment changed unexpectedly")
    return bytes(final)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--ci-image", required=True, help="Raw CI out/target/product/TB373FU/vendor_boot.img")
    parser.add_argument("--crypto-bin", help="Standalone tb373fu_crypto_profile binary")
    parser.add_argument("--minui-bin", help="Standalone libminuitwrp.so binary")
    parser.add_argument("--out-zst", required=True, help="Output 4-zero-prefixed recovery.cpio.zst")
    parser.add_argument("--base", help="Approved working vendor_boot.img base to repack into")
    parser.add_argument("--out-image", help="Output repacked direct-flashable vendor_boot.img")
    args = parser.parse_args()

    ci_data = Path(args.ci_image).read_bytes()
    _, _, _, ci_entries, _ = layout(ci_data)
    rec_frag = next(p for _, kind, name, p in ci_entries if kind == 2 and name == "recovery")
    cpio = decode_ramdisk(rec_frag)
    cpio = ensure_binaries_and_prop(
        cpio,
        Path(args.crypto_bin) if args.crypto_bin else None,
        Path(args.minui_bin) if args.minui_bin else None,
    )
    entries, _, _ = parse_newc(cpio)
    if "system/bin/tb373fu_crypto_profile" not in entries:
        raise ValueError("system/bin/tb373fu_crypto_profile missing from final recovery CPIO")

    if _stdlib_zstd is not None:
        compressed = _stdlib_zstd.compress(
            cpio,
            options={
                _stdlib_zstd.CompressionParameter.compression_level: 19,
                _stdlib_zstd.CompressionParameter.window_log: 23,
            },
        )
    else:
        compressed = subprocess.run(
            ["zstd", "-19", "--long=23", "-c"], input=cpio, stdout=subprocess.PIPE, stderr=subprocess.PIPE, check=True
        ).stdout
    out_zst = Path(args.out_zst)
    out_zst.parent.mkdir(parents=True, exist_ok=True)
    out_zst.write_bytes(b"\0" * 4 + compressed)
    print(f"Wrote {out_zst} ({out_zst.stat().st_size} bytes, {len(entries)} CPIO entries)")

    if args.base and args.out_image:
        repacked = repack_into_base(Path(args.base).read_bytes(), compressed)
        out_img = Path(args.out_image)
        out_img.parent.mkdir(parents=True, exist_ok=True)
        out_img.write_bytes(repacked)
        print(f"Wrote {out_img} ({len(repacked)} bytes, sha256={hashlib.sha256(repacked).hexdigest()})")


if __name__ == "__main__":
    main()
