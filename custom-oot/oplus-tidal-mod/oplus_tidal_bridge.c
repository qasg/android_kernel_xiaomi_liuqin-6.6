// SPDX-License-Identifier: GPL-2.0
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/init.h>
#include <linux/proc_fs.h>
#include <linux/seq_file.h>
#include <linux/uaccess.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include <linux/mutex.h>
#include <linux/sched.h>
#include <linux/sched/rt.h>
#include <linux/sched/task.h>
#include <uapi/linux/sched/types.h>
#include <linux/pid.h>
#include <linux/workqueue.h>
#include <linux/atomic.h>
#include <linux/hashtable.h>
#include <linux/jiffies.h>
#include <linux/sysctl.h>
#include <linux/ioprio.h>
#include <linux/blk_types.h>
#include <linux/of.h>
#include <linux/devfreq.h>
#include <linux/pm_qos.h>
#include <trace/hooks/fuse.h>
#include <trace/hooks/blk.h>
#include <trace/hooks/binder.h>

#define TIDAL_BITS 10
#define MAX_TRACKED 2048
#define SWEEP_BATCH 32
#define FUSE_REQ_SLOTS 64
#define FUSE_BOOST_RING 32
#define BINDER_UX_RING 64
#define BINDER_ACTIVE_SLOTS 128

enum tidal_field {
	TIDAL_F_UX = 0,
	TIDAL_F_IM = 1,
	TIDAL_F_BINDER = 2,
	TIDAL_F_QOS = 3,
	TIDAL_F_GAME = 4,
};

enum timed_src {
	BOOST_SRC_FB = 0,
	BOOST_SRC_FUSE = 1,
	BOOST_SRC_BINDER = 2,
};

struct tidal_entry {
	struct hlist_node node;
	pid_t tid;
	u64 start_boottime;
	s32 ux_state, im_flag, binder_ux, qos_level, game_boost;
	u32 fb_min, fuse_min, binder_txn_min;
	unsigned long fb_expire, fuse_expire, game_expire, binder_txn_expire;
	bool has_orig;
	bool orig_user_defined;
	u32 orig_umin;
	bool boosted;
	u32 applied_min;
	u32 seq;
	bool pending_sync;
	unsigned long last_jiffies;
};

static DEFINE_HASHTABLE(tidal_ht, TIDAL_BITS);
static DEFINE_SPINLOCK(tidal_lock);
/* Lock order: strictly uclamp_apply_mutex -> tidal_lock (never reverse) */
static DEFINE_MUTEX(uclamp_apply_mutex);
static atomic_t tracked_cnt = ATOMIC_INIT(0);
static atomic64_t stat_ux_set = ATOMIC64_INIT(0), stat_ux_get = ATOMIC64_INIT(0);
static atomic64_t stat_im_set = ATOMIC64_INIT(0), stat_binder_ux = ATOMIC64_INIT(0);
static atomic64_t stat_fb_ioctl = ATOMIC64_INIT(0), stat_fb_missed = ATOMIC64_INIT(0);
static atomic64_t stat_fb_fling = ATOMIC64_INIT(0), stat_fb_launch = ATOMIC64_INIT(0);
static atomic64_t stat_fb_unk = ATOMIC64_INIT(0), stat_fb_decayed = ATOMIC64_INIT(0);
static atomic_t last_fb_unk_cmd = ATOMIC_INIT(0);
static atomic64_t stat_qos_set = ATOMIC64_INIT(0), stat_uclamp_ok = ATOMIC64_INIT(0);
static atomic64_t stat_uclamp_err = ATOMIC64_INIT(0), stat_gopt = ATOMIC64_INIT(0);
static atomic64_t stat_evicted = ATOMIC64_INIT(0), stat_restored = ATOMIC64_INIT(0);
static atomic64_t stat_dead_reaped = ATOMIC64_INIT(0), stat_stale_skip = ATOMIC64_INIT(0);
static atomic64_t stat_fuse_ux_req = ATOMIC64_INIT(0), stat_fuse_boost = ATOMIC64_INIT(0);
static atomic64_t stat_fuse_done = ATOMIC64_INIT(0);
static atomic64_t stat_bio_ux_boost = ATOMIC64_INIT(0), stat_bio_ux_skip = ATOMIC64_INIT(0);
static atomic64_t stat_binder_txn_boost = ATOMIC64_INIT(0), stat_binder_txn_restore = ATOMIC64_INIT(0);
static atomic64_t stat_binder_txn_decayed = ATOMIC64_INIT(0), stat_binder_txn_cancel = ATOMIC64_INIT(0);
static atomic64_t stat_gpu_boost = ATOMIC64_INIT(0), stat_gpu_unboost = ATOMIC64_INIT(0);
static atomic64_t stat_gpu_extend = ATOMIC64_INIT(0);
static int fb_enabled = 1, audio_status = 0, fuse_prio_enabled = 1;
static int bio_ioprio_enabled = 1, binder_prio_enabled = 1;
static int gpu_boost_enabled = 1, gpu_boost_khz = 645000;

static unsigned long sweep_next_jiffies;
static unsigned long last_reap_jiffies;
static void tidal_sweep_fn(struct work_struct *w);
static DECLARE_DELAYED_WORK(tidal_sweep_work, tidal_sweep_fn);

/* Exact tracking of TIDs boosted by our binder_sync_txn_recvd_hook */
static pid_t binder_active_tids[BINDER_ACTIVE_SLOTS];
static atomic_t binder_active_cnt = ATOMIC_INIT(0);
static DEFINE_SPINLOCK(binder_active_lock);

static bool binder_active_mark(pid_t tid)
{
	unsigned long flags;
	int i, free_idx = -1;

	if (tid <= 0)
		return false;
	spin_lock_irqsave(&binder_active_lock, flags);
	for (i = 0; i < BINDER_ACTIVE_SLOTS; i++) {
		if (binder_active_tids[i] == tid) {
			spin_unlock_irqrestore(&binder_active_lock, flags);
			return true;
		}
		if (binder_active_tids[i] == 0 && free_idx < 0)
			free_idx = i;
	}
	if (free_idx >= 0) {
		binder_active_tids[free_idx] = tid;
		atomic_inc(&binder_active_cnt);
		spin_unlock_irqrestore(&binder_active_lock, flags);
		return true;
	}
	spin_unlock_irqrestore(&binder_active_lock, flags);
	return false;
}

static bool binder_active_clear(pid_t tid)
{
	unsigned long flags;
	int i;

	if (tid <= 0 || atomic_read(&binder_active_cnt) == 0)
		return false;
	spin_lock_irqsave(&binder_active_lock, flags);
	for (i = 0; i < BINDER_ACTIVE_SLOTS; i++) {
		if (binder_active_tids[i] == tid) {
			binder_active_tids[i] = 0;
			atomic_dec(&binder_active_cnt);
			spin_unlock_irqrestore(&binder_active_lock, flags);
			return true;
		}
	}
	spin_unlock_irqrestore(&binder_active_lock, flags);
	return false;
}

