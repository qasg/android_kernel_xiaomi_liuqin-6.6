// SPDX-License-Identifier: GPL-2.0
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/init.h>
#include <linux/proc_fs.h>
#include <linux/seq_file.h>
#include <linux/uaccess.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include <linux/sched.h>
#include <linux/sched/task.h>
#include <uapi/linux/sched/types.h>
#include <linux/pid.h>
#include <linux/workqueue.h>
#include <linux/atomic.h>
#include <linux/hashtable.h>
#include <linux/jiffies.h>

#define TIDAL_BITS 9
#define MAX_TRACKED 1024

struct tidal_entry {
	struct hlist_node node;
	pid_t tid;
	s32 ux_state, im_flag, binder_ux, qos_level, game_boost;
	u32 applied_min;
	unsigned long last_jiffies;
};

static DEFINE_HASHTABLE(tidal_ht, TIDAL_BITS);
static DEFINE_SPINLOCK(tidal_lock);
static atomic_t tracked_cnt = ATOMIC_INIT(0);
static atomic64_t stat_ux_set = ATOMIC64_INIT(0), stat_ux_get = ATOMIC64_INIT(0);
static atomic64_t stat_im_set = ATOMIC64_INIT(0), stat_binder_ux = ATOMIC64_INIT(0);
static atomic64_t stat_fb_ioctl = ATOMIC64_INIT(0), stat_fb_missed = ATOMIC64_INIT(0);
static atomic64_t stat_fb_fling = ATOMIC64_INIT(0), stat_fb_launch = ATOMIC64_INIT(0);
static atomic64_t stat_fb_unk = ATOMIC64_INIT(0), stat_fb_decayed = ATOMIC64_INIT(0);
static atomic_t last_fb_unk_cmd = ATOMIC_INIT(0);
static atomic64_t stat_qos_set = ATOMIC64_INIT(0), stat_uclamp_ok = ATOMIC64_INIT(0), stat_gopt = ATOMIC64_INIT(0);
static atomic64_t stat_evicted = ATOMIC64_INIT(0);
static int fb_enabled = 1, audio_status = 0;

static void apply_task_uclamp(pid_t tid, u32 umin, u32 umax)
{
	struct task_struct *p;
	struct sched_attr attr;
	if (tid <= 0) return;
	if (umin > 1024) umin = 1024;
	if (umax > 1024) umax = 1024;
	rcu_read_lock();
	p = find_task_by_vpid(tid);
	if (p) get_task_struct(p);
	rcu_read_unlock();
	if (!p) return;
	memset(&attr, 0, sizeof(attr));
	attr.size = sizeof(attr);
	attr.sched_flags = SCHED_FLAG_KEEP_ALL | SCHED_FLAG_UTIL_CLAMP_MIN;
	attr.sched_util_min = umin;
	if (umax > 0 && umax <= 1024) {
		attr.sched_flags |= SCHED_FLAG_UTIL_CLAMP_MAX;
		attr.sched_util_max = umax;
	}
	if (sched_setattr_nocheck(p, &attr) == 0)
		atomic64_inc(&stat_uclamp_ok);
	put_task_struct(p);
}

static u32 compute_uclamp_min(const struct tidal_entry *e)
{
	u32 u = 0;
	if (e->ux_state > 0) u = max_t(u32, u, (e->ux_state & 0x1e) ? 480 : 360);
	if (e->im_flag > 0) u = max_t(u32, u, (e->im_flag >= 2 && e->im_flag <= 6) ? 360 : 300);
	if (e->binder_ux > 0) u = max_t(u32, u, 384);
	if (e->qos_level > 0) u = max_t(u32, u, min_t(u32, (u32)e->qos_level * 140, 640));
	if (e->game_boost >= 2) u = max_t(u32, u, 560);
	else if (e->game_boost == 1) u = max_t(u32, u, 420);
	return u;
}

