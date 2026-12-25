<p align="center">
  <img src="https://image.ibb.co/cTMWux/logo.jpg" alt="OrangeFox Recovery" width="420"/>
</p>

<h1 align="center">OrangeFox Recovery — Lenovo Idea Tab Pro (TB373FU / TB375FC)</h1>

<p align="center">
  Unofficial OrangeFox <b>R12.0_3</b> (<code>fox_14.1</code>) with a <b>native horizontal (landscape) UI</b> for the<br/>
  <b>Lenovo Idea Tab Pro 12.7</b> (Global <code>TB373FU</code>) &amp; <b>Xiaoxin Pad Pro 12.7 2025</b> (CN <code>TB375FC</code>).<br/>
  Dimensity 8300 (MT6897) · Maintainer: <b>XenoOP</b>
</p>

---

## Working

- [x] Native horizontal (landscape) UI — 2944×1840 @ 120 Hz
- [x] Touch & Wake
- [x] Decryption (FBEv2 & decrypted/DFE auto-detection)
- [x] Flashing (ROMs, ZIPs, images)
- [x] Backup & Restore
- [x] MTP & USB OTG Storage
- [x] MicroSD Card (`/external_sd`)
- [x] ADB & Fastbootd
- [x] Factory Reset / Format Data

---

## Screenshots

<table align="center">
  <tr>
    <td align="center"><img src="screenshots/files.png" alt="Files" width="440"/><br/><sub><b>Files</b></sub></td>
    <td align="center"><img src="screenshots/menu.png" alt="Menu" width="440"/><br/><sub><b>Menu</b></sub></td>
  </tr>
  <tr>
    <td align="center"><img src="screenshots/reboot.png" alt="Reboot" width="440"/><br/><sub><b>Reboot</b></sub></td>
    <td align="center"><img src="screenshots/format-data.png" alt="Format Data" width="440"/><br/><sub><b>Format Data</b></sub></td>
  </tr>
</table>

---

## Downloads

| Variant | Use when |
| :--- | :--- |
| **Standard** (`*-vendor_boot.img` / `*-Recovery.zip`) | **Recommended.** Works on encrypted ROMs, decrypted ROMs, and stock kernel. |
| **NoEncrypt** (`*-vendor_boot-NoEncrypt.img` / `*-Recovery-NoEncrypt.zip`) | Encryption flags removed from `vendor_boot`. **Decrypted setups only.** |
| **Repack Kit** (`*-repack-kit.tar.gz`) | Optional kit for patching onto your own `vendor_boot.img`. |

---

## How to Flash

### From Recovery (Recommended)
1. Flash `OrangeFox-TB373FU-*-Recovery.zip` (or `-Recovery-NoEncrypt.zip` if decrypted).
2. Reboot → Recovery.

### From Fastboot
```bash
fastboot flash vendor_boot OrangeFox-TB373FU-*-vendor_boot.img
fastboot reboot recovery
```

---

## How to Build

```bash
# 1. Sync OrangeFox 14.1 source
mkdir -p ~/fox_14.1
git clone https://gitlab.com/OrangeFox/sync.git /tmp/fox_sync
cd /tmp/fox_sync
./orangefox_sync.sh --branch 14.1 --path ~/fox_14.1

# 2. Build using this device tree (kept outside the source tree)
FOX_SOURCE_ROOT=~/fox_14.1 \
VENDOR_BOOT_BASE=/path/to/vendor_boot.img \
VALIDATION_INIT_BOOT=/path/to/init_boot.img \
RECOVERY_OUTPUT=~/OrangeFox-TB373FU.img \
bash build_fox.sh
```

Cloud builds are also available under **Actions → Build OrangeFox Recovery (TB373FU)**.

---

## Credits

- [TeamWin / TWRP](https://github.com/TeamWin) — recovery foundation
- [OrangeFox Recovery Project](https://gitlab.com/OrangeFox) — `MrYacha`, `fordownloads`, `DarthJabba9`, `Ctapchuk`
- Lenovo & MediaTek for kernel sources
