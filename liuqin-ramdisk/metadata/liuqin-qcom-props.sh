#!/system/bin/sh
trace() { :; }
prop_tool=/data/adb/ksu/bin/resetprop
tmp_tool=
if [ ! -x "$prop_tool" ] && [ -f /metadata/resetprop.gz ]; then
    if /system/bin/gzip -dc /metadata/resetprop.gz > /dev/resetprop 2>/dev/null; then
        chmod 0755 /dev/resetprop
        chcon u:object_r:system_file:s0 /dev/resetprop 2>/dev/null
        prop_tool=/dev/resetprop
        tmp_tool=/dev/resetprop
    fi
fi
if [ -x "$prop_tool" ]; then
    [ "$(getprop ro.hardware)" = qcom ] || "$prop_tool" -n ro.hardware qcom
    [ "$(getprop ro.boot.hardware)" = qcom ] || "$prop_tool" -n ro.boot.hardware qcom
    # s208: Global smoothness props (applied before zygote & surfaceflinger start on boot)
    "$prop_tool" -n ro.surface_flinger.set_touch_timer_ms 1800
    "$prop_tool" -n ro.surface_flinger.set_idle_timer_ms 3000
    # s221: Disable broken Oplus LHDC V5/V3 software encoder (tx lhdc packet is not allowed)
    "$prop_tool" -n vendor.bluetooth.lhdc_codec.supported false
    "$prop_tool" -n persist.bluetooth.lhdc_codec.enabled false
    "$prop_tool" -n persist.bluetooth.a2dp.lhdc false
    "$prop_tool" -n persist.bluetooth.a2dp.lhdcv5 false
    "$prop_tool" -n persist.vendor.bluetooth.3rd.lhdcv5.support false
    "$prop_tool" -n ro.oplus.audio.split_lhdcv3_lhdcv5 false
    "$prop_tool" -n ro.oplus.audio.support.lhdc_2p5 false
    "$prop_tool" -n ro.oplus.audio.support.LHDC_RING false
    "$prop_tool" -n persist.vendor.qcom.bluetooth.a2dp_offload_cap sbc-aptx-aptxtws-aptxhd-aac-ldac-aptxadaptiver2
    "$prop_tool" -n dalvik.vm.usap_pool_enabled true
    "$prop_tool" -n persist.device_config.runtime_native.usap_pool_enabled true
    "$prop_tool" -n ro.hwui.texture_cache_size 128
    "$prop_tool" -n ro.hwui.layer_cache_size 64
    "$prop_tool" -n ro.hwui.r_buffer_cache_size 16
    "$prop_tool" -n ro.hwui.drop_shadow_cache_size 8
    trace "applied s208 early-boot props"
else
    trace "resetprop unavailable at $(cat /proc/uptime)"
fi
[ -n "$tmp_tool" ] && rm -f "$tmp_tool"
exit 0
