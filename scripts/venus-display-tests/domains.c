#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <pthread.h>
#include <stdatomic.h>
#include <sched.h>
#include <string.h>
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#define SDE_ERROR(...) ((void)0)
#define set_bit(n,p) (*(p) |= 1UL << (n))
#define test_bit(n,p) (!!(*(p) & (1UL << (n))))
#define MSM_SMMU_DOMAIN_MAX 3
#define container_of(p,t,m) ((t *)((char *)(p) - offsetof(t,m)))
struct list_head { struct list_head *next, *prev; };
#define LIST_HEAD(n) struct list_head n = { &n, &n }
#define INIT_LIST_HEAD(h) ((h)->next = (h)->prev = (h))
#define list_entry(p,t,m) container_of(p,t,m)
#define list_for_each_entry(p,h,m) \
    for (p = list_entry((h)->next, __typeof__(*p), m); &p->m != (h); p = list_entry(p->m.next, __typeof__(*p), m))
#define list_for_each_entry_safe(p,n,h,m) \
    for (p = list_entry((h)->next, __typeof__(*p), m), n = list_entry(p->m.next, __typeof__(*p), m); \
         &p->m != (h); p = n, n = list_entry(n->m.next, __typeof__(*n), m))
static void list_add_tail(struct list_head *n, struct list_head *h)
{ n->prev = h->prev; n->next = h; h->prev->next = n; h->prev = n; }
static void list_del_init(struct list_head *n)
{ n->prev->next = n->next; n->next->prev = n->prev; INIT_LIST_HEAD(n); }
struct mutex { pthread_mutex_t m; bool is_list; };
static _Thread_local int list_depth, task_token;
#define current (&task_token)
static void mutex_init(struct mutex *m, bool list)
{ assert(!pthread_mutex_init(&m->m, NULL)); m->is_list = list; }
static void mutex_lock(struct mutex *m)
{ assert(!pthread_mutex_lock(&m->m)); if (m->is_list) list_depth++; }
static void mutex_unlock(struct mutex *m)
{ if (m->is_list) list_depth--; assert(!pthread_mutex_unlock(&m->m)); }
struct kref { atomic_int n; };
static bool kref_get_unless_zero(struct kref *r)
{
    int n = atomic_load(&r->n);
    while (n && !atomic_compare_exchange_weak(&r->n, &n, n + 1)) {}
    return n != 0;
}
struct msm_mmu;
struct msm_mmu_funcs {
    int (*attach)(struct msm_mmu *, const char * const *, int);
    void (*detach)(struct msm_mmu *, const char * const *, int);
    bool (*is_domain_secure)(struct msm_mmu *);
};
struct msm_mmu {
    const struct msm_mmu_funcs *funcs;
    bool physical, secure;
    int attach_error, attaches, detaches;
};
struct msm_gem_address_space {
    struct mutex list_lock, client_lock;
    struct list_head active_list, clients;
    bool domain_attached;
    void *transition_owner;
    struct msm_mmu *mmu;
    atomic_int mapping_inflight;
    int mapping_idle;
};
static atomic_bool mapper_waiting;
#define atomic_read(p) atomic_load(p)
#define wait_event(q, condition) do { while (!(condition)) { \
    assert(!list_depth); atomic_store(&mapper_waiting, true); sched_yield(); } } while (0)
