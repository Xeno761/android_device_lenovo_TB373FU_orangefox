#!/system/bin/sh
# Recovery-only selector for an installation completed by Android's DSU service.
# Flag semantics follow AOSP system/gsid/{libgsi.cpp,gsi_service.cpp,file_paths.h}.
# This helper neither imports images nor reboots the device.
set -eu
BASE=/metadata/gsi/dsu

die() { echo "$*" >&2; exit 1; }
mounted_metadata() { awk '$2 == "/metadata" { found=1 } END {exit !found}' /proc/mounts; }
recovery_only() {
    [ "$(id -u)" = 0 ] || die 'Root is required'
    [ -x /system/bin/recovery ] || [ -x /sbin/recovery ] || die 'Run this selector inside recovery'
    mounted_metadata || die 'Mount Metadata in OrangeFox first'
    [ -d "$BASE" ] && [ ! -L "$BASE" ] || die 'DSU metadata is unavailable'
}
valid_slot() {
    case "$1" in ''|*[!A-Za-z0-9_-]*) die 'Invalid DSU slot name';; esac
    [ ! -L "$BASE/$1" ] || die 'Symlinked DSU slot refused'
    [ "$(cat "$BASE/$1/complete" 2>/dev/null)" = OK ] || die 'DSU installation is incomplete'
    [ -s "$BASE/$1/lp_metadata" ] || die 'DSU partition metadata is missing'
    [ -s "$BASE/$1/install_dir" ] || die 'DSU install directory record is missing'
}
write_flag() {
    [ ! -L "$BASE/$1" ] || die 'Symlinked DSU flag refused'
    printf '%s' "$2" > "$BASE/$1"
}

recovery_only
case "${1:-status}" in
    status)
        echo "Active slot: $(cat "$BASE/active" 2>/dev/null || true)"
        echo "Boot status: $(cat "$BASE/install_status" 2>/dev/null || true)"
        for complete in "$BASE"/*/complete; do
            [ -f "$complete" ] || continue
            slot=${complete%/complete}; slot=${slot##*/}
            [ "$(cat "$complete")" = OK ] && echo "Installed: $slot"
        done
        ;;
    boot-once)
        [ "$#" = 2 ] || die 'Usage: tb373fu_multiboot.sh boot-once SLOT'
        valid_slot "$2"
        [ -f "$BASE/install_status" ] || die 'No completed DSU installation status'
        # Keep the primary ROM selected until every secondary flag is in place.
        write_flag install_status disabled
        write_flag active "$2"
        write_flag one_shot_boot 1
        sync
        write_flag install_status 0
        sync
        echo "Selected $2 for one boot. Use Reboot > System."
        ;;
    primary)
        [ -f "$BASE/install_status" ] || die 'No DSU installation status'
        write_flag install_status disabled
        sync
        echo 'Primary ROM selected. Secondary ROM files are retained.'
        ;;
    *) die 'Usage: tb373fu_multiboot.sh [status|boot-once SLOT|primary]';;
esac
