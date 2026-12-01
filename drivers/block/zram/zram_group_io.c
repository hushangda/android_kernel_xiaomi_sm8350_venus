// SPDX-License-Identifier: GPL-2.0-only
/*
 * Xiaomi MIMD/MCTRL per-memcg bridge to the native ZRAM writeback engine.
 *
 * This file is included by zram_drv.c so it can use the driver's private
 * slot locks, writeback bitmap, prefetch cache and post-processing pipeline.
 * All physical I/O and block allocation remain in the native ZRAM code.
 */
#define MI_ZRAM_IDLE_AGE_SECONDS 60

static bool zram_group_slot_matches(struct zram *zram, unsigned long index,
                                    struct mem_cgroup *memcg)
{
    struct mem_cgroup *owner = zram->table[index].memcg;

    return owner && mem_cgroup_is_descendant(owner, memcg);
}

static u64 zram_group_percent(u64 total, u32 ratio)
{
    return total / 100 * ratio + total % 100 * ratio / 100;
}

static bool zram_group_ratio_allows(struct mem_cgroup *memcg, u32 old_bytes,
                                    u64 selected_comp, u64 selected_wb,
                                    u32 ratio)
{
    struct mi_memcg_stats stats;
    u64 projected_comp, projected_wb, total;

    if (ratio >= 100)
        return true;
    if (!ratio)
        return false;

    mi_memcg_stats(memcg, &stats);
    if (stats.compressed_bytes < selected_comp ||
        stats.compressed_bytes - selected_comp < old_bytes)
        return false;
    if (stats.writeback_bytes > U64_MAX - selected_wb ||
        stats.writeback_bytes + selected_wb > U64_MAX - PAGE_SIZE)
        return false;

    projected_comp = stats.compressed_bytes - selected_comp - old_bytes;
    projected_wb = stats.writeback_bytes + selected_wb + PAGE_SIZE;
    if (projected_comp > U64_MAX - projected_wb)
        return false;
    total = projected_comp + projected_wb;

    return projected_wb <= zram_group_percent(total, ratio);
}

/*
 * Select only slots owned by this memcg (or its descendants). Writeback
 * candidates must have been untouched for at least 60 seconds; this uses the
 * normal ZRAM access-time tracker and does not mark freshly accessed pages
 * idle just to force a write.
 */
static int zram_group_scan_slots(struct zram *zram, struct mem_cgroup *memcg,
                                 u64 bytes, bool write, u32 ratio,
                                 struct zram_pp_ctl *ctl,
                                 bool (*cancelled)(void *), void *context)
{
    unsigned long index, nr_pages = zram->disksize >> PAGE_SHIFT;
    u64 selected = 0, selected_comp = 0, selected_wb = 0;
    u64 now = ktime_get_boottime_seconds();
    time64_t cutoff;
    int ret = 0;

    if (!bytes)
        return 0;

#ifndef CONFIG_ZRAM_TRACK_ENTRY_ACTIME
    if (write)
        return -EOPNOTSUPP;
#endif

    if (write) {
        /* Do not mark every page idle during the first minute after boot. */
        if (now <= MI_ZRAM_IDLE_AGE_SECONDS)
            return 0;
        cutoff = now - MI_ZRAM_IDLE_AGE_SECONDS;
        mark_idle(zram, cutoff);
    }

    for (index = 0; index < nr_pages && selected < bytes; index++) {
        u32 size;
        bool eligible;

        /* Sparse ownership scans can skip millions of slots. */
        if (!(index & 1023))
            cond_resched();
        if (cancelled && cancelled(context)) {
            ret = -EINTR;
            break;
        }

        slot_lock(zram, index);
        eligible = slot_allocated(zram, index) &&
                   !test_slot_flag(zram, index, ZRAM_PP_SLOT) &&
                   zram_group_slot_matches(zram, index, memcg);

        if (write) {
            eligible = eligible &&
                       !test_slot_flag(zram, index, ZRAM_WB) &&
                       !test_slot_flag(zram, index, ZRAM_SAME) &&
                       zram_anno_writeback_allowed(zram, index, false) &&
                       test_slot_flag(zram, index, ZRAM_IDLE);
            if (!eligible) {
                slot_unlock(zram, index);
                continue;
            }

            size = get_slot_size(zram, index);
            if (!zram_group_ratio_allows(memcg, size, selected_comp,
                                         selected_wb, ratio)) {
                slot_unlock(zram, index);
                continue;
            }
            if (!place_pp_slot(zram, ctl, index)) {
                slot_unlock(zram, index);
                ret = -ENOMEM;
                break;
            }
            selected_comp += size;
            selected_wb += PAGE_SIZE;
            selected += PAGE_SIZE;
        } else {
            eligible = eligible && test_slot_flag(zram, index, ZRAM_WB);
            if (!eligible) {
                slot_unlock(zram, index);
                continue;
            }
            if (!place_pp_slot(zram, ctl, index)) {
                slot_unlock(zram, index);
                ret = -ENOMEM;
                break;
            }
            selected += PAGE_SIZE;
        }
        slot_unlock(zram, index);
        cond_resched();
    }

    return ret;
}

