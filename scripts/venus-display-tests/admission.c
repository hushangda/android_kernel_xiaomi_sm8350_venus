#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdatomic.h>
#define ERR_PTR(x) ((void *)(intptr_t)(x))
#define PTR_ERR(x) ((int)(intptr_t)(x))
#define IS_ERR(x) ((uintptr_t)(x) >= (uintptr_t)-4095)
#define WARN_ON(x) assert(!(x))
#define PAGE_SHIFT 12
#define MSM_BO_EXTBUF 1
struct mutex { bool held; };
static int list_depth, token, foreign_token;
#define current (&token)
static void mutex_lock(struct mutex *m) { assert(!m->held); m->held = true; list_depth++; }
static void mutex_unlock(struct mutex *m) { assert(m->held); m->held = false; list_depth--; }
static bool mutex_is_locked(struct mutex *m) { return m->held; }
#define atomic_inc(p) atomic_fetch_add(p, 1)
#define atomic_dec_and_test(p) (atomic_fetch_sub(p, 1) == 1)
static void wake_up_all(int *q) { (*q)++; }
struct device { int unused; };
struct dma_buf_attachment { struct device *dev; };
struct drm_gem_object { struct dma_buf_attachment *import_attach; unsigned size; };
struct msm_gem_address_space {
    struct mutex list_lock;
    bool domain_attached;
    void *transition_owner;
    atomic_int mapping_inflight;
    int mapping_idle;
};
struct msm_gem_vma { uint64_t iova; };
struct msm_gem_object {
    struct drm_gem_object base;
    struct mutex lock;
    bool obj_dirty, in_active_list;
    unsigned flags;
    void *sgt;
    struct msm_gem_vma *vma;
};
#define to_msm_bo(obj) ((struct msm_gem_object *)(obj))
struct page { int unused; };
static struct device device;
static int fail_at, call_count, vmas;
static void allocation_point(void)
{ assert(!list_depth); call_count++; } /* reclaim must not recurse into list_lock */
static struct msm_gem_vma *lookup_vma(struct drm_gem_object *obj, struct msm_gem_address_space *a)
{ assert(!list_depth); return to_msm_bo(obj)->vma; }
static struct device *msm_gem_get_aspace_device(struct msm_gem_address_space *a) { return &device; }
static int msm_gem_rebind_import(struct drm_gem_object *obj, struct device *dev)
{ allocation_point(); return fail_at == 1 ? -EIO : 0; }
static int msm_gem_delayed_import(struct drm_gem_object *obj)
{ allocation_point(); return fail_at == 2 ? -EIO : 0; }
static struct msm_gem_vma *add_vma(struct drm_gem_object *obj, struct msm_gem_address_space *a)
{
    allocation_point(); if (fail_at == 3) return ERR_PTR(-ENOMEM);
    struct msm_gem_vma *v = calloc(1, sizeof(*v)); assert(v); vmas++; return v;
}
static struct page **get_pages(struct drm_gem_object *obj)
{ allocation_point(); return fail_at == 4 ? ERR_PTR(-ENOMEM) : NULL; }
static int msm_gem_map_vma(struct msm_gem_address_space *a, struct msm_gem_vma *v, void *sgt, int n, unsigned flags)
{ allocation_point(); if (fail_at == 5) return -ENOSPC; v->iova = 4096; return 0; }
static void del_vma(struct msm_gem_vma *v) { vmas--; free(v); }
static void msm_gem_add_obj_to_aspace_active_list(struct msm_gem_address_space *a, struct drm_gem_object *obj)
{ assert(a->list_lock.held); to_msm_bo(obj)->in_active_list = true; }
/* PRODUCTION */
int main(void)
{
    struct msm_gem_address_space a = {0};
    struct dma_buf_attachment attach = {.dev = &device};
    struct msm_gem_object obj = {.base = {.import_attach = &attach, .size = 4096}, .lock = {.held = true}, .obj_dirty = true, .flags = MSM_BO_EXTBUF};
    uint64_t iova = 0;
    assert(msm_gem_get_iova_locked(&obj.base, &a, &iova) == -EBUSY);
    a.domain_attached = true; a.transition_owner = &foreign_token;
    assert(msm_gem_get_iova_locked(&obj.base, &a, &iova) == -EBUSY);
    assert(!call_count && !atomic_load(&a.mapping_inflight) && !a.mapping_idle);
    a.transition_owner = current;
    for (fail_at = 1; fail_at <= 5; fail_at++) {
        int ret = msm_gem_get_iova_locked(&obj.base, &a, &iova);
        assert(ret == (fail_at < 3 ? -EIO : fail_at < 5 ? -ENOMEM : -ENOSPC));
        assert(!atomic_load(&a.mapping_inflight) && !list_depth && !vmas && !obj.in_active_list);
        assert(a.mapping_idle == fail_at);
    }
    /* Existing VMA path also participates in admission/drain and list ownership. */
    struct msm_gem_vma vma = {.iova = 8192}; obj.vma = &vma;
    assert(!msm_gem_get_iova_locked(&obj.base, &a, &iova));
    assert(iova == 8192 && obj.in_active_list && !atomic_load(&a.mapping_inflight));
    assert(a.mapping_idle == 6 && !list_depth);
    puts("PASS: mapping admission/owner gate, five allocation/map failures, no list lock during reclaim, in-flight accounting and existing VMA");
}
