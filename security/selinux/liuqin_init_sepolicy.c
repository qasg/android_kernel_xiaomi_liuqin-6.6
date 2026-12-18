#include <linux/printk.h>
#include "liuqin_sepol_ops.h"
#define ALL NULL
#define D "liuqin_init"
#define SM "servicemanager"
#define HW "hwservicemanager"
#define DM "domain"
#define PA "priv_app_36"
#define HC "hal_camera_default"
struct r4 { const char *s, *t, *c, *p; };
static const struct r4 rules[] = {
 {"init",D,ALL,ALL},
 {SM,D,"dir","search"},{SM,D,"dir","read"},{SM,D,"file","open"},{SM,D,"file","read"},{SM,D,"process","getattr"},
 {DM,D,"process","sigchld"},
 {"logd",D,"dir","search"},{"logd",D,"file","read"},{"logd",D,"file","open"},{"logd",D,"file","getattr"},
 {DM,D,"fd","use"},{DM,D,"fifo_file","write"},{DM,D,"fifo_file","read"},{DM,D,"fifo_file","open"},{DM,D,"fifo_file","getattr"},
 {DM,D,"unix_stream_socket","read"},{DM,D,"unix_stream_socket","write"},{DM,D,"unix_stream_socket","connectto"},
 {DM,D,"unix_stream_socket","getopt"},{DM,D,"unix_stream_socket","getattr"},
 {DM,D,"memfd_file","execute"},{DM,D,"memfd_file","getattr"},{DM,D,"memfd_file","map"},{DM,D,"memfd_file","read"},{DM,D,"memfd_file","write"},
 {HW,D,"dir","search"},{HW,D,"file","read"},{HW,D,"file","open"},{HW,D,"process","getattr"},
 {DM,D,"binder",ALL},{"system_server",D,"process","getpgid"},{"system_server",D,"process","sigkill"},
 {"kernel","device","dir",ALL},{"kernel","device","chr_file",ALL},{"kernel","device","blk_file",ALL},{"kernel","device","lnk_file",ALL},{"kernel","device","file",ALL},
 {"kernel","firmware_file","dir",ALL},{"kernel","firmware_file","file",ALL},{"kernel","firmware_file","lnk_file",ALL},
 {"kernel","kernel","capability","dac_read_search"},
 {"hal_cryptoeng_oplus","mnt_vendor_file","dir",ALL},{"hal_cryptoeng_oplus","mnt_vendor_file","file",ALL},
 {"init","vendor_sysfs_sndcard","file","setattr"},{"init","vendor_sysfs_agm","file","setattr"},{"init","debugfs","filesystem","mount"},
 {"vendor_hal_usb_qti","device","dir","read"},{"vendor_hal_usb_qti","device","dir","watch"},{"vendor_hal_usb_qti","device","dir","watch_reads"},
 {"hal_charger_oplus","hal_charger_oplus","capability","dac_override"},
 {PA,"vendor_hal_camerapostproc_xiaomi_hwservice","hwservice_manager","find"},
 {PA,HC,"binder","call"},{PA,HC,"binder","transfer"},{HC,PA,"binder","call"},{HC,PA,"binder","transfer"},
 {PA,"vendor_camera_sensor_prop","file","read"},{PA,"vendor_camera_sensor_prop","file","open"},{PA,"vendor_camera_sensor_prop","file","getattr"},{PA,"vendor_camera_sensor_prop","file","map"},
 {PA,"vendor_panel_info_prop","file","read"},{PA,"vendor_panel_info_prop","file","open"},{PA,"vendor_panel_info_prop","file","getattr"},{PA,"vendor_panel_info_prop","file","map"},
 {"init","vendor_sysfs_graphics","file","write"},{"init","vendor_sysfs_graphics","file","open"},
};
void liuqin_apply_init_sepolicy(struct policydb *db) {
 size_t i;
 if (!db) return;
 lqs_type(db,D,"domain"); lqs_permissive(db,D);
 lqs_typeattribute(db,D,"mlstrustedsubject"); lqs_typeattribute(db,D,"netdomain"); lqs_typeattribute(db,D,"bluetoothdomain");
 lqs_allow(db,D,ALL,ALL,ALL);
 if (db->policyvers >= POLICYDB_VERSION_XPERMS_IOCTL) {
  lqs_allowxperm(db,D,ALL,"blk_file",ALL); lqs_allowxperm(db,D,ALL,"fifo_file",ALL);
  lqs_allowxperm(db,D,ALL,"chr_file",ALL); lqs_allowxperm(db,D,ALL,"file",ALL);
 }
 for (i = 0; i < ARRAY_SIZE(rules); i++)
  lqs_allow(db,rules[i].s,rules[i].t,rules[i].c,rules[i].p);
 pr_info("SELinux: liuqin_init domain applied\n");
}