#!/system/bin/sh
# s231: Proven P1-R2 runtime tunables (event-driven oneshot, zero polling / zero deep-sleep impact)
[ -w /sys/kernel/mm/lru_gen/min_ttl_ms ] && echo 2000 > /sys/kernel/mm/lru_gen/min_ttl_ms 2>/dev/null
[ -w /proc/sys/vm/watermark_scale_factor ] && echo 200 > /proc/sys/vm/watermark_scale_factor 2>/dev/null
if grep -q '/dev/block/zram0' /proc/swaps 2>/dev/null; then
    [ -w /proc/sys/vm/swappiness ] && echo 120 > /proc/sys/vm/swappiness 2>/dev/null
fi
for f in /sys/fs/f2fs/*/adjust_lock_priority; do
    [ -w "$f" ] && echo 41 > "$f" 2>/dev/null
done
[ -w /sys/block/sda/queue/iosched/async_depth ] && echo 32 > /sys/block/sda/queue/iosched/async_depth 2>/dev/null
exit 0
