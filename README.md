# OrangeFox Recovery — Lenovo Idea Tab Pro (TB373FU)

Unofficial OrangeFox Recovery (`fox_14.1` / R12.0_3) for the **Lenovo Idea Tab Pro 12.7 / Xiaoxin Pad Pro 12.7 2025** (`TB373FU` / `TB375FC`, MediaTek MT6897 / MT8792). Maintainer: **XenoOP**.

---

## Downloads (Which file to flash?)

Every release provides two variants built from the **same latest stock `vendor_boot.img` base** (223/223 stock `6.1.138-android14-11-gfdf3de8ccf1b` modules, including `afw.ko`), with only the `recovery` ramdisk fragment replaced:

| Variant | Files | Use when |
| :--- | :--- | :--- |
| **Standard** | `*-vendor_boot.img` / `*-Recovery.zip` | **Recommended for most users.** Keeps stock `fstab` encryption flags — works with encrypted ROMs, already-decrypted ROMs, and stock `6.1.138` `boot.img`. |
| **NoEncrypt** | `*-vendor_boot-NoEncrypt.img` / `*-Recovery-NoEncrypt.zip` | Strips `fileencryption=`, `keydirectory=`, `inlinecrypt`, and `encryptable=userdata` from `first_stage_ramdisk/fstab.mt6897` and `fstab.mt8792` so `vendor_boot` cannot trigger encryption on Format Data. **Decrypted setups only** (will fail to boot Android if `/data` is currently encrypted). |

- Use the **`-Recovery.zip`** to update directly from an existing OrangeFox/TWRP recovery (verifies device codename, detects active A/B slot, checks `VNDRBOOT` v4 + `frag[0]` driver integrity, and verifies SHA-256 before writing).
- Use the **`-vendor_boot.img`** for direct `fastboot` flashing.

---

## Key Features & Fixes

- **Stock-compatible `vendor_boot` base:** Preserves all 223 stock `6.1.138` platform/driver modules, DTB, and valid unsigned `AVB0` footer so both stock kernel and custom kernels (e.g. Aphelion) remain compatible.
- **Native 2944×1840 landscape UI @ 120 Hz:** Dark theme, aligned Reboot menu cards, clean About page (MultiROM, `More...`, and `about_credits`/Changelog removed).
- **Adaptive FBEv2 & Plaintext decryption:** Detects ColorOS `my_manifest`/`my_product` overrides, syncs `ro.system.build.version.*`, speeds up Beanpod TEE readiness checks (`0.2s` polling), and stops `keystore2` from crash-looping on plaintext/blocked `/data` (encrypted ROMs are untouched).
- **Storage & Connectivity:** Hotplug-safe USB OTG and MicroSD (`/external_sd`), ADB, MTP, and fastbootd.

---

## Installation

### Option 1 — Recovery ZIP (Recommended)
1. Boot into your current OrangeFox/TWRP recovery.
2. Flash `OrangeFox-TB373FU-*-Recovery.zip` (or `-Recovery-NoEncrypt.zip` if decrypted).
3. Reboot → Recovery.

### Option 2 — Fastboot
```bash
fastboot flash vendor_boot OrangeFox-TB373FU-*-vendor_boot.img
fastboot reboot recovery
```

### Always keep a backup
Before flashing a new recovery, keep a copy of your working `vendor_boot.img`:
```bash
fastboot flash vendor_boot /path/to/working_vendor_boot.img
fastboot reboot recovery
```

> **Note:** Never flash a raw AOSP-built `out/target/product/TB373FU/vendor_boot.img` directly on TB373FU — it lacks the device's `frag[0]` platform/driver modules and proper 4-zero + Zstd-19 framing, which prevents both recovery and Android from booting.

---

## Building (GitHub Actions & Local)

- **CI workflow:** [.github/workflows/build-orangefox.yml](.github/workflows/build-orangefox.yml) uses the official `OrangeFox/sync` (`14.1`) script, `12G` swap, and `ccache` inside `out/.ccache`.
- CI **never** uploads raw AOSP `vendor_boot.img`. It always outputs a repack kit (`recovery.cpio.zst` + `tb373fu_crypto_profile` + `libminuitwrp.so` + repack/ZIP tools), and when `vendor_boot_base_url` (or `VENDOR_BOOT_BASE_URL` secret) is supplied, it also repacks the direct `.img` and `-Recovery.zip`.
- **Included tools:**
  - `tools/repack_ci_recovery.py` — extracts/patches recovery CPIO (injects `tb373fu_crypto_profile` and `libminuitwrp.so`), compresses with Zstd-19 + 4-zero prefix, and repacks only `frag[1]` into an approved `vendor_boot.img` base with updated `AVB0` SHA-256 footer.
  - `tools/make_flashable_zip.py` — wraps a validated repacked `vendor_boot.img` into an A/B + device + SHA-256 + `VNDRBOOT` v4 checked recovery ZIP.
  - `tools/make_landscape_theme.py` — generates `landscape_hdpi` from `portrait_hdpi`.

### Local repack from a CI repack kit
```bash
python3 tools/repack_ci_recovery.py \
  --ci-image path/to/raw_ci_vendor_boot.img \
  --crypto-bin tb373fu_crypto_profile \
  --minui-bin libminuitwrp.so \
  --out-zst recovery.cpio.zst \
  --base path/to/stock_vendor_boot.img \
  --out-image OrangeFox-TB373FU-vendor_boot.img

python3 tools/make_flashable_zip.py \
  --image OrangeFox-TB373FU-vendor_boot.img \
  --output OrangeFox-TB373FU-Recovery.zip
```

---

## Credits

- **TeamWin / TWRP** — recovery foundation
- **OrangeFox Recovery Project** (`MrYacha`, `fordownloads`, `DarthJabba9`, `Ctapchuk`)
- **XenoOP** — TB373FU device tree & maintenance
