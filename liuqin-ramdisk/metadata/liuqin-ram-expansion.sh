#!/system/bin/sh
# Dynamic ColorOS RAM Expansion sync: follows Settings switch (persist.sys.oplus.nandswap)
# and selected size (persist.sys.oplus.nandswap.swapsize: 4/8/12 GB).
trace() { :; }

LOCKDIR=/dev/liuqin-ramexp.lock
i=0
while ! mkdir "$LOCKDIR" 2>/dev/null; do
    i=$((i + 1))
    [ "$i" -ge 30 ] && exit 0
    sleep 0.2
done
trap 'rmdir "$LOCKDIR" 2>/dev/null' EXIT

# Unlock ColorOS Settings RAM Expansion UI (counteract init.oplus.nandswap.sh err=1008/1004)
setprop persist.sys.oplus.nandswap.condition true
setprop persist.sys.oplus.nandswap.err 0

enabled=$(getprop persist.sys.oplus.nandswap)
sz_gb=$(getprop persist.sys.oplus.nandswap.swapsize)
case "$sz_gb" in
    ''|*[!0-9]*) sz_gb=4 ;;
esac
[ "$sz_gb" -lt 1 ] && sz_gb=4
[ "$sz_gb" -gt 16 ] && sz_gb=16

if [ "$enabled" = "true" ]; then
    target_gb="$sz_gb"
    target_mb=$((target_gb * 1024))
    target_swappiness=120
else
    target_gb=0
    target_mb=0
    target_swappiness=60
fi

if [ ! -b /dev/block/zram0 ] || [ ! -w /sys/block/zram0/disksize ]; then
    setprop vendor.xg.zram.applied 0
    setprop persist.sys.oplus.nandswap.swapsize.curr 0
    echo "$target_swappiness" > /proc/sys/vm/swappiness 2>/dev/null
    trace "zram0 unavailable enabled=$enabled"
    exit 0
fi

cur_mb=$(awk '{printf "%d", $1/1048576}' /sys/block/zram0/disksize 2>/dev/null)
cur_algo=$(cat /sys/block/zram0/comp_algorithm 2>/dev/null)
is_on=0
grep -q '/dev/block/zram0' /proc/swaps 2>/dev/null && is_on=1

need_reconfig=0
if [ "$target_mb" -eq 0 ]; then
    [ "$is_on" -eq 1 ] || [ "${cur_mb:-0}" -gt 0 ] && need_reconfig=1
else
    [ "$is_on" -eq 0 ] && need_reconfig=1
    [ "${cur_mb:-0}" -ne "$target_mb" ] && need_reconfig=1
    case "$cur_algo" in
        *'[lz4]'*) ;;
        *) need_reconfig=1 ;;
    esac
fi

if [ "$need_reconfig" -eq 1 ]; then
    if [ "$is_on" -eq 1 ]; then
        # Safety check before live swapoff: ensure MemAvailable > zram orig_data_size + 512 MiB
        orig_kb=$(awk '{printf "%d", $1/1024}' /sys/block/zram0/mm_stat 2>/dev/null)
        avail_kb=$(awk '/^MemAvailable:/ {print $2}' /proc/meminfo 2>/dev/null)
        need_kb=$(( ${orig_kb:-0} + 524288 ))
        if [ "${avail_kb:-0}" -lt "$need_kb" ]; then
            trace "defer live swapoff (avail=${avail_kb}kB < need=${need_kb}kB); applies on reboot"
            exit 0
        fi
        swapoff /dev/block/zram0 2>/dev/null
        if grep -q '/dev/block/zram0' /proc/swaps 2>/dev/null; then
            trace "swapoff busy; defer to reboot"
            exit 0
        fi
    fi

    echo 1 > /sys/block/zram0/reset 2>/dev/null

    if [ "$target_mb" -gt 0 ]; then
        echo 8 > /sys/block/zram0/max_comp_streams 2>/dev/null
        echo lz4 > /sys/block/zram0/comp_algorithm 2>/dev/null
        # s227: Register secondary zstd algorithm for cold-page recompression (CONFIG_ZRAM_MULTI_COMP + ACTIME)
        [ -w /sys/block/zram0/recomp_algorithm ] && echo "algo=zstd priority=1" > /sys/block/zram0/recomp_algorithm 2>/dev/null
        echo "${target_mb}M" > /sys/block/zram0/disksize 2>/dev/null
        mkswap /dev/block/zram0 >/dev/null 2>&1
        swapon -p 32758 /dev/block/zram0 >/dev/null 2>&1
    fi
fi

# s227: Read back actual active ZRAM size before reporting applied state (no fake success)
actual_mb=$(awk '{printf "%d", $1/1048576}' /sys/block/zram0/disksize 2>/dev/null)
if [ "$target_mb" -gt 0 ] && grep -q '/dev/block/zram0' /proc/swaps 2>/dev/null && [ "${actual_mb:-0}" -gt 0 ]; then
    applied_gb=$(( (actual_mb + 512) / 1024 ))
else
    applied_gb=0
fi
echo "$target_swappiness" > /proc/sys/vm/swappiness 2>/dev/null
setprop vendor.xg.zram.applied "$applied_gb"
setprop persist.sys.oplus.nandswap.swapsize.curr "$applied_gb"
trace "applied enabled=$enabled target=${target_gb}GB disksize=$(cat /sys/block/zram0/disksize 2>/dev/null) swappiness=$target_swappiness"