static struct tidal_entry *alloc_or_evict_locked(pid_t tid, pid_t *evicted_tid)
{
	struct tidal_entry *e, *oldest = NULL;
	struct hlist_node *tmp;
	int bkt;
	if (atomic_read(&tracked_cnt) >= MAX_TRACKED) {
		hash_for_each_safe(tidal_ht, bkt, tmp, e, node) {
			if (!oldest || time_before(e->last_jiffies, oldest->last_jiffies))
				oldest = e;
		}
		if (oldest) {
			if (oldest->applied_min > 0)
				*evicted_tid = oldest->tid;
			atomic64_inc(&stat_evicted);
			hash_del(&oldest->node);
			memset(oldest, 0, sizeof(*oldest));
			oldest->tid = tid;
			oldest->last_jiffies = jiffies;
			hash_add(tidal_ht, &oldest->node, tid);
			return oldest;
		}
	}
	e = kzalloc(sizeof(*e), GFP_ATOMIC);
	if (!e) return NULL;
	e->tid = tid;
	e->last_jiffies = jiffies;
	hash_add(tidal_ht, &e->node, tid);
	atomic_inc(&tracked_cnt);
	return e;
}

static void update_tid_state(pid_t tid, int field, s32 val)
{
	unsigned long flags;
	struct tidal_entry *e = NULL, *cur, *to_free = NULL;
	pid_t evicted_tid = 0;
	u32 nmin = 0, omin = 0;
	if (tid <= 0) return;
	spin_lock_irqsave(&tidal_lock, flags);
	hash_for_each_possible(tidal_ht, cur, node, tid) {
		if (cur->tid == tid) {
			cur->last_jiffies = jiffies;
			e = cur;
			break;
		}
	}
	if (!e) {
		if (val <= 0) {
			spin_unlock_irqrestore(&tidal_lock, flags);
			return;
		}
		e = alloc_or_evict_locked(tid, &evicted_tid);
	}
	if (e) {
		omin = e->applied_min;
		if (field == 0) e->ux_state = val;
		else if (field == 1) e->im_flag = val;
		else if (field == 2) e->binder_ux = val;
		else if (field == 3) e->qos_level = val;
		else if (field == 4) e->game_boost = val;
		nmin = compute_uclamp_min(e);
		e->applied_min = nmin;
		if (!e->ux_state && !e->im_flag && !e->binder_ux &&
		    !e->qos_level && !e->game_boost) {
			hash_del(&e->node);
			atomic_dec(&tracked_cnt);
			to_free = e;
		}
	}
	spin_unlock_irqrestore(&tidal_lock, flags);
	kfree(to_free);
	if (evicted_tid > 0 && evicted_tid != tid)
		apply_task_uclamp(evicted_tid, 0, 1024);
	if (e && nmin != omin)
		apply_task_uclamp(tid, nmin, 1024);
}

static s32 get_tid_field(pid_t tid, int field)
{
	unsigned long flags;
	struct tidal_entry *e;
	s32 val = 0;
	spin_lock_irqsave(&tidal_lock, flags);
	hash_for_each_possible(tidal_ht, e, node, tid) {
		if (e->tid == tid) {
			if (field == 0) val = e->ux_state;
			else if (field == 1) val = e->im_flag;
			else if (field == 2) val = e->binder_ux;
			else if (field == 3) val = e->qos_level;
			else if (field == 4) val = e->game_boost;
			break;
		}
	}
	spin_unlock_irqrestore(&tidal_lock, flags);
	return val;
}

/* 1. /proc/oplus_scheduler/sched_assist/ux_task & ux_task_app */
struct ux_ctrl_req { s32 pid; s32 tid; s32 state; };
struct ux_read_req { s32 pid; s32 tid; };

static long ux_ioctl(struct file *filp, unsigned int cmd, unsigned long arg)
{
	if (cmd == 0x400c2701) {
		struct ux_ctrl_req req;
		if (copy_from_user(&req, (void __user *)arg, sizeof(req)))
			return -EFAULT;
		atomic64_inc(&stat_ux_set);
		update_tid_state(req.tid > 0 ? req.tid : req.pid, 0, req.state);
		return 0;
	}
	if (cmd == 0x80082700) {
		struct ux_read_req req;
		if (copy_from_user(&req, (void __user *)arg, sizeof(req)))
			return -EFAULT;
		atomic64_inc(&stat_ux_get);
		return get_tid_field(req.tid > 0 ? req.tid : req.pid, 0);
	}
	return 0;
}

static ssize_t ux_write(struct file *filp, const char __user *ubuf, size_t cnt, loff_t *ppos)
{
	char buf[64];
	int a = 0, b = 0, c = 0;
	size_t n = min(cnt, sizeof(buf) - 1);
	if (copy_from_user(buf, ubuf, n)) return -EFAULT;
	buf[n] = '\0';
	if (sscanf(buf, "p %d %d", &a, &b) == 2 || sscanf(buf, "r %d %d", &a, &b) == 2 ||
	    sscanf(buf, "%d %d %d", &a, &b, &c) >= 2) {
		atomic64_inc(&stat_ux_set);
		update_tid_state(a, 0, b);
	}
	return cnt;
}