/* Lazy, thermal-bounded KGSL devfreq min-freq QoS guard (zero msm_kgsl.ko dependency) */
static DEFINE_MUTEX(gpu_qos_mutex);
static struct dev_pm_qos_request gpu_qos_req;
static bool gpu_qos_ready;
static bool gpu_qos_boosted;
static u32 gpu_qos_applied_khz;
static unsigned long gpu_init_next_jiffies;
static atomic_long_t gpu_boost_last_jiffies = ATOMIC_LONG_INIT(0);

static void gpu_unboost_work_fn(struct work_struct *w);
static DECLARE_DELAYED_WORK(gpu_unboost_work, gpu_unboost_work_fn);

static bool gpu_qos_ensure_init_locked(void)
{
	struct device_node *np;
	struct devfreq *df;
	int ret;

	if (gpu_qos_ready)
		return true;
	if (gpu_init_next_jiffies && time_before(jiffies, gpu_init_next_jiffies))
		return false;
	gpu_init_next_jiffies = jiffies + 2 * HZ;

	np = of_find_compatible_node(NULL, NULL, "qcom,kgsl-3d0");
	if (!np)
		return false;
	df = devfreq_get_devfreq_by_node(np);
	of_node_put(np);
	if (IS_ERR_OR_NULL(df) || !df->dev.parent)
		return false;

	ret = dev_pm_qos_add_request(df->dev.parent, &gpu_qos_req,
				     DEV_PM_QOS_MIN_FREQUENCY, 0);
	if (ret < 0)
		return false;

	gpu_qos_ready = true;
	return true;
}

static void gpu_unboost_work_fn(struct work_struct *w)
{
	mutex_lock(&gpu_qos_mutex);
	if (gpu_qos_ready && gpu_qos_boosted) {
		dev_pm_qos_update_request(&gpu_qos_req, 0);
		gpu_qos_boosted = false;
		gpu_qos_applied_khz = 0;
		atomic64_inc(&stat_gpu_unboost);
	}
	mutex_unlock(&gpu_qos_mutex);
}

static void gpu_boost_work_fn(struct work_struct *w)
{
	int en = READ_ONCE(gpu_boost_enabled);
	int khz = READ_ONCE(gpu_boost_khz);

	if (khz > 0)
		khz = clamp(khz, 220000, 765000);

	mutex_lock(&gpu_qos_mutex);
	if (!en || khz <= 0) {
		if (gpu_qos_ready && gpu_qos_boosted) {
			dev_pm_qos_update_request(&gpu_qos_req, 0);
			gpu_qos_boosted = false;
			gpu_qos_applied_khz = 0;
			atomic64_inc(&stat_gpu_unboost);
		}
		mutex_unlock(&gpu_qos_mutex);
		return;
	}

	if (gpu_qos_ensure_init_locked()) {
		if (!gpu_qos_boosted || gpu_qos_applied_khz != (u32)khz) {
			if (dev_pm_qos_update_request(&gpu_qos_req, khz) >= 0) {
				gpu_qos_boosted = true;
				gpu_qos_applied_khz = (u32)khz;
				atomic64_inc(&stat_gpu_boost);
			}
		} else {
			atomic64_inc(&stat_gpu_extend);
		}
		if (gpu_qos_boosted)
			mod_delayed_work(system_wq, &gpu_unboost_work, msecs_to_jiffies(150));
	}
	mutex_unlock(&gpu_qos_mutex);
}
static DECLARE_WORK(gpu_boost_work, gpu_boost_work_fn);

static inline void trigger_gpu_boost(void)
{
	if (READ_ONCE(gpu_boost_enabled) && READ_ONCE(gpu_boost_khz) > 0) {
		atomic_long_set(&gpu_boost_last_jiffies, (long)jiffies);
		queue_work(system_highpri_wq, &gpu_boost_work);
	}
}

/* Rate-limited (40ms) GPU anti-dip guard for high-frequency ofbBoostHint (0xc030de02) */
static inline void trigger_gpu_boost_throttled(void)
{
	unsigned long now, last;

	if (!READ_ONCE(gpu_boost_enabled) || READ_ONCE(gpu_boost_khz) <= 0)
		return;
	now = jiffies;
	last = (unsigned long)atomic_long_read(&gpu_boost_last_jiffies);
	if (last && time_before(now, last + msecs_to_jiffies(40)))
		return;
	if (atomic_long_cmpxchg(&gpu_boost_last_jiffies, (long)last, (long)now) == (long)last)
		queue_work(system_highpri_wq, &gpu_boost_work);
}

static int gpu_boost_sysctl_handler(struct ctl_table *table, int write,
				    void *buffer, size_t *lenp, loff_t *ppos)
{
	int ret = proc_dointvec(table, write, buffer, lenp, ppos);

	if (ret == 0 && write) {
		if (!READ_ONCE(gpu_boost_enabled) || READ_ONCE(gpu_boost_khz) <= 0)
			queue_work(system_highpri_wq, &gpu_boost_work);
	}
	return ret;
}

static struct task_struct *get_task_checked(pid_t tid, u64 expected_start, u64 *out_start)
{
	struct task_struct *p;
	if (tid <= 0)
		return NULL;
	rcu_read_lock();
	p = find_task_by_vpid(tid);
	if (p) {
		if (expected_start && p->start_boottime != expected_start) {
			p = NULL;
		} else {
			if (out_start)
				*out_start = p->start_boottime;
			get_task_struct(p);
		}
	}
	rcu_read_unlock();
	return p;
}

static inline bool task_is_dead_rcu(pid_t tid, u64 expected_start)
{
	struct task_struct *p;
	bool dead;

	if (tid <= 0)
		return true;
	rcu_read_lock();
	p = find_task_by_vpid(tid);
	dead = (!p || (expected_start && p->start_boottime != expected_start));
	rcu_read_unlock();
	return dead;
}

static inline bool entry_is_persistent_locked(const struct tidal_entry *e)
{
	return e->ux_state > 0 || e->im_flag > 0 || e->binder_ux > 0 || e->qos_level > 0;
}

static bool entry_is_idle_locked(const struct tidal_entry *e)
{
	return !e->ux_state && !e->im_flag && !e->binder_ux &&
	       !e->qos_level && !e->game_boost && !e->fb_min && !e->fuse_min && !e->binder_txn_min;
}

static int apply_task_uclamp_min(struct task_struct *p, u32 umin)
{
	struct sched_attr attr;
	int ret;

	if (!p)
		return -ESRCH;
	if (umin > 1024)
		umin = 1024;
	memset(&attr, 0, sizeof(attr));
	attr.size = sizeof(attr);
	/* s227+: NEVER touch SCHED_FLAG_UTIL_CLAMP_MAX so external/thermal/cgroup caps stay intact */
	attr.sched_flags = SCHED_FLAG_KEEP_ALL | SCHED_FLAG_UTIL_CLAMP_MIN;
	attr.sched_util_min = umin;
	ret = sched_setattr_nocheck(p, &attr);
	if (ret == 0)
		atomic64_inc(&stat_uclamp_ok);
	else
		atomic64_inc(&stat_uclamp_err);
	return ret;
}