struct drm_gem_object { struct kref refcount; };
struct msm_gem_object {
    struct drm_gem_object base;
    struct list_head iova_list, transition_entry;
    struct mutex lock;
    struct msm_gem_address_space *aspace;
    bool mapped, freed;
    int map_error;
};
struct aspace_client {
    int (*cb)(void *, bool);
    void *cb_data;
    struct list_head list;
};
struct sde_kms { struct msm_gem_address_space *aspace[MSM_SMMU_DOMAIN_MAX]; };
static const char *iommu_ports[] = { "test" };
static void release_object(struct drm_gem_object *obj)
{
    struct msm_gem_object *bo = container_of(obj, struct msm_gem_object, base);
    assert(!list_depth && !atomic_load(&obj->refcount.n) && !bo->freed);
    mutex_lock(&bo->lock);
    mutex_lock(&bo->aspace->list_lock);
    list_del_init(&bo->iova_list);
    mutex_unlock(&bo->aspace->list_lock);
    bo->mapped = false; bo->freed = true;
    mutex_unlock(&bo->lock);
}
static void drm_gem_object_put(struct drm_gem_object *obj)
{
    int n = atomic_fetch_sub(&obj->refcount.n, 1);
    assert(n > 0); if (n == 1) release_object(obj);
}
static int msm_gem_get_iova(struct drm_gem_object *obj, struct msm_gem_address_space *a, uint64_t *iova)
{
    struct msm_gem_object *bo = container_of(obj, struct msm_gem_object, base);
    assert(!list_depth && !bo->freed); /* catches the original ABBA nesting */
    mutex_lock(&bo->lock);
    mutex_lock(&a->list_lock);
    assert(a->domain_attached && a->transition_owner == current && a->mmu->physical);
    int ret = bo->map_error;
    if (!ret) { bo->mapped = true; *iova = 4096; }
    mutex_unlock(&a->list_lock);
    mutex_unlock(&bo->lock);
    return ret;
}
static void msm_gem_detach_object(struct drm_gem_object *obj)
{
    struct msm_gem_object *bo = container_of(obj, struct msm_gem_object, base);
    assert(!list_depth && !bo->freed);
    mutex_lock(&bo->lock); bo->mapped = false; mutex_unlock(&bo->lock);
}
static atomic_bool release_zero;
static void cond_resched(void) { atomic_store(&release_zero, true); sched_yield(); }
/* PRODUCTION */
static int hw_attach(struct msm_mmu *m, const char * const *n, int cnt)
{ assert(!m->physical); m->attaches++; if (m->attach_error) return m->attach_error; m->physical = true; return 0; }
static void hw_detach(struct msm_mmu *m, const char * const *n, int cnt)
{ assert(m->physical); m->detaches++; m->physical = false; }
static bool hw_secure(struct msm_mmu *m) { return m->secure; }
static const struct msm_mmu_funcs ops = { hw_attach, hw_detach, hw_secure };
struct client_state {
    struct msm_gem_address_space *aspace;
    int attach_error, detach_error, attaches, detaches;
    bool live;
    struct drm_gem_object *close;
};
static int client_cb(void *data, bool detach)
{
    struct client_state *c = data;
    assert(!list_depth && c->aspace->transition_owner == current);
    if (c->close) {
        assert(atomic_load(&c->close->refcount.n) == 2);
        drm_gem_object_put(c->close); c->close = NULL;
    }
    c->live = !detach;
    if (detach) { c->detaches++; return c->detach_error; }
    c->attaches++; return c->attach_error;
}
struct fixture {
    struct sde_kms kms;
    struct msm_gem_address_space a[3];
    struct msm_mmu mmu[3];
    struct msm_gem_object bo[3];
    struct aspace_client client[3];
    struct client_state state[3];
};
static void setup(struct fixture *f, bool attached)
{
    memset(f, 0, sizeof(*f));
    for (int i = 0; i < 3; i++) {
        struct msm_gem_address_space *a = &f->a[i];
        f->kms.aspace[i] = a;
        mutex_init(&a->list_lock, true); mutex_init(&a->client_lock, false);
        INIT_LIST_HEAD(&a->active_list); INIT_LIST_HEAD(&a->clients);
        a->domain_attached = attached; a->mmu = &f->mmu[i];
        f->mmu[i] = (struct msm_mmu){ .funcs = &ops, .physical = attached, .secure = i != 0 };
        struct msm_gem_object *bo = &f->bo[i];
        mutex_init(&bo->lock, false); atomic_init(&bo->base.refcount.n, 1);
        bo->aspace = a; bo->mapped = attached;
        INIT_LIST_HEAD(&bo->transition_entry); list_add_tail(&bo->iova_list, &a->active_list);
        f->state[i].aspace = a; f->state[i].live = attached;
        f->client[i].cb = client_cb; f->client[i].cb_data = &f->state[i];
        list_add_tail(&f->client[i].list, &a->clients);
    }
}
static void cleanup(struct fixture *f)
{
    for (int i = 0; i < 3; i++) {
        assert(!f->a[i].transition_owner);
        assert(f->bo[i].transition_entry.next == &f->bo[i].transition_entry);
        if (!f->bo[i].freed) {
            assert(atomic_load(&f->bo[i].base.refcount.n) == 1);
            drm_gem_object_put(&f->bo[i].base);
        }
        pthread_mutex_destroy(&f->a[i].list_lock.m);
        pthread_mutex_destroy(&f->a[i].client_lock.m);
        pthread_mutex_destroy(&f->bo[i].lock.m);
    }
}
static void assert_detached(struct fixture *f)
{
    for (int i = 0; i < 3; i++)
        assert(!f->a[i].domain_attached && !f->mmu[i].physical && !f->bo[i].mapped && !f->state[i].live);
}
static void *finish_zero_release(void *arg)
{
    while (!atomic_load(&release_zero)) sched_yield();
    release_object(arg); return NULL;
}
static void *finish_inflight_map(void *arg)
{
    struct msm_gem_address_space *a = arg;
    while (!atomic_load(&mapper_waiting)) sched_yield();
    mutex_lock(&a->list_lock);
    assert(a->transition_owner && a->domain_attached);
    atomic_fetch_sub(&a->mapping_inflight, 1);
    mutex_unlock(&a->list_lock);
    return NULL;
}
int main(void)
{
    struct fixture f;
    /* Failure at each domain, at both physical attach and GEM restoration. */
    for (int mode = 0; mode < 3; mode++) for (int bad = 0; bad < 3; bad++) {
        setup(&f, false);
        if (!mode) f.mmu[bad].attach_error = -EIO;
        if (mode == 1) f.bo[bad].map_error = -ENOMEM;
        if (mode == 2) f.state[bad].attach_error = -EFAULT;
        assert(sde_kms_mmu_attach(&f.kms, false) == (!mode ? -EIO : mode == 1 ? -ENOMEM : -EFAULT));
        assert_detached(&f);
        if (!mode) assert(!f.state[bad].attaches && !f.mmu[bad].detaches);
        f.mmu[bad].attach_error = f.bo[bad].map_error = f.state[bad].attach_error = 0;
        assert(!sde_kms_mmu_attach(&f.kms, false));
        for (int i = 0; i < 3; i++) assert(f.a[i].domain_attached && f.mmu[i].physical && f.bo[i].mapped && f.state[i].live);
        assert(!sde_kms_mmu_detach(&f.kms, false)); assert_detached(&f); cleanup(&f);
    }
    /* Already attached nonsecure domain must survive another domain's rollback. */
    setup(&f, true);
    assert(!sde_kms_mmu_detach(&f.kms, true));
    assert(f.a[0].domain_attached && !f.mmu[0].detaches);
    f.mmu[2].attach_error = -EIO;
    assert(sde_kms_mmu_attach(&f.kms, true) == -EIO);
    assert(f.a[0].domain_attached && f.mmu[0].physical && f.bo[0].mapped && !f.mmu[0].detaches);
    cleanup(&f);
    /* Callback failure while detaching rolls all touched domains back. */
    setup(&f, true); f.state[1].detach_error = -EIO;
    assert(sde_kms_mmu_detach(&f.kms, false) == -EIO);
    for (int i = 0; i < 3; i++) assert(f.a[i].domain_attached && f.bo[i].mapped && f.state[i].live);
    cleanup(&f);
    /* A close inside a transition callback drops only the owner's reference. */
    setup(&f, true); f.state[0].close = &f.bo[0].base;
    assert(!sde_kms_mmu_detach(&f.kms, false)); assert(f.bo[0].freed); cleanup(&f);
    /* Final release already started: no zero-ref resurrection, no ABBA. */
    setup(&f, true); atomic_store(&f.bo[0].base.refcount.n, 0);
    atomic_store(&release_zero, false); pthread_t release;
    assert(!pthread_create(&release, NULL, finish_zero_release, &f.bo[0].base));
    assert(!sde_kms_mmu_detach(&f.kms, false));
    assert(!pthread_join(release, NULL)); assert(f.bo[0].freed); cleanup(&f);
    /* Transition waits without list/BO locks for an admitted mapper to exit. */
    setup(&f, true); atomic_store(&f.a[0].mapping_inflight, 1);
    atomic_store(&mapper_waiting, false);
    assert(!pthread_create(&release, NULL, finish_inflight_map, &f.a[0]));
    assert(!sde_kms_mmu_detach(&f.kms, false));
    assert(!pthread_join(release, NULL)); assert_detached(&f); cleanup(&f);
    puts("PASS: 9 domain failure/retry cases, partial rollback, secure filtering, callback failure, close/snapshot race, zero-ref release and in-flight map drain");
}
