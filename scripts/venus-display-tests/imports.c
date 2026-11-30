/* Host mocks: never replace the production functions below with copies. */
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <stddef.h>
#define ERR_PTR(x) ((void *)(intptr_t)(x))
#define PTR_ERR(x) ((int)(intptr_t)(x))
#define IS_ERR(x) ((uintptr_t)(x) >= (uintptr_t)-4095)
#define DMA_BIDIRECTIONAL 0
#define DMA_ATTR_DELAYED_UNMAP 1
#define DMA_ATTR_SKIP_CPU_SYNC 2
#define DMA_ATTR_IOMMU_USE_UPSTREAM_HINT 4
#define DMA_ATTR_IOMMU_USE_LLC_NWA 8
#define MSM_BO_SKIPSYNC 1
#define MSM_BO_KEEPATTRS 2
struct device { int id; };
struct dma_buf { int refs; };
struct dma_buf_attachment;
struct sg_table { struct dma_buf_attachment *owner; };
struct dma_buf_attachment {
    struct dma_buf *dmabuf;
    struct device *dev;
    unsigned long dma_map_attrs;
    struct sg_table *mapped;
};
struct drm_gem_object { struct dma_buf_attachment *import_attach; };
struct msm_gem_object { struct drm_gem_object base; struct sg_table *sgt; unsigned flags; bool obj_dirty; };
#define to_msm_bo(x) ((struct msm_gem_object *)(x))
static int attach_error, map_error, attachments, mappings, unmaps, detaches;
static struct dma_buf_attachment *dma_buf_attach(struct dma_buf *buf, struct device *dev)
{
    if (attach_error) return ERR_PTR(attach_error);
    struct dma_buf_attachment *a = calloc(1, sizeof(*a));
    assert(a); a->dmabuf = buf; a->dev = dev; attachments++;
    return a;
}
static struct sg_table *dma_buf_map_attachment(struct dma_buf_attachment *a, int dir)
{
    assert(a && !IS_ERR(a) && !a->mapped);
    if (map_error) return ERR_PTR(map_error);
    a->mapped = calloc(1, sizeof(*a->mapped)); assert(a->mapped);
    a->mapped->owner = a; mappings++; return a->mapped;
}
static void dma_buf_unmap_attachment(struct dma_buf_attachment *a, struct sg_table *s, int dir)
{
    assert(a && s && s == a->mapped && s->owner == a);
    free(s); a->mapped = NULL; mappings--; unmaps++;
}
static void dma_buf_detach(struct dma_buf *buf, struct dma_buf_attachment *a)
{
    assert(a && a->dmabuf == buf && !a->mapped);
    free(a); attachments--; detaches++;
}
/* PRODUCTION */
int main(void)
{
    struct dma_buf buf = {.refs = 1};
    struct device olddev = {1}, newdev = {2};
    struct msm_gem_object obj = {.flags = MSM_BO_SKIPSYNC | MSM_BO_KEEPATTRS, .obj_dirty = true};
    struct dma_buf_attachment *old = dma_buf_attach(&buf, &olddev);
    struct sg_table *sgt = dma_buf_map_attachment(old, 0);
    obj.base.import_attach = old; obj.sgt = sgt;
    old->dma_map_attrs = 0x100;
    attach_error = -ENOMEM;
    assert(msm_gem_rebind_import(&obj.base, &newdev) == -ENOMEM);
    assert(obj.base.import_attach == old && obj.sgt == sgt && obj.obj_dirty);
    assert(attachments == 1 && mappings == 1 && !unmaps && !detaches);
    attach_error = 0; map_error = -EIO;
    assert(msm_gem_rebind_import(&obj.base, &newdev) == -EIO);
    assert(obj.base.import_attach == old && obj.sgt == sgt && obj.obj_dirty);
    assert(attachments == 1 && mappings == 1 && !unmaps && detaches == 1);
    map_error = 0;
    assert(!msm_gem_rebind_import(&obj.base, &newdev));
    assert(obj.base.import_attach != old && obj.sgt != sgt && !obj.obj_dirty);
    assert(obj.base.import_attach->dma_map_attrs == 0x10f);
    assert(attachments == 1 && mappings == 1 && unmaps == 1 && detaches == 2);
    /* Detached dirty object has an attachment but no SG; retry is still valid. */
    dma_buf_unmap_attachment(obj.base.import_attach, obj.sgt, 0);
    obj.sgt = NULL; obj.obj_dirty = true; map_error = -ENOSPC;
    old = obj.base.import_attach;
    assert(msm_gem_rebind_import(&obj.base, &newdev) == -ENOSPC);
    assert(obj.base.import_attach == old && !obj.sgt && obj.obj_dirty);
    map_error = 0;
    assert(!msm_gem_rebind_import(&obj.base, &newdev));
    dma_buf_unmap_attachment(obj.base.import_attach, obj.sgt, 0);
    dma_buf_detach(&buf, obj.base.import_attach);
    assert(!attachments && !mappings && buf.refs == 1);
    puts("PASS: DMA-BUF attach/map failure, retry, attributes, SG ownership and cleanup");
}
