/*
 * Copyright (C) 2017 Google.
 *
 * This file is released under the GPLv2.
 *
 * Based on drivers/md/dm-verity-chromeos.c
 */

#include <linux/device-mapper.h>
#include <linux/module.h>
#include <linux/file.h>
#include "dm-verity.h"

#define DM_MSG_PREFIX "verity-avb"

/* Set via module parameters. */
static char avb_vbmeta_device[64];
static char avb_invalidate_on_error[4];

struct avb_io {
	struct completion done;
	refcount_t refs;
	struct page *page;
	struct file *file;
	blk_status_t status;
};

static void avb_io_put(struct avb_io *io)
{
	if (refcount_dec_and_test(&io->refs)) {
		put_page(io->page);
		fput(io->file);
		kfree(io);
	}
}

static void avb_end_io(struct bio *bio)
{
	struct avb_io *io = bio->bi_private;

	io->status = bio->bi_status;
	complete(&io->done);
	bio_put(bio);
	avb_io_put(io);
}

static int avb_transfer(struct file *file, struct page *page, sector_t sector,
			unsigned int bytes, blk_opf_t op)
{
	struct block_device *bdev = file_bdev(file);
	struct avb_io *io;
	struct bio *bio;
	int ret;

	io = kzalloc(sizeof(*io), GFP_NOIO);
	if (!io)
		return -ENOMEM;
	bio = bio_alloc(bdev, 1, op | REQ_SYNC, GFP_NOIO);
	if (!bio) {
		kfree(io);
		return -ENOMEM;
	}
	if (bio_add_page(bio, page, bytes, 0) != bytes) {
		bio_put(bio);
		kfree(io);
		return -EIO;
	}
	/* Completion may run after the bounded reboot-path wait expires. */
	init_completion(&io->done);
	refcount_set(&io->refs, 2);
	io->file = get_file(file);
	get_page(page);
	io->page = page;
	bio->bi_private = io;
	bio->bi_end_io = avb_end_io;
	bio->bi_iter.bi_sector = sector;
	submit_bio(bio);
	if (wait_for_completion_timeout(&io->done, msecs_to_jiffies(2000)))
		ret = blk_status_to_errno(io->status);
	else
		ret = -ETIMEDOUT;
	avb_io_put(io);
	return ret;
}

static int invalidate_vbmeta(dev_t dev)
{
	struct file *file __free(fput) = bdev_file_open_by_dev(dev,
			BLK_OPEN_READ | BLK_OPEN_WRITE, invalidate_vbmeta, NULL);
	struct block_device *bdev;
	struct page *page;
	unsigned int bytes, offset = 0;
	sector_t sector = 0, sectors;
	int ret;

	if (IS_ERR(file))
		return PTR_ERR(file);
	bdev = file_bdev(file);
	bytes = bdev_logical_block_size(bdev);
	sectors = bdev_nr_sectors(bdev);
	if (bytes < SECTOR_SIZE || bytes > PAGE_SIZE ||
	    sectors < bytes >> SECTOR_SHIFT)
		return -EINVAL;
	page = alloc_page(GFP_NOIO);
	if (!page)
		return -ENOMEM;
	ret = avb_transfer(file, page, sector, bytes, REQ_OP_READ);
	if (ret)
		goto out;
	if (memcmp(page_address(page), "AVB0", 4)) {
		/* The AVB footer starts 64 bytes from the end of the device. */
		sector = sectors - (bytes >> SECTOR_SHIFT);
		offset = bytes - 64;
		ret = avb_transfer(file, page, sector, bytes, REQ_OP_READ);
		if (ret)
			goto out;
		if (memcmp(page_address(page) + offset, "AVBf", 4)) {
			ret = -EINVAL;
			goto out;
		}
	}
	memcpy(page_address(page) + offset, "AVE0", 4);
	ret = avb_transfer(file, page, sector, bytes, REQ_OP_WRITE | REQ_FUA);
out:
	put_page(page);
	return ret;
}

void dm_verity_avb_error_handler(void)
{
	dev_t dev;
	int ret;

	if (strcmp(avb_invalidate_on_error, "yes"))
		return;
	if (!avb_vbmeta_device[0]) {
		DMERR("AVB device missing from boot parameters");
		return;
	}
	ret = blk_lookup_partition_spec(avb_vbmeta_device, &dev);
	if (ret && avb_vbmeta_device[0] == '/')
		ret = lookup_bdev(avb_vbmeta_device, &dev);
	if (!ret)
		ret = invalidate_vbmeta(dev);
	if (ret)
		DMERR("AVB invalidation failed for %s: %d", avb_vbmeta_device, ret);
}

/* Declare parameter with no module prefix */
#undef MODULE_PARAM_PREFIX
#define MODULE_PARAM_PREFIX	"androidboot.vbmeta."
module_param_string(device, avb_vbmeta_device, sizeof(avb_vbmeta_device), 0);
module_param_string(invalidate_on_error, avb_invalidate_on_error,
		    sizeof(avb_invalidate_on_error), 0);
