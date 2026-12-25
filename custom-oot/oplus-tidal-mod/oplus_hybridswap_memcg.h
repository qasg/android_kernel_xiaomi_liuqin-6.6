#include <linux/cgroup.h>
extern struct cgroup_subsys memory_cgrp_subsys;
static struct proc_dir_entry *d_nswap;
static int ns_fn_enable, ns_dev_life, ns_swap_limit;
static char ns_swap_ctl[64] = "0";
static char omem_swap_para[128] = "vm_swappiness=100\ndirect_swappiness=60\n";

static int ns_u32_show(struct seq_file *m, void *v)
{ int *p = m->private; seq_printf(m, "%d\n", p ? *p : 0); return 0; }
static int ns_u32_open(struct inode *i, struct file *f) { return single_open(f, ns_u32_show, pde_data(i)); }
static ssize_t ns_u32_write(struct file *f, const char __user *u, size_t n, loff_t *p)
{
	char b[32]; int val, *ptr = pde_data(file_inode(f));
	if (!n || n >= sizeof(b)) return -EINVAL;
	if (copy_from_user(b, u, n)) return -EFAULT;
	b[n] = 0;
	if (ptr && kstrtoint(strim(b), 0, &val) == 0) *ptr = val;
	return n;
}
static const struct proc_ops ns_u32_ops = {
	.proc_open = ns_u32_open, .proc_read = seq_read, .proc_write = ns_u32_write,
	.proc_lseek = seq_lseek, .proc_release = single_release,
};
static int ns_str_show(struct seq_file *m, void *v) { seq_printf(m, "%s\n", (char *)m->private); return 0; }
static int ns_str_open(struct inode *i, struct file *f) { return single_open(f, ns_str_show, pde_data(i)); }
static ssize_t ns_str_write(struct file *f, const char __user *u, size_t n, loff_t *p)
{
	char *dst = pde_data(file_inode(f)); size_t c = min_t(size_t, n, 60);
	if (dst && c && !copy_from_user(dst, u, c)) { dst[c] = 0; strim(dst); }
	return n;
}
static const struct proc_ops ns_str_ops = {
	.proc_open = ns_str_open, .proc_read = seq_read, .proc_write = ns_str_write,
	.proc_lseek = seq_lseek, .proc_release = single_release,
};
static int hs_cg_show(struct seq_file *m, void *v) { seq_puts(m, "0\n"); return 0; }
static ssize_t hs_cg_write(struct kernfs_open_file *of, char *buf, size_t n, loff_t off) { return n; }
#define HS_CF(nm, md) { .name = nm, .seq_show = hs_cg_show, .write = hs_cg_write }
#define HS_CF_RO(nm) { .name = nm, .seq_show = hs_cg_show }

static struct cftype oplus_hs_cftypes[] = {
	HS_CF("name", 0664), HS_CF("app_score", 0664), HS_CF("app_uid", 0664),
	HS_CF("avail_buffers", 0664), HS_CF("zram_wm_ratio", 0664), HS_CF("compress_ratio", 0664),
	HS_CF_RO("swapd_pid"), HS_CF("swapd_max_reclaim_size", 0664),
	HS_CF("area_anon_refault_threshold", 0664), HS_CF("empty_round_skip_interval", 0664),
	HS_CF("max_skip_interval", 0664), HS_CF("empty_round_check_threshold", 0664),
	HS_CF("anon_refault_snapshot_min_interval", 0664), HS_CF("swapd_memcgs_param", 0664),
	HS_CF("zram_used_limit_mb", 0664), HS_CF("zram_critical_threshold", 0664),
	HS_CF("cpuload_threshold", 0664), HS_CF("reclaim_exceed_sleep_ms", 0664),
	HS_CF("swapd_bind", 0664), HS_CF("max_reclaimin_size_mb", 0664),
	HS_CF("swapd_shrink_parameter", 0664), HS_CF("swapd_nap_jiffies", 0664),
	HS_CF_RO("swap_stat"), HS_CF_RO("total_info_per_app"), HS_CF_RO("active_app_info_list"),
	HS_CF("ub_ufs2zram_ratio", 0664), HS_CF_RO("psi"), HS_CF("stored_wm_ratio", 0664),
	HS_CF("swapd_single_memcg_param", 0664), HS_CF("force_shrink_anon", 0664),
	HS_CF("force_shrink_file", 0666), {}
};
static bool oplus_hs_cftypes_added;
static void oplus_hs_memcg_init(struct proc_dir_entry *omem)
{
	int ret;
	if ((d_nswap = proc_mkdir("nandswap", NULL))) {
		proc_create_data("fn_enable", 0660, d_nswap, &ns_u32_ops, &ns_fn_enable);
		proc_create_data("dev_life", 0660, d_nswap, &ns_u32_ops, &ns_dev_life);
		proc_create_data("swap_limit", 0660, d_nswap, &ns_u32_ops, &ns_swap_limit);
		proc_create_data("swap_ctl", 0660, d_nswap, &ns_str_ops, ns_swap_ctl);
		proc_create_data("life_protect", 0440, d_nswap, &ns_u32_ops, &ns_dev_life);
		proc_create_data("stat_info", 0440, d_nswap, &ns_str_ops, ns_swap_ctl);
	}
	if (omem) proc_create_data("swappiness_para", 0664, omem, &ns_str_ops, omem_swap_para);
	ret = cgroup_add_legacy_cftypes(&memory_cgrp_subsys, oplus_hs_cftypes);
	oplus_hs_cftypes_added = (ret == 0);
	pr_info("oplus_tidal_bridge: hybridswap memcg cftypes ret=%d\n", ret);
}
static void oplus_hs_memcg_exit(void)
{
	if (oplus_hs_cftypes_added) {
		cgroup_rm_cftypes(oplus_hs_cftypes);
		oplus_hs_cftypes_added = false;
	}
	if (d_nswap) {
		proc_remove(d_nswap);
		d_nswap = NULL;
	}
}