static u32 compute_uclamp_min_locked(struct tidal_entry *e, unsigned long now)
{
	u32 u = 0;

	if (e->fb_min && time_after_eq(now, e->fb_expire)) {
		e->fb_min = 0;
		e->fb_expire = 0;
		atomic64_inc(&stat_fb_decayed);
	}
	if (e->fuse_min && time_after_eq(now, e->fuse_expire)) {
		e->fuse_min = 0;
		e->fuse_expire = 0;
	}
	if (e->binder_txn_min && time_after_eq(now, e->binder_txn_expire)) {
		e->binder_txn_min = 0;
		e->binder_txn_expire = 0;
		binder_active_clear(e->tid);
		atomic64_inc(&stat_binder_txn_decayed);
	}
	if (e->game_boost > 0 && e->game_expire && time_after_eq(now, e->game_expire)) {
		e->game_boost = 0;
		e->game_expire = 0;
	}

	if (e->ux_state > 0)
		u = max_t(u32, u, (e->ux_state & 0x1e) ? 480 : 360);
	if (e->im_flag > 0)
		u = max_t(u32, u, (e->im_flag >= 2 && e->im_flag <= 6) ? 360 : 300);
	if (e->binder_ux > 0)
		u = max_t(u32, u, 384);
	if (e->qos_level > 0)
		u = max_t(u32, u, min_t(u32, (u32)e->qos_level * 140, 640));
	if (e->game_boost >= 2)
		u = max_t(u32, u, 560);
	else if (e->game_boost == 1)
		u = max_t(u32, u, 420);
	if (e->fb_min > 0)
		u = max_t(u32, u, e->fb_min);
	if (e->fuse_min > 0)
		u = max_t(u32, u, e->fuse_min);
	if (e->binder_txn_min > 0)
		u = max_t(u32, u, e->binder_txn_min);
	return u;
}

static void schedule_sweep_locked(unsigned long exp, unsigned long now)
{
	unsigned long delay;
	if (!exp)
		return;
	if (!sweep_next_jiffies || time_before(exp, sweep_next_jiffies)) {
		delay = time_after(exp, now) ? (exp - now) : 1;
		sweep_next_jiffies = exp;
		mod_delayed_work(system_wq, &tidal_sweep_work, delay);
	}
}

struct restore_item {
	pid_t tid;
	u64 start_boottime;
	u32 target_umin;
	u32 seq;
	bool is_restore;
	bool track_commit;
};

/*
 * v11-s231: Strictly linearized uclamp commit (uclamp_apply_mutex -> tidal_lock).
 * Guarantees an older sweep restore can NEVER overwrite a newer boost, and
 * applied_min/boosted/pending_sync are committed ONLY after sched_setattr_nocheck succeeds.
 */
static void execute_restore_item(const struct restore_item *it)
{
	struct task_struct *p;
	struct tidal_entry *cur, *to_free = NULL;
	unsigned long flags;
	bool still_current = true;
	int ret;

	if (it->tid <= 0)
		return;

	mutex_lock(&uclamp_apply_mutex);
	if (it->track_commit) {
		spin_lock_irqsave(&tidal_lock, flags);
		still_current = false;
		hash_for_each_possible(tidal_ht, cur, node, it->tid) {
			if (cur->tid == it->tid && cur->start_boottime == it->start_boottime) {
				if (cur->seq == it->seq)
					still_current = true;
				break;
			}
		}
		spin_unlock_irqrestore(&tidal_lock, flags);
		if (!still_current) {
			atomic64_inc(&stat_stale_skip);
			mutex_unlock(&uclamp_apply_mutex);
			return;
		}
	}

	p = get_task_checked(it->tid, it->start_boottime, NULL);
	if (!p) {
		if (it->track_commit) {
			spin_lock_irqsave(&tidal_lock, flags);
			hash_for_each_possible(tidal_ht, cur, node, it->tid) {
				if (cur->tid == it->tid && cur->start_boottime == it->start_boottime &&
				    cur->seq == it->seq) {
					if (cur->binder_txn_min)
						binder_active_clear(cur->tid);
					hash_del(&cur->node);
					atomic_dec(&tracked_cnt);
					atomic64_inc(&stat_dead_reaped);
					to_free = cur;
					break;
				}
			}
			spin_unlock_irqrestore(&tidal_lock, flags);
			kfree(to_free);
		}
		mutex_unlock(&uclamp_apply_mutex);
		return;
	}

	ret = apply_task_uclamp_min(p, it->target_umin);
	if (ret == 0 && it->is_restore)
		atomic64_inc(&stat_restored);

	if (it->track_commit) {
		spin_lock_irqsave(&tidal_lock, flags);
		hash_for_each_possible(tidal_ht, cur, node, it->tid) {
			if (cur->tid == it->tid && cur->start_boottime == it->start_boottime &&
			    cur->seq == it->seq) {
				if (ret == 0) {
					cur->applied_min = it->target_umin;
					cur->boosted = !it->is_restore;
				}
				/* Always clear pending_sync for this seq so sweep never loops forever on error */
				cur->pending_sync = false;
				if (ret == 0 && entry_is_idle_locked(cur) && !cur->boosted) {
					hash_del(&cur->node);
					atomic_dec(&tracked_cnt);
					to_free = cur;
				}
				break;
			}
		}
		spin_unlock_irqrestore(&tidal_lock, flags);
	}

	mutex_unlock(&uclamp_apply_mutex);
	kfree(to_free);
	put_task_struct(p);
}

static struct tidal_entry *alloc_or_evict_locked(pid_t tid, u64 start_bt,
						 struct restore_item *evict_out)
{
	struct tidal_entry *e, *dead_victim = NULL;
	struct tidal_entry *temp_oldest = NULL, *persist_oldest = NULL, *victim = NULL;
	struct hlist_node *tmp;
	int bkt;

