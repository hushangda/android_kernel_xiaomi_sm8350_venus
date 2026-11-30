/* Exercise actual component error handling; platform/DRM teardown is mocked. */
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#define ERR_PTR(x) ((void *)(intptr_t)(x))
#define PTR_ERR(x) ((int)(intptr_t)(x))
#define IS_ERR(x) ((uintptr_t)(x) >= (uintptr_t)-4095)
#define IS_ERR_OR_NULL(x) (!(x) || IS_ERR(x))
#define dev_err(...) ((void)0)
#define DRM_ERROR(...) ((void)0)
#define pr_err(...) ((void)0)
#define THIS_MODULE NULL
struct sched_param { int priority; };
struct drm_crtc { int unused; };
struct device { int unused; };
struct platform_device { struct device dev; void *data; };
struct drm_device {
    void *dev_private;
    struct { const void *funcs, *helper_private; } mode_config;
};
struct msm_kms;
struct kms_funcs {
    int (*cont_splash_config)(struct msm_kms *, void *);
    int (*postinit)(struct msm_kms *);
};
struct msm_kms { const struct kms_funcs *funcs; struct { void *dev; } client; };
struct msm_drm_private {
    void *wq, *fbdev;
    int pending_crtcs_event, client_event_list, inactive_list, gem_list_lock;
    int vm_client_list, vm_client_lock, phandle, num_crtcs;
    bool registered, init_power_ref;
};
static int mode_config_funcs, mode_config_helper_funcs, msm_client_funcs, msm_driver;
static int wq_token, allocate_fail, uninit_count, init_count, early_frees;
static struct msm_kms *helper_result;
static struct drm_device ddev;
static struct msm_drm_private priv;
static struct platform_device *to_platform_device(struct device *d) { return (struct platform_device *)d; }
static void *platform_get_drvdata(struct platform_device *p) { return p->data; }
static void platform_set_drvdata(struct platform_device *p, void *d) { p->data = d; }
static int msm_mdss_init(struct drm_device *d) { return 0; }
static void msm_mdss_destroy(struct drm_device *d) {}
static void *alloc_ordered_workqueue(const char *name, int flags) { return allocate_fail ? NULL : &wq_token; }
static void destroy_workqueue(void *wq) { assert(wq == &wq_token); }
#define init_waitqueue_head(p) (*(p) = 0)
#define INIT_LIST_HEAD(p) (*(p) = 0)
#define mutex_init(p) (*(p) = 0)
static int msm_component_bind_all(struct device *d, struct drm_device *drm) { return 0; }
static int msm_init_vram(struct drm_device *d) { return 0; }
static struct msm_kms *_msm_drm_component_init_helper(struct msm_drm_private *p, struct drm_device *drm, struct device *d, struct platform_device *pdev) { return helper_result; }
static void sde_rotator_register(void) {}
static void sde_rotator_smmu_driver_register(void) {}
static int msm_drm_display_thread_create(struct sched_param s, struct msm_drm_private *p, struct drm_device *drm, struct device *d) { return 0; }
static int drm_vblank_init(struct drm_device *d, int n) { return 0; }
#define drm_for_each_crtc(c,d) for ((c) = NULL; (c); (c) = NULL)
static void drm_crtc_vblank_reset(struct drm_crtc *c) {}
static int pm_runtime_get_sync(struct device *d) { return 0; }
static int pm_runtime_put_sync(struct device *d) { return 0; }
static void pm_runtime_disable(struct device *d) {}
static int platform_get_irq(struct platform_device *p, int n) { return 1; }
static int msm_irq_install(struct drm_device *d, int irq) { return 0; }
static void drm_mode_config_reset(struct drm_device *d) {}
static int drm_dev_register(struct drm_device *d, int flags) { return 0; }
static int drm_client_init(struct drm_device *d, void *client, const char *name, void *funcs) { return 0; }
static void drm_client_register(void *c) {}
static int sde_dbg_debugfs_register(struct device *d) { return 0; }
static void drm_kms_helper_poll_init(struct drm_device *d) {}
static void sde_dbg_destroy(void) {}
static void sde_power_resource_deinit(struct platform_device *p, void *h) {}
static void drm_mode_config_cleanup(struct drm_device *d) {}
static void drm_dev_put(struct drm_device *d) {}
static void kfree(void *p) { assert(p == &priv); early_frees++; }
static int msm_drm_uninit(struct device *d)
{
    assert(to_platform_device(d)->data == &ddev && ddev.dev_private == &priv);
    to_platform_device(d)->data = NULL; ddev.dev_private = NULL; uninit_count++; return 0;
}
static int msm_drm_device_init(struct platform_device *p, void *driver)
{
    assert(!p->data); init_count++; memset(&priv, 0, sizeof(priv));
    ddev.dev_private = &priv; p->data = &ddev; return 0;
}
/* PRODUCTION */
int main(void)
{
    struct platform_device p = {0};
    int errors[] = {-ENOMEM, -517, -EIO};
    for (unsigned i = 0; i < sizeof(errors) / sizeof(errors[0]); i++) {
        helper_result = ERR_PTR(errors[i]);
        assert(msm_drm_bind(&p.dev) == errors[i]);
        assert(!p.data && !ddev.dev_private && uninit_count == (int)i + 1);
    }
    helper_result = NULL;
    assert(msm_drm_bind(&p.dev) == -ENODEV);
    assert(!p.data && uninit_count == 4 && init_count == 4);
    allocate_fail = 1;
    assert(msm_drm_bind(&p.dev) == -ENOMEM);
    assert(!p.data && !ddev.dev_private && early_frees == 1 && init_count == 5);
    puts("PASS: KMS ERR_PTR/NULL errno propagation, failed-bind retry reinitialization and workqueue allocation failure");
}
