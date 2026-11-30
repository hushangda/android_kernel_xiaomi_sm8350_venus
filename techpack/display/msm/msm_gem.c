/*
 * Copyright (c) 2018-2021, The Linux Foundation. All rights reserved.
 * Copyright (C) 2013 Red Hat
 * Author: Rob Clark <robdclark@gmail.com>
 *
 * This program is free software; you can redistribute it and/or modify it
 * under the terms of the GNU General Public License version 2 as published by
 * the Free Software Foundation.
 *
 * This program is distributed in the hope that it will be useful, but WITHOUT
 * ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or
 * FITNESS FOR A PARTICULAR PURPOSE.  See the GNU General Public License for
 * more details.
 *
 * You should have received a copy of the GNU General Public License along with
 * this program.  If not, see <http://www.gnu.org/licenses/>.
 */

#include <linux/spinlock.h>
#include <linux/shmem_fs.h>
#include <linux/dma-buf.h>
#include <linux/iosys-map.h>
#include <linux/ion.h>
#include <linux/limits.h>

#include "msm_drv.h"
#include "msm_gem.h"
#include "msm_mmu.h"
#include "sde_dbg.h"

static void msm_gem_vunmap_locked(struct drm_gem_object *obj);
static void put_pages(struct drm_gem_object *obj);

static const struct vm_operations_struct msm_gem_vm_ops = {
	.fault = msm_gem_fault,
	.open = drm_gem_vm_open,
	.close = drm_gem_vm_close,
};

static const struct drm_gem_object_funcs msm_gem_object_funcs = {
	.free = msm_gem_free_object,
	.pin = msm_gem_prime_pin,
	.unpin = msm_gem_prime_unpin,
	.get_sg_table = msm_gem_prime_get_sg_table,
	.vmap = msm_gem_prime_vmap,
	.vunmap = msm_gem_prime_vunmap,
	.vm_ops = &msm_gem_vm_ops,
	.mmap = msm_gem_mmap_obj,
};

static void msm_gem_dma_buf_vunmap(struct dma_buf *dmabuf, void *vaddr)
{
	struct iosys_map map = IOSYS_MAP_INIT_VADDR(vaddr);

	dma_buf_vunmap(dmabuf, &map);
}


static dma_addr_t physaddr(struct drm_gem_object *obj)
{
	struct msm_gem_object *msm_obj = to_msm_bo(obj);
	struct msm_drm_private *priv = obj->dev->dev_private;
	return (((dma_addr_t)msm_obj->vram_node->start) << PAGE_SHIFT) +
			priv->vram.paddr;
}

static bool use_pages(struct drm_gem_object *obj)
{
	struct msm_gem_object *msm_obj = to_msm_bo(obj);
	return !msm_obj->vram_node;
}

/* allocate pages from VRAM carveout, used when no IOMMU: */
static struct page **get_pages_vram(struct drm_gem_object *obj, int npages)
{
	struct msm_gem_object *msm_obj = to_msm_bo(obj);
	struct msm_drm_private *priv = obj->dev->dev_private;
	dma_addr_t paddr;
	struct page **p;
	int ret, i;

	p = kvmalloc_array(npages, sizeof(struct page *), GFP_KERNEL);
	if (!p)
		return ERR_PTR(-ENOMEM);

	spin_lock(&priv->vram.lock);
	ret = drm_mm_insert_node(&priv->vram.mm, msm_obj->vram_node, npages);
	spin_unlock(&priv->vram.lock);
	if (ret) {
		kvfree(p);
		return ERR_PTR(ret);
	}

	paddr = physaddr(obj);
	for (i = 0; i < npages; i++) {
		p[i] = phys_to_page(paddr);
		paddr += PAGE_SIZE;
	}

	return p;
}

static struct page **get_pages(struct drm_gem_object *obj)
{
	struct msm_gem_object *msm_obj = to_msm_bo(obj);

	if (obj->import_attach)
		return msm_obj->pages;

	if (!msm_obj->pages) {
		struct drm_device *dev = obj->dev;
		struct page **p;
		int npages = obj->size >> PAGE_SHIFT;

		if (use_pages(obj))
			p = drm_gem_get_pages(obj);
		else
			p = get_pages_vram(obj, npages);

		if (IS_ERR(p)) {
			dev_err(dev->dev, "could not get pages: %ld\n",
					PTR_ERR(p));
			return p;
		}

		msm_obj->pages = p;

		msm_obj->sgt = drm_prime_pages_to_sg(dev, p, npages);
		if (IS_ERR(msm_obj->sgt)) {
			void *ptr = ERR_CAST(msm_obj->sgt);

			dev_err(dev->dev, "failed to allocate sgt\n");
			msm_obj->sgt = NULL;
			put_pages(obj);
			return ptr;
		}

		/* The address-space map transfers cache ownership for these pages. */
	}

	return msm_obj->pages;
}

static void put_pages_vram(struct drm_gem_object *obj)
{
	struct msm_gem_object *msm_obj = to_msm_bo(obj);
	struct msm_drm_private *priv = obj->dev->dev_private;

	spin_lock(&priv->vram.lock);
	drm_mm_remove_node(msm_obj->vram_node);
	spin_unlock(&priv->vram.lock);

	kvfree(msm_obj->pages);
}

static void put_pages(struct drm_gem_object *obj)
{
	struct msm_gem_object *msm_obj = to_msm_bo(obj);

	if (msm_obj->pages) {
		if (msm_obj->sgt) {
			sg_free_table(msm_obj->sgt);
			kfree(msm_obj->sgt);
			msm_obj->sgt = NULL;
		}

		if (use_pages(obj))
			drm_gem_put_pages(obj, msm_obj->pages, true, false);
		else
			put_pages_vram(obj);

		msm_obj->pages = NULL;
	}
}

struct page **msm_gem_get_pages(struct drm_gem_object *obj)
{
	struct msm_gem_object *msm_obj = to_msm_bo(obj);
	struct page **p;

	mutex_lock(&msm_obj->lock);

	if (WARN_ON(msm_obj->madv != MSM_MADV_WILLNEED)) {
		mutex_unlock(&msm_obj->lock);
		return ERR_PTR(-EBUSY);
	}

	p = get_pages(obj);
	mutex_unlock(&msm_obj->lock);
	return p;
}

void msm_gem_put_pages(struct drm_gem_object *obj)
{
	/* when we start tracking the pin count, then do something here */
}

