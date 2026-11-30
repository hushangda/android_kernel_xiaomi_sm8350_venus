#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define ERR_PTR(x) ((void *)(intptr_t)(x))
#define PTR_ERR(x) ((int)(intptr_t)(x))
#define IS_ERR(x) ((uintptr_t)(x) >= (uintptr_t)-4095)
#define IS_ERR_OR_NULL(x) (!(x) || IS_ERR(x))
#define SZ_4K 4096
#define MSM_BO_UNCACHED 0
#define MSM_SMMU_DOMAIN_UNSECURE 0
#define OBJ_LOCK_NORMAL 0
#define display_for_each_ctrl(i,d) for ((i) = 0; (i) < (d)->ctrl_count; (i)++)
struct drm_gem_object { int vmaps; char memory[4]; };
struct msm_gem_address_space { int unused; };
struct dsi_ctrl {
    struct drm_gem_object *tx_cmd_buf;
    uint64_t cmd_buffer_iova;
    unsigned cmd_buffer_size;
    void *vaddr;
    bool secure_mode;
};
struct dsi_display_ctrl { struct dsi_ctrl *ctrl; };
struct dsi_display {
    struct drm_gem_object *tx_cmd_buf;
    struct msm_gem_address_space *aspace;
    uint64_t cmd_buffer_iova;
    unsigned cmd_buffer_size;
    void *vaddr, *drm_dev, *panel;
    int ctrl_count;
    struct dsi_display_ctrl ctrl[2];
};
static int new_error, aspace_error, iova_error, vaddr_error, register_error;
static int bos, vmaps, registrations, panel_locked;
static struct msm_gem_address_space aspace;
static struct drm_gem_object *msm_gem_new(void *dev, int size, int flags)
{
    if (new_error) return ERR_PTR(new_error);
    struct drm_gem_object *bo = calloc(1, sizeof(*bo)); assert(bo); bos++; return bo;
}
static struct msm_gem_address_space *msm_gem_smmu_address_space_get(void *dev, int domain)
{ return aspace_error ? ERR_PTR(aspace_error) : &aspace; }
static int msm_gem_get_iova(struct drm_gem_object *bo, struct msm_gem_address_space *a, uint64_t *iova)
{ assert(bo && !IS_ERR(bo)); if (iova_error) return iova_error; *iova = 4096; return 0; }
static void *msm_gem_get_vaddr(struct drm_gem_object *bo)
{ assert(bo && !IS_ERR(bo)); if (vaddr_error) return ERR_PTR(vaddr_error); bo->vmaps++; vmaps++; return bo->memory; }
static void msm_gem_put_vaddr(struct drm_gem_object *bo)
{ assert(bo->vmaps > 0); bo->vmaps--; vmaps--; }
static void msm_gem_vunmap(struct drm_gem_object *bo, int subclass)
{ assert(bo->vmaps == 0); }
static void drm_gem_object_put(struct drm_gem_object *bo)
{ assert(bo && !IS_ERR(bo) && !bo->vmaps && !registrations); free(bo); bos--; }
static int msm_gem_address_space_register_cb(struct msm_gem_address_space *a, int (*cb)(void *, bool), void *data)
{
    struct dsi_display *d = data;
    assert(a && d->tx_cmd_buf && d->vaddr && d->cmd_buffer_iova);
    if (register_error) return register_error;
    registrations++; return 0;
}
static int msm_gem_address_space_unregister_cb(struct msm_gem_address_space *a, int (*cb)(void *, bool), void *data)
{ if (!a) return -EINVAL; assert(registrations == 1); registrations--; return 0; }
static void dsi_panel_acquire_panel_lock(void *panel) { assert(!panel_locked); panel_locked = 1; }
static void dsi_panel_release_panel_lock(void *panel) { assert(panel_locked); panel_locked = 0; }
/* PRODUCTION */
int main(void)
{
    struct dsi_ctrl ctrl[2];
    struct dsi_display d;
    for (int failure = 0; failure < 6; failure++) {
        memset(&d, 0, sizeof(d)); memset(ctrl, 0, sizeof(ctrl));
        d.ctrl_count = 2; d.ctrl[0].ctrl = &ctrl[0]; d.ctrl[1].ctrl = &ctrl[1];
        new_error = aspace_error = iova_error = vaddr_error = register_error = 0;
        if (failure == 0) new_error = -ENOMEM;
        if (failure == 1) aspace_error = -EINVAL;
        if (failure == 2) iova_error = -ENOSPC;
        if (failure == 3) vaddr_error = -ENOMEM;
        if (failure == 4) register_error = -EBUSY;
        int expected[] = {-ENOMEM, -EINVAL, -ENOSPC, -ENOMEM, -EBUSY, 0};
        assert(dsi_host_alloc_cmd_tx_buffer(&d) == expected[failure]);
        if (failure == 5) {
            assert(bos == 1 && registrations == 1 && vmaps == 1);
            assert(ctrl[0].tx_cmd_buf == d.tx_cmd_buf && ctrl[1].tx_cmd_buf == d.tx_cmd_buf);
            assert(!dsi_display_aspace_cb_locked(&d, true));
            assert(!dsi_display_aspace_cb_locked(&d, true));
            assert(!vmaps && !d.vaddr && ctrl[0].secure_mode && !ctrl[1].cmd_buffer_iova);
            iova_error = -EIO;
            assert(dsi_display_aspace_cb_locked(&d, false) == -EIO);
            iova_error = 0; vaddr_error = -ENOMEM;
            assert(dsi_display_aspace_cb_locked(&d, false) == -ENOMEM);
            assert(!dsi_display_aspace_cb_locked(&d, true));
            vaddr_error = 0;
            assert(!dsi_display_aspace_cb_locked(&d, false));
            assert(!dsi_display_aspace_cb_locked(&d, false));
            assert(vmaps == 1 && !ctrl[0].secure_mode && ctrl[1].vaddr == d.vaddr);
            dsi_host_free_cmd_tx_buffer(&d);
        }
        assert(!bos && !vmaps && !registrations && !panel_locked);
        assert(!d.tx_cmd_buf && !d.vaddr && !d.cmd_buffer_iova);
        for (int i = 0; i < 2; i++) assert(!ctrl[i].tx_cmd_buf && !ctrl[i].vaddr);
    }
    puts("PASS: DSI allocation/aspace/IOVA/vmap/registration failures, shared-buffer ownership, idempotent detach/restore and error propagation");
}