	if (atomic_read(&tracked_cnt) >= MAX_TRACKED) {
		hash_for_each_safe(tidal_ht, bkt, tmp, e, node) {
			if (task_is_dead_rcu(e->tid, e->start_boottime)) {
				dead_victim = e;
				break;
			}
			if (!entry_is_persistent_locked(e)) {
				if (!temp_oldest || time_before(e->last_jiffies, temp_oldest->last_jiffies))
					temp_oldest = e;
			} else {
				if (!persist_oldest || time_before(e->last_jiffies, persist_oldest->last_jiffies))
					persist_oldest = e;
			}
		}

		if (dead_victim) {
			victim = dead_victim;
			if (victim->binder_txn_min)
				binder_active_clear(victim->tid);
			atomic64_inc(&stat_dead_reaped);
		} else {
			victim = temp_oldest ? temp_oldest : persist_oldest;
			if (victim) {
				if (victim->binder_txn_min)
					binder_active_clear(victim->tid);
				if (victim->boosted && victim->tid != tid) {
					evict_out->tid = victim->tid;
					evict_out->start_boottime = victim->start_boottime;
					evict_out->target_umin = victim->orig_user_defined ? victim->orig_umin : 0;
					evict_out->seq = 0;
					evict_out->is_restore = true;
					evict_out->track_commit = false;
				}
				atomic64_inc(&stat_evicted);
			}
		}

		if (victim) {
			hash_del(&victim->node);
			memset(victim, 0, sizeof(*victim));
			victim->tid = tid;
			victim->start_boottime = start_bt;
			victim->last_jiffies = jiffies;
			hash_add(tidal_ht, &victim->node, tid);
			return victim;
		}
	}
	e = kzalloc(sizeof(*e), GFP_ATOMIC);
	if (!e)
		return NULL;
	e->tid = tid;
	e->start_boottime = start_bt;
	e->last_jiffies = jiffies;
	hash_add(tidal_ht, &e->node, tid);
	atomic_inc(&tracked_cnt);
	return e;
}

/* Unified task state update: handles persistent fields + timed boosts cleanly */
static void commit_task_boost(pid_t tid, int mode, int field_or_src, s32 val, unsigned long ms)
{
	struct task_struct *p;
	u64 start_bt = 0;
	unsigned long flags, now, exp = 0;
	struct tidal_entry *e = NULL, *cur, *to_free = NULL;
	struct restore_item evict = { 0 }, apply_it = { 0 };
	bool need_apply = false, is_restore = false;
	u32 target_umin = 0, orig_umin = 0;
	bool orig_udef = false;

	if (tid <= 0)
		return;

	p = get_task_checked(tid, 0, &start_bt);
	if (!p) {
		/* Task already exited: remove stale entry if present */
		binder_active_clear(tid);
		spin_lock_irqsave(&tidal_lock, flags);
		hash_for_each_possible(tidal_ht, cur, node, tid) {
			if (cur->tid == tid) {
				hash_del(&cur->node);
				atomic_dec(&tracked_cnt);
				atomic64_inc(&stat_dead_reaped);
				to_free = cur;
				break;
			}
		}
		spin_unlock_irqrestore(&tidal_lock, flags);
		kfree(to_free);
		return;
	}

	orig_umin = p->uclamp_req[UCLAMP_MIN].value;
	orig_udef = !!p->uclamp_req[UCLAMP_MIN].user_defined;
	put_task_struct(p);

	now = jiffies;
	if (ms > 0)
		exp = now + msecs_to_jiffies(ms);

	spin_lock_irqsave(&tidal_lock, flags);
	hash_for_each_possible(tidal_ht, cur, node, tid) {
		if (cur->tid == tid) {
			if (cur->start_boottime != start_bt) {
				/* Recycled TID: wipe stale fields */
				struct hlist_node saved = cur->node;
				if (cur->binder_txn_min)
					binder_active_clear(tid);
				memset(cur, 0, sizeof(*cur));
				cur->node = saved;
				cur->tid = tid;
				cur->start_boottime = start_bt;
			}
			cur->last_jiffies = now;
			e = cur;
			break;
		}
	}

	if (!e) {
		if (val <= 0) {
			spin_unlock_irqrestore(&tidal_lock, flags);
			return;
		}
		e = alloc_or_evict_locked(tid, start_bt, &evict);
		if (!e) {
			spin_unlock_irqrestore(&tidal_lock, flags);
			return;
		}
	}

	if (!e->has_orig) {
		e->has_orig = true;
		e->orig_umin = orig_umin;
		e->orig_user_defined = orig_udef;
	}

	if (mode == 0) {
		/* Persistent field update */
		if (field_or_src == TIDAL_F_UX) e->ux_state = val;
		else if (field_or_src == TIDAL_F_IM) e->im_flag = val;
		else if (field_or_src == TIDAL_F_BINDER) e->binder_ux = val;
		else if (field_or_src == TIDAL_F_QOS) e->qos_level = val;
		else if (field_or_src == TIDAL_F_GAME) {
			e->game_boost = val;
			e->game_expire = (val > 0 && exp) ? exp : 0;
			if (e->game_expire)
				schedule_sweep_locked(e->game_expire, now);
		}
	} else {
		/* Timed boost source (FrameBoost / FUSE / Binder) */
		u32 umin = (u32)max(val, 0);
		if (field_or_src == BOOST_SRC_FB) {
			if (umin > e->fb_min || time_after_eq(now, e->fb_expire))
				e->fb_min = umin;
			if (exp && (!e->fb_expire || time_after(exp, e->fb_expire)))
				e->fb_expire = exp;
			schedule_sweep_locked(e->fb_expire, now);
		} else if (field_or_src == BOOST_SRC_FUSE) {
			if (umin > e->fuse_min || time_after_eq(now, e->fuse_expire))
				e->fuse_min = umin;
			if (exp && (!e->fuse_expire || time_after(exp, e->fuse_expire)))
				e->fuse_expire = exp;
			schedule_sweep_locked(e->fuse_expire, now);
		} else if (field_or_src == BOOST_SRC_BINDER) {
			if (umin == 0) {
				e->binder_txn_min = 0;
				e->binder_txn_expire = 0;
			} else {
				if (umin > e->binder_txn_min || time_after_eq(now, e->binder_txn_expire))
					e->binder_txn_min = umin;
				if (exp && (!e->binder_txn_expire || time_after(exp, e->binder_txn_expire)))
					e->binder_txn_expire = exp;
				schedule_sweep_locked(e->binder_txn_expire, now);
			}
		}
	}

	{
		u32 nmin = compute_uclamp_min_locked(e, now);
		u32 base_orig = e->orig_user_defined ? e->orig_umin : 0;

		if (nmin > 0) {
			target_umin = max_t(u32, nmin, base_orig);
			if (!e->boosted || target_umin != e->applied_min || e->pending_sync)
				need_apply = true;
		} else {
			if (e->boosted || e->pending_sync) {
				target_umin = base_orig;
				need_apply = true;
				is_restore = true;
			} else if (entry_is_idle_locked(e)) {
				hash_del(&e->node);
				atomic_dec(&tracked_cnt);
				to_free = e;
				e = NULL;
			}
		}
	}

	if (need_apply && e) {
		e->seq++;
		e->pending_sync = true;
		apply_it.tid = e->tid;
		apply_it.start_boottime = e->start_boottime;
		apply_it.target_umin = target_umin;
		apply_it.seq = e->seq;
		apply_it.is_restore = is_restore;
		apply_it.track_commit = true;
	}

	/* Opportunistic lazy zombie reap trigger when table grows past 75% (no periodic timer) */
	if (atomic_read(&tracked_cnt) >= (MAX_TRACKED * 3) / 4 &&
	    time_after_eq(now, last_reap_jiffies + 5 * HZ)) {
		schedule_sweep_locked(now + 1, now);
	}
	spin_unlock_irqrestore(&tidal_lock, flags);

	kfree(to_free);
	if (evict.tid > 0)
		execute_restore_item(&evict);
	if (apply_it.tid > 0)
		execute_restore_item(&apply_it);
}