void msm_gem_sync(struct drm_gem_object *obj)
{
	struct msm_gem_object *msm_obj;
	struct device *aspace_dev;

	if (!obj)
		return;

	msm_obj = to_msm_bo(obj);

	if (msm_obj->vram_node)
		return;
	/*
	 * dma_sync_sg_for_device synchronises a single contiguous or
	 * scatter/gather mapping for the CPU and device.
	 */
	aspace_dev = msm_gem_get_aspace_device(msm_obj->aspace);
	if (aspace_dev)
		dma_sync_sg_for_device(aspace_dev, msm_obj->sgt->sgl,
				msm_obj->sgt->nents, DMA_BIDIRECTIONAL);
	else
		DRM_ERROR("failed to get aspace_device\n");
}


int msm_gem_mmap_obj(struct drm_gem_object *obj,
		struct vm_area_struct *vma)
{
	struct msm_gem_object *msm_obj = to_msm_bo(obj);

	vm_flags_mod(vma, VM_MIXEDMAP | VM_IO | VM_DONTEXPAND | VM_DONTDUMP, VM_PFNMAP);

	if (msm_obj->flags & MSM_BO_WC) {
		vma->vm_page_prot = pgprot_writecombine(vm_get_page_prot(vma->vm_flags));
	} else if (msm_obj->flags & MSM_BO_UNCACHED) {
		vma->vm_page_prot = pgprot_noncached(vm_get_page_prot(vma->vm_flags));
	} else {
		/*
		 * Shunt off cached objs to shmem file so they have their own
		 * address_space (so unmap_mapping_range does what we want,
		 * in particular in the case of mmap'd dmabufs)
		 */
		if (!obj->filp)
			return -EINVAL;
		vma_set_file(vma, obj->filp);
		vma->vm_pgoff = 0;

		vma->vm_page_prot = vm_get_page_prot(vma->vm_flags);
	}

	return 0;
}

int msm_gem_mmap(struct file *filp, struct vm_area_struct *vma)
{
	return drm_gem_mmap(filp, vma);
}

vm_fault_t msm_gem_fault(struct vm_fault *vmf)
{
	struct vm_area_struct *vma = vmf->vma;
	struct drm_gem_object *obj = vma->vm_private_data;
	struct msm_gem_object *msm_obj = to_msm_bo(obj);
	struct page **pages;
	unsigned long pfn;
	pgoff_t pgoff;
	int err;
	vm_fault_t ret;

	/*
	 * vm_ops.open/drm_gem_mmap_obj and close get and put
	 * a reference on obj. So, we dont need to hold one here.
	 */
	err = mutex_lock_interruptible(&msm_obj->lock);
	if (err) {
		ret = VM_FAULT_NOPAGE;
		goto out;
	}

	if (WARN_ON(msm_obj->madv != MSM_MADV_WILLNEED)) {
		mutex_unlock(&msm_obj->lock);
		return VM_FAULT_SIGBUS;
	}

	msm_obj->aspace = msm_gem_smmu_address_space_get(obj->dev,
		MSM_SMMU_DOMAIN_UNSECURE);
	/* make sure we have pages attached now */
	pages = get_pages(obj);
	if (IS_ERR(pages)) {
		ret = vmf_error(PTR_ERR(pages));
		goto out_unlock;
	}

	/* We don't use vmf->pgoff since that has the fake offset: */
	pgoff = (vmf->address - vma->vm_start) >> PAGE_SHIFT;

	if (pgoff >= obj->size >> PAGE_SHIFT) {
		ret = VM_FAULT_SIGBUS;
		goto out_unlock;
	}
	pfn = page_to_pfn(pages[pgoff]);

	VERB("Inserting %pK pfn %lx, pa %lx", (void *)vmf->address,
			pfn, pfn << PAGE_SHIFT);

	ret = vmf_insert_mixed(vma, vmf->address, pfn);
out_unlock:
	mutex_unlock(&msm_obj->lock);
out:
	return ret;
}

/** get mmap offset */
static uint64_t mmap_offset(struct drm_gem_object *obj)
{
	struct drm_device *dev = obj->dev;
	struct msm_gem_object *msm_obj = to_msm_bo(obj);
	int ret;

	WARN_ON(!mutex_is_locked(&msm_obj->lock));

	/* Make it mmapable */
	ret = drm_gem_create_mmap_offset(obj);

	if (ret) {
		dev_err(dev->dev, "could not allocate mmap offset\n");
		return 0;
	}

	return drm_vma_node_offset_addr(&obj->vma_node);
}

uint64_t msm_gem_mmap_offset(struct drm_gem_object *obj)
{
	uint64_t offset;
	struct msm_gem_object *msm_obj = to_msm_bo(obj);

	mutex_lock(&msm_obj->lock);
	offset = mmap_offset(obj);
	mutex_unlock(&msm_obj->lock);
	return offset;
}

dma_addr_t msm_gem_get_dma_addr(struct drm_gem_object *obj)
{
	struct msm_gem_object *msm_obj = to_msm_bo(obj);
	struct sg_table *sgt;
	dma_addr_t addr = 0;

	dma_resv_lock(obj->resv, NULL);
	mutex_lock(&msm_obj->lock);
	if (!msm_obj->sgt) {
		if (!obj->import_attach)
			goto out;
		sgt = dma_buf_map_attachment(obj->import_attach,
					    DMA_BIDIRECTIONAL);
		if (IS_ERR_OR_NULL(sgt)) {
			DRM_ERROR("dma_buf_map_attachment failure, err=%ld\n",
				  sgt ? PTR_ERR(sgt) : -ENOMEM);
			goto out;
		}
		msm_obj->sgt = sgt;
	}
	addr = sg_phys(msm_obj->sgt->sgl);
out:
	mutex_unlock(&msm_obj->lock);
	dma_resv_unlock(obj->resv);
	return addr;
}

static struct msm_gem_vma *add_vma(struct drm_gem_object *obj,
		struct msm_gem_address_space *aspace)
{
	struct msm_gem_object *msm_obj = to_msm_bo(obj);
	struct msm_gem_vma *vma;

	WARN_ON(!mutex_is_locked(&msm_obj->lock));

	vma = kzalloc(sizeof(*vma), GFP_KERNEL);
	if (!vma)
		return ERR_PTR(-ENOMEM);

	vma->aspace = aspace;
	msm_obj->aspace = aspace;

	list_add_tail(&vma->list, &msm_obj->vmas);

	return vma;
}

static struct msm_gem_vma *lookup_vma(struct drm_gem_object *obj,
		struct msm_gem_address_space *aspace)
{
	struct msm_gem_object *msm_obj = to_msm_bo(obj);
	struct msm_gem_vma *vma;

	WARN_ON(!mutex_is_locked(&msm_obj->lock));

	list_for_each_entry(vma, &msm_obj->vmas, list) {
		if (vma->aspace == aspace)
			return vma;
	}

	return NULL;
}

