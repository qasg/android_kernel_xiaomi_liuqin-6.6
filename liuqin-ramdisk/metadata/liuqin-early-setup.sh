#!/system/bin/sh
trace() { :; }
trace "begin early-fs setup"
# s195: Detect DSU boot and whether DSU replaced /vendor
is_dsu=0
if [ "$(getprop ro.gsid.image_running)" = "1" ] || [ -e /dev/block/mapper/userdata_gsi ]; then
    is_dsu=1
fi
dsu_vendor=0
if [ "$is_dsu" = 1 ] && [ -r /metadata/gsi/dsu/lp_names ] && grep -qE '(^|,)vendor(_[ab])?(_gsi)?(,|$)' /metadata/gsi/dsu/lp_names 2>/dev/null; then
    dsu_vendor=1
fi
/system/bin/restorecon -R /metadata/gsi 2>/dev/null
# s122/s195: Perform bind mounts with target existence + DSU vendor safety guards
if [ -f /system/framework/QPerformance.jar ]; then
    cp /metadata/QPerformance.jar /dev/liuqin-QPerformance.jar 2>/dev/null
    chmod 0644 /dev/liuqin-QPerformance.jar 2>/dev/null
    chcon u:object_r:system_file:s0 /dev/liuqin-QPerformance.jar 2>/dev/null
    mount -o bind /dev/liuqin-QPerformance.jar /system/framework/QPerformance.jar 2>/dev/null
fi

if [ "$dsu_vendor" = 0 ] && [ -f /vendor/etc/camera/camxoverridesettings.txt ]; then
    cp /metadata/camxoverridesettings.txt /dev/liuqin-camxoverridesettings.txt 2>/dev/null
    chmod 0644 /dev/liuqin-camxoverridesettings.txt 2>/dev/null
    chcon u:object_r:vendor_configs_file:s0 /dev/liuqin-camxoverridesettings.txt 2>/dev/null
    mount -o bind /dev/liuqin-camxoverridesettings.txt /vendor/etc/camera/camxoverridesettings.txt 2>/dev/null
fi

if [ "$dsu_vendor" = 0 ] && [ -f /vendor/etc/fstab.qcom ]; then
    cp /metadata/liuqin-userdata.fstab /dev/liuqin-userdata.fstab 2>/dev/null
    chmod 0644 /dev/liuqin-userdata.fstab 2>/dev/null
    chcon u:object_r:vendor_configs_file:s0 /dev/liuqin-userdata.fstab 2>/dev/null
    mount -o bind /dev/liuqin-userdata.fstab /vendor/etc/fstab.qcom 2>/dev/null
fi

if [ -d /vendor/etc/audio/sku_cape ] && [ -d /vendor/etc/audio/sku_taro ]; then
    mount -o bind /vendor/etc/audio/sku_cape /vendor/etc/audio/sku_taro 2>/dev/null
fi
# s207: Strip ghost secure_element & qtiradioconfig VINTF HALs
strip_hal() {
    _s="$1"; _d="$2"; _p="$3"
    [ -f "$_s" ] && grep -qF "$_p" "$_s" 2>/dev/null || return 0
    /system/bin/awk -v p="$_p" '/<hal[ >]/{b=$0"\n";h=1;next} h{b=b $0"\n";if(index($0,"</hal>")){if(!index(b,p))printf"%s",b;h=0;b=""};next} {print}' "$_s" > "$_d" 2>/dev/null
    if grep -qF "</manifest>" "$_d" 2>/dev/null; then
        chmod 0644 "$_d" 2>/dev/null; chcon u:object_r:vendor_configs_file:s0 "$_d" 2>/dev/null
        mount -o bind "$_d" "$_s" 2>/dev/null
    fi
}
[ "$dsu_vendor" = 0 ] && strip_hal /vendor/etc/vintf/manifest_cape.xml /dev/liuqin-manifest_cape.xml android.hardware.secure_element
strip_hal /odm/etc/vintf/manifest/network_manifest.xml /dev/liuqin-network_manifest.xml vendor.qti.hardware.radio.qtiradioconfig
trace "s122 ksu bind-mounts ready"
radio_dst=/odm/lib64_aidl/lib-virtual-modem-radio-aidl.so
radio_src=/dev/liuqin-radio-qcom.so
if [ -f "$radio_dst" ] &&
    cp /metadata/liuqin-radio-qcom.so "$radio_src" &&
    chmod 0644 "$radio_src" &&
    chcon u:object_r:vendor_file:s0 "$radio_src" &&
    mount -o bind "$radio_src" "$radio_dst"; then
    trace "virtual RIL Qualcomm fallback mounted"