static void update_tid_state(pid_t tid, int field, s32 val)
{
	commit_task_boost(tid, 0, field, val, 0);
}

static void update_game_tid_state(pid_t tid, s32 val, unsigned long ms)
{
	commit_task_boost(tid, 0, TIDAL_F_GAME, val, ms);
}

static void trigger_timed_boost(pid_t tid, enum timed_src src, u32 umin, unsigned long ms)
{
	if (src == BOOST_SRC_FB && !fb_enabled)
		return;
	if (src == BOOST_SRC_FUSE && !fuse_prio_enabled)
		return;
	if (src == BOOST_SRC_BINDER && !binder_prio_enabled)
		return;
	if (tid <= 0)
		tid = current->pid;
	commit_task_boost(tid, 1, src, (s32)umin, ms);
}

/*
 * v11-s231: Uses e->pending_sync so >SWEEP_BATCH simultaneous expirations are NEVER
 * dropped across passes, and commits applied_min/boosted only after sched_setattr_nocheck
 * succeeds under uclamp_apply_mutex + seq verification.
 */
static void tidal_sweep_fn(struct work_struct *w)
{
	struct restore_item batch[SWEEP_BATCH];
	struct tidal_entry *free_batch[SWEEP_BATCH];
	int n_apply, n_free, bkt, i;
	unsigned long flags, now, next_exp;
	bool has_next, more, reap_dead;

	do {
		n_apply = 0;
		n_free = 0;
		has_next = false;
		next_exp = 0;
		more = false;
		now = jiffies;

		spin_lock_irqsave(&tidal_lock, flags);
		reap_dead = time_after_eq(now, last_reap_jiffies + 5 * HZ);
		{
			struct tidal_entry *e;
			struct hlist_node *tmp;
			hash_for_each_safe(tidal_ht, bkt, tmp, e, node) {
				if (reap_dead && task_is_dead_rcu(e->tid, e->start_boottime)) {
					if (n_free < SWEEP_BATCH) {
						if (e->binder_txn_min)
							binder_active_clear(e->tid);
						hash_del(&e->node);
						atomic_dec(&tracked_cnt);
						atomic64_inc(&stat_dead_reaped);
						free_batch[n_free++] = e;
						continue;
					} else {
						more = true;
					}
				}

				if (e->fb_min && time_after_eq(now, e->fb_expire)) {
					e->fb_min = 0; e->fb_expire = 0; e->pending_sync = true;
					atomic64_inc(&stat_fb_decayed);
				}
				if (e->fuse_min && time_after_eq(now, e->fuse_expire)) {
					e->fuse_min = 0; e->fuse_expire = 0; e->pending_sync = true;
				}
				if (e->binder_txn_min && time_after_eq(now, e->binder_txn_expire)) {
					e->binder_txn_min = 0; e->binder_txn_expire = 0; e->pending_sync = true;
					binder_active_clear(e->tid);
					atomic64_inc(&stat_binder_txn_decayed);
				}
				if (e->game_boost > 0 && e->game_expire && time_after_eq(now, e->game_expire)) {
					e->game_boost = 0; e->game_expire = 0; e->pending_sync = true;
				}

				if (e->pending_sync) {
					u32 nmin = compute_uclamp_min_locked(e, now);
					u32 base_orig = e->orig_user_defined ? e->orig_umin : 0;
					u32 want = (nmin > 0) ? max_t(u32, nmin, base_orig) : base_orig;
					bool rest = (nmin == 0);

					if (e->boosted && (rest || want != e->applied_min)) {
						if (n_apply < SWEEP_BATCH) {
							e->seq++;
							batch[n_apply].tid = e->tid;
							batch[n_apply].start_boottime = e->start_boottime;
							batch[n_apply].target_umin = want;
							batch[n_apply].seq = e->seq;
							batch[n_apply].is_restore = rest;
							batch[n_apply].track_commit = true;
							n_apply++;
						} else {
							/* Keep pending_sync=true so next pass picks this up! */
							more = true;
						}
					} else {
						e->pending_sync = false;
						if (entry_is_idle_locked(e) && !e->boosted) {
							if (n_free < SWEEP_BATCH) {
								hash_del(&e->node);
								atomic_dec(&tracked_cnt);
								free_batch[n_free++] = e;
								continue;
							} else {
								more = true;
							}
						}
					}
				}

				if (e->fb_min && e->fb_expire && (!has_next || time_before(e->fb_expire, next_exp))) {
					next_exp = e->fb_expire; has_next = true;
				}
				if (e->fuse_min && e->fuse_expire && (!has_next || time_before(e->fuse_expire, next_exp))) {
					next_exp = e->fuse_expire; has_next = true;
				}
				if (e->binder_txn_min && e->binder_txn_expire && (!has_next || time_before(e->binder_txn_expire, next_exp))) {
					next_exp = e->binder_txn_expire; has_next = true;
				}
				if (e->game_boost > 0 && e->game_expire && (!has_next || time_before(e->game_expire, next_exp))) {
					next_exp = e->game_expire; has_next = true;
				}
			}
		}
		if (!more) {
			if (reap_dead)
				last_reap_jiffies = now;
			if (has_next) {
				unsigned long delay = time_after(next_exp, now) ? (next_exp - now) : 1;
				sweep_next_jiffies = next_exp;
				mod_delayed_work(system_wq, &tidal_sweep_work, delay);
			} else {
				sweep_next_jiffies = 0;
			}
		}
		spin_unlock_irqrestore(&tidal_lock, flags);

		for (i = 0; i < n_free; i++)
			kfree(free_batch[i]);
		for (i = 0; i < n_apply; i++)
			execute_restore_item(&batch[i]);
	} while (more);
}

static s32 get_tid_field(pid_t tid, int field)
{
	unsigned long flags;
	struct tidal_entry *e;
	s32 val = 0;
	spin_lock_irqsave(&tidal_lock, flags);
	hash_for_each_possible(tidal_ht, e, node, tid) {
		if (e->tid == tid) {
			if (field == TIDAL_F_UX) val = e->ux_state;
			else if (field == TIDAL_F_IM) val = e->im_flag;
			else if (field == TIDAL_F_BINDER) val = e->binder_ux;
			else if (field == TIDAL_F_QOS) val = e->qos_level;
			else if (field == TIDAL_F_GAME) val = e->game_boost;
			break;
		}
	}
	spin_unlock_irqrestore(&tidal_lock, flags);
	return val;
}