static ssize_t zero_read(struct file *filp, char __user *ubuf, size_t cnt, loff_t *ppos)
{
	return simple_read_from_buffer(ubuf, cnt, ppos, "0\n", 2);
}

static const struct proc_ops ux_proc_ops = {
	.proc_ioctl = ux_ioctl,
	.proc_compat_ioctl = ux_ioctl,
	.proc_write = ux_write,
	.proc_read = zero_read,
};

/* 2. im_flag & im_flag_app */
static ssize_t im_write(struct file *filp, const char __user *ubuf, size_t cnt, loff_t *ppos)
{
	char buf[64];
	int pid = 0, flag = 0;
	size_t n = min(cnt, sizeof(buf) - 1);
	if (copy_from_user(buf, ubuf, n)) return -EFAULT;
	buf[n] = '\0';
	if (sscanf(buf, "p %d %d", &pid, &flag) == 2 || sscanf(buf, "%d %d", &pid, &flag) == 2) {
		atomic64_inc(&stat_im_set);
		update_tid_state(pid, 1, flag);
	}
	return cnt;
}
static const struct proc_ops im_proc_ops = { .proc_write = im_write, .proc_read = zero_read };

/* 3. /proc/oplus_binder/ux_flag */
struct binder_ux_req { s32 tid; s32 flag; };

static long binder_ux_ioctl(struct file *filp, unsigned int cmd, unsigned long arg)
{
	if (cmd == 0x407a6900) {
		struct binder_ux_req req;
		if (copy_from_user(&req, (void __user *)arg, sizeof(req)))
			return -EFAULT;
		atomic64_inc(&stat_binder_ux);
		update_tid_state(req.tid, 2, req.flag);
		return 0;
	}
	return 0;
}

static ssize_t binder_ux_write(struct file *filp, const char __user *ubuf, size_t cnt, loff_t *ppos)
{
	char buf[64];
	int tid = 0, flag = 0;
	size_t n = min(cnt, sizeof(buf) - 1);
	if (copy_from_user(buf, ubuf, n)) return -EFAULT;
	buf[n] = '\0';
	if (sscanf(buf, "%d %d", &tid, &flag) == 2) {
		atomic64_inc(&stat_binder_ux);
		update_tid_state(tid, 2, flag);
	}
	return cnt;
}
static const struct proc_ops binder_ux_ops = {
	.proc_ioctl = binder_ux_ioctl, .proc_compat_ioctl = binder_ux_ioctl,
	.proc_write = binder_ux_write, .proc_read = zero_read,
};

/* 4. FrameBoost (ctrl, sys_ctrl, async_perf_ctrl) + auto-decay boost */
struct ofb_ctrl_data {
	s32 pid; s32 tid; s32 h_pid; s32 level;
	s32 stage; s32 pad0; s64 vsync_ns;
	s32 state; s32 pad1; s32 m_id; s32 pad2;
};

#define FB_BOOST_SLOTS 16
struct fb_boost_slot {
	pid_t tid;
	u32 umin;
	unsigned long expire;
};
static struct fb_boost_slot fb_slots[FB_BOOST_SLOTS];
static DEFINE_SPINLOCK(fb_boost_lock);
static unsigned long fb_next_decay;
static void fb_decay_fn(struct work_struct *w);
static DECLARE_DELAYED_WORK(fb_decay_work, fb_decay_fn);

static u32 lookup_base_uclamp(pid_t t)
{
	u32 base = 0;
	unsigned long flags;
	struct tidal_entry *e;
	spin_lock_irqsave(&tidal_lock, flags);
	hash_for_each_possible(tidal_ht, e, node, t) {
		if (e->tid == t) { base = e->applied_min; break; }
	}
	spin_unlock_irqrestore(&tidal_lock, flags);
	return base;
}

