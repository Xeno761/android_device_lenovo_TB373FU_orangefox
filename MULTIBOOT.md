# TB373FU recovery MultiROM manager

Status: development feature branch, not a published release. Two independent
OneUI DSU installations reached setup/home on hardware, and return to stock was
tested. Recovery imports have passed source/readback SHA-256 verification.
The latest UI and backend were tested live; the final repack passed archive,
AVB hash, DTB and platform-fragment preservation checks. A complete regression
pass, Android-side notification check and last-slot automatic restore boot test
remain outstanding.

The landscape theme includes a ROMs tab, private userdata size,
rename (including a main-ROM display name), default selection and guest deletion.
Reboot → System boots the saved default directly (stock when none is saved).
Choose a different ROM explicitly from ROM Manager. An invalid guest default
stops the reboot and reports an error rather than silently selecting another ROM.
The image picker browses directories and `.img` files; its source-read-only probe
displays partition size, Android build properties and fingerprint. Sparse Android
images are converted with recovery's `simg2img` into a private temporary raw image
after conservative free-space checks. The temporary file is removed after the
operation succeeds or fails normally. A power loss can leave a temporary file
under `/data/local/tmp/fox-raw-super-*`; image probing also needs conversion space.
The original input image is not modified. Image property probing
currently supports single-extent slot-A system/product/system_ext partitions.

While guest backing directories exist, the manager disables `com.android.dynsystem`
for main-ROM user 0 by editing recognized ABX package restrictions. It backs up the
original file, preserves ownership/SELinux labeling, verifies the saved disabled
state before importing, and restores the original enabled state after the final
guest is removed. It does not disable DSU boot support or modify EROFS system.
Other Android users, guest notification services, unrecognized settings formats,
and ROM/package-state changes require separate validation. Never claim protection
is active solely because a metadata marker exists.

`tools/build_rom_manager.sh` builds the native backend against matching recovery
libraries. `tools/make_rom_manager_ui.py` regenerates the theme additions.
Run `tools/package_rom_manager.py --base /path/to/vendor_boot.img` under WSL to
overlay that base's recovery archive, then pass the compressed output to
`tools/repack_recovery.py`. Preserve the supplied base's platform fragments/DTB.
The current workflow is a selective-source repack, not a full OrangeFox build.

The secondary ROM uses Android DSU backing images under `/data/gsi`, its own
userdata allocation, and slot-specific metadata/encryption state. The physical
primary `super`, boot chain, and userdata partition layout are retained.
This isolates ordinary Android storage; it is not a security boundary against
root or a secondary ROM that deliberately accesses physical block devices.

## Host tools

`python tools/dsu_super.py SUPER --userdata-gib 32` inspects a raw super image.
Add `--output ROM.zip` to create an Android DSU package. This streams partitions
directly into a stored ZIP64 archive without creating a second extracted image
set. LP geometry, metadata checksums, table bounds, and extent bounds are checked.
Only the selected slot's supported read-only partitions are included; source
userdata and boot-chain images are never imported. These host ZIP tools still
require raw input (convert with simg2img first); recovery's native importer handles
sparse conversion automatically. Each partition gets a SHA-256 in dsu-manifest.json.
The selected size means userdata capacity, in addition to system image storage.

`python tools/dsu_super_tests.py` exercises fragmented/zero extents, ZIP roundtrip,
metadata corruption, truncation, and existing-output protection.

`python tools/dsu_device.py verify --package ROM.zip` rereads and hashes all images.

`python tools/dsu_verify.py --serial SERIAL --package ROM.zip` verifies installed
images through the raw physical extents recorded in DSU LP metadata and checks
the allocated userdata size. Host backing-file hashes are not authoritative on
metadata-encrypted storage; raw DSU mappings must be checked instead.

`python tools/dsu_device.py preflight --serial SERIAL --package ROM.zip` checks the
device, root, bootloader state, existing DSU state, and storage budget. Use
`--adb PATH` when adb is not on PATH. `install` stages the ZIP and opens Android's
credential verification/DSU installer with `KEY_ENABLE_WHEN_COMPLETED=false`.
It stages the ROM package under `/data/system` with system ownership and standard
SELinux labeling: the platform installer cannot read ADB's shell-data directory.
`start` reopens a staged package without retransferring it, for example after
unlocking the tablet when the keyguard confirmation was cancelled.
It does not reboot or select a secondary boot. This is the prototype installer;
installation directly inside recovery remains to be implemented.

## Recovery selection

For the current Android-side prototype, `tools/Select-ROM.ps1` offers `Stock`,
`OneUIOnce`, `OneUIDefault`, and `Status`. It requires an authorized ADB connection
and root in the currently running ROM. It preserves the installation and only
reboots when explicitly passed `-Reboot`. `OneUIDefault` uses DSU's persistent
selection; `OneUIOnce` falls back to stock on the next reboot. Avoid the Android
DSU "Discard" action, which removes the secondary installation and its data.

`recovery/root/system/bin/tb373fu_multiboot.sh` implements `status`,
`boot-once SLOT`, and `primary`. It requires recovery and a mounted Metadata
partition. It refuses incomplete installations, invalid slot names, symlinked
flags, and missing LP metadata. It writes the AOSP DSU selection flags; it never
flashes, formats, deletes images, or reboots. Boot-once leaves AOSP's one-attempt
fallback behavior enabled. The helper is not yet packaged into a recovery image
or integrated with the GUI, and requires hardware verification before release.

## Remaining validation and implementation

### Second-slot hardware installation

Two slots now coexist: `tb373fu_oneui9` and `tb373fu_oneui9_test2`, each with
32 GiB userdata. Both sets of seven read-only images passed raw-extent SHA-256
verification. `dsu_compare_slots.py` confirmed that all physical extents across
the two slots, including userdata, are disjoint. The original slot's LP metadata,
completion marker, and metadata-encryption-directory record remained unchanged.
Return from the original OneUI slot to stock succeeded. The second slot was
selected explicitly for a one-shot boot, and the user confirmed it reached
OneUI setup/home. Both secondary slots have now booted successfully. Repeated
switching, persistence of personalized data across switches, and recovery GUI
selection still require verification.

`dsu_add_slot.py` installs a named additional slot using gsi_tool create-partition
without the framework installer's remove-existing step. It reads bounded byte
ranges directly from a ZIP_STORED archive on the device. Do not use the device's
unzip command for these ZIP64 images: it stalled on the large system image in
the hardware test. The interrupted target was cancelled and resumed; the
original slot remained intact. Each new partition is followed immediately by
disabling secondary boot, and failures cancel the operation and invalidate the
new slot's completion marker. The CLI's per-partition completion markers mean
power-loss-safe installation still requires a stronger transaction mechanism.

The Windows selector accepts `-Slot tb373fu_oneui9_test2` to select the second
copy. Its default slot remains the original `tb373fu_oneui9`.

- Android-side installation and raw backing-image verification: passed on stock A16.
- Verify first-stage EROFS and AVB handling with this port on the installed boot chain.
- One-shot boot, confirm private userdata capacity and correct module loading.
- Confirm both ROMs retain independent data and the primary boots normally afterward.
- Build the recovery importer and GUI only after the backing-image boot path passes.
- Exercise recovery selection and interrupted/failed-install recovery on hardware.

Reference code: AOSP `system/gsid`, `system/core/fs_mgr/libfstab/fstab.cpp`, and
`frameworks/base/packages/DynamicSystemInstallationService`. Only small reference
source files were downloaded for the prototype; no Android platform source sync
is required for these host tools or the shell selector.