/* ===== v11-s231: Strict UX predicate (RT or uclamp_min >= 300; never generic nice < 0) ===== */
static inline bool task_is_ux_fast(struct task_struct *p)
{
	if (!p)
		return false;
	if (rt_task(p))
		return true;
#ifdef CONFIG_UCLAMP_TASK
	if (p->uclamp_req[UCLAMP_MIN].value >= 300)
		return true;
#endif
	return false;
}

/* Foreground UX UI caller check for Binder propagation (exclude high-freq RT daemon IPC churn) */
static inline bool task_is_fg_ux_for_binder(struct task_struct *p)
{
	if (!p || rt_task(p))
		return false;
#ifdef CONFIG_UCLAMP_TASK
	if (p->uclamp_req[UCLAMP_MIN].value >= 360)
		return true;
#endif
	return false;
}

/* ===== s227: FUSE UX Priority Propagation via android_vh_fuse_request_* ===== */
struct fuse_ux_slot {
	const void *req;
	unsigned long stamp;
};

static struct fuse_ux_slot fuse_ux_reqs[FUSE_REQ_SLOTS];
static pid_t fuse_boost_ring[FUSE_BOOST_RING];
static unsigned int fuse_ring_cnt;
static DEFINE_SPINLOCK(fuse_ux_lock);

static void fuse_boost_work_fn(struct work_struct *w)
{
	pid_t local_tids[FUSE_BOOST_RING];
	unsigned int n, i;
	unsigned long flags;

	spin_lock_irqsave(&fuse_ux_lock, flags);
	n = fuse_ring_cnt;
	if (n > FUSE_BOOST_RING)
		n = FUSE_BOOST_RING;
	for (i = 0; i < n; i++)
		local_tids[i] = fuse_boost_ring[i];
	fuse_ring_cnt = 0;
	spin_unlock_irqrestore(&fuse_ux_lock, flags);

	for (i = 0; i < n; i++) {
		if (local_tids[i] > 0) {
			trigger_timed_boost(local_tids[i], BOOST_SRC_FUSE, 384, 80);
			atomic64_inc(&stat_fuse_boost);
		}
	}
}
static DECLARE_WORK(fuse_boost_work, fuse_boost_work_fn);

static inline bool current_is_ux_for_fuse(void)
{
	return task_is_ux_fast(current);
}

static void fuse_send_ext_hook(void *data, struct fuse_req *req, struct wait_queue_head *wq_head)
{
	unsigned long flags, now;
	int i, free_idx = -1, oldest_idx = 0;

	if (!fuse_prio_enabled || !req)
		return;
	if (!current_is_ux_for_fuse())
		return;

	now = jiffies;
	spin_lock_irqsave(&fuse_ux_lock, flags);
	for (i = 0; i < FUSE_REQ_SLOTS; i++) {
		if (fuse_ux_reqs[i].req == (const void *)req) {
			fuse_ux_reqs[i].stamp = now;
			spin_unlock_irqrestore(&fuse_ux_lock, flags);
			return;
		}
		if (!fuse_ux_reqs[i].req || time_after(now, fuse_ux_reqs[i].stamp + 2 * HZ)) {
			if (free_idx < 0)
				free_idx = i;
		}
		if (fuse_ux_reqs[i].req && time_before(fuse_ux_reqs[i].stamp, fuse_ux_reqs[oldest_idx].stamp))
			oldest_idx = i;
	}
	i = (free_idx >= 0) ? free_idx : oldest_idx;
	fuse_ux_reqs[i].req = (const void *)req;
	fuse_ux_reqs[i].stamp = now;
	spin_unlock_irqrestore(&fuse_ux_lock, flags);
	atomic64_inc(&stat_fuse_ux_req);
}

static void fuse_fetch_hook(void *data, struct fuse_req *req, struct task_struct *self)
{
	unsigned long flags;
	int i;
	bool hit = false, queued = false;
	pid_t dtid;

	if (!fuse_prio_enabled || !req || !self)
		return;
	dtid = self->pid;
	if (dtid <= 0)
		return;

	spin_lock_irqsave(&fuse_ux_lock, flags);
	for (i = 0; i < FUSE_REQ_SLOTS; i++) {
		if (fuse_ux_reqs[i].req == (const void *)req) {
			fuse_ux_reqs[i].req = NULL;
			fuse_ux_reqs[i].stamp = 0;
			hit = true;
			break;
		}
	}
	if (hit) {
		bool dup = false;
		unsigned int k;
		for (k = 0; k < fuse_ring_cnt; k++) {
			if (fuse_boost_ring[k] == dtid) { dup = true; break; }
		}
		if (!dup && fuse_ring_cnt < FUSE_BOOST_RING) {
			fuse_boost_ring[fuse_ring_cnt++] = dtid;
			queued = true;
		}
	}
	spin_unlock_irqrestore(&fuse_ux_lock, flags);

	if (queued)
		queue_work(system_highpri_wq, &fuse_boost_work);
}

static void fuse_end_ext_hook(void *data, struct fuse_req *req, struct task_struct *self)
{
	unsigned long flags;
	int i;

	if (!req)
		return;
	spin_lock_irqsave(&fuse_ux_lock, flags);
	for (i = 0; i < FUSE_REQ_SLOTS; i++) {
		if (fuse_ux_reqs[i].req == (const void *)req) {
			fuse_ux_reqs[i].req = NULL;
			fuse_ux_reqs[i].stamp = 0;
			break;
		}
	}
	spin_unlock_irqrestore(&fuse_ux_lock, flags);
	atomic64_inc(&stat_fuse_done);
}

/* ===== v11-s231: Strict UX Sync BIO IOPRIO + Low-Overhead Exact Async Binder UX ===== */
static void bio_check_set_ioprio_hook(void *data, struct bio *bio)
{
	unsigned short cur_prio;
	if (!bio_ioprio_enabled || !bio) return;
	if (!in_task()) return;
	if (!op_is_sync(bio->bi_opf)) return;
	if (current->flags & PF_KTHREAD) return;
	if (!task_is_ux_fast(current)) return;
	cur_prio = bio->bi_ioprio;
	if (IOPRIO_PRIO_CLASS(cur_prio) == IOPRIO_CLASS_RT &&
	    IOPRIO_PRIO_LEVEL(cur_prio) <= 4) {
		atomic64_inc(&stat_bio_ux_skip);
		return;
	}
	bio->bi_ioprio = IOPRIO_PRIO_VALUE(IOPRIO_CLASS_RT, 4);
	atomic64_inc(&stat_bio_ux_boost);
}

struct binder_ux_evt { pid_t tid; u8 is_boost; };
static struct binder_ux_evt binder_ux_ring[BINDER_UX_RING];
static unsigned int binder_ring_cnt;
static DEFINE_SPINLOCK(binder_ux_lock);