static void fb_decay_fn(struct work_struct *w)
{
	pid_t expired[FB_BOOST_SLOTS];
	int nexp = 0, i;
	unsigned long flags, now = jiffies, next_exp = 0;
	bool has_next = false;

	spin_lock_irqsave(&fb_boost_lock, flags);
	for (i = 0; i < FB_BOOST_SLOTS; i++) {
		if (fb_slots[i].tid <= 0) continue;
		if (time_after_eq(now, fb_slots[i].expire)) {
			expired[nexp++] = fb_slots[i].tid;
			fb_slots[i].tid = 0;
			fb_slots[i].umin = 0;
		} else if (!has_next || time_before(fb_slots[i].expire, next_exp)) {
			next_exp = fb_slots[i].expire;
			has_next = true;
		}
	}
	if (has_next) {
		unsigned long delay = time_after(next_exp, now) ? (next_exp - now) : 1;
		fb_next_decay = next_exp;
		mod_delayed_work(system_wq, &fb_decay_work, delay);
	} else {
		fb_next_decay = 0;
	}
	spin_unlock_irqrestore(&fb_boost_lock, flags);

	for (i = 0; i < nexp; i++) {
		apply_task_uclamp(expired[i], lookup_base_uclamp(expired[i]), 1024);
		atomic64_inc(&stat_fb_decayed);
	}
}

static void trigger_temp_boost(pid_t tid, u32 umin, unsigned long ms)
{
	unsigned long flags, exp, now;
	int i, free_idx = -1, oldest_idx = 0;
	bool need_apply = true;
	pid_t evicted = 0;

	if (!fb_enabled) return;
	if (tid <= 0) tid = current->pid;
	now = jiffies;
	exp = now + msecs_to_jiffies(ms);

	spin_lock_irqsave(&fb_boost_lock, flags);
	for (i = 0; i < FB_BOOST_SLOTS; i++) {
		if (fb_slots[i].tid == tid) {
			if (fb_slots[i].umin >= umin) {
				need_apply = false;
			} else {
				fb_slots[i].umin = umin;
			}
			if (time_after(exp, fb_slots[i].expire))
				fb_slots[i].expire = exp;
			free_idx = i;
			break;
		}
		if (fb_slots[i].tid <= 0 && free_idx < 0)
			free_idx = i;
		if (fb_slots[i].tid > 0 && time_before(fb_slots[i].expire, fb_slots[oldest_idx].expire))
			oldest_idx = i;
	}
	if (i == FB_BOOST_SLOTS) {
		int dst = (free_idx >= 0) ? free_idx : oldest_idx;
		if (free_idx < 0 && fb_slots[dst].tid > 0)
			evicted = fb_slots[dst].tid;
		fb_slots[dst].tid = tid;
		fb_slots[dst].umin = umin;
		fb_slots[dst].expire = exp;
	}
	if (!fb_next_decay || time_before(exp, fb_next_decay)) {
		unsigned long delay = time_after(exp, now) ? (exp - now) : 1;
		fb_next_decay = exp;
		mod_delayed_work(system_wq, &fb_decay_work, delay);
	}
	spin_unlock_irqrestore(&fb_boost_lock, flags);

	if (evicted > 0 && evicted != tid)
		apply_task_uclamp(evicted, lookup_base_uclamp(evicted), 1024);
	if (need_apply)
		apply_task_uclamp(tid, umin, 1024);
}

static long fb_ioctl(struct file *filp, unsigned int cmd, unsigned long arg)
{
	struct ofb_ctrl_data d;
	atomic64_inc(&stat_fb_ioctl);
	if (!fb_enabled) return 0;
	switch (cmd) {
	case 0xc030de04: /* ofbSfFrameMissed */
	case 0xc030de02: /* ofbBoostHint / ofbCfgFrameTask */
	case 0xc030de05: /* ofbSfComposeHint */
	case 0xc030fb07: /* ofbNotifyFling */
	case 0xc030fb05: /* ofbNotifyColdLaunch */
	case 0xc030fb06: /* ofbNotifyLaunch */
	case 0xc030fb04: /* ofbNotifyActivityChange */
		if (copy_from_user(&d, (void __user *)arg, sizeof(d)))
			return -EFAULT;
		break;
	default:
		atomic64_inc(&stat_fb_unk);
		atomic_set(&last_fb_unk_cmd, (int)cmd);
		return 0;
	}
	switch (cmd) {
	case 0xc030de04:
		atomic64_inc(&stat_fb_missed);
		trigger_temp_boost(d.pid > 0 ? d.pid : current->pid, 512, 100);
		break;
	case 0xc030de02:
		if (d.tid > 0 || d.pid > 0)
			trigger_temp_boost(d.tid > 0 ? d.tid : d.pid, 480, 120);
		break;
	case 0xc030de05:
		trigger_temp_boost(d.pid > 0 ? d.pid : current->pid, 480, 80);
		break;
	case 0xc030fb07:
		atomic64_inc(&stat_fb_fling);
		trigger_temp_boost(d.h_pid > 0 ? d.h_pid : current->pid, 540, 160);
		break;
	case 0xc030fb05:
	case 0xc030fb06:
	case 0xc030fb04:
		atomic64_inc(&stat_fb_launch);
		trigger_temp_boost(d.h_pid > 0 ? d.h_pid : current->pid, 640, 300);
		break;
	}
	return 0;
}
static const struct proc_ops fb_ctrl_ops = {
	.proc_ioctl = fb_ioctl, .proc_compat_ioctl = fb_ioctl, .proc_read = zero_read,
};

