#!/system/bin/sh
trace() { :; }
if ! mkdir /dev/liuqin-wifi-init.lock 2>/dev/null; then
    trace "initialization already running"
    exit 0
fi
trap 'rmdir /dev/liuqin-wifi-init.lock' EXIT
trap 'exit 1' HUP INT TERM
echo /dev/liuqin-fw > /sys/module/firmware_class/parameters/path
if [ -r /metadata/wifi-mods/modules.order.wifi ]; then
    while IFS= read -r wmod; do
        [ -n "$wmod" ] || continue
        case "$wmod" in
            wlan.ko) continue ;;
        esac
        if [ ! -d "/sys/module/${wmod%.ko}" ] && [ -f "/metadata/wifi-mods/$wmod" ]; then
            insmod "/metadata/wifi-mods/$wmod" >/dev/null 2>&1
            trace "insmod $wmod rc=$?"
        fi
    done < /metadata/wifi-mods/modules.order.wifi
fi
# s199: Ensure /data/vendor/wifi/* dirs exist on fresh DSU /data so cnss-daemon binds cnss_user_server
for _wd in /data/vendor/wifi /data/vendor/wifi/sockets /data/vendor/wifi/wpa /data/vendor/wifi/wpa/sockets /data/vendor/wifi/hostapd /data/vendor/wifi/hostapd/ctrl /data/vendor/wifi/hostapd/sockets; do
    if [ ! -d "$_wd" ]; then
        mkdir -p "$_wd" 2>/dev/null
        chown 1010:1010 "$_wd" 2>/dev/null
        chmod 0770 "$_wd" 2>/dev/null
    fi
done
/system/bin/restorecon -RF /data/vendor/wifi 2>/dev/null || true
restart cnss-daemon
for i in 1 2 3 4 5 6 7 8 9 10; do
    [ -e /sys/kernel/cnss/fs_ready ] && break
    sleep 1
done
[ -w /sys/kernel/cnss/fs_ready ] && echo 1 > /sys/kernel/cnss/fs_ready
trace "fs_ready set, waiting 2s before wlan.ko"
sleep 2
if [ ! -d /sys/module/wlan ]; then
    insmod /metadata/wifi-mods/wlan.ko >/dev/null 2>&1
    rc=$?
        trace "insmod wlan.ko rc=$rc"
fi
if [ "$1" = boot ]; then
    for attempt in 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15; do
        [ -d /sys/class/net/wlan0 ] && break
        sleep 1
    done
    if [ ! -d /sys/class/net/wlan0 ]; then
        trace "wlan0 did not enumerate"
        exit 1
    fi
    trace "wlan0 ready"
    wifi_on=$(settings get global wifi_on)
    airplane_on=$(settings get global airplane_mode_on)
    case "$wifi_on:$airplane_on" in
        1:0|2:0|2:1)
            svc wifi enable
            trace "restored saved Wi-Fi state rc=$?"
            ;;
    esac
fi