static void binder_ux_work_fn(struct work_struct *w)
{
	struct binder_ux_evt local[BINDER_UX_RING];
	unsigned int n, i;
	unsigned long flags;
	spin_lock_irqsave(&binder_ux_lock, flags);
	n = min_t(unsigned int, binder_ring_cnt, BINDER_UX_RING);
	for (i = 0; i < n; i++) local[i] = binder_ux_ring[i];
	binder_ring_cnt = 0;
	spin_unlock_irqrestore(&binder_ux_lock, flags);
	for (i = 0; i < n; i++) {
		if (local[i].tid <= 0) continue;
		if (local[i].is_boost) {
			if (READ_ONCE(binder_prio_enabled)) {
				trigger_timed_boost(local[i].tid, BOOST_SRC_BINDER, 384, 200);
				atomic64_inc(&stat_binder_txn_boost);
			} else {
				binder_active_clear(local[i].tid);
			}
		} else {
			commit_task_boost(local[i].tid, 1, BOOST_SRC_BINDER, 0, 0);
			atomic64_inc(&stat_binder_txn_restore);
		}
	}
}
static DECLARE_WORK(binder_ux_work, binder_ux_work_fn);

static bool binder_ux_enqueue(pid_t tid, u8 is_boost)
{
	unsigned long flags;
	bool accepted = false, queued = false;
	unsigned int i;
	if (tid <= 0) return false;
	spin_lock_irqsave(&binder_ux_lock, flags);
	for (i = 0; i < binder_ring_cnt; i++) {
		if (binder_ux_ring[i].tid == tid) {
			if (!is_boost && binder_ux_ring[i].is_boost) {
				binder_ux_ring[i].tid = 0;
				binder_ux_ring[i].is_boost = 0;
				atomic64_inc(&stat_binder_txn_cancel);
			} else {
				binder_ux_ring[i].is_boost = is_boost;
			}
			accepted = true;
			spin_unlock_irqrestore(&binder_ux_lock, flags);
			return accepted;
		}
	}
	if (binder_ring_cnt < BINDER_UX_RING) {
		binder_ux_ring[binder_ring_cnt].tid = tid;
		binder_ux_ring[binder_ring_cnt].is_boost = is_boost;
		binder_ring_cnt++;
		accepted = true;
		queued = true;
	}
	spin_unlock_irqrestore(&binder_ux_lock, flags);
	if (queued) queue_work(system_highpri_wq, &binder_ux_work);
	return accepted;
}

static void binder_sync_txn_recvd_hook(void *data, struct task_struct *tsk, struct task_struct *from)
{
	if (!binder_prio_enabled || !tsk || !from || tsk == from) return;
	if (tsk->tgid == from->tgid) return;
	if ((tsk->flags & PF_KTHREAD) || rt_task(tsk)) return;
	if (!task_is_fg_ux_for_binder(from)) return;
#ifdef CONFIG_UCLAMP_TASK
	if (tsk->uclamp_req[UCLAMP_MIN].value >= 300) return;
#endif
	if (!binder_active_mark(tsk->pid))
		return;
	if (!binder_ux_enqueue(tsk->pid, 1))
		binder_active_clear(tsk->pid);
}

static void binder_restore_prio_hook(void *data, struct binder_transaction *t, struct task_struct *task)
{
	if (!task || atomic_read(&binder_active_cnt) == 0) return;
	if (!binder_active_clear(task->pid)) return;
	binder_ux_enqueue(task->pid, 0);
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
		update_tid_state(req.tid > 0 ? req.tid : req.pid, TIDAL_F_UX, req.state);
		return 0;
	}
	if (cmd == 0x80082700) {
		struct ux_read_req req;
		if (copy_from_user(&req, (void __user *)arg, sizeof(req)))
			return -EFAULT;
		atomic64_inc(&stat_ux_get);
		return get_tid_field(req.tid > 0 ? req.tid : req.pid, TIDAL_F_UX);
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
		update_tid_state(a, TIDAL_F_UX, b);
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
		update_tid_state(pid, TIDAL_F_IM, flag);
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
		update_tid_state(req.tid, TIDAL_F_BINDER, req.flag);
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
		update_tid_state(tid, TIDAL_F_BINDER, flag);
	}
	return cnt;
}
static const struct proc_ops binder_ux_ops = {
	.proc_ioctl = binder_ux_ioctl, .proc_compat_ioctl = binder_ux_ioctl,
	.proc_write = binder_ux_write, .proc_read = zero_read,
};