#include <linux/sysctl.h>
struct qos_req { s32 id_or_cnt; s32 level; s32 tids[64]; };

static long qos_ioctl(struct file *filp, unsigned int cmd, unsigned long arg)
{
	struct qos_req r;
	int i, n;
	if (cmd == 0x40107001) return 0;
	if (cmd == 0x41087101 || cmd == 0x41087102 || cmd == 0x41087103) {
		if (copy_from_user(&r, (void __user *)arg, sizeof(r)))
			return -EFAULT;
		atomic64_inc(&stat_qos_set);
		if (cmd == 0x41087101) update_tid_state(r.id_or_cnt, 3, r.level);
		else if (cmd == 0x41087102) update_tid_state(r.id_or_cnt & 0x00ffffff, 3, r.level);
		else {
			n = clamp(r.id_or_cnt, 0, 64);
			for (i = 0; i < n; i++) update_tid_state(r.tids[i], 3, r.level);
		}
	}
	return 0;
}
static const struct proc_ops qos_ops = { .proc_ioctl = qos_ioctl, .proc_compat_ioctl = qos_ioctl, .proc_read = zero_read };
static long nop_ioctl(struct file *filp, unsigned int cmd, unsigned long arg) { return 0; }
static ssize_t int_write(struct file *filp, const char __user *ubuf, size_t cnt, loff_t *ppos)
{
	char buf[32]; int v = 0; size_t n = min(cnt, sizeof(buf) - 1);
	if (copy_from_user(buf, ubuf, n)) return -EFAULT;
	buf[n] = '\0';
	if (kstrtoint(strim(buf), 10, &v) == 0) audio_status = v;
	return cnt;
}
static const struct proc_ops ddl_ops = { .proc_ioctl = nop_ioctl, .proc_compat_ioctl = nop_ioctl, .proc_read = zero_read };
static const struct proc_ops audio_ops = { .proc_write = int_write, .proc_read = zero_read };

#include "oplus_game_opt_bridge.h"

static int info_show(struct seq_file *m, void *v)
{
	seq_printf(m, "oplus_tidal_bridge active=1 fb_enabled=%d tracked=%d evicted=%lld\n",
		fb_enabled, atomic_read(&tracked_cnt), atomic64_read(&stat_evicted));
	seq_printf(m, "ux_set=%lld ux_get=%lld im_set=%lld binder_ux=%lld qos_set=%lld\n",
		atomic64_read(&stat_ux_set), atomic64_read(&stat_ux_get), atomic64_read(&stat_im_set),
		atomic64_read(&stat_binder_ux), atomic64_read(&stat_qos_set));
	seq_printf(m, "fb_ioctl=%lld fb_missed=%lld fb_fling=%lld fb_launch=%lld uclamp_ok=%lld\n",
		atomic64_read(&stat_fb_ioctl), atomic64_read(&stat_fb_missed), atomic64_read(&stat_fb_fling),
		atomic64_read(&stat_fb_launch), atomic64_read(&stat_uclamp_ok));
	seq_printf(m, "fb_decayed=%lld fb_unk=%lld last_unk=0x%08x\n",
		atomic64_read(&stat_fb_decayed), atomic64_read(&stat_fb_unk), (unsigned int)atomic_read(&last_fb_unk_cmd));
	seq_printf(m, "game_opt_ioctl=%lld game_render=%lld game_gamt=%lld game_pid=%d render_tid=%d version=v6-s222\n",
		atomic64_read(&stat_gopt), atomic64_read(&stat_game_render), atomic64_read(&stat_game_gamt), game_pid, game_render_tid);
	return 0;
}
static int info_open(struct inode *inode, struct file *file) { return single_open(file, info_show, NULL); }
static const struct proc_ops info_ops = {
	.proc_open = info_open, .proc_read = seq_read, .proc_lseek = seq_lseek, .proc_release = single_release,
};

