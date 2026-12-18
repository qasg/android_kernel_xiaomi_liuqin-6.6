#ifdef CONFIG_ZRAM_WRITEBACK
static void zram_hs_mark_idle_batch(struct zram *zram, unsigned long max_mark)
{
	unsigned long nr_pages = zram->disksize >> PAGE_SHIFT, idx, m = 0;
	for (idx = 0; idx < nr_pages && m < max_mark; idx++) {
		zram_slot_lock(zram, idx);
		if (zram_allocated(zram, idx) && !zram_test_flag(zram, idx, ZRAM_WB) &&
		    !zram_test_flag(zram, idx, ZRAM_SAME) && !zram_test_flag(zram, idx, ZRAM_UNDER_WB) &&
		    !zram_test_flag(zram, idx, ZRAM_IDLE)) {
			zram_set_flag(zram, idx, ZRAM_IDLE);
			m++;
		}
		zram_slot_unlock(zram, idx);
		if ((idx & 0x3ff) == 0) cond_resched();
	}
	zram->hs_idle_marked += m;
}
static unsigned long zram_hs_wb_batch(struct zram *zram, unsigned long max_wb)
{
	unsigned long nr_pages = zram->disksize >> PAGE_SHIFT, idx, done = 0, blk_idx = 0;
	struct bio bio; struct bio_vec bv;
	struct page *page = alloc_page(GFP_KERNEL);
	if (!page) return 0;
	for (idx = 0; idx < nr_pages && done < max_wb; idx++) {
		if (!atomic_read(&zram->hs_enable) || atomic_read(&zram->hs_dev_life) ||
		    atomic_read(&zram->hs_swapd_pause)) break;
		spin_lock(&zram->wb_limit_lock);
		if (zram->wb_limit_enable && !zram->bd_wb_limit) { spin_unlock(&zram->wb_limit_lock); break; }
		spin_unlock(&zram->wb_limit_lock);
		if (!blk_idx && !(blk_idx = alloc_block_bdev(zram))) break;
		zram_slot_lock(zram, idx);
		if (!zram_allocated(zram, idx) || zram_test_flag(zram, idx, ZRAM_WB) ||
		    zram_test_flag(zram, idx, ZRAM_SAME) || zram_test_flag(zram, idx, ZRAM_UNDER_WB) ||
		    (!zram_test_flag(zram, idx, ZRAM_IDLE) && !zram_test_flag(zram, idx, ZRAM_HUGE))) {
			zram_slot_unlock(zram, idx); continue;
		}
		zram_set_flag(zram, idx, ZRAM_UNDER_WB); zram_set_flag(zram, idx, ZRAM_IDLE);
		zram_slot_unlock(zram, idx);
		if (zram_read_page(zram, page, idx, NULL)) {
			zram_slot_lock(zram, idx);
			zram_clear_flag(zram, idx, ZRAM_UNDER_WB); zram_clear_flag(zram, idx, ZRAM_IDLE);
			zram_slot_unlock(zram, idx); continue;
		}
		bio_init(&bio, zram->bdev, &bv, 1, REQ_OP_WRITE | REQ_SYNC);
		bio.bi_iter.bi_sector = blk_idx * (PAGE_SIZE >> 9);
		__bio_add_page(&bio, page, PAGE_SIZE, 0);
		if (submit_bio_wait(&bio)) {
			zram_slot_lock(zram, idx);
			zram_clear_flag(zram, idx, ZRAM_UNDER_WB); zram_clear_flag(zram, idx, ZRAM_IDLE);
			zram_slot_unlock(zram, idx); continue;
		}
		atomic64_inc(&zram->stats.bd_writes);
		zram_slot_lock(zram, idx);
		if (!zram_allocated(zram, idx) || !zram_test_flag(zram, idx, ZRAM_IDLE)) {
			zram_clear_flag(zram, idx, ZRAM_UNDER_WB); zram_clear_flag(zram, idx, ZRAM_IDLE);
			zram_slot_unlock(zram, idx); continue;
		}
		zram_free_page(zram, idx); zram_clear_flag(zram, idx, ZRAM_UNDER_WB);
		zram_set_flag(zram, idx, ZRAM_WB); zram_set_element(zram, idx, blk_idx);
		blk_idx = 0; atomic64_inc(&zram->stats.pages_stored);
		spin_lock(&zram->wb_limit_lock);
		if (zram->wb_limit_enable && zram->bd_wb_limit > 0) zram->bd_wb_limit -= 1UL << (PAGE_SHIFT - 12);
		spin_unlock(&zram->wb_limit_lock);
		zram_slot_unlock(zram, idx);
		if ((++done & 0x3f) == 0) cond_resched();
	}
	if (blk_idx) free_block_bdev(zram, blk_idx);
	__free_page(page);
	return done;
}