static void del_vma(struct msm_gem_vma *vma)
{
	if (!vma)
		return;

	list_del(&vma->list);
	kfree(vma);
}

/* Called with msm_obj->lock locked */
static void
put_iova(struct drm_gem_object *obj)
{
	struct msm_gem_object *msm_obj = to_msm_bo(obj);
	struct msm_gem_vma *vma, *tmp;

	WARN_ON(!mutex_is_locked(&msm_obj->lock));

	list_for_each_entry_safe(vma, tmp, &msm_obj->vmas, list) {
		msm_gem_unmap_vma(vma->aspace, vma, msm_obj->sgt,
				msm_obj->flags);
		/*
		 * put_iova removes the domain connected to the obj which makes
		 * the aspace inaccessible. Store the aspace, as it is used to
		 * update the active_list during gem_free_obj and gem_purge.
		 */
		msm_obj->aspace = vma->aspace;
		del_vma(vma);
	}
}

/* All imported mappings use reservation -> BO locking. */
static struct sg_table *msm_gem_map_import(struct msm_gem_object *msm_obj,
		struct dma_buf_attachment *attach)
{
	struct sg_table *sgt;

	dma_resv_assert_held(msm_obj->base.resv);
	lockdep_assert_held(&msm_obj->lock);

	attach->dma_map_attrs |= DMA_ATTR_DELAYED_UNMAP;
	if (msm_obj->flags & MSM_BO_SKIPSYNC)
		attach->dma_map_attrs |= DMA_ATTR_SKIP_CPU_SYNC;
	if (msm_obj->flags & MSM_BO_KEEPATTRS)
		attach->dma_map_attrs |= DMA_ATTR_IOMMU_USE_UPSTREAM_HINT |
			DMA_ATTR_IOMMU_USE_LLC_NWA;

	sgt = dma_buf_map_attachment(attach, DMA_BIDIRECTIONAL);
	return sgt ? sgt : ERR_PTR(-ENOMEM);
}

/*
 * The caller prepared attach outside both locks.  Until map succeeds it owns
 * attach and the current attachment/sgt remain unchanged.  On success the BO
 * owns attach and the caller must detach *retired after dropping both locks.
 */
static int msm_gem_rebind_import(struct drm_gem_object *obj,
		struct dma_buf_attachment *attach,
		struct dma_buf_attachment **retired)
{
	struct msm_gem_object *msm_obj = to_msm_bo(obj);
	struct dma_buf_attachment *old = obj->import_attach;
	struct sg_table *sgt;

	dma_resv_assert_held(obj->resv);
	lockdep_assert_held(&msm_obj->lock);

	attach->dma_map_attrs |= old->dma_map_attrs;
	sgt = msm_gem_map_import(msm_obj, attach);
	if (IS_ERR(sgt))
		return PTR_ERR(sgt);

	if (msm_obj->sgt)
		dma_buf_unmap_attachment(old, msm_obj->sgt, DMA_BIDIRECTIONAL);
	obj->import_attach = attach;
	msm_obj->sgt = sgt;
	msm_obj->obj_dirty = false;
	*retired = old;
	return 0;
}

/* get iova, taking a reference.  Should have a matching put */
static int msm_gem_get_iova_locked(struct drm_gem_object *obj,
		struct msm_gem_address_space *aspace, uint64_t *iova)
{
	struct msm_gem_object *msm_obj = to_msm_bo(obj);
	struct msm_gem_vma *vma;
	int ret = 0;

	dma_resv_assert_held(obj->resv);
	lockdep_assert_held(&msm_obj->lock);

	/* Admission and any attachment preparation precede both locks. */
	vma = lookup_vma(obj, aspace);

	if (!vma) {
		struct page **pages;

		if ((msm_obj->flags & MSM_BO_EXTBUF) && !msm_obj->sgt) {
			ret = msm_gem_delayed_import(obj);
			if (ret)
				goto out;
		}

		vma = add_vma(obj, aspace);
		if (IS_ERR(vma)) {
			ret = PTR_ERR(vma);
			goto out;
		}

		pages = get_pages(obj);
		if (IS_ERR(pages)) {
			ret = PTR_ERR(pages);
			goto fail;
		}

		ret = msm_gem_map_vma(aspace, vma, msm_obj->sgt,
				obj->size >> PAGE_SHIFT,
				msm_obj->flags);
		if (ret)
			goto fail;
	}

	*iova = vma->iova;

	if (aspace) {
		mutex_lock(&aspace->list_lock);
		if (!msm_obj->in_active_list)
			msm_gem_add_obj_to_aspace_active_list(aspace, obj);
		mutex_unlock(&aspace->list_lock);
	}
	goto out;

fail:
	del_vma(vma);
out:
	return ret;
}

static int msm_gem_pin_iova(struct drm_gem_object *obj,
		struct msm_gem_address_space *aspace)
{
	struct msm_gem_object *msm_obj = to_msm_bo(obj);
	struct msm_gem_vma *vma;
	struct page **pages;

	WARN_ON(!mutex_is_locked(&msm_obj->lock));

	if (WARN_ON(msm_obj->madv != MSM_MADV_WILLNEED))
		return -EBUSY;

	vma = lookup_vma(obj, aspace);
	if (WARN_ON(!vma))
		return -EINVAL;

	pages = get_pages(obj);
	if (IS_ERR(pages))
		return PTR_ERR(pages);

	return msm_gem_map_vma(aspace, vma, msm_obj->sgt,
			obj->size >> PAGE_SHIFT, msm_obj->flags);
}

/* Unlocked entry: the caller must not hold obj->resv or the BO mutex. */
static int msm_gem_get_iova_common(struct drm_gem_object *obj,
		struct msm_gem_address_space *aspace, uint64_t *iova, bool pin)
{
	struct msm_gem_object *msm_obj = to_msm_bo(obj);
	struct dma_buf_attachment *prepared = NULL, *retired = NULL;
	struct device *dev;
	u64 local;
	int ret;

