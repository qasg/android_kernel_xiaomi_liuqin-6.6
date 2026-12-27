#!/system/bin/sh
# s228: Low-overhead event-driven ZRAM cold-page ZSTD recompression (no polling / no alarmtimer)
[ -w /sys/block/zram0/recompress ] && [ -w /sys/block/zram0/idle ] || exit 0
grep -q 'zstd' /sys/block/zram0/recomp_algorithm 2>/dev/null || exit 0
grep -q '/dev/block/zram0' /proc/swaps 2>/dev/null || exit 0

# 6-hour cooldown (21600s) unless forced via persist.sys.liuqin.zram_recomp=force
force_mode=$(getprop persist.sys.liuqin.zram_recomp)
now_s=$(awk '{printf "%d", $1}' /proc/uptime 2>/dev/null)
ts_file=/dev/liuqin-zram-recomp.ts
if [ "$force_mode" != "force" ] && [ -f "$ts_file" ]; then
    last_s=$(cat "$ts_file" 2>/dev/null)
    if [ -n "$last_s" ] && [ $(( ${now_s:-0} - last_s )) -lt 21600 ]; then
        exit 0
    fi
fi

# Gate: only run when (screen off AND charging/full) OR (screen off AND low loadavg < 1.50), unless forced
if [ "$force_mode" != "force" ]; then
    bl=1
    for f in /sys/class/backlight/*/brightness; do
        [ -r "$f" ] && bl=$(cat "$f" 2>/dev/null) && break
    done
    [ "${bl:-1}" -eq 0 ] || exit 0
    chg=$(cat /sys/class/power_supply/battery/status 2>/dev/null)
    if [ "$chg" != "Charging" ] && [ "$chg" != "Full" ]; then
        load_x100=$(awk '{printf "%d", $1*100}' /proc/loadavg 2>/dev/null)
        [ "${load_x100:-999}" -lt 150 ] || exit 0
    fi
fi

# Only recompress pages idle >= 1800s (30 min) via CONFIG_ZRAM_TRACK_ENTRY_ACTIME
echo 1800 > /sys/block/zram0/idle 2>/dev/null || exit 0
echo "type=idle priority=1" > /sys/block/zram0/recompress 2>/dev/null || exit 0
echo "${now_s:-0}" > "$ts_file" 2>/dev/null
[ "$force_mode" = "force" ] && setprop persist.sys.liuqin.zram_recomp done 2>/dev/null
exit 0