else
    trace "virtual RIL fallback mount failed"
fi
slot=$(getprop ro.boot.slot_suffix)
case "$slot" in
    _a|_b)
        [ -b "/dev/block/by-name/modem$slot" ] && mount -t vfat -o ro,shortname=lower,uid=1000,gid=1000,dmask=227,fmask=337,context=u:object_r:firmware_file:s0 "/dev/block/by-name/modem$slot" /vendor/firmware_mnt
        [ -b "/dev/block/by-name/bluetooth$slot" ] && mount -t vfat -o ro,shortname=lower,uid=1002,gid=3002,dmask=227,fmask=337,context=u:object_r:bt_firmware_file:s0 "/dev/block/by-name/bluetooth$slot" /vendor/bt_firmware
        [ -b "/dev/block/by-name/dsp$slot" ] && mount -t ext4 -o ro,nosuid,nodev,barrier=1 "/dev/block/by-name/dsp$slot" /vendor/dsp
        ;;
esac
mkdir -p /dev/liuqin-fw
chmod 0755 /dev/liuqin-fw
for d in /vendor/firmware /vendor/firmware_mnt/image; do
    if [ -d "$d" ]; then
        for f in "$d"/*; do
            [ -e "$f" ] || continue
            b="${f##*/}"
            [ -e "/dev/liuqin-fw/$b" ] || ln -s "$f" "/dev/liuqin-fw/$b"
        done
    fi
done
if [ -d /vendor/firmware_mnt/image/qca6490 ] && [ -L /dev/liuqin-fw/qca6490 ]; then
    rm -f /dev/liuqin-fw/qca6490
    mkdir -p /dev/liuqin-fw/qca6490
    chmod 0755 /dev/liuqin-fw/qca6490
    for f in /vendor/firmware/qca6490/* /vendor/firmware_mnt/image/qca6490/*; do
        [ -e "$f" ] || continue
        b="${f##*/}"
        [ -e "/dev/liuqin-fw/qca6490/$b" ] || ln -s "$f" "/dev/liuqin-fw/qca6490/$b"
    done
fi
echo /dev/liuqin-fw > /sys/module/firmware_class/parameters/path
# s122: Restore SELinux labels on bind-mounted /metadata files & /dev/liuqin-fw for Enforcing mode
chcon u:object_r:system_file:s0 /metadata/QPerformance.jar 2>/dev/null
chcon u:object_r:vendor_configs_file:s0 /metadata/camxoverridesettings.txt /metadata/liuqin-userdata.fstab 2>/dev/null
chcon u:object_r:firmware_file:s0 /dev/liuqin-fw /dev/liuqin-fw/qca6490 2>/dev/null
if [ -f /system/priv-app/MiuiCamera/lib/arm64/libcamera_algoup_jni.xiaomi.so ]; then
    cp /metadata/libcamera_algoup_jni.xiaomi.so /dev/liuqin-libcamera_algoup_jni.so 2>/dev/null
    chmod 0644 /dev/liuqin-libcamera_algoup_jni.so 2>/dev/null
    chcon u:object_r:system_file:s0 /dev/liuqin-libcamera_algoup_jni.so 2>/dev/null
    mount -o bind /dev/liuqin-libcamera_algoup_jni.so /system/priv-app/MiuiCamera/lib/arm64/libcamera_algoup_jni.xiaomi.so 2>/dev/null
fi
if [ "$dsu_vendor" = 0 ] && [ -r /metadata/camera-mod/com.qti.feature2.fusion.so ] && [ -f /vendor/lib64/com.qti.feature2.fusion.so ]; then
    cp /metadata/camera-mod/com.qti.feature2.fusion.so /dev/liuqin-fusion.so 2>/dev/null
    chmod 0644 /dev/liuqin-fusion.so 2>/dev/null
    chcon u:object_r:vendor_file:s0 /dev/liuqin-fusion.so 2>/dev/null
    mount -o bind /dev/liuqin-fusion.so /vendor/lib64/com.qti.feature2.fusion.so 2>/dev/null
    trace "liuqin-fusion bind=$(grep -c com.qti.feature2.fusion.so /proc/mounts)"
