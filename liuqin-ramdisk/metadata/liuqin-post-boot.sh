#!/system/bin/sh
trace() { :; }
/vendor/bin/sh /vendor/bin/init.kernel.post_boot.sh >/dev/null 2>&1
rc=$?

# Enable Qualcomm LPM deep idle & 300 MHz Silver floor immediately after post_boot
echo 0 > /sys/devices/system/cpu/qcom_lpm/parameters/sleep_disabled 2>/dev/null
echo 0 > /sys/devices/system/cpu/qcom_lpm/cluster-pd/D0/disable 2>/dev/null
echo 0 > /sys/devices/system/cpu/qcom_lpm/cluster-pd/D1/disable 2>/dev/null
echo 300000 > /sys/devices/system/cpu/cpufreq/policy0/scaling_min_freq 2>/dev/null

# Sync ZRAM dynamically with ColorOS Settings RAM Expansion switch & size
/system/bin/sh /metadata/liuqin-ram-expansion.sh >/dev/null 2>&1

# s227: Expand SELinux AVC cache threshold (512 -> 4096) to cut AVC miss/reclaim overhead
echo 4096 > /sys/fs/selinux/avc/cache_threshold 2>/dev/null

# s227: One-time reset of legacy stuck boot_monitor.mode left over from volatile /metadata/boot_monitor
if [ -d /metadata/boot_monitor ] && [ ! -f /metadata/boot_monitor/.s227_migrated ]; then
    if [ "$(getprop persist.sys.boot_monitor.mode)" = "opex_incremental_disable" ]; then
        setprop persist.sys.boot_monitor.mode normal 2>/dev/null
    fi
    : > /metadata/boot_monitor/.s227_migrated 2>/dev/null
fi

# Enable MGLRU and balanced VM reclaim
echo y > /sys/kernel/mm/lru_gen/enabled 2>/dev/null
echo 2000 > /sys/kernel/mm/lru_gen/min_ttl_ms 2>/dev/null
echo 100 > /proc/sys/vm/watermark_scale_factor 2>/dev/null
echo 32768 > /proc/sys/vm/min_free_kbytes 2>/dev/null
echo 60 > /proc/sys/vm/vfs_cache_pressure 2>/dev/null
echo 0 > /proc/sys/vm/page-cluster 2>/dev/null
echo 5 > /proc/sys/vm/dirty_background_ratio 2>/dev/null
echo 20 > /proc/sys/vm/dirty_ratio 2>/dev/null

# s158: FPC1540 sysfs perms for regular files only (never follow symlinks or strip +x on dirs)
if [ -d /sys/bus/platform/devices/soc:fingerprint_fpc ]; then
    for f in /sys/bus/platform/devices/soc:fingerprint_fpc/*; do
        [ -f "$f" ] && [ ! -L "$f" ] || continue
        chown system:system "$f" 2>/dev/null
        chmod 0660 "$f" 2>/dev/null
    done
    chmod 0444 /sys/bus/platform/devices/soc:fingerprint_fpc/modalias /sys/bus/platform/devices/soc:fingerprint_fpc/uevent 2>/dev/null
    chmod 0755 /sys/bus/platform /sys/bus/platform/devices/soc:fingerprint_fpc/power 2>/dev/null
fi
/system/bin/sh /metadata/liuqin-pin-display.sh
trace "init.kernel.post_boot.sh rc=$rc zram=$(cat /sys/block/zram0/disksize 2>/dev/null)/$(cat /sys/block/zram0/comp_algorithm 2>/dev/null) lpm=$(cat /sys/devices/system/cpu/qcom_lpm/parameters/sleep_disabled 2>/dev/null) gov0=$(cat /sys/devices/system/cpu/cpufreq/policy0/scaling_governor 2>/dev/null)"
