#!/system/bin/sh
echo 4 > /sys/class/backlight/panel0-backlight/bl_power 2>/dev/null
echo 0 > /sys/class/backlight/panel0-backlight/brightness 2>/dev/null
echo 1 > /sys/kernel/shutdown_wlan/shutdown 2>/dev/null
echo Y > /sys/module/frpc_adsprpc/parameters/skip_adsp_release_on_shutdown 2>/dev/null
