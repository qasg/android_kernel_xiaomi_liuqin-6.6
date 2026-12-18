#!/system/bin/sh
trace() { :; }
dest=/mnt/vendor/persist
source=/mnt/liuqin-persist-ro
[ "$(/system/bin/stat -f -c %T "$dest")" = tmpfs ] || exit 0
mkdir -p "$source" || exit 1
mount -t ext4 -o ro,noload,nosuid,nodev,noexec /dev/block/by-name/persist "$source" || exit 1
if [ -d "$source/sensors/registry" ] && cp -a "$source/sensors" "$dest/"; then
    /system/bin/restorecon -R "$dest/sensors"
    trace "sensor calibration copied"
fi
for pdir in qca6490 bluetooth audio rfs; do
    if [ -d "$source/$pdir" ] && [ ! -e "$dest/$pdir" ]; then
        cp -a "$source/$pdir" "$dest/" && /system/bin/restorecon -R "$dest/$pdir"
        trace "persist/$pdir copied"
    fi
done
umount "$source"