static void hybridswap_work_fn(struct work_struct *work)
{
	struct zram *zram = container_of(to_delayed_work(work), struct zram, hs_work);
	unsigned long avail_mb, compr_mb;
	if (!atomic_read(&zram->hs_enable)) return;
	if (!atomic_read(&zram->hs_dev_life) && !atomic_read(&zram->hs_swapd_pause)) {
		if (down_read_trylock(&zram->init_lock)) {
			if (init_done(zram) && zram->backing_dev) {
				avail_mb = (si_mem_available() << PAGE_SHIFT) >> 20;
				compr_mb = atomic64_read(&zram->stats.compr_data_size) >> 20;
				if (avail_mb < 2048 || compr_mb > 1536) {
					zram->hs_wb_cycles++;
					if ((zram->hs_wb_cycles % 3) == 1)
						zram_hs_mark_idle_batch(zram, 8192);
					zram->hs_wb_pages += zram_hs_wb_batch(zram, 4096);
				}
			}
			up_read(&zram->init_lock);
		}
	}
	if (atomic_read(&zram->hs_enable))
		schedule_delayed_work(&zram->hs_work, msecs_to_jiffies(10000));
}

static ssize_t hybridswap_core_enable_show(struct device *dev, struct device_attribute *a, char *buf)
{ return sysfs_emit(buf, "1\n"); }
static DEVICE_ATTR_RO(hybridswap_core_enable);

static ssize_t hybridswap_enable_show(struct device *dev, struct device_attribute *a, char *buf)
{ return sysfs_emit(buf, "%d\n", atomic_read(&dev_to_zram(dev)->hs_enable)); }
static ssize_t hybridswap_enable_store(struct device *dev, struct device_attribute *a, const char *buf, size_t len)
{
	struct zram *zram = dev_to_zram(dev);
	unsigned long v;
	if (kstrtoul(buf, 0, &v)) return -EINVAL;
	if (v) { atomic_set(&zram->hs_enable, 1); schedule_delayed_work(&zram->hs_work, msecs_to_jiffies(10000)); }
	else { atomic_set(&zram->hs_enable, 0); cancel_delayed_work_sync(&zram->hs_work); }
	return len;
}
static DEVICE_ATTR_RW(hybridswap_enable);

static ssize_t hybridswap_loop_device_show(struct device *dev, struct device_attribute *a, char *buf)
{ return sysfs_emit(buf, "%s\n", dev_to_zram(dev)->hs_loop_dev); }
static ssize_t hybridswap_loop_device_store(struct device *dev, struct device_attribute *a, const char *buf, size_t len)
{
	struct zram *zram = dev_to_zram(dev);
	char *fn = kmalloc(PATH_MAX, GFP_KERNEL);
	struct file *bd = NULL; struct inode *ino; struct block_device *bdev = NULL;
	unsigned long nr_pages, *bm = NULL; int err; size_t sz;
	if (!fn) return -ENOMEM;
	strscpy(fn, buf, PATH_MAX);
	sz = strlen(fn);
	while (sz > 0 && (fn[sz - 1] == '\n' || fn[sz - 1] == ' ')) fn[--sz] = 0;
	if (!sz || !strcmp(fn, "chp")) { strscpy(zram->hs_loop_dev, fn, sizeof(zram->hs_loop_dev)); kfree(fn); return len; }
	down_write(&zram->init_lock);
	if (zram->backing_dev) {
		if (!strcmp(zram->hs_loop_dev, fn)) { up_write(&zram->init_lock); kfree(fn); return len; }
		err = -EBUSY; goto out;
	}
	bd = filp_open_block(fn, O_RDWR | O_LARGEFILE, 0);
	if (IS_ERR(bd)) { err = PTR_ERR(bd); bd = NULL; goto out; }
	ino = bd->f_mapping->host;
	if (!S_ISBLK(ino->i_mode)) { err = -ENOTBLK; goto out; }
	bdev = blkdev_get_by_dev(ino->i_rdev, BLK_OPEN_READ | BLK_OPEN_WRITE, zram, NULL);
	if (IS_ERR(bdev)) { err = PTR_ERR(bdev); bdev = NULL; goto out; }
	nr_pages = i_size_read(ino) >> PAGE_SHIFT;
	if (!nr_pages) { err = -EINVAL; goto out; }
	bm = kvzalloc(BITS_TO_LONGS(nr_pages) * sizeof(long), GFP_KERNEL);
	if (!bm) { err = -ENOMEM; goto out; }
	zram->bdev = bdev; zram->backing_dev = bd; zram->bitmap = bm; zram->nr_pages = nr_pages;
	strscpy(zram->hs_loop_dev, fn, sizeof(zram->hs_loop_dev));
	up_write(&zram->init_lock);
	pr_info("zram: hybridswap attached %s (%lu MB)\n", fn, (nr_pages << PAGE_SHIFT) >> 20);
	kfree(fn); return len;
out:
	kvfree(bm); if (bdev) blkdev_put(bdev, zram); if (bd) filp_close(bd, NULL);
	up_write(&zram->init_lock); kfree(fn); return err;
}
static DEVICE_ATTR_RW(hybridswap_loop_device);