	/*
	 * Keep the target domain stable through preparation, publication and
	 * deferred detach.  Domain updates wait without holding list_lock,
	 * reservation or BO locks.  Restore callbacks are admitted for owner.
	 */
	if (aspace) {
		mutex_lock(&aspace->list_lock);
		if (!aspace->domain_attached ||
		    (aspace->transition_owner && aspace->transition_owner != current)) {
			mutex_unlock(&aspace->list_lock);
			return -EBUSY;
		}
		atomic_inc(&aspace->mapping_inflight);
		mutex_unlock(&aspace->list_lock);
	}

retry:
	dma_resv_lock(obj->resv, NULL);
	mutex_lock(&msm_obj->lock);
	dev = msm_gem_get_aspace_device(aspace);
	if (!lookup_vma(obj, aspace) && dev && obj->import_attach &&
	    (dev != obj->import_attach->dev || msm_obj->obj_dirty)) {
		if (!prepared) {
			mutex_unlock(&msm_obj->lock);
			dma_resv_unlock(obj->resv);
			/* import_dmabuf is immutable and the GEM reference keeps it. */
			prepared = dma_buf_attach(msm_obj->import_dmabuf, dev);
			if (IS_ERR(prepared)) {
				ret = PTR_ERR(prepared);
				prepared = NULL;
				goto out;
			}
			/* Another caller may have mapped/rebound while unlocked. */
			goto retry;
		}
		if (prepared->dev != dev) {
			ret = -EAGAIN;
			goto unlock;
		}
		ret = msm_gem_rebind_import(obj, prepared, &retired);
		if (ret)
			goto unlock;
		prepared = NULL; /* ownership transferred to obj->import_attach */
	}

	ret = msm_gem_get_iova_locked(obj, aspace, &local);
	if (!ret && pin)
		ret = msm_gem_pin_iova(obj, aspace);
	if (!ret)
		*iova = local;
unlock:
	mutex_unlock(&msm_obj->lock);
	dma_resv_unlock(obj->resv);
out:
	/* dma_buf_detach takes the reservation lock internally. */
	if (prepared)
		dma_buf_detach(msm_obj->import_dmabuf, prepared);
	if (retired)
		dma_buf_detach(msm_obj->import_dmabuf, retired);
	if (aspace && atomic_dec_and_test(&aspace->mapping_inflight))
		wake_up_all(&aspace->mapping_idle);
	return ret;
}

/* get iova and pin it. Should have a matching put */
int msm_gem_get_and_pin_iova(struct drm_gem_object *obj,
		struct msm_gem_address_space *aspace, uint64_t *iova)
{
	return msm_gem_get_iova_common(obj, aspace, iova, true);
}

int msm_gem_get_iova(struct drm_gem_object *obj,
		struct msm_gem_address_space *aspace, uint64_t *iova)
{
	return msm_gem_get_iova_common(obj, aspace, iova, false);
}

/* get iova without taking a reference, used in places where you have
 * already done a 'msm_gem_get_iova()'.
 */
uint64_t msm_gem_iova(struct drm_gem_object *obj,
		struct msm_gem_address_space *aspace)
{
	struct msm_gem_object *msm_obj = to_msm_bo(obj);
	struct msm_gem_vma *vma;
	u64 iova;

	mutex_lock(&msm_obj->lock);
	vma = lookup_vma(obj, aspace);
	iova = vma ? vma->iova : 0;
	WARN_ON(!vma);
	mutex_unlock(&msm_obj->lock);

	return iova;
}

/*
 * Unpin a iova by updating the reference counts. The memory isn't actually
 * purged until something else (shrinker, mm_notifier, destroy, etc) decides
 * to get rid of it
 */
void msm_gem_unpin_iova(struct drm_gem_object *obj,
		struct msm_gem_address_space *aspace)
{
	struct msm_gem_object *msm_obj = to_msm_bo(obj);
	struct msm_gem_vma *vma;

	mutex_lock(&msm_obj->lock);
	vma = lookup_vma(obj, aspace);

	if (!WARN_ON(!vma))
		msm_gem_unmap_vma(vma->aspace, vma, msm_obj->sgt,
				msm_obj->flags);

	mutex_unlock(&msm_obj->lock);
}

void msm_gem_put_iova(struct drm_gem_object *obj,
		struct msm_gem_address_space *aspace)
{
	// XXX TODO ..
	// NOTE: probably don't need a _locked() version.. we wouldn't
	// normally unmap here, but instead just mark that it could be
	// unmapped (if the iova refcnt drops to zero), but then later
	// if another _get_iova_locked() fails we can start unmapping
	// things that are no longer needed..
}

static void msm_gem_detach_object(struct drm_gem_object *obj)
{
	struct msm_gem_object *msm_obj = to_msm_bo(obj);

	dma_resv_lock(obj->resv, NULL);
	mutex_lock(&msm_obj->lock);
	put_iova(obj);
	if (obj->import_attach) {
		if (msm_obj->sgt) {
			dma_buf_unmap_attachment(obj->import_attach, msm_obj->sgt,
					 DMA_BIDIRECTIONAL);
			msm_obj->sgt = NULL;
		}
		msm_obj->obj_dirty = true;
	}
	mutex_unlock(&msm_obj->lock);
	dma_resv_unlock(obj->resv);
}

static void msm_gem_put_aspace_snapshot(struct list_head *objects)
{
	struct msm_gem_object *msm_obj, *tmp;

	list_for_each_entry_safe(msm_obj, tmp, objects, transition_entry) {
		list_del_init(&msm_obj->transition_entry);
		drm_gem_object_put(&msm_obj->base);
	}
}

int msm_gem_aspace_domain_attach_detach_update(
		struct msm_gem_address_space *aspace, bool is_detach)
{
	struct msm_gem_object *msm_obj;
	struct aspace_client *client;
	LIST_HEAD(objects);
	uint64_t iova;
	int ret = 0;

	if (!aspace)
		return -EINVAL;

	/* Callbacks never run under list_lock or a BO mutex. */
	mutex_lock(&aspace->client_lock);
	mutex_lock(&aspace->list_lock);
	if (is_detach && !aspace->domain_attached) {
		mutex_unlock(&aspace->list_lock);
		mutex_unlock(&aspace->client_lock);
		return 0;
	}
	aspace->transition_owner = current;
	mutex_unlock(&aspace->list_lock);
	/* Admission is closed; finish existing maps before taking the snapshot. */
	wait_event(aspace->mapping_idle, !atomic_read(&aspace->mapping_inflight));
	mutex_lock(&aspace->list_lock);
	aspace->domain_attached = !is_detach;
retry:
	list_for_each_entry(msm_obj, &aspace->active_list, iova_list) {
		/* Never resurrect an object whose final release has started. */
		if (!kref_get_unless_zero(&msm_obj->base.refcount)) {
			mutex_unlock(&aspace->list_lock);
			msm_gem_put_aspace_snapshot(&objects);
			/* Let final release remove its active-list node. */
			cond_resched();
			mutex_lock(&aspace->list_lock);
			goto retry;
		}
		list_add_tail(&msm_obj->transition_entry, &objects);
	}
	mutex_unlock(&aspace->list_lock);

