#!/system/bin/sh
sleep 90
[ -f /dev/liuqin-original-data-mounted ] && exit 0
echo 'LIUQIN S189: userdata mount timed out' >/dev/console
/system/bin/reboot recovery
