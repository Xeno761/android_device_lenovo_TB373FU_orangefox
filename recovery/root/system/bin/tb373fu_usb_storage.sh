#!/system/bin/sh

# Maintain stable recovery-only links for the first removable SCSI disk.
# Internal UFS LUNs sda/sdb/sdc report removable=0 and are never selected.
while true; do
    selected=""
    for sysdev in /sys/class/block/sd?; do
        test -r "$sysdev/removable" || continue
        test "$(cat "$sysdev/removable" 2>/dev/null)" = "1" || continue
        name=${sysdev##*/}
        device="/dev/block/$name"
        test -b "$device" || continue
        selected=$device
        partition=""
        for candidate in /dev/block/${name}[0-9]*; do
            test -b "$candidate" || continue
            partition=$candidate
            break
        done
        ln -sf "$device" /dev/block/usb_otg
        if test -n "$partition"; then
            ln -sf "$partition" /dev/block/usb_otg1
        else
            ln -sf "$device" /dev/block/usb_otg1
        fi
        break
    done
    if test -z "$selected"; then
        rm -f /dev/block/usb_otg /dev/block/usb_otg1
    fi

    # Use the kernel's SD card type. This controller may report removable=0,
    # and the mmcblk number depends on the kernel's enumeration order.
    sd_partition=""
    for sysdev in /sys/class/block/mmcblk*; do
        test ! -f "$sysdev/partition" || continue
        test "$(cat "$sysdev/device/type" 2>/dev/null)" = "SD" || continue
        sd_dev="/dev/block/${sysdev##*/}"
        test -b "$sd_dev" || continue
        sd_partition=$sd_dev
        if test -b "${sd_dev}p1"; then
            sd_partition="${sd_dev}p1"
        fi
        break
    done
    sd_link=/dev/block/recovery_microsd
    if test -n "$sd_partition"; then
        if test "$(readlink "$sd_link")" != "$sd_partition"; then
            ln -sf "$sd_partition" "$sd_link"
        fi
    elif test -L "$sd_link"; then
        rm "$sd_link"
    fi
    sleep 1
done