	if (!is_detach) {
		list_for_each_entry(msm_obj, &objects, transition_entry) {
			ret = msm_gem_get_iova(&msm_obj->base, aspace, &iova);
			if (ret)
				goto rollback;
		}
	}
	list_for_each_entry(client, &aspace->clients, list) {
		ret = client->cb(client->cb_data, is_detach);
		if (ret)
			goto rollback;
	}
	if (is_detach)
		list_for_each_entry(msm_obj, &objects, transition_entry)
			msm_gem_detach_object(&msm_obj->base);
	goto out;

rollback:
	/* Restore failure leaves the domain closed and every client detached. */
	mutex_lock(&aspace->list_lock);
	aspace->domain_attached = false;
	mutex_unlock(&aspace->list_lock);
	list_for_each_entry(client, &aspace->clients, list)
		client->cb(client->cb_data, true);
	list_for_each_entry(msm_obj, &objects, transition_entry)
		msm_gem_detach_object(&msm_obj->base);
out:
	mutex_lock(&aspace->list_lock);
	aspace->transition_owner = NULL;
	mutex_unlock(&aspace->list_lock);
	/* Release snapshot links before another update can reuse them. */
	msm_gem_put_aspace_snapshot(&objects);
	mutex_unlock(&aspace->client_lock);
	return ret;
}

int msm_gem_dumb_create(struct drm_file *file, struct drm_device *dev,
		struct drm_mode_create_dumb *args)
{
	args->pitch = align_pitch(args->width, args->bpp);
	args->size  = PAGE_ALIGN(args->pitch * args->height);
	return msm_gem_new_handle(dev, file, args->size,
			MSM_BO_SCANOUT | MSM_BO_WC, &args->handle, "dumb");
}

int msm_gem_dumb_map_offset(struct drm_file *file, struct drm_device *dev,
		uint32_t handle, uint64_t *offset)
{
	struct drm_gem_object *obj;
	int ret = 0;

	/* GEM does all our handle to object mapping */
	obj = drm_gem_object_lookup(file, handle);
	if (obj == NULL) {
		ret = -ENOENT;
		goto fail;
	}

	*offset = msm_gem_mmap_offset(obj);

	drm_gem_object_put(obj);

fail:
	return ret;
}

/* Mapping only: callers hold reservation -> BO; no CPU begin/end here. */
static void *get_vaddr_locked(struct drm_gem_object *obj, unsigned madv)
{
	struct msm_gem_object *msm_obj = to_msm_bo(obj);
	struct iosys_map map;
	int ret = 0;

	dma_resv_assert_held(obj->resv);
	lockdep_assert_held(&msm_obj->lock);

	if (WARN_ON(msm_obj->madv > madv)) {
		dev_err(obj->dev->dev, "Invalid madv state: %u vs %u\n",
			msm_obj->madv, madv);
		return ERR_PTR(-EBUSY);
	}
	if (msm_obj->vmap_count == U8_MAX)
		return ERR_PTR(-EOVERFLOW);

	/* Protect the mapping from reclaim before any allocation can reclaim. */
	msm_obj->vmap_count++;
	if (!msm_obj->vaddr) {
		struct page **pages = get_pages(obj);

		if (IS_ERR(pages)) {
			ret = PTR_ERR(pages);
			goto fail;
		}
		if (msm_obj->import_dmabuf) {
			ret = dma_buf_vmap(msm_obj->import_dmabuf, &map);
			if (ret || map.is_iomem || iosys_map_is_null(&map)) {
				if (!ret && !iosys_map_is_null(&map))
					dma_buf_vunmap(msm_obj->import_dmabuf, &map);
				if (!ret)
					ret = -EOPNOTSUPP;
				goto fail;
			}
			msm_obj->vaddr = map.vaddr;
		} else {
			msm_obj->vaddr = vmap(pages, obj->size >> PAGE_SHIFT,
				VM_MAP, pgprot_writecombine(PAGE_KERNEL));
		}
		if (!msm_obj->vaddr) {
			ret = -ENOMEM;
			goto fail;
		}
	}
	return msm_obj->vaddr;
fail:
	msm_obj->vmap_count--;
	return ERR_PTR(ret);
}

/* DRM's vmap callback already owns obj->resv.  It does not begin CPU access. */
void *msm_gem_get_vaddr_locked(struct drm_gem_object *obj)
{
	struct msm_gem_object *msm_obj = to_msm_bo(obj);
	void *vaddr;

	dma_resv_assert_held(obj->resv);
	mutex_lock(&msm_obj->lock);
	vaddr = get_vaddr_locked(obj, MSM_MADV_WILLNEED);
	mutex_unlock(&msm_obj->lock);
	return vaddr;
}

void msm_gem_put_vaddr_locked(struct drm_gem_object *obj)
{
	struct msm_gem_object *msm_obj = to_msm_bo(obj);

	dma_resv_assert_held(obj->resv);
	mutex_lock(&msm_obj->lock);
	if (!WARN_ON(!msm_obj->vmap_count))
		msm_obj->vmap_count--;
	mutex_unlock(&msm_obj->lock);
}

/*
 * Ordinary callers own a CPU-access session from successful get until put.
 * Neither get nor put may be called with obj->resv or the BO mutex held.
 */
static void *get_vaddr(struct drm_gem_object *obj, unsigned madv)
{
	struct msm_gem_object *msm_obj = to_msm_bo(obj);
	struct dma_buf *dmabuf = msm_obj->import_dmabuf;
	void *vaddr;
	int ret;

	/* May wait for fences; neither reservation nor BO may be held here. */
	if (dmabuf) {
		ret = dma_buf_begin_cpu_access(dmabuf, DMA_BIDIRECTIONAL);
		if (ret)
			return ERR_PTR(ret);
	}

	dma_resv_lock(obj->resv, NULL);
	mutex_lock(&msm_obj->lock);
	vaddr = get_vaddr_locked(obj, madv);
	if (!IS_ERR(vaddr) && dmabuf)
		msm_obj->cpu_access_count++;
	mutex_unlock(&msm_obj->lock);
	dma_resv_unlock(obj->resv);

	if (IS_ERR(vaddr) && dmabuf) {
		ret = dma_buf_end_cpu_access(dmabuf, DMA_BIDIRECTIONAL);
		if (ret)
			DRM_ERROR("failed vmap CPU access end: %d\n", ret);
	}
	return vaddr;
}

void *msm_gem_get_vaddr(struct drm_gem_object *obj)
{
	return get_vaddr(obj, MSM_MADV_WILLNEED);
}

/*
 * Don't use this!  It is for the very special case of dumping
 * submits from GPU hangs or faults, were the bo may already
 * be MSM_MADV_DONTNEED, but we know the buffer is still on the
 * active list.
 */
void *msm_gem_get_vaddr_active(struct drm_gem_object *obj)
{
	return get_vaddr(obj, __MSM_MADV_PURGED);
}

