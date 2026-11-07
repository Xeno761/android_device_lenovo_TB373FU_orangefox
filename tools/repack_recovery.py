#!/usr/bin/env python3
"""Replace only the RECOVERY fragment in a full vendor_boot v4 partition image."""

import argparse
import os
from pathlib import Path
import shutil
import subprocess
import tempfile

from repack_current_vendor_boot import layout, repack
from validate_recovery_image import inspect_image


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--base", default="vendor_boot.img")
    parser.add_argument("--recovery", default="recovery.cpio.lz4")
    parser.add_argument("--output", default="vendor_boot-repacked.img")
    parser.add_argument("--partition-size", type=int,
                        help="vendor_boot partition size; defaults to the full base image size")
    args = parser.parse_args()

    base_path = Path(args.base).resolve()
    recovery_path = Path(args.recovery).resolve()
    output_path = Path(args.output).resolve()
    if output_path.exists():
        raise ValueError(f"refusing to overwrite {output_path}")
    original = base_path.read_bytes()
    partition_size = args.partition_size or len(original)
    if partition_size < len(original) or partition_size % 4096:
        raise ValueError("partition size must be page-aligned and at least the base image size")
    replacement = recovery_path.read_bytes()
    rebuilt, compressed_size = repack(original, replacement)

    avbtool = shutil.which("avbtool") or "/usr/local/bin/avbtool"
    if not Path(avbtool).is_file():
        raise FileNotFoundError("avbtool is required")
    output_path.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.NamedTemporaryFile(prefix=output_path.name + ".", suffix=".tmp",
                                     dir=output_path.parent, delete=False) as temporary:
        temporary_path = Path(temporary.name)
        temporary.write(rebuilt)
        temporary.flush()
        os.fsync(temporary.fileno())
    try:
        subprocess.run([avbtool, "add_hash_footer", "--image", str(temporary_path),
                        "--partition_size", str(partition_size),
                        "--partition_name", "vendor_boot"], check=True)
        verified, _ = inspect_image(temporary_path)
        for _, kind, name, contents in layout(original)[3]:
            if kind != 2 and verified[kind, name] != contents:
                raise ValueError("a non-recovery vendor ramdisk fragment changed")
        os.replace(temporary_path, output_path)
    finally:
        temporary_path.unlink(missing_ok=True)

    print(f"PASS: {output_path.name}, recovery compressed_size={compressed_size}, "
          f"partition_size={partition_size}")


if __name__ == "__main__":
    main()
