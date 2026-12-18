#!/system/bin/sh
# s195: Recognize DSU boot (userdata_gsi mounted rw as f2fs or ext4) instead of rebooting to recovery
is_dsu=0
if [ "$(getprop ro.gsid.image_running)" = "1" ] || [ -e /dev/block/mapper/userdata_gsi ]; then
    is_dsu=1
fi
if [ "$is_dsu" = 1 ]; then
    if awk '$2 == "/data" && ($3 == "f2fs" || $3 == "ext4") && $4 ~ /^rw(,|$)/ { ok=1 } END { exit !ok }' /proc/mounts; then
        : > /dev/liuqin-original-data-mounted
        exit 0
    fi
    echo "<3>liuqin-userdata: DSU /data mount failed; returning to recovery" > /dev/kmsg
    echo "LIUQIN S195: DSU userdata_gsi mount failed; returning to recovery" >/dev/console
    /system/bin/setprop sys.powerctl reboot,recovery
    while :; do sleep 60; done
fi

raw=$(readlink -f /dev/block/by-name/userdata 2>/dev/null)
mapped=$(readlink -f /dev/block/mapper/userdata 2>/dev/null)
if [ -z "$mapped" ]; then
    mapped=$(awk '$2 == "/data" && $3 == "f2fs" && $4 ~ /^rw(,|$)/ { print $1; exit }' /proc/mounts)
    mapped=$(readlink -f "$mapped" 2>/dev/null)
fi
if [ -n "$raw" ] && [ -n "$mapped" ] &&
   [ -e "/sys/class/block/${mapped##*/}/slaves/${raw##*/}" ] &&
   awk -v dev="$mapped" '$1 == dev && $2 == "/data" && $3 == "f2fs" && $4 ~ /^rw(,|$)/ { ok=1 } END { exit !ok }' /proc/mounts; then
    : > /dev/liuqin-original-data-mounted
    exit 0
fi
echo "<3>liuqin-userdata: mount failed; returning to recovery" > /dev/kmsg
echo "LIUQIN S189: userdata mount failed; returning to recovery" >/dev/console
/system/bin/setprop sys.powerctl reboot,recovery
while :; do sleep 60; done
