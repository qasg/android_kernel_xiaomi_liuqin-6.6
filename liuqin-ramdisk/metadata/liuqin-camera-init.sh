#!/system/bin/sh
RP=/data/adb/ksu/bin/resetprop; K=/data/adb/ksu/bin/ksud; TD=
if [ ! -x "$RP" ] || [ ! -x "$K" ]; then
  if [ -f /metadata/resetprop.gz ]; then
    TD=/dev/liuqin-camtmp; mkdir -p "$TD"
    if /system/bin/gzip -dc /metadata/resetprop.gz > "$TD/ksud" 2>/dev/null && [ -s "$TD/ksud" ]; then
      chmod 0755 "$TD/ksud"; chcon u:object_r:system_file:s0 "$TD/ksud" 2>/dev/null || true
      ln -sf "$TD/ksud" "$TD/resetprop"
      [ -x "$RP" ] || RP="$TD/resetprop"; [ -x "$K" ] || K="$TD/ksud"
    fi
  fi
fi
cln() { [ -n "$TD" ] && rm -rf "$TD"; }
[ -x "$RP" ] && [ -r /metadata/camera-mod/camera.ko ] || { cln; exit 1; }
[ -d /sys/module/camera ] || insmod /metadata/camera-mod/camera.ko || { cln; exit 1; }
[ -r /metadata/camera-mod/msm-eva.ko ] && [ ! -d /sys/module/msm_eva ] && insmod /metadata/camera-mod/msm-eva.ko || true
if [ -c /dev/cvp ] || [ -d /sys/bus/platform/drivers/msm_cvp/ab00000.qcom,cvp ]; then umount /vendor/etc/camera/camxoverridesettings.txt 2>/dev/null || true; fi
[ -r /metadata/camera-mod/cam_sepolicy.rule ] && [ -x "$K" ] && "$K" sepolicy apply /metadata/camera-mod/cam_sepolicy.rule >/dev/null 2>&1 || true
for i in 1 2 3 4 5; do [ -c /dev/media0 ] && [ -c /dev/video0 ] && break; sleep 1; done
[ -c /dev/media0 ] && [ -c /dev/video0 ] || { cln; exit 1; }
"$RP" -n ro.hardware.camera xiaomi || { cln; exit 1; }
"$RP" -n persist.vendor.camera.privapp.list "com.android.camera,com.oplus.engineercamera,com.oplus.camera" 2>/dev/null || true
"$RP" -n persist.camera.privapp.list "com.android.camera,com.oplus.engineercamera,com.oplus.camera" 2>/dev/null || true
"$RP" -n vendor.camera.aux.packagelist "com.android.camera,com.oplus.engineercamera,com.oplus.camera" 2>/dev/null || true
"$RP" -n debug.sf.disable_client_composition_cache 0 2>/dev/null || true
cln
setprop debug.liuqin.camera.ready 1
setprop ctl.start vendor.camera-provider-2-7
