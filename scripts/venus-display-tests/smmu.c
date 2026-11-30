#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#define pr_err(...) ((void)0)
#define dev_dbg(...) ((void)0)
#define dev_err(...) ((void)0)
struct device { void *dma_ops; };
struct msm_mmu { int unused; };
struct msm_smmu_client {
    bool domain_attached;
    struct device *dev;
    void *domain, *dma_ops;
};
struct msm_smmu { struct msm_mmu base; struct msm_smmu_client *client; };
#define to_msm_smmu(p) ((struct msm_smmu *)(p))
static struct msm_smmu_client *msm_smmu_to_client(struct msm_smmu *s) { return s->client; }
static void set_dma_ops(struct device *dev, void *ops) { dev->dma_ops = ops; }
static int attach_error, attach_calls;
static int iommu_attach_device(void *domain, struct device *dev)
{ assert(domain && dev->dma_ops); attach_calls++; return attach_error; }
/* PRODUCTION */
int main(void)
{
    int saved_ops, domain;
    struct device dev = {0};
    struct msm_smmu_client client = {.dev = &dev, .domain = &domain, .dma_ops = &saved_ops};
    struct msm_smmu smmu = {.client = &client};
    attach_error = -EIO;
    assert(msm_smmu_attach(&smmu.base, NULL, 0) == -EIO);
    assert(!dev.dma_ops && client.dma_ops == &saved_ops && !client.domain_attached);
    attach_error = -ENOMEM;
    assert(msm_smmu_attach(&smmu.base, NULL, 0) == -ENOMEM);
    assert(!dev.dma_ops && client.dma_ops == &saved_ops && !client.domain_attached);
    attach_error = 0;
    assert(!msm_smmu_attach(&smmu.base, NULL, 0));
    assert(dev.dma_ops == &saved_ops && !client.dma_ops && client.domain_attached);
    assert(!msm_smmu_attach(&smmu.base, NULL, 0) && attach_calls == 3);
    smmu.client = NULL;
    assert(msm_smmu_attach(&smmu.base, NULL, 0) == -EINVAL);
    puts("PASS: physical SMMU attach failures preserve DMA ops for retry, success and repeated attach");
}