fi
trace "liuqin-cam-jni bind=$(grep -c libcamera_algoup_jni /proc/mounts)"
trace "liuqin-fw amss20=$(test -r /dev/liuqin-fw/qca6490/amss20.bin && echo yes || echo no)"
# s191: Mount real /mnt/vendor/persist rw (for Keymaster64/Widevine SFS, sensors, wifi, audio)
if ! grep -q ' /mnt/vendor/persist ext4 ' /proc/mounts 2>/dev/null && [ -b /dev/block/by-name/persist ]; then
    mkdir -p /mnt/vendor/persist 2>/dev/null
    /system/bin/e2fsck -p /dev/block/by-name/persist >/dev/null 2>&1
    if mount -t ext4 -o rw,noatime,nosuid,nodev,barrier=1 /dev/block/by-name/persist /mnt/vendor/persist 2>/dev/null ||
       mount -t ext4 -o rw,noatime,nosuid,nodev /dev/block/by-name/persist /mnt/vendor/persist 2>/dev/null; then
        chown root:system /mnt/vendor/persist 2>/dev/null
        chmod 0771 /mnt/vendor/persist 2>/dev/null
        /system/bin/restorecon /mnt/vendor/persist 2>/dev/null
    fi
fi
# s191: Create /dev/ufs-bsg alias for /dev/ufs-bsg0 (Linux 6.6 renamed ufs-bsg -> ufs-bsg0)
if [ -c /dev/ufs-bsg0 ]; then
    chown system:system /dev/ufs-bsg0 2>/dev/null
    chmod 0660 /dev/ufs-bsg0 2>/dev/null
    chcon u:object_r:vendor_bsg_device:s0 /dev/ufs-bsg0 2>/dev/null
    if [ ! -e /dev/ufs-bsg ]; then
        bsg_maj=$(stat -c '%t' /dev/ufs-bsg0 2>/dev/null)
        bsg_min=$(stat -c '%T' /dev/ufs-bsg0 2>/dev/null)
        if [ -n "$bsg_maj" ] && [ -n "$bsg_min" ]; then
            mknod /dev/ufs-bsg c $((0x$bsg_maj)) $((0x$bsg_min)) 2>/dev/null
            chown system:system /dev/ufs-bsg 2>/dev/null
            chmod 0660 /dev/ufs-bsg 2>/dev/null
            chcon u:object_r:vendor_bsg_device:s0 /dev/ufs-bsg 2>/dev/null
        fi
    fi
fi
[ "$(getprop persist.sys.boot_monitor.mode)" != "normal" ] && setprop persist.sys.boot_monitor.mode normal
if [ ! -f /metadata/liuqin-real-vold-ready ] && [ -b /dev/block/by-name/metadata ]; then
    /system/bin/e2fsck -p /dev/block/by-name/metadata >/dev/null 2>&1
    mkdir -p /dev/liuqin-real-metadata /metadata/vold 2>/dev/null
    if ! mount -t ext4 -o rw,noatime,nosuid,nodev,discard /dev/block/by-name/metadata /dev/liuqin-real-metadata 2>/dev/null &&
       ! mount -t ext4 -o rw,noatime,nosuid,nodev /dev/block/by-name/metadata /dev/liuqin-real-metadata 2>/dev/null; then
        # Only format metadata if partition has no recognizable filesystem (e.g. fastboot erase metadata)
        if [ -x /system/bin/blkid ] && [ -x /system/bin/mke2fs ] &&
           ! /system/bin/blkid /dev/block/by-name/metadata 2>/dev/null | grep -q 'TYPE='; then
            /system/bin/mke2fs -F -t ext4 -b 4096 /dev/block/by-name/metadata >/dev/null 2>&1
            mount -t ext4 -o rw,noatime,nosuid,nodev,discard /dev/block/by-name/metadata /dev/liuqin-real-metadata 2>/dev/null
        fi
    fi
    if grep -q ' /dev/liuqin-real-metadata ' /proc/mounts; then
        mkdir -m 0700 -p /dev/liuqin-real-metadata/vold /metadata/vold 2>/dev/null
        if mount -o bind /dev/liuqin-real-metadata/vold /metadata/vold 2>/dev/null; then
            mkdir -m 0771 -p /dev/liuqin-real-metadata/password_slots /metadata/password_slots 2>/dev/null
            mount -o bind /dev/liuqin-real-metadata/password_slots /metadata/password_slots 2>/dev/null
            if [ ! -f /metadata/liuqin-real-gsi-ready ]; then
                mkdir -m 0771 -p /dev/liuqin-real-metadata/gsi /dev/liuqin-real-metadata/gsi/dsu /dev/liuqin-real-metadata/gsi/ota /dev/liuqin-real-metadata/gsi/remount /metadata/gsi 2>/dev/null
                chown 0:1000 /dev/liuqin-real-metadata/gsi /dev/liuqin-real-metadata/gsi/dsu /dev/liuqin-real-metadata/gsi/ota /dev/liuqin-real-metadata/gsi/remount 2>/dev/null
                if mount -o bind /dev/liuqin-real-metadata/gsi /metadata/gsi 2>/dev/null; then
                    : > /metadata/liuqin-real-gsi-ready
                    /system/bin/restorecon -R /metadata/gsi 2>/dev/null
                fi
            fi
            : > /metadata/liuqin-real-vold-ready
        fi
        umount /dev/liuqin-real-metadata 2>/dev/null
    fi
    rmdir /dev/liuqin-real-metadata 2>/dev/null
