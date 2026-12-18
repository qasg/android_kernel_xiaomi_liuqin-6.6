#!/system/bin/sh
APEX_SRC=/metadata/vndk33-apex
K=/data/adb/ksu/bin/ksud; RP=/data/adb/ksu/bin/resetprop; TD=
if [ ! -x "$K" ] || [ ! -x "$RP" ]; then
  if [ -f /metadata/resetprop.gz ]; then
    TD=/dev/liuqin-ksutmp; mkdir -p "$TD"
    if /system/bin/gzip -dc /metadata/resetprop.gz > "$TD/ksud" 2>/dev/null && [ -s "$TD/ksud" ]; then
      chmod 0755 "$TD/ksud"; chcon u:object_r:system_file:s0 "$TD/ksud" 2>/dev/null || true
      ln -sf "$TD/ksud" "$TD/resetprop"
      [ -x "$K" ] || K="$TD/ksud"; [ -x "$RP" ] || RP="$TD/resetprop"
    fi
  fi
fi
if [ -f "$APEX_SRC/vndk33.tar.gz" ] && [ ! -d "$APEX_SRC/lib64" ]; then
  /system/bin/tar -xzf "$APEX_SRC/vndk33.tar.gz" -C "$APEX_SRC" 2>/dev/null || true
  rm -f "$APEX_SRC/vndk33.tar.gz"
  chmod 0755 "$APEX_SRC" "$APEX_SRC/etc" "$APEX_SRC/lib" "$APEX_SRC/lib64" 2>/dev/null || true
  chmod 0644 "$APEX_SRC"/apex_manifest.* "$APEX_SRC"/etc/* "$APEX_SRC"/lib/* "$APEX_SRC"/lib64/* 2>/dev/null || true
fi
if [ -d "$APEX_SRC/lib64" ]; then
  chcon -R u:object_r:system_file:s0 "$APEX_SRC" 2>/dev/null || true
  chcon -R u:object_r:system_lib_file:s0 "$APEX_SRC/lib64" "$APEX_SRC/lib" 2>/dev/null || true
  mkdir -p /apex/com.android.vndk.v33 /apex/com.android.vndk.v33@1
  # s192: Seed underlying /apex mountpoints with etc/ + apex_manifest.* (~3 KB, 0755/0644)
  # before bind-mounting $APEX_SRC so KSU/SUSFS try_umount never exposes an empty 0700 dir.
  for _d in /apex/com.android.vndk.v33 /apex/com.android.vndk.v33@1; do
    if ! grep -q " $_d " /proc/mounts 2>/dev/null; then
      chmod 0755 "$_d" 2>/dev/null || true
      mkdir -p "$_d/etc" 2>/dev/null || true
      cp -f "$APEX_SRC"/etc/* "$_d/etc/" 2>/dev/null || true
      cp -f "$APEX_SRC"/apex_manifest.json "$APEX_SRC"/apex_manifest.pb "$_d/" 2>/dev/null || true
      chmod 0755 "$_d/etc" 2>/dev/null || true
      chmod 0644 "$_d"/etc/* "$_d"/apex_manifest.* 2>/dev/null || true
      chcon u:object_r:system_file:s0 "$_d" "$_d/etc" "$_d"/etc/* "$_d"/apex_manifest.* 2>/dev/null || true
    fi
  done
  grep -q " /apex/com.android.vndk.v33 " /proc/mounts 2>/dev/null || mount -o bind,ro "$APEX_SRC" /apex/com.android.vndk.v33 2>/dev/null || true
  grep -q " /apex/com.android.vndk.v33@1 " /proc/mounts 2>/dev/null || mount -o bind,ro "$APEX_SRC" /apex/com.android.vndk.v33@1 2>/dev/null || true
  # s206: Guard default mount ns (/apex/com.android.resolv) before ro.vndk.version & linkerconfig
  _apex_st=$(getprop apexd.status 2>/dev/null); _apex_all=$(getprop apex.all.ready 2>/dev/null)
  if [ -d /apex/com.android.resolv ] && { [ "$_apex_st" = "activated" ] || [ "$_apex_st" = "ready" ] || [ "$_apex_all" = "true" ]; } && [ -r /apex/com.android.vndk.v33/etc/vndkcore.libraries.33.txt ]; then
    _cur_vndk=$(getprop ro.vndk.version 2>/dev/null)
    [ -x "$RP" ] && { [ -z "$_cur_vndk" ] || [ "$_cur_vndk" = "33" ]; } && "$RP" ro.vndk.version 33 2>/dev/null || true
    if [ -x /apex/com.android.runtime/bin/linkerconfig ] && [ "$(getprop ro.vndk.version)" = "33" ]; then
      grep -q "com.android.vndk.v33" /linkerconfig/ld.config.txt 2>/dev/null || /apex/com.android.runtime/bin/linkerconfig --target /linkerconfig 2>/dev/null || true
    fi
  fi
fi
[ -r /metadata/camera-mod/cam_sepolicy.rule ] && [ -x "$K" ] && "$K" sepolicy apply /metadata/camera-mod/cam_sepolicy.rule >/dev/null 2>&1 || true
[ -n "$TD" ] && rm -rf "$TD"
