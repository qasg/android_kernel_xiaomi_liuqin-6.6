#!/system/bin/sh
# s208: Strip ghost VINTF HALs in pre-import `on init` (after apexd-bootstrap, BEFORE servicemanager)
is_dsu=0
if [ "$(getprop ro.gsid.image_running)" = "1" ] || [ -e /dev/block/mapper/userdata_gsi ]; then
    is_dsu=1
fi
dsu_vendor=0
if [ "$is_dsu" = 1 ] && [ -r /metadata/gsi/dsu/lp_names ] && grep -qE '(^|,)vendor(_[ab])?(_gsi)?(,|$)' /metadata/gsi/dsu/lp_names 2>/dev/null; then
    dsu_vendor=1
fi
strip_hal() {
    _s="$1"; _d="$2"; _p="$3"
    [ -f "$_s" ] && grep -qF "$_p" "$_s" 2>/dev/null || return 0
    /system/bin/awk -v p="$_p" '/<hal[ >]/{b=$0"\n";h=1;next} h{b=b $0"\n";if(index($0,"</hal>")){if(!index(b,p))printf"%s",b;h=0;b=""};next} {print}' "$_s" > "$_d" 2>/dev/null
    if grep -qF "</manifest>" "$_d" 2>/dev/null; then
        chmod 0644 "$_d" 2>/dev/null; chcon u:object_r:vendor_configs_file:s0 "$_d" 2>/dev/null
        mount -o bind "$_d" "$_s" 2>/dev/null
    fi
}
[ "$dsu_vendor" = 0 ] && strip_hal /vendor/etc/vintf/manifest_taro.xml /dev/liuqin-manifest_taro.xml android.hardware.secure_element
[ "$dsu_vendor" = 0 ] && strip_hal /vendor/etc/vintf/manifest_cape.xml /dev/liuqin-manifest_cape.xml android.hardware.secure_element
[ "$dsu_vendor" = 0 ] && strip_hal /vendor/etc/vintf/manifest/vendor.qti.hardware.radio.ims.xml /dev/liuqin-vendor_ims_manifest.xml vendor.qti.hardware.radio.ims
strip_hal /odm/etc/vintf/manifest/network_manifest.xml /dev/liuqin-network_manifest.xml vendor.qti.hardware.radio.qtiradioconfig
