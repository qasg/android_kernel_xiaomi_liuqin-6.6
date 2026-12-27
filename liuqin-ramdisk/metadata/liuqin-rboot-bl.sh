#!/system/bin/sh
# s236: Cut IPS LCD backlight right after rbootanim part0 fades out (~1.35s)
sleep 1.35
if [ -n "$(getprop sys.shutdown.requested)" ] || [ "$(getprop init.svc.rbootanim)" = "running" ]; then
    echo 4 > /sys/class/backlight/panel0-backlight/bl_power 2>/dev/null
    echo 0 > /sys/class/backlight/panel0-backlight/brightness 2>/dev/null
fi