static struct proc_dir_entry *d_sched, *d_sa, *d_aud, *d_binder, *d_fb, *d_fba, *d_qos, *d_gopt, *d_gfs, *d_osv, *d_omem;
/* gopt_ops provided by oplus_game_opt_bridge.h */
static struct ctl_table_header *fbg_hdr;
#include "oplus_hybridswap_memcg.h"

static struct ctl_table fbg_tbl[] = {
	{ .procname = "frame_boost_enabled", .data = &fb_enabled, .maxlen = sizeof(int), .mode = 0666, .proc_handler = proc_dointvec },
	{}
};

static int __init oplus_tidal_init(void)
{
	d_sched = proc_mkdir("oplus_scheduler", NULL);
	if (d_sched && (d_sa = proc_mkdir("sched_assist", d_sched))) {
		proc_create("ux_task", 0666, d_sa, &ux_proc_ops);
		proc_create("ux_task_app", 0666, d_sa, &ux_proc_ops);
		proc_create("im_flag", 0666, d_sa, &im_proc_ops);
		proc_create("im_flag_app", 0666, d_sa, &im_proc_ops);
		proc_create("ddl_task", 0666, d_sa, &ddl_ops);
		if ((d_aud = proc_mkdir("audio", d_sa))) proc_create("status", 0666, d_aud, &audio_ops);
	}
	if ((d_binder = proc_mkdir("oplus_binder", NULL))) proc_create("ux_flag", 0666, d_binder, &binder_ux_ops);
	if ((d_fb = proc_mkdir("oplus_frame_boost", NULL))) {
		proc_create("ctrl", 0666, d_fb, &fb_ctrl_ops);
		proc_create("sys_ctrl", 0666, d_fb, &fb_ctrl_ops);
		proc_create("info", 0444, d_fb, &info_ops);
	}
	if ((d_fba = proc_mkdir("oplus_frame_boost_async", NULL))) proc_create("async_perf_ctrl", 0666, d_fba, &fb_ctrl_ops);
	if ((d_qos = proc_mkdir("oplus_qos_sched", NULL))) {
		proc_create("qos_level", 0666, d_qos, &qos_ops);
		proc_create("qos_lut", 0666, d_qos, &qos_ops);
	}
	if ((d_gopt = proc_mkdir("game_opt", NULL))) {
		proc_create("hfs_ctrl", 0666, d_gopt, &gopt_ops);
		proc_create("render_thread_info", 0666, d_gopt, &render_thread_ops);
		proc_create("gamt", 0666, d_gopt, &gamt_ops);
		proc_create("game_pid", 0666, d_gopt, &game_pid_ops);
		if ((d_gfs = proc_mkdir("frame_sync", d_gopt))) proc_create("sync_ctrl", 0666, d_gfs, &gopt_ops);
	}
	if ((d_osv = proc_mkdir("osvelte", NULL))) proc_create("lowmem_dbg", 0444, d_osv, &info_ops);
	if ((d_omem = proc_mkdir("oplus_mem", NULL))) proc_create("stat", 0444, d_omem, &info_ops);
	oplus_hs_memcg_init(d_omem);
	fbg_hdr = register_sysctl("fbg", fbg_tbl);
	pr_info("oplus_tidal_bridge: initialized\n");
	return 0;
}
static void __exit oplus_tidal_exit(void)
{
	struct tidal_entry *e; struct hlist_node *tmp; int bkt;
	cancel_delayed_work_sync(&fb_decay_work);
	cancel_delayed_work_sync(&game_decay_work);
	if (fbg_hdr) unregister_sysctl_table(fbg_hdr);
	oplus_hs_memcg_exit();
	if (d_omem) proc_remove(d_omem);
	if (d_osv) proc_remove(d_osv);
	if (d_gopt) proc_remove(d_gopt);
	if (d_qos) proc_remove(d_qos);
	if (d_fba) proc_remove(d_fba);
	if (d_fb) proc_remove(d_fb);
	if (d_binder) proc_remove(d_binder);
	if (d_sched) proc_remove(d_sched);
	hash_for_each_safe(tidal_ht, bkt, tmp, e, node) { hash_del(&e->node); kfree(e); }
}
module_init(oplus_tidal_init);
module_exit(oplus_tidal_exit);
MODULE_LICENSE("GPL");