void msm_gem_put_vaddr(struct drm_gem_object *obj)
{
	struct msm_gem_object *msm_obj = to_msm_bo(obj);
	struct dma_buf *dmabuf = msm_obj->import_dmabuf;
	int ret;

	if (dmabuf) {
		/* Claim this CPU session, but retain its mapping ref across end. */
		mutex_lock(&msm_obj->lock);
		if (WARN_ON(!msm_obj->cpu_access_count || !msm_obj->vmap_count)) {
			mutex_unlock(&msm_obj->lock);
			return;
		}
		msm_obj->cpu_access_count--;
		mutex_unlock(&msm_obj->lock);

		ret = dma_buf_end_cpu_access(dmabuf, DMA_BIDIRECTIONAL);
		if (ret)
			DRM_ERROR("CPU access end: %d\n", ret);
	}

	dma_resv_lock(obj->resv, NULL);
	msm_gem_put_vaddr_locked(obj);
	dma_resv_unlock(obj->resv);
}

/* Update madvise status, returns true if not purged, else
 * false or -errno.
 */
int msm_gem_madvise(struct drm_gem_object *obj, unsigned madv)
{
	struct msm_gem_object *msm_obj = to_msm_bo(obj);

	mutex_lock(&msm_obj->lock);

	WARN_ON(!mutex_is_locked(msm_gem_lock(obj->dev)));

	if (msm_obj->madv != __MSM_MADV_PURGED)
		msm_obj->madv = madv;

	madv = msm_obj->madv;

	mutex_unlock(&msm_obj->lock);

	return (madv != __MSM_MADV_PURGED);
}

/* Active-list membership pins the aspace even while all VMAs are detached. */
static void msm_gem_remove_from_active(struct drm_gem_object *obj)
{
	struct msm_gem_object *msm_obj = to_msm_bo(obj);
	struct msm_gem_address_space *aspace = msm_obj->active_aspace;

	lockdep_assert_held(&msm_obj->lock);
	if (!msm_obj->in_active_list)
		return;
	mutex_lock(&aspace->list_lock);
	msm_gem_remove_obj_from_aspace_active_list(aspace, obj);
	mutex_unlock(&aspace->list_lock);
	msm_obj->aspace = NULL;
	msm_obj->active_aspace = NULL;
	msm_gem_address_space_put(aspace);
}

void msm_gem_purge(struct drm_gem_object *obj, enum msm_gem_lock subclass)
{
	struct drm_device *dev = obj->dev;
	struct msm_gem_object *msm_obj = to_msm_bo(obj);

	WARN_ON(!mutex_is_locked(msm_gem_lock(dev)));
	WARN_ON(!is_purgeable(msm_obj));
	WARN_ON(obj->import_attach);

	mutex_lock_nested(&msm_obj->lock, subclass);

	put_iova(obj);
	msm_gem_remove_from_active(obj);

	msm_gem_vunmap_locked(obj);

	put_pages(obj);

	msm_obj->madv = __MSM_MADV_PURGED;

	drm_vma_node_unmap(&obj->vma_node, dev->anon_inode->i_mapping);
	drm_gem_free_mmap_offset(obj);

	/* Our goal here is to return as much of the memory as
	 * is possible back to the system as we are called from OOM.
	 * To do this we must instruct the shmfs to drop all of its
	 * backing pages, *now*.
	 */
	shmem_truncate_range(file_inode(obj->filp), 0, (loff_t)-1);

	invalidate_mapping_pages(file_inode(obj->filp)->i_mapping,
			0, (loff_t)-1);

	mutex_unlock(&msm_obj->lock);
}

static void msm_gem_vunmap_locked(struct drm_gem_object *obj)
{
	struct msm_gem_object *msm_obj = to_msm_bo(obj);

	WARN_ON(!mutex_is_locked(&msm_obj->lock));

	if (!msm_obj->vaddr || WARN_ON(!is_vunmapable(msm_obj)))
		return;

	if (msm_obj->import_dmabuf) {
		dma_resv_assert_held(obj->resv);
		msm_gem_dma_buf_vunmap(msm_obj->import_dmabuf, msm_obj->vaddr);
	} else {
		vunmap(msm_obj->vaddr);
	}

	msm_obj->vaddr = NULL;
}

void msm_gem_vunmap(struct drm_gem_object *obj, enum msm_gem_lock subclass)
{
	struct msm_gem_object *msm_obj = to_msm_bo(obj);

	/* A reclaim caller must not wait on a reservation held by allocation. */
	if (subclass == OBJ_LOCK_SHRINKER) {
		if (!dma_resv_trylock(obj->resv))
			return;
	} else {
		dma_resv_lock(obj->resv, NULL);
	}
	mutex_lock_nested(&msm_obj->lock, subclass);
	msm_gem_vunmap_locked(obj);
	mutex_unlock(&msm_obj->lock);
	dma_resv_unlock(obj->resv);
}

int msm_gem_cpu_prep(struct drm_gem_object *obj, uint32_t op, ktime_t *timeout)
{
	bool write = !!(op & MSM_PREP_WRITE);
	unsigned long remain =
		op & MSM_PREP_NOSYNC ? 0 : timeout_to_jiffies(timeout);
	long ret;

	ret = dma_resv_wait_timeout(obj->resv, dma_resv_usage_rw(write),
				    true, remain);
	if (ret == 0)
		return remain == 0 ? -EBUSY : -ETIMEDOUT;
	else if (ret < 0)
		return ret;

	/* TODO cache maintenance */

	return 0;
}

int msm_gem_cpu_fini(struct drm_gem_object *obj)
{
	/* TODO cache maintenance */
	return 0;
}

#ifdef CONFIG_DEBUG_FS
static void describe_fence(struct dma_fence *fence, const char *type,
		struct seq_file *m)
{
	if (!dma_fence_is_signaled(fence))
		seq_printf(m, "\t%9s: %s %s seq %llu\n", type,
				fence->ops->get_driver_name(fence),
				fence->ops->get_timeline_name(fence),
				fence->seqno);
}