static ssize_t hybridswap_zram_increase_show(struct device *d, struct device_attribute *a, char *b)
{ return sysfs_emit(b, "%llu\n", dev_to_zram(d)->hs_zram_increase_mb); }
static ssize_t hybridswap_zram_increase_store(struct device *d, struct device_attribute *a, const char *b, size_t l)
{ u64 v; if (kstrtou64(b, 0, &v)) return -EINVAL; dev_to_zram(d)->hs_zram_increase_mb = v; return l; }
static DEVICE_ATTR_RW(hybridswap_zram_increase);

static ssize_t hybridswap_loglevel_show(struct device *d, struct device_attribute *a, char *b)
{ return sysfs_emit(b, "%d\n", atomic_read(&dev_to_zram(d)->hs_loglevel)); }
static ssize_t hybridswap_loglevel_store(struct device *d, struct device_attribute *a, const char *b, size_t l)
{ int v; if (kstrtoint(b, 0, &v)) return -EINVAL; atomic_set(&dev_to_zram(d)->hs_loglevel, v); return l; }
static DEVICE_ATTR_RW(hybridswap_loglevel);

static ssize_t hybridswap_dev_life_show(struct device *d, struct device_attribute *a, char *b)
{ return sysfs_emit(b, "%d\n", atomic_read(&dev_to_zram(d)->hs_dev_life)); }
static ssize_t hybridswap_dev_life_store(struct device *d, struct device_attribute *a, const char *b, size_t l)
{ int v; if (kstrtoint(b, 0, &v)) return -EINVAL; atomic_set(&dev_to_zram(d)->hs_dev_life, v ? 1 : 0); return l; }
static DEVICE_ATTR_RW(hybridswap_dev_life);

static ssize_t hybridswap_swapd_pause_show(struct device *d, struct device_attribute *a, char *b)
{ return sysfs_emit(b, "%d\n", atomic_read(&dev_to_zram(d)->hs_swapd_pause)); }
static ssize_t hybridswap_swapd_pause_store(struct device *d, struct device_attribute *a, const char *b, size_t l)
{ int v; if (kstrtoint(b, 0, &v)) return -EINVAL; atomic_set(&dev_to_zram(d)->hs_swapd_pause, v ? 1 : 0); return l; }
static DEVICE_ATTR_RW(hybridswap_swapd_pause);

static ssize_t hybridswap_stat_snap_show(struct device *d, struct device_attribute *a, char *b)
{
	struct zram *z = dev_to_zram(d);
	return sysfs_emit(b, "enable=%d dev=%s inc_mb=%llu bd_cnt=%llu bd_r=%llu bd_w=%llu cyc=%llu wb=%llu idle=%llu\n",
		atomic_read(&z->hs_enable), z->hs_loop_dev, z->hs_zram_increase_mb,
		(u64)atomic64_read(&z->stats.bd_count), (u64)atomic64_read(&z->stats.bd_reads),
		(u64)atomic64_read(&z->stats.bd_writes), z->hs_wb_cycles, z->hs_wb_pages, z->hs_idle_marked);
}
static DEVICE_ATTR_RO(hybridswap_stat_snap);

static ssize_t hybridswap_psi_show(struct device *d, struct device_attribute *a, char *b)
{ return sysfs_emit(b, "some avg10=0.00 avg60=0.00 avg300=0.00 total=0\n"); }
static DEVICE_ATTR_RO(hybridswap_psi);
#endif