fi
if [ -f /metadata/liuqin-real-vold-ready ]; then
    chmod 0700 /metadata/vold 2>/dev/null
    /system/bin/restorecon -R /metadata/vold /metadata/password_slots 2>/dev/null
fi
meta_dev=$(readlink -f /dev/block/by-name/metadata 2>/dev/null)
data_dev=$(readlink -f /dev/block/by-name/userdata 2>/dev/null)
qp_ok=1
if [ "$is_dsu" = 0 ] && [ -f /system/framework/QPerformance.jar ]; then
    cmp -s /metadata/QPerformance.jar /system/framework/QPerformance.jar || qp_ok=0
fi
if [ "$qp_ok" = 1 ] &&
   [ -f /metadata/liuqin-real-vold-ready ] &&
   [ -n "$data_dev" ] && [ "$(cat "/sys/class/block/${data_dev##*/}/ro" 2>/dev/null)" = 0 ] &&
   [ -n "$meta_dev" ] && [ "$(cat "/sys/class/block/${meta_dev##*/}/ro" 2>/dev/null)" = 0 ]; then
    setprop persist.vold.dont_commit_checkpoint 0
    setprop sys.liuqin.userdata_probe 1
fi
/dev/liuqin-patchprop 2>/dev/null
trace "patchprop wsa=$(getprop ro.oplus.wifi.wsa)/$(getprop ro.vendor.oplus.wifi.wsa)"

trace "data_mount=$(grep ' /data ' /proc/mounts)"

grep -q ' /config configfs ' /proc/mounts || mount -t configfs -o nodev,noexec,nosuid none /config 2>/dev/null
# UsbDeviceManager opens MTP/PTP ep0 while system_server starts.
gadget=/config/usb_gadget/g1/functions
for kind in mtp ptp; do
    mkdir -p "$gadget/ffs.$kind" "/dev/usb-ffs/$kind"
    chown system:usb "$gadget/ffs.$kind"
    chown mtp:mtp "/dev/usb-ffs/$kind"
    chmod 0770 "$gadget/ffs.$kind" "/dev/usb-ffs/$kind"
    grep -q " /dev/usb-ffs/$kind functionfs " /proc/mounts ||
        mount -t functionfs -o rmode=0770,fmode=0660,uid=1024,gid=1024,no_disconnect=1 "$kind" "/dev/usb-ffs/$kind"
    trace "usb $kind ep0=$(test -e "/dev/usb-ffs/$kind/ep0" && echo ready || echo missing)"
done
mkdir -p "$gadget/gsi.rndis"
chown system:usb "$gadget/gsi.rndis"
mkdir -p "$gadget/rndis.rndis"
chown system:usb "$gadget/rndis.rndis"
chmod 0770 "$gadget/rndis.rndis"
rndis="$gadget/rndis.rndis"
printf '%s\n' ef > "$rndis/class"
printf '%s\n' 4 > "$rndis/subclass"
printf '%s\n' 1 > "$rndis/protocol"
printf '%s\n' RNDIS > "$rndis/os_desc/interface.rndis/compatible_id"
printf '%s\n' 5162001 > "$rndis/os_desc/interface.rndis/sub_compatible_id"
printf '%s\n' MSFT100 > /config/usb_gadget/g1/os_desc/qw_sign
printf '%s\n' 0xcd > /config/usb_gadget/g1/os_desc/b_vendor_code
printf '%s\n' 0x0201 > /config/usb_gadget/g1/bcdDevice
mkdir -p /config/usb_gadget/g1/strings/0x409
mkdir -p /config/usb_gadget/g1/configs/b.1/strings/0x409
mkdir -p /config/usb_gadget/g1/functions/ffs.adb
mkdir -p /config/usb_gadget/g1/functions/mtp.gs0
mkdir -p /config/usb_gadget/g1/functions/ptp.gs1
echo 0x2717 > /config/usb_gadget/g1/idVendor 2>/dev/null
echo 0x4ee7 > /config/usb_gadget/g1/idProduct 2>/dev/null
echo 0x0210 > /config/usb_gadget/g1/bcdUSB 2>/dev/null
echo 0x0100 > /config/usb_gadget/g1/bcdDevice 2>/dev/null
echo high-speed > /config/usb_gadget/g1/max_speed 2>/dev/null
serial=$(getprop ro.boot.serialno); [ -n "$serial" ] && echo "$serial" > /config/usb_gadget/g1/strings/0x409/serialnumber 2>/dev/null
echo Xiaomi > /config/usb_gadget/g1/strings/0x409/manufacturer 2>/dev/null
echo liuqin > /config/usb_gadget/g1/strings/0x409/product 2>/dev/null
echo 900 > /config/usb_gadget/g1/configs/b.1/MaxPower 2>/dev/null
echo adb > /config/usb_gadget/g1/configs/b.1/strings/0x409/configuration 2>/dev/null
chown -R 1000:1000 /config/usb_gadget/g1 2>/dev/null

mkdir -p /dev/usb-ffs/adb
chown 2000:1000 /dev/usb-ffs /dev/usb-ffs/adb
chmod 0775 /dev/usb-ffs
chmod 0770 /dev/usb-ffs/adb
if ! grep -q ' /dev/usb-ffs/adb ' /proc/mounts; then
    mount -t functionfs adb /dev/usb-ffs/adb -o uid=2000,gid=1000,rmode=0770,fmode=0660 2>/dev/null
fi
/system/bin/restorecon -R /dev/usb-ffs 2>/dev/null
trace "usb_ffs=$(grep ' /dev/usb-ffs/adb ' /proc/mounts) ep0=$(test -e /dev/usb-ffs/adb/ep0 && echo yes || echo no)"
# s160: ocompiler
setprop persist.oplus.ocompiler true
setprop persist.oplus.zygote_ocomp true
# s185/s195: Bluetooth 192kHz LHDC V5 (only when host /vendor is mounted)
if [ "$dsu_vendor" = 0 ] && [ -s /metadata/bt_lhdc_192.xml ] && [ -f /vendor/etc/bluetooth_qti_hearing_aid_audio_policy_configuration.xml ]; then
    if cp /metadata/bt_lhdc_192.xml /dev/liuqin-bt-lhdc-192.xml 2>/dev/null && [ -s /dev/liuqin-bt-lhdc-192.xml ]; then
        chmod 0644 /dev/liuqin-bt-lhdc-192.xml 2>/dev/null
        chcon u:object_r:vendor_configs_file:s0 /dev/liuqin-bt-lhdc-192.xml 2>/dev/null
        mount -o bind /dev/liuqin-bt-lhdc-192.xml /vendor/etc/bluetooth_qti_hearing_aid_audio_policy_configuration.xml 2>/dev/null
    fi
fi
if [ "$dsu_vendor" = 0 ] && [ -s /metadata/bt_aidl_192.so.gz ] && [ -f /vendor/lib64/libbluetooth_audio_session_aidl.so ]; then
    if /system/bin/gzip -dc /metadata/bt_aidl_192.so.gz > /dev/liuqin-bt-aidl-192.so 2>/dev/null && [ -s /dev/liuqin-bt-aidl-192.so ]; then
        chmod 0644 /dev/liuqin-bt-aidl-192.so 2>/dev/null
        chcon u:object_r:vendor_file:s0 /dev/liuqin-bt-aidl-192.so 2>/dev/null
        mount -o bind /dev/liuqin-bt-aidl-192.so /vendor/lib64/libbluetooth_audio_session_aidl.so 2>/dev/null
    fi
fi
