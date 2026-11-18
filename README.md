# OrangeFox Recovery for Lenovo TB373FU

Device configuration and direct recovery/UI components for the Lenovo Idea Tab Pro,
MediaTek MT6897/MT8792, NT36532 touchscreen. Maintainer: **XenoOP**.

## Included

- Device build configuration, firmware dependencies and recovery init files.
- `components/recovery`: directly compiled recovery changes and built-in UI resources.
- `components/vold`: the decryption implementation used by this build.
- `components/foxextras`: startup integration that preserves the verified crypto profile.
- Build and image-validation tools only; no patch archive or workflow.

## Features and Fixes

- Recovery ROM Manager for compatible Android DSU guests, separate sized userdata,
  stock/guest naming and saved-default System reboot.
- Folder browsing for `.img` files, build/fingerprint inspection and automatic
  temporary sparse-to-raw conversion for supported super images.
- Automatic protection of the main user's DSU installer while guest ROMs exist,
  with saved-state restoration after the last guest is removed.
- Built-in native 2944x1840 landscape layout with dark default and full-width keyboard.
- Corrected sidebar/arrow alignment, backup keyboard clearance and maintainer image.
- Built-in scrolling Credits, Translators and Changelog under About, without external text-file dependencies.
- Native 120 Hz mode selection, MediaTek mode-index handling and smoother time-based scrolling.
- Recovery ADB, Windows MTP transfers and fastbootd entry/return verified on-device.
- Metadata and user-0 decryption verified on stock Android 14/15/16, MagicOS 10
  Android 16, OriginOS Android 16, ColorOS Android 16/17, HyperOS Android 17 and
  One UI 9 Android 17 while retaining the TB373FU vendor/boot firmware family.
- Plaintext/DFE userdata detection and same-session MTP refresh after Format Data verified on-device.
- Hotplug-safe removable USB storage discovery for Mount, wipe and MTP use.
- Hotplug-safe MicroSD card storage (/external_sd) discovery and mounting.
- Driver-preserving vendor_boot repacking, validated ramdisk framing and corrected HAL manifests.
- Audited Mount/backup targets, consistent partition labels and guarded crypto-mapper release before Format Data.
- Active-ROM crypto profile detection, normal Metadata recovery before inspection, and a no-upgrade key verification gate.
- Automatic Android timezone selection, power-key wake fixes, and reduced transparent/rounded-texture rendering work.
- Right-aligned Files sorting without a redundant overflow menu.

MultiROM guests share the device's kernel and retained boot/vendor components.
Guest images and private userdata live under `/data/gsi`; Format Data erases them.
Sparse image inspection/import needs extra temporary free space on host data.
Installer protection supports the recognized ABX package settings for main-ROM
user 0; rooted guests are not a security boundary against host storage.

## Build

Start with an OrangeFox `fox_14.1` / Android 14 source tree. The component baselines are
`bootable/recovery` commit `bcff7d6e9ee6f80387d1b036c0f9e58216053b69` and `system/vold` commit
`b865130d263a84d86440f6b8b9e1f08c6938d6a5`. The script copies the direct components into that
tree before compiling; keep this device repository outside the Android tree.

Required tools include the normal Android build dependencies, Python 3.14+ (`compression.zstd`),
LZ4, liblz4/libzstd and AVB tools. Provide the driver-base and matching installed generic-ramdisk
images separately.

```bash
FOX_SOURCE_ROOT=/path/to/fox_14.1 \
VENDOR_BOOT_BASE=/path/to/vendor_boot_final.img \
VALIDATION_INIT_BOOT=/path/to/init_boot.img \
RECOVERY_OUTPUT=/path/to/new-recovery.img \
bash build_fox.sh
```

The build preserves the supplied platform drivers, DTB, boot arguments and board IDs. It checks
the complete selected ramdisk stream, manifests, AVB integrity, crypto profile and baked resources.
Use the final image from `RECOVERY_OUTPUT`, not intermediate images or ZIPs from Android build hooks.

## Boot-chain compatibility

Recovery runs with the active Android boot chain. Use a `boot.img`, `init_boot.img`, `dtbo.img`,
and the PLATFORM fragment inside `vendor_boot.img` from the same TB373FU firmware family. These
provide the kernel, modules, DTB/DTBO, generic ramdisk, TEE/RPMB drivers and boot-patch/root-of-trust
state used by KeyMint. Mixing donor-device vendor or boot-chain images can boot yet still make
encrypted data impossible to unlock.

The released full `vendor_boot.img` preserves its tested PLATFORM fragment and changes only the
RECOVERY fragment. A raw recovery CPIO is portable only to another compatible TB373FU vendor_boot;
it does not make arbitrary firmware drivers compatible.

## Repack a raw recovery fragment

The release repack kit contains Linux and Windows/WSL wrappers. Keep these files in one directory:

```text
vendor_boot.img
recovery.cpio.lz4
repack_recovery.py
repack_current_vendor_boot.py
validate_recovery_image.py
validate_ramdisk_stream.py
repack_recovery.sh          # Linux
repack_recovery.ps1         # Windows with WSL
```

Linux:

```bash
chmod +x repack_recovery.sh
./repack_recovery.sh
```

Windows PowerShell:

```powershell
powershell -ExecutionPolicy Bypass -File .\repack_recovery.ps1
```

The wrapper creates `vendor_boot-repacked.img` atomically and refuses to overwrite existing output.
It requires Python 3, `lz4`, `avbtool`, and the Python `zstandard`/`lz4` modules in Linux or WSL.
The generic wrapper validates vendor_boot structure and preserves every non-recovery fragment, but
cannot prove compatibility with an external boot/init_boot/DTBO set; use firmware-matching images.

## Plaintext / DFE userdata

Recovery probes raw userdata read-only in a private mount namespace. If it is a mountable F2FS or
ext4 filesystem and the standard DE/CE roots have no fscrypt policy, recovery selects a dedicated
`plaintext` state, removes encryption/keydirectory flags from its temporary authenticated fstab,
and mounts raw `/dev/block/by-name/userdata` without starting KeyMint. Encrypted ROMs continue
through the normal authenticated KeyMint path, so plaintext support does not weaken FBE handling.
After Format Data, recovery refreshes the partition state, recreates `/data/media`, remounts the
new plaintext filesystem and re-registers internal storage with MTP without requiring a reboot.

This recovery-only adaptation does not modify the installed vendor partition. Android itself must
also use a DFE-compatible `/vendor/etc/fstab.mt6897` (raw userdata, with `fileencryption`,
`metadata_encryption` and `keydirectory` flags removed), commonly supplied by a DFE package or a
boot-time overlay. Otherwise Android vold can try to recreate encryption or fail to boot.

Formatting raw userdata is destructive and is never performed automatically. Advanced users who
have already backed up all data may create a clean plaintext F2FS filesystem manually:

```sh
make_f2fs -f -O encrypt,casefold,extra_attr -w 4096 /dev/block/by-name/userdata
```

The current tested ROM uses release 17, OS patch 2026-08-05 and vendor/boot patch 2026-05-05.
The detector accepts numeric Android 14-17 profiles but requires compatible vendor crypto
components and safe storage state. Other ROMs and credential-protected CE require separate
hardware verification; this is not an unconditional all-ROM compatibility claim.
Data backup excludes internal storage and
boot-image backups select the active slot. Destructive wipe/restore/format/re-encryption and USB OTG
media have not been exercised on user data. License notices remain with the source components.