void msm_gem_describe(struct drm_gem_object *obj, struct seq_file *m)
{
	struct msm_gem_object *msm_obj = to_msm_bo(obj);
	struct dma_resv_iter cursor;
	struct dma_fence *fence;
	struct msm_gem_vma *vma;
	uint64_t off = drm_vma_node_start(&obj->vma_node);
	const char *madv;

	mutex_lock(&msm_obj->lock);

	switch (msm_obj->madv) {
	case __MSM_MADV_PURGED:
		madv = " purged";
		break;
	case MSM_MADV_DONTNEED:
		madv = " purgeable";
		break;
	case MSM_MADV_WILLNEED:
	default:
		madv = "";
		break;
	}

	seq_printf(m, "%08x: %c %2d (%2d) %08llx %pK\t",
			msm_obj->flags, is_active(msm_obj) ? 'A' : 'I',
			obj->name, kref_read(&obj->refcount),
			off, msm_obj->vaddr);

	seq_printf(m, " %08zu %9s %-32s\n", obj->size, madv, msm_obj->name);

	if (!list_empty(&msm_obj->vmas)) {

		seq_puts(m, "      vmas:");

		list_for_each_entry(vma, &msm_obj->vmas, list)
			seq_printf(m, " [%s: %08llx,%s,inuse=%d]", vma->aspace->name,
				vma->iova, vma->mapped ? "mapped" : "unmapped",
				vma->inuse);

		seq_puts(m, "\n");
	}

	dma_resv_iter_begin(&cursor, obj->resv, DMA_RESV_USAGE_READ);
	dma_resv_for_each_fence_unlocked(&cursor, fence)
		describe_fence(fence,
			dma_resv_iter_usage(&cursor) == DMA_RESV_USAGE_READ ?
			"Shared" : "Exclusive", m);
	dma_resv_iter_end(&cursor);

	mutex_unlock(&msm_obj->lock);
}

void msm_gem_describe_objects(struct list_head *list, struct seq_file *m)
{
	/* Caller holds priv->gem_list_lock while traversing the BO list. */
	struct msm_gem_object *msm_obj;
	int count = 0;
	size_t size = 0;

	seq_puts(m, "   flags       id ref  offset   kaddr            size     madv      name\n");
	list_for_each_entry(msm_obj, list, mm_list) {
		struct drm_gem_object *obj = &msm_obj->base;
		seq_puts(m, "   ");
		msm_gem_describe(obj, m);
		count++;
		size += obj->size;
	}

	seq_printf(m, "Total %d objects, %zu bytes\n", count, size);
}
#endif

/* don't call directly!  Use drm_gem_object_put() and friends */
void msm_gem_free_object(struct drm_gem_object *obj)
{
	struct drm_device *dev = obj->dev;
	struct msm_drm_private *priv = dev->dev_private;
	struct msm_gem_object *msm_obj = to_msm_bo(obj);
	struct sg_table *sgt = NULL;

	/* object should not be on active list: */
	WARN_ON(is_active(msm_obj));

	/* Native GEM can release from vm_close or while struct_mutex is held. */
	mutex_lock(&priv->gem_list_lock);
	list_del_init(&msm_obj->mm_list);
	mutex_unlock(&priv->gem_list_lock);

	dma_resv_lock(obj->resv, NULL);
	mutex_lock(&msm_obj->lock);
	put_iova(obj);
	msm_gem_remove_from_active(obj);

	if (obj->import_attach) {
		/* Every ordinary CPU get must have been paired before final put. */
		WARN_ON(msm_obj->cpu_access_count);
		WARN_ON(msm_obj->vmap_count);
		if (msm_obj->vaddr) {
			msm_gem_dma_buf_vunmap(msm_obj->import_dmabuf,
					      msm_obj->vaddr);
			msm_obj->vaddr = NULL;
		}
		/* Imported pages belong to the exporter; only the array is ours. */
		kvfree(msm_obj->pages);
		msm_obj->pages = NULL;
		sgt = msm_obj->sgt;
		msm_obj->sgt = NULL;
	} else {
		msm_gem_vunmap_locked(obj);
		put_pages(obj);
	}
	mutex_unlock(&msm_obj->lock);
	dma_resv_unlock(obj->resv);

	/* Unmap-unlocked, detach and the final DMA-BUF put acquire their locks. */
	if (obj->import_attach)
		drm_prime_gem_destroy(obj, sgt);
	drm_gem_object_release(obj);
	kfree(msm_obj);
}

/* convenience method to construct a GEM buffer object, and userspace handle */
int msm_gem_new_handle(struct drm_device *dev, struct drm_file *file,
		uint32_t size, uint32_t flags, uint32_t *handle,
		char *name)
{
	struct drm_gem_object *obj;
	int ret;

	obj = msm_gem_new(dev, size, flags);

	if (IS_ERR(obj))
		return PTR_ERR(obj);

	if (name)
		msm_gem_object_set_name(obj, "%s", name);

	ret = drm_gem_handle_create(file, obj, handle);

	/* drop reference from allocate - handle holds it now */
	drm_gem_object_put(obj);

	return ret;
}

static int msm_gem_new_impl(struct drm_device *dev,
		uint32_t size, uint32_t flags,
		struct dma_resv *resv,
		struct drm_gem_object **obj,
		bool private)
{
	struct msm_drm_private *priv = dev->dev_private;
	struct msm_gem_object *msm_obj;
	int ret;

	switch (flags & MSM_BO_CACHE_MASK) {
	case MSM_BO_UNCACHED:
	case MSM_BO_CACHED:
	case MSM_BO_WC:
		break;
	default:
		dev_err(dev->dev, "invalid cache flag: %x\n",
				(flags & MSM_BO_CACHE_MASK));
		return -EINVAL;
	}

	msm_obj = kzalloc(sizeof(*msm_obj), GFP_KERNEL);
	if (!msm_obj)
		return -ENOMEM;

	mutex_init(&msm_obj->lock);

	msm_obj->flags = flags;
	msm_obj->madv = MSM_MADV_WILLNEED;

	msm_obj->base.funcs = &msm_gem_object_funcs;
	msm_obj->base.resv = resv;
	INIT_LIST_HEAD(&msm_obj->mm_list);
	INIT_LIST_HEAD(&msm_obj->submit_entry);
	INIT_LIST_HEAD(&msm_obj->vmas);
	INIT_LIST_HEAD(&msm_obj->iova_list);
	INIT_LIST_HEAD(&msm_obj->transition_entry);
	msm_obj->aspace = NULL;
	msm_obj->in_active_list = false;
	msm_obj->obj_dirty = false;

	if (private) {
		drm_gem_private_object_init(dev, &msm_obj->base, size);
	} else {
		ret = drm_gem_object_init(dev, &msm_obj->base, size);
		if (ret) {
			drm_gem_object_put(&msm_obj->base);
			return ret;
		}
	}

	mutex_lock(&priv->gem_list_lock);
	list_add_tail(&msm_obj->mm_list, &priv->inactive_list);
	mutex_unlock(&priv->gem_list_lock);

	*obj = &msm_obj->base;

	return 0;
}

