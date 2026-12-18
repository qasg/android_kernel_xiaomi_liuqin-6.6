#!/system/bin/sh
trace() { :; }
apply_interactive_policy() {
    [ "$(getprop sys.boot_completed)" = 1 ] || return 0

    # 1. Keep Qualcomm LPM deep idle (C4 + Cluster D0/D1 rail-pc) & 300 MHz Silver floor
    echo 0 > /sys/devices/system/cpu/qcom_lpm/parameters/sleep_disabled 2>/dev/null
    echo 0 > /sys/devices/system/cpu/qcom_lpm/cluster-pd/D0/disable 2>/dev/null
    echo 0 > /sys/devices/system/cpu/qcom_lpm/cluster-pd/D1/disable 2>/dev/null
    echo 300000 > /sys/devices/system/cpu/cpufreq/policy0/scaling_min_freq 2>/dev/null

    # 2. Disable Gold & Prime core_ctl core-pausing (LPM C4/D0/D1 already power-collapses idle cores)
    echo 0 > /sys/devices/system/cpu/cpu4/core_ctl/enable 2>/dev/null
    echo 0 > /sys/devices/system/cpu/cpu7/core_ctl/enable 2>/dev/null

    # 3. Crisp WALT migration, 220ms hand-gesture input boost & anti-drop cpufreq governor
    echo "1440000 0 0 0 2112000 0 0 2246400" > /proc/sys/walt/input_boost/input_boost_freq 2>/dev/null
    echo 500 > /proc/sys/walt/input_boost/input_boost_ms 2>/dev/null
    echo 1 > /proc/sys/walt/input_boost/sched_boost_on_input 2>/dev/null
    echo "35 55" > /proc/sys/walt/sched_upmigrate 2>/dev/null
    echo "20 35" > /proc/sys/walt/sched_downmigrate 2>/dev/null
    echo 45 > /proc/sys/walt/sched_group_downmigrate 2>/dev/null
    echo 65 > /proc/sys/walt/sched_group_upmigrate 2>/dev/null
    echo 40 > /proc/sys/walt/sched_min_task_util_for_boost 2>/dev/null
    echo 30 > /proc/sys/walt/sched_min_task_util_for_colocation 2>/dev/null

    # s208: WALT cpufreq 20ms frame-to-frame hold & RTG UI/RenderThread boost
    echo 20000 > /sys/devices/system/cpu/cpufreq/policy0/walt/down_rate_limit_us 2>/dev/null
    echo 80 > /sys/devices/system/cpu/cpufreq/policy0/walt/hispeed_load 2>/dev/null
    echo 1440000 > /sys/devices/system/cpu/cpufreq/policy0/walt/hispeed_freq 2>/dev/null
    echo 1228800 > /sys/devices/system/cpu/cpufreq/policy0/walt/rtg_boost_freq 2>/dev/null
    echo 40000 > /sys/devices/system/cpu/cpufreq/policy4/walt/down_rate_limit_us 2>/dev/null
    echo 75 > /sys/devices/system/cpu/cpufreq/policy4/walt/hispeed_load 2>/dev/null
    echo 2112000 > /sys/devices/system/cpu/cpufreq/policy4/walt/hispeed_freq 2>/dev/null
    echo 1651200 > /sys/devices/system/cpu/cpufreq/policy4/walt/rtg_boost_freq 2>/dev/null
    echo 40000 > /sys/devices/system/cpu/cpufreq/policy7/walt/down_rate_limit_us 2>/dev/null
    echo 75 > /sys/devices/system/cpu/cpufreq/policy7/walt/hispeed_load 2>/dev/null
    echo 2246400 > /sys/devices/system/cpu/cpufreq/policy7/walt/hispeed_freq 2>/dev/null
    echo 1651200 > /sys/devices/system/cpu/cpufreq/policy7/walt/rtg_boost_freq 2>/dev/null

    # 4. Cpuset & cpuctl hierarchy (s208: un-starve /foreground for system_server, SystemUI, oplus.gesture)
    echo 0-3 > /dev/cpuset/background/cpus 2>/dev/null
    echo 0-3 > /dev/cpuset/system-background/cpus 2>/dev/null
    echo 0-3 > /dev/cpuset/h-background/cpus 2>/dev/null
    echo 0-7 > /dev/cpuset/foreground/cpus 2>/dev/null
    echo 0-7 > /dev/cpuset/top-app/cpus 2>/dev/null
    echo 4-7 > /dev/cpuset/display/cpus 2>/dev/null
    echo 4-7 > /dev/cpuset/sf/cpus 2>/dev/null

    echo 4096 > /dev/cpuctl/display/cpu.shares 2>/dev/null
    echo 4096 > /dev/cpuctl/top-app/cpu.shares 2>/dev/null
    echo 4096 > /dev/cpuctl/systemui/cpu.shares 2>/dev/null
    echo 3072 > /dev/cpuctl/foreground/cpu.shares 2>/dev/null
    echo 512 > /dev/cpuctl/system-background/cpu.shares 2>/dev/null
    echo 256 > /dev/cpuctl/background/cpu.shares 2>/dev/null
    echo 256 > /dev/cpuctl/dex2oat/cpu.shares 2>/dev/null

    echo 45 > /dev/cpuctl/display/cpu.uclamp.min 2>/dev/null
    echo 1 > /dev/cpuctl/display/cpu.uclamp.latency_sensitive 2>/dev/null
    echo 40 > /dev/cpuctl/systemui/cpu.uclamp.min 2>/dev/null
    echo 1 > /dev/cpuctl/systemui/cpu.uclamp.latency_sensitive 2>/dev/null
    echo 25 > /dev/cpuctl/top-app/cpu.uclamp.min 2>/dev/null
    echo 1 > /dev/cpuctl/top-app/cpu.uclamp.latency_sensitive 2>/dev/null
    echo 23 > /dev/cpuctl/foreground/cpu.uclamp.min 2>/dev/null
    echo 1 > /dev/cpuctl/foreground/cpu.uclamp.latency_sensitive 2>/dev/null
    echo 40 > /dev/cpuctl/system-background/cpu.uclamp.max 2>/dev/null
    echo 20 > /dev/cpuctl/background/cpu.uclamp.max 2>/dev/null
    echo 35 > /dev/cpuctl/dex2oat/cpu.uclamp.max 2>/dev/null

    # 5. Adreno 730 anti-220MHz-domino (645 MHz wakeup + mod_percent=300 + 64ms fast SLUMBER, 220 MHz idle floor)
    echo -10 > /sys/class/kgsl/kgsl-3d0/wake_nice 2>/dev/null
    echo 400 > /sys/class/kgsl/kgsl-3d0/devfreq/mod_percent 2>/dev/null
    echo 3 > /sys/class/kgsl/kgsl-3d0/default_pwrlevel 2>/dev/null
    echo 12 > /sys/class/kgsl/kgsl-3d0/min_pwrlevel 2>/dev/null
    echo 64 > /sys/class/kgsl/kgsl-3d0/idle_timer 2>/dev/null
    echo 0 > /sys/class/kgsl/kgsl-3d0/bus_split 2>/dev/null
    echo 220000000 > /sys/class/kgsl/kgsl-3d0/devfreq/min_freq 2>/dev/null
    echo 220000000 > /sys/class/devfreq/kgsl-busmon/min_freq 2>/dev/null

    for ddrbw in /sys/devices/system/cpu/bus_dcvs/DDR/*bwmon*; do
        [ -d "$ddrbw" ] || continue
        echo 3196000 > "$ddrbw/max_freq" 2>/dev/null
        echo 1 > "$ddrbw/use_sched_boost" 2>/dev/null
    done
    for llccbw in /sys/devices/system/cpu/bus_dcvs/LLCC/*bwmon*; do
        [ -d "$llccbw" ] || continue
        echo 1066000 > "$llccbw/max_freq" 2>/dev/null
        echo 1 > "$llccbw/use_sched_boost" 2>/dev/null
    done
    echo 2092000 > /sys/devices/system/cpu/bus_dcvs/DDR/boost_freq 2>/dev/null
    echo 806000 > /sys/devices/system/cpu/bus_dcvs/LLCC/boost_freq 2>/dev/null
    echo 1267200 > /sys/devices/system/cpu/bus_dcvs/L3/boost_freq 2>/dev/null
    echo 20 > /sys/class/devfreq/1d84000.ufshc/polling_interval 2>/dev/null

    # 6. MGLRU + 12GB anti-allocstall VM runway (~330MB kswapd cushion, swappiness=60) + UFS mq-deadline
    echo y > /sys/kernel/mm/lru_gen/enabled 2>/dev/null
    echo 1500 > /sys/kernel/mm/lru_gen/min_ttl_ms 2>/dev/null
    echo 150 > /proc/sys/vm/watermark_scale_factor 2>/dev/null
    echo 49152 > /proc/sys/vm/min_free_kbytes 2>/dev/null
    echo 50 > /proc/sys/vm/vfs_cache_pressure 2>/dev/null
    echo 60 > /proc/sys/vm/swappiness 2>/dev/null
    for mf in /dev/memcg/memory.swappiness /dev/memcg/apps/memory.swappiness /dev/memcg/system/memory.swappiness; do
        [ -w "$mf" ] && echo 60 > "$mf" 2>/dev/null
    done
    setprop log.tag.OplusAudioxEffect_AIDL W
    setprop log.tag.SurfaceFlinger W
    setprop log.tag.bt_device_interop W
    echo 0 > /proc/sys/vm/page-cluster 2>/dev/null
    echo 5 > /proc/sys/vm/dirty_background_ratio 2>/dev/null
    echo 20 > /proc/sys/vm/dirty_ratio 2>/dev/null
    for d in /sys/block/sd[a-h]/queue; do
        [ -d "$d" ] || continue
        echo mq-deadline > "$d/scheduler" 2>/dev/null
        echo 128 > "$d/read_ahead_kb" 2>/dev/null
        echo 0 > "$d/iostats" 2>/dev/null
        echo 0 > "$d/add_random" 2>/dev/null
    done
    for q in /sys/block/dm-*/queue; do
        [ -d "$q" ] || continue
        echo 128 > "$q/read_ahead_kb" 2>/dev/null
        echo 0 > "$q/iostats" 2>/dev/null
    done
}
pin_once() {
    apply_interactive_policy 2>/dev/null
    echo 4-7 > /dev/cpuset/display/cpus 2>/dev/null
    echo 4-7 > /dev/cpuset/sf/cpus 2>/dev/null
    moved_comp=0
    moved_sf=0
    for proc in vendor.qti.hardware.display.composer-service vendor.qti.hardware.display.allocator-service; do
        for pid in $(pidof "$proc" 2>/dev/null); do
            for t in /proc/"$pid"/task/*; do
                tid=${t##*/}
                [ -n "$tid" ] || continue
                [ "$(cat "$t/cpuset" 2>/dev/null)" != "/display" ] && echo "$tid" > /dev/cpuset/display/tasks 2>/dev/null && moved_comp=$((moved_comp+1))
                echo "$tid" > /dev/cpuctl/display/tasks 2>/dev/null
            done
        done
    done
    for pid in $(pidof surfaceflinger 2>/dev/null); do
        for t in /proc/"$pid"/task/*; do
            tid=${t##*/}
            [ -n "$tid" ] || continue
            case "$(cat "$t/comm" 2>/dev/null)" in
                "BckgrndExec LP"|"BckgrndExec WL")
                    echo "$tid" > /dev/cpuset/background/tasks 2>/dev/null
                    taskset -p 0f "$tid" >/dev/null 2>&1
                    ;;
                *)
                    [ "$(cat "$t/cpuset" 2>/dev/null)" != "/sf" ] && echo "$tid" > /dev/cpuset/sf/tasks 2>/dev/null && moved_sf=$((moved_sf+1))
                    echo "$tid" > /dev/cpuctl/display/tasks 2>/dev/null
                    ;;
            esac
        done
    done
    for pid in $(pidof com.android.systemui 2>/dev/null); do
        echo "$pid" > /dev/cpuset/top-app/cgroup.procs 2>/dev/null
        echo "$pid" > /dev/cpuctl/systemui/cgroup.procs 2>/dev/null
        for t in /proc/"$pid"/task/*; do
            tid=${t##*/}
            case "$(cat "$t/comm" 2>/dev/null)" in
                ndroid.systemui|wmshell*|*startingwindow*|ll.splashscreen|GestureUI|SwipeUPGestureU|KgdAnimThread|RenderThread|hwuiTask*|SysUi*)
                    taskset -p f0 "$tid" >/dev/null 2>&1
                    renice -n -16 -p "$tid" 2>/dev/null
                    ;;
            esac
        done
    done
    for pid in $(pidof com.oplus.gesture 2>/dev/null); do
        echo "$pid" > /dev/cpuset/top-app/cgroup.procs 2>/dev/null
        echo "$pid" > /dev/cpuctl/systemui/cgroup.procs 2>/dev/null
    done
    for pid in $(pidof com.android.launcher 2>/dev/null); do
        for t in /proc/"$pid"/task/*; do
            tid=${t##*/}
            case "$(cat "$t/comm" 2>/dev/null)" in
                ndroid.launcher|launcher.anim|RenderThread|hwuiTask*|uiengine_global|RenderActionThr|RecentTasksList|TaskThumbnailCa|TaskIconCache)
                    taskset -p f0 "$tid" >/dev/null 2>&1
                    echo "$tid" > /dev/cpuset/top-app/tasks 2>/dev/null
                    renice -n -10 -p "$tid" 2>/dev/null
                    ;;
            esac
        done
    done
    # s208: Un-pin kswapd0 across all cores (0-7) so background reclaim never lags into direct allocstall
    for pid in $(pidof kswapd0 2>/dev/null); do
        taskset -p ff "$pid" >/dev/null 2>&1
    done
    # s208: Isolate polling watch scripts & logd to Silver background cores (0-3, uclamp.max=20)
    for pid in $(ps -A -o PID,ARGS 2>/dev/null | awk '/liuqin-jdsp-watch|liuqin-vcomm-watch|fixdd\/service[.]sh|\blogd\b/ && !/awk/ {print $1}'); do
        echo "$pid" > /dev/cpuset/background/cgroup.procs 2>/dev/null
        echo "$pid" > /dev/cpuctl/background/cgroup.procs 2>/dev/null
        renice -n 10 -p "$pid" 2>/dev/null
    done
    for bpkg in com.heytap.accessory com.heytap.accessory:service com.oplus.ovoicemanager.wakeup com.oplus.athena; do
        for pid in $(pidof "$bpkg" 2>/dev/null); do
            echo "$pid" > /dev/cpuset/background/cgroup.procs 2>/dev/null
            echo "$pid" > /dev/cpuctl/system-background/cgroup.procs 2>/dev/null
            renice -n 5 -p "$pid" 2>/dev/null
        done
    done
    for pid in $(pidof system_server 2>/dev/null); do
        for t in /proc/"$pid"/task/*; do
            tid=${t##*/}
            case "$(cat "$t/comm" 2>/dev/null)" in
                android.anim*|android.ui|android.display|oplus.ui|OplusUIFirst|InputDispatcher|InputReader|wmshell*)
                    taskset -p f0 "$tid" >/dev/null 2>&1
                    echo "$tid" > /dev/cpuset/top-app/tasks 2>/dev/null
                    echo "$tid" > /dev/cpuctl/top-app/tasks 2>/dev/null
                    renice -n -16 -p "$tid" 2>/dev/null
                    ;;
            esac
        done
    done
    [ "$moved_comp" -gt 0 ] || [ "$moved_sf" -gt 0 ] && trace "display=$(cat /dev/cpuset/display/cpus 2>/dev/null) sf=$(cat /dev/cpuset/sf/cpus 2>/dev/null) moved_comp=$moved_comp moved_sf=$moved_sf"
}
pin_once
if [ "${1:-}" = "watch" ]; then
    sleep 5
    pin_once
    sed -i 's/target_swappiness=100/target_swappiness=60/g' /metadata/liuqin-ram-expansion.sh 2>/dev/null
    /system/bin/sh /metadata/liuqin-ram-expansion.sh 2>/dev/null
    echo 60 > /proc/sys/vm/swappiness 2>/dev/null
    # s208: Restore sane max_cached_processes=32 (prevents 12GB RAM exhaustion during rapid app switching)
    device_config put activity_manager max_cached_processes 32 2>/dev/null
    settings put global activity_manager_constants max_cached_processes=32 2>/dev/null
    device_config put runtime_native usap_pool_enabled true 2>/dev/null
    pm enable com.oplus.ovoicemanager.wakeup >/dev/null 2>&1
    pm grant james.dsp android.permission.DUMP >/dev/null 2>&1
    if ! pm list packages 2>/dev/null | grep -qi drivedroid; then
        for p in $(ps -A -o PID,ARGS 2>/dev/null | awk '/fixdd/ && /service[.]sh/ {print $1}'); do
            kill -9 "$p" 2>/dev/null
        done
    fi
    # Bounded post-boot sync (including final pass after vendor solidified-postboot at ~125s), then exit (0% bg CPU)
    for delay in 10 20 25 35 65; do
        sleep "$delay"
        pin_once
    done
    pm grant james.dsp android.permission.DUMP >/dev/null 2>&1
    sed -i 's/target_swappiness=100/target_swappiness=60/g' /metadata/liuqin-ram-expansion.sh 2>/dev/null
    /system/bin/sh /metadata/liuqin-ram-expansion.sh 2>/dev/null
    echo 60 > /proc/sys/vm/swappiness 2>/dev/null
fi
