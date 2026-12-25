/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _OPLUS_GAME_OPT_BRIDGE_H
#define _OPLUS_GAME_OPT_BRIDGE_H

static atomic64_t stat_game_render = ATOMIC64_INIT(0);
static atomic64_t stat_game_gamt = ATOMIC64_INIT(0);
static pid_t game_pid = 0, game_render_tid = 0;
static int gamt_state = 0;

static void clear_all_game_boosts(void)
{
	struct tidal_entry *e, *to_free[32];
	struct hlist_node *tmp;
	pid_t rs[32]; u32 nm[32];
	int n = 0, nf = 0, bkt, i; unsigned long fl;
	spin_lock_irqsave(&tidal_lock, fl);
	hash_for_each_safe(tidal_ht, bkt, tmp, e, node) {
		if (e->game_boost > 0) {
			e->game_boost = 0;
			if (n < 32) {
				u32 v = compute_uclamp_min(e);
				if (v != e->applied_min) { e->applied_min = v; rs[n] = e->tid; nm[n] = v; n++; }
			}
			if (nf < 32 && !e->ux_state && !e->im_flag &&
			    !e->binder_ux && !e->qos_level && !e->game_boost) {
				hash_del(&e->node);
				atomic_dec(&tracked_cnt);
				to_free[nf++] = e;
			}
		}
	}
	spin_unlock_irqrestore(&tidal_lock, fl);
	for (i = 0; i < nf; i++) kfree(to_free[i]);
	for (i = 0; i < n; i++) apply_task_uclamp(rs[i], nm[i], 1024);
}
static void game_decay_fn(struct work_struct *w) { clear_all_game_boosts(); game_render_tid = 0; }
static DECLARE_DELAYED_WORK(game_decay_work, game_decay_fn);

static void set_game_render_tid(pid_t pid, pid_t tid, int lv)
{
	if (pid > 0) game_pid = pid;
	if (tid > 0) {
		if (lv >= 2 && game_render_tid > 0 && game_render_tid != tid)
			update_tid_state(game_render_tid, 4, 0);
		if (lv >= 2) game_render_tid = tid;
		update_tid_state(tid, 4, lv);
		atomic64_inc(&stat_game_render);
		mod_delayed_work(system_wq, &game_decay_work, msecs_to_jiffies(3000));
	} else {
		clear_all_game_boosts();
		game_render_tid = 0;
	}
}
struct hfs_ctrl_hdr { s32 type, pad, pid, tid; };
static long gopt_ioctl(struct file *f, unsigned int cmd, unsigned long arg)
{
	struct hfs_ctrl_hdr h;
	atomic64_inc(&stat_gopt);
	if (cmd == 0xc100e101 && arg && !copy_from_user(&h, (void __user *)arg, sizeof(h))) {
		if (h.type == 9) set_game_render_tid(h.pid, h.tid, 2);
		else if (h.type == 10) set_game_render_tid(h.pid, h.tid, 1);
		else if (h.type == 11 && h.pid > 0) set_game_render_tid(h.pid, h.pid, 1);
		else if (h.pid > 0 || game_render_tid > 0)
			mod_delayed_work(system_wq, &game_decay_work, msecs_to_jiffies(3000));
	}
	return 0;
}
static const struct proc_ops gopt_ops = { .proc_ioctl = gopt_ioctl, .proc_compat_ioctl = gopt_ioctl, .proc_read = zero_read };
static ssize_t rt_wr(struct file *f, const char __user *u, size_t c, loff_t *p)
{
	char b[64]; int x = 0, y = 0, k; size_t n = min(c, sizeof(b) - 1);
	if (copy_from_user(b, u, n)) return -EFAULT;
	b[n] = '\0'; k = sscanf(b, "%d %d", &x, &y);
	if (k == 2) set_game_render_tid(x, y, 2); else if (k == 1) set_game_render_tid(0, x, 2);
	return c;
}
static ssize_t rt_rd(struct file *f, char __user *u, size_t c, loff_t *p)
{
	char b[32]; return simple_read_from_buffer(u, c, p, b, scnprintf(b, sizeof(b), "%d %d\n", game_pid, game_render_tid));
}
static const struct proc_ops render_thread_ops = { .proc_write = rt_wr, .proc_read = rt_rd, .proc_ioctl = gopt_ioctl, .proc_compat_ioctl = gopt_ioctl };
static ssize_t gamt_wr(struct file *f, const char __user *u, size_t c, loff_t *p)
{
	char b[64]; int x = 0, y = 0, k; size_t n = min(c, sizeof(b) - 1);
	if (copy_from_user(b, u, n)) return -EFAULT;
	b[n] = '\0'; atomic64_inc(&stat_game_gamt);
	k = sscanf(b, "%d %d", &x, &y);
	if (k >= 1) gamt_state = x;
	if (k == 2 && y > 0) set_game_render_tid(x, y, 1);
	return c;
}
static ssize_t gamt_rd(struct file *f, char __user *u, size_t c, loff_t *p)
{
	char b[32]; return simple_read_from_buffer(u, c, p, b, scnprintf(b, sizeof(b), "%d\n", gamt_state));
}
static const struct proc_ops gamt_ops = { .proc_write = gamt_wr, .proc_read = gamt_rd, .proc_ioctl = gopt_ioctl, .proc_compat_ioctl = gopt_ioctl };
static ssize_t gpid_wr(struct file *f, const char __user *u, size_t c, loff_t *p)
{
	char b[32]; int v = 0; size_t n = min(c, sizeof(b) - 1);
	if (copy_from_user(b, u, n)) return -EFAULT;
	b[n] = '\0';
	if (!kstrtoint(strim(b), 10, &v)) {
		game_pid = v > 0 ? v : 0;
		if (!game_pid) { clear_all_game_boosts(); game_render_tid = 0; }
	}
	return c;
}
static ssize_t gpid_rd(struct file *f, char __user *u, size_t c, loff_t *p)
{
	char b[32]; return simple_read_from_buffer(u, c, p, b, scnprintf(b, sizeof(b), "%d\n", game_pid));
}
static const struct proc_ops game_pid_ops = { .proc_write = gpid_wr, .proc_read = gpid_rd };
#endif