static struct drm_gem_object *_msm_gem_new(struct drm_device *dev,
		uint32_t size, uint32_t flags, bool struct_mutex_locked)
{
	struct msm_drm_private *priv = dev->dev_private;
	struct drm_gem_object *obj = NULL;
	bool use_vram = false;
	int ret;

	size = PAGE_ALIGN(size);

	if (!msm_display_has_iommu(dev->dev))
		use_vram = true;
	else if ((flags & (MSM_BO_STOLEN | MSM_BO_SCANOUT)) && priv->vram.size)
		use_vram = true;

	if (WARN_ON(use_vram && !priv->vram.size))
		return ERR_PTR(-EINVAL);

	/* Disallow zero sized objects as they make the underlying
	 * infrastructure grumpy
	 */
	if (size == 0)
		return ERR_PTR(-EINVAL);

	if (struct_mutex_locked)
		lockdep_assert_held(msm_gem_lock(dev));

	ret = msm_gem_new_impl(dev, size, flags, NULL, &obj, use_vram);
	if (ret)
		goto fail;

	if (use_vram) {
		struct msm_gem_vma *vma;
		struct page **pages;
		struct msm_gem_object *msm_obj = to_msm_bo(obj);

		mutex_lock(&msm_obj->lock);

		vma = add_vma(obj, NULL);
		mutex_unlock(&msm_obj->lock);
		if (IS_ERR(vma)) {
			ret = PTR_ERR(vma);
			goto fail;
		}

		msm_obj->vram_node = &msm_obj->vram_node_storage;

		pages = get_pages(obj);
		if (IS_ERR(pages)) {
			ret = PTR_ERR(pages);
			goto fail;
		}

		vma->iova = physaddr(obj);
	}

	return obj;

fail:
	drm_gem_object_put(obj);
	return ERR_PTR(ret);
}

struct drm_gem_object *msm_gem_new_locked(struct drm_device *dev,
		uint32_t size, uint32_t flags)
{
	return _msm_gem_new(dev, size, flags, true);
}

struct drm_gem_object *msm_gem_new(struct drm_device *dev,
		uint32_t size, uint32_t flags)
{
	return _msm_gem_new(dev, size, flags, false);
}

int msm_gem_delayed_import(struct drm_gem_object *obj)
{
	struct msm_gem_object *msm_obj;
	struct sg_table *sgt;

	if (!obj || !obj->import_attach)
		return -EINVAL;
	msm_obj = to_msm_bo(obj);
	dma_resv_assert_held(obj->resv);
	lockdep_assert_held(&msm_obj->lock);
	if (msm_obj->sgt)
		return 0;
	sgt = msm_gem_map_import(msm_obj, obj->import_attach);
	if (IS_ERR(sgt))
		return PTR_ERR(sgt);
	msm_obj->sgt = sgt;
	return 0;
}

struct drm_gem_object *msm_gem_import(struct drm_device *dev,
		struct dma_buf *dmabuf, struct sg_table *sgt)
{
	struct msm_gem_object *msm_obj;
	struct drm_gem_object *obj = NULL;
	uint32_t size;
	int ret;
	unsigned long flags = 0;

	size = PAGE_ALIGN(dmabuf->size);

	ret = msm_gem_new_impl(dev, size, MSM_BO_WC, dmabuf->resv, &obj,
			true);
	if (ret)
		goto fail;

	msm_obj = to_msm_bo(obj);
	mutex_lock(&msm_obj->lock);
	msm_obj->sgt = sgt;
	msm_obj->pages = NULL;
	/* Borrow the PRIME reference, released only by drm_prime_gem_destroy. */
	msm_obj->import_dmabuf = dmabuf;
	/*
	 * 1) If sg table is NULL, user should call msm_gem_delayed_import
	 * to add back the sg table to the drm gem object.
	 *
	 * 2) Add buffer flag unconditionally for all import cases.
	 *    # Cached buffer will be attached immediately hence sgt will
	 *      be available upon gem obj creation.
	 *    # Un-cached buffer will follow delayed attach hence sgt
	 *      will be NULL upon gem obj creation.
	 */
	msm_obj->flags |= MSM_BO_EXTBUF;

	/*
	 * For all uncached buffers, there is no need to perform cache
	 * maintenance on dma map/unmap time.
	 */
	ret = dma_buf_get_flags(dmabuf, &flags);
	if (ret) {
		DRM_ERROR("dma_buf_get_flags failure, err=%d\n", ret);
	} else if ((flags & ION_FLAG_CACHED) == 0) {
		DRM_DEBUG("Buffer is uncached type\n");
		msm_obj->flags |= MSM_BO_SKIPSYNC;
	}

	mutex_unlock(&msm_obj->lock);
	return obj;

fail:
	drm_gem_object_put(obj);
	return ERR_PTR(ret);
}

static void *_msm_gem_kernel_new(struct drm_device *dev, uint32_t size,
		uint32_t flags, struct msm_gem_address_space *aspace,
		struct drm_gem_object **bo, uint64_t *iova, bool locked)
{
	void *vaddr;
	struct drm_gem_object *obj = _msm_gem_new(dev, size, flags, locked);
	int ret;

	if (IS_ERR(obj))
		return ERR_CAST(obj);

	if (iova) {
		ret = msm_gem_get_iova(obj, aspace, iova);
		if (ret)
			goto err;
	}

	vaddr = msm_gem_get_vaddr(obj);
	if (IS_ERR(vaddr)) {
		msm_gem_put_iova(obj, aspace);
		ret = PTR_ERR(vaddr);
		goto err;
	}

	if (bo)
		*bo = obj;

	return vaddr;
err:
	drm_gem_object_put(obj);

	return ERR_PTR(ret);

}

void *msm_gem_kernel_new(struct drm_device *dev, uint32_t size,
		uint32_t flags, struct msm_gem_address_space *aspace,
		struct drm_gem_object **bo, uint64_t *iova)
{
	return _msm_gem_kernel_new(dev, size, flags, aspace, bo, iova, false);
}

void *msm_gem_kernel_new_locked(struct drm_device *dev, uint32_t size,
		uint32_t flags, struct msm_gem_address_space *aspace,
		struct drm_gem_object **bo, uint64_t *iova)
{
	return _msm_gem_kernel_new(dev, size, flags, aspace, bo, iova, true);
}

void msm_gem_kernel_put(struct drm_gem_object *bo,
		struct msm_gem_address_space *aspace, bool locked)
{
	if (IS_ERR_OR_NULL(bo))
		return;

	msm_gem_put_vaddr(bo);
	msm_gem_unpin_iova(bo, aspace);

	drm_gem_object_put(bo);
}

void msm_gem_object_set_name(struct drm_gem_object *bo, const char *fmt, ...)
{
	struct msm_gem_object *msm_obj = to_msm_bo(bo);
	va_list ap;

	if (!fmt)
		return;

	va_start(ap, fmt);
	vsnprintf(msm_obj->name, sizeof(msm_obj->name), fmt, ap);
	va_end(ap);
}