u64 mi_zram_quota_read(void)
{
    struct zram *zram;
    unsigned long flags;
    u64 bytes = 0;

    mutex_lock(&zram_index_mutex);
    zram = idr_find(&zram_index_idr, 0);
    if (zram) {
        down_read(&zram->init_lock);
        spin_lock_irqsave(&zram->wb_limit_lock, flags);
        if (zram->wb_limit_enable)
            bytes = min_t(u64, zram->bd_wb_limit, U64_MAX >> 12) << 12;
        spin_unlock_irqrestore(&zram->wb_limit_lock, flags);
        up_read(&zram->init_lock);
    }
    mutex_unlock(&zram_index_mutex);
    return bytes;
}
EXPORT_SYMBOL_GPL(mi_zram_quota_read);

int mi_zram_quota_write(u64 bytes)
{
    struct zram *zram;
    unsigned long flags;
    u64 units;
    int ret = -ENODEV;

    if (bytes & (PAGE_SIZE - 1))
        return -EINVAL;
    units = bytes >> 12;
    units = rounddown(units, (u64)PAGE_SIZE >> 12);

    mutex_lock(&zram_index_mutex);
    zram = idr_find(&zram_index_idr, 0);
    if (zram) {
        down_write(&zram->init_lock);
        spin_lock_irqsave(&zram->wb_limit_lock, flags);
        zram->bd_wb_limit = units;
        zram->wb_limit_enable = true;
        spin_unlock_irqrestore(&zram->wb_limit_lock, flags);
        up_write(&zram->init_lock);
        ret = 0;
    }
    mutex_unlock(&zram_index_mutex);
    return ret;
}
EXPORT_SYMBOL_GPL(mi_zram_quota_write);

int mi_zram_group_io(struct mem_cgroup *memcg, u64 bytes, bool write,
                     u64 *done, u32 ratio,
                     bool (*cancelled)(void *), void *context)
{
    struct zram *zram;
    int id, ret = 0;
    bool found = false, busy = false;

    if (!memcg || !done || ratio > 100)
        return -EINVAL;
    *done = 0;
    if (!bytes)
        return 0;

    mutex_lock(&zram_index_mutex);
    idr_for_each_entry(&zram_index_idr, zram, id) {
        struct zram_pp_ctl *pp_ctl = NULL;
        struct zram_wb_ctl *wb_ctl = NULL;
        u64 processed = 0;

        if (*done >= bytes)
            break;
        if (cancelled && cancelled(context)) {
            ret = -EINTR;
            break;
        }
        down_read(&zram->init_lock);
        if (!init_done(zram) || !zram->group_enabled ||
            !zram->backing_dev || !zram->bdev)
            goto next_device;
        found = true;

        /* A memcg can own slots on more than one swap device. A busy
         * device must not prevent an independent device from progressing.
         */
        if (atomic_xchg(&zram->pp_in_progress, 1)) {
            busy = true;
            goto next_device;
        }

        pp_ctl = init_pp_ctl();
        if (!pp_ctl) {
            ret = -ENOMEM;
            goto finish_device;
        }

        if (write) {
            wb_ctl = init_wb_ctl(zram);
            if (!wb_ctl) {
                ret = -ENOMEM;
                goto finish_device;
            }
        }

        ret = zram_group_scan_slots(zram, memcg, bytes - *done, write,
                                    ratio, pp_ctl, cancelled, context);
        if (ret)
            goto finish_device;

        if (cancelled && cancelled(context)) {
            ret = -EINTR;
            goto finish_device;
        }

        if (write) {
            ret = zram_writeback_slots(zram, pp_ctl, wb_ctl,
                                       cancelled, context);
            processed = wb_ctl->processed_bytes;
        } else {
            ret = zram_prefetch_slots(zram, pp_ctl, &processed,
                                      cancelled, context);
        }

finish_device:
        release_pp_ctl(zram, pp_ctl);
        release_wb_ctl(wb_ctl);
        atomic_set(&zram->pp_in_progress, 0);
        *done += processed;
next_device:
        up_read(&zram->init_lock);
        if (ret)
            break;
    }
    mutex_unlock(&zram_index_mutex);

    if (ret)
        return ret;
    if (!found)
        return -ENODEV;
    /* Report contention when some of the requested bytes are still
     * outstanding; successful transfers remain accounted in *done.
     */
    return busy && *done < bytes ? -EAGAIN : 0;
}
EXPORT_SYMBOL_GPL(mi_zram_group_io);
