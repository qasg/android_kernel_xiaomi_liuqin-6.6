#!/system/bin/sh
trace() { :; }
fw_dir=""
if [ -d /vendor/firmware_mnt/image ]; then
    fw_dir=/vendor/firmware_mnt/image
else
    slot=$(getprop ro.boot.slot_suffix)
    mkdir -p /mnt/liuqin-fw
    if mount -t vfat -o ro,nosuid,nodev,noexec "/dev/block/by-name/modem${slot:-_a}" /mnt/liuqin-fw; then
        fw_dir=/mnt/liuqin-fw/image
    fi
fi
trace "fw_dir=$fw_dir"
if [ -n "$fw_dir" ]; then
    echo "$fw_dir" > /sys/module/firmware_class/parameters/path
    for subsystem in slpi adsp cdsp; do
        for remote in /sys/class/remoteproc/remoteproc*; do
            name=$(cat "$remote/name" 2>/dev/null)
            case "$name" in
                *remoteproc-"$subsystem") ;;
                *) continue ;;
            esac
            firmware=$(cat "$remote/firmware" 2>/dev/null)
            state=$(cat "$remote/state" 2>/dev/null)
            has_fw=$(test -r "$fw_dir/$firmware" && echo yes || echo no)
            if [ -n "$firmware" ] && [ "$has_fw" = yes ] &&
               [ "$state" != running ] && [ "$state" != attached ]; then
                err=$( (echo start > "$remote/state") 2>&1 )
                rc=$?
                trace "$name firmware=$firmware start rc=$rc err='$err' state=$(cat "$remote/state")"
            else
                trace "$name firmware=$firmware has_fw=$has_fw state=$state"
            fi
            break
        done
    done
fi
echo /dev/liuqin-fw > /sys/module/firmware_class/parameters/path