/* 4. FrameBoost (ctrl, sys_ctrl, async_perf_ctrl) -> unified timed boost + short GPU QoS guard */
struct ofb_ctrl_data {
	s32 pid; s32 tid; s32 h_pid; s32 level;
	s32 stage; s32 pad0; s64 vsync_ns;
	s32 state; s32 pad1; s32 m_id; s32 pad2;
};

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
		trigger_timed_boost(d.pid > 0 ? d.pid : current->pid, BOOST_SRC_FB, 512, 100);
		trigger_gpu_boost();
		break;
	case 0xc030de02:
		if (d.tid > 0 || d.pid > 0)
			trigger_timed_boost(d.tid > 0 ? d.tid : d.pid, BOOST_SRC_FB, 480, 120);
		trigger_gpu_boost_throttled();
		break;
	case 0xc030de05:
		trigger_timed_boost(d.pid > 0 ? d.pid : current->pid, BOOST_SRC_FB, 480, 80);
		trigger_gpu_boost();
		break;
	case 0xc030fb07:
		atomic64_inc(&stat_fb_fling);
		trigger_timed_boost(d.h_pid > 0 ? d.h_pid : current->pid, BOOST_SRC_FB, 540, 160);
		trigger_gpu_boost();
		break;
	case 0xc030fb05:
	case 0xc030fb06:
	case 0xc030fb04:
		atomic64_inc(&stat_fb_launch);
		trigger_timed_boost(d.h_pid > 0 ? d.h_pid : current->pid, BOOST_SRC_FB, 640, 300);
		trigger_gpu_boost();
		break;
	}
	return 0;
}
static const struct proc_ops fb_ctrl_ops = {
	.proc_ioctl = fb_ioctl, .proc_compat_ioctl = fb_ioctl, .proc_read = zero_read,
};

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
		if (cmd == 0x41087101) update_tid_state(r.id_or_cnt, TIDAL_F_QOS, r.level);
		else if (cmd == 0x41087102) update_tid_state(r.id_or_cnt & 0x00ffffff, TIDAL_F_QOS, r.level);
		else {
			n = clamp(r.id_or_cnt, 0, 64);
			for (i = 0; i < n; i++) update_tid_state(r.tids[i], TIDAL_F_QOS, r.level);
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
	seq_printf(m, "oplus_tidal_bridge active=1 fb_enabled=%d fuse_prio=%d tracked=%d dead_reaped=%lld evicted=%lld restored=%lld stale_skip=%lld\n",
		fb_enabled, fuse_prio_enabled, atomic_read(&tracked_cnt),
		atomic64_read(&stat_dead_reaped), atomic64_read(&stat_evicted),
		atomic64_read(&stat_restored), atomic64_read(&stat_stale_skip));
	seq_printf(m, "ux_set=%lld ux_get=%lld im_set=%lld binder_ux=%lld qos_set=%lld\n",
		atomic64_read(&stat_ux_set), atomic64_read(&stat_ux_get), atomic64_read(&stat_im_set),
		atomic64_read(&stat_binder_ux), atomic64_read(&stat_qos_set));
	seq_printf(m, "fb_ioctl=%lld fb_missed=%lld fb_fling=%lld fb_launch=%lld uclamp_ok=%lld uclamp_err=%lld\n",
		atomic64_read(&stat_fb_ioctl), atomic64_read(&stat_fb_missed), atomic64_read(&stat_fb_fling),
		atomic64_read(&stat_fb_launch), atomic64_read(&stat_uclamp_ok), atomic64_read(&stat_uclamp_err));
	seq_printf(m, "fb_decayed=%lld fb_unk=%lld last_unk=0x%08x fuse_ux_req=%lld fuse_boost=%lld fuse_done=%lld\n",
		atomic64_read(&stat_fb_decayed), atomic64_read(&stat_fb_unk), (unsigned int)atomic_read(&last_fb_unk_cmd),
		atomic64_read(&stat_fuse_ux_req), atomic64_read(&stat_fuse_boost), atomic64_read(&stat_fuse_done));
	seq_printf(m, "bio_prio=%d bio_boost=%lld bio_skip=%lld binder_prio=%d binder_active=%d binder_boost=%lld binder_restore=%lld binder_cancel=%lld binder_decayed=%lld\n",
		bio_ioprio_enabled, atomic64_read(&stat_bio_ux_boost), atomic64_read(&stat_bio_ux_skip),
		binder_prio_enabled, atomic_read(&binder_active_cnt),
		atomic64_read(&stat_binder_txn_boost), atomic64_read(&stat_binder_txn_restore),
		atomic64_read(&stat_binder_txn_cancel), atomic64_read(&stat_binder_txn_decayed));
	seq_printf(m, "gpu_boost=%d gpu_ready=%d gpu_khz=%d gpu_boost_cnt=%lld gpu_extend_cnt=%lld gpu_unboost_cnt=%lld\n",
		gpu_boost_enabled, gpu_qos_ready ? 1 : 0, gpu_boost_khz,
		atomic64_read(&stat_gpu_boost), atomic64_read(&stat_gpu_extend), atomic64_read(&stat_gpu_unboost));
	seq_printf(m, "game_opt_ioctl=%lld game_render=%lld game_gamt=%lld game_pid=%d render_tid=%d version=v11-s231\n",
		atomic64_read(&stat_gopt), atomic64_read(&stat_game_render), atomic64_read(&stat_game_gamt),
		game_pid, game_render_tid);
	return 0;
}
static int info_open(struct inode *inode, struct file *file) { return single_open(file, info_show, NULL); }
static const struct proc_ops info_ops = {
	.proc_open = info_open, .proc_read = seq_read, .proc_lseek = seq_lseek, .proc_release = single_release,
};

static struct proc_dir_entry *d_sched, *d_sa, *d_aud, *d_binder, *d_fb, *d_fba, *d_qos, *d_gopt, *d_gfs, *d_osv, *d_omem;
static struct ctl_table_header *fbg_hdr;
#include "oplus_hybridswap_memcg.h"

static struct ctl_table fbg_tbl[] = {
	{ .procname = "frame_boost_enabled", .data = &fb_enabled, .maxlen = sizeof(int), .mode = 0666, .proc_handler = proc_dointvec },
	{ .procname = "fuse_prio_enabled", .data = &fuse_prio_enabled, .maxlen = sizeof(int), .mode = 0666, .proc_handler = proc_dointvec },
	{ .procname = "bio_ioprio_enabled", .data = &bio_ioprio_enabled, .maxlen = sizeof(int), .mode = 0666, .proc_handler = proc_dointvec },
	{ .procname = "binder_prio_enabled", .data = &binder_prio_enabled, .maxlen = sizeof(int), .mode = 0666, .proc_handler = proc_dointvec },
	{ .procname = "gpu_boost_enabled", .data = &gpu_boost_enabled, .maxlen = sizeof(int), .mode = 0666, .proc_handler = gpu_boost_sysctl_handler },
	{ .procname = "gpu_boost_khz", .data = &gpu_boost_khz, .maxlen = sizeof(int), .mode = 0666, .proc_handler = gpu_boost_sysctl_handler },
	{}
};

static int __init oplus_tidal_init(void)
{
	last_reap_jiffies = jiffies;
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

	register_trace_android_vh_fuse_request_send_ext(fuse_send_ext_hook, NULL);
	register_trace_android_vh_fuse_request_fetch(fuse_fetch_hook, NULL);
	register_trace_android_vh_fuse_request_end_ext(fuse_end_ext_hook, NULL);
	register_trace_android_vh_check_set_ioprio(bio_check_set_ioprio_hook, NULL);
	register_trace_android_vh_sync_txn_recvd(binder_sync_txn_recvd_hook, NULL);
	register_trace_android_vh_binder_restore_priority(binder_restore_prio_hook, NULL);

	pr_info("oplus_tidal_bridge: v11-s231 initialized (linearized seq uclamp sync + zero-drop sweep + GPU QoS guard)\n");
	return 0;
}

static void __exit oplus_tidal_exit(void)
{
	struct tidal_entry *e;
	struct hlist_node *tmp;
	int bkt;

	unregister_trace_android_vh_fuse_request_send_ext(fuse_send_ext_hook, NULL);
	unregister_trace_android_vh_fuse_request_fetch(fuse_fetch_hook, NULL);
	unregister_trace_android_vh_binder_restore_priority(binder_restore_prio_hook, NULL);
	unregister_trace_android_vh_sync_txn_recvd(binder_sync_txn_recvd_hook, NULL);
	unregister_trace_android_vh_check_set_ioprio(bio_check_set_ioprio_hook, NULL);
	unregister_trace_android_vh_fuse_request_end_ext(fuse_end_ext_hook, NULL);
	tracepoint_synchronize_unregister();

	cancel_work_sync(&gpu_boost_work);
	cancel_delayed_work_sync(&gpu_unboost_work);
	mutex_lock(&gpu_qos_mutex);
	if (gpu_qos_ready) {
		dev_pm_qos_remove_request(&gpu_qos_req);
		gpu_qos_ready = false;
		gpu_qos_boosted = false;
		gpu_qos_applied_khz = 0;
	}
	mutex_unlock(&gpu_qos_mutex);

	cancel_work_sync(&binder_ux_work);
	cancel_work_sync(&fuse_boost_work);
	cancel_delayed_work_sync(&tidal_sweep_work);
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
