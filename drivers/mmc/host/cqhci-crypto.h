/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * CQHCI crypto engine (inline encryption) support
 *
 * Copyright 2020 Google LLC
 */

#ifndef LINUX_MMC_CQHCI_CRYPTO_H
#define LINUX_MMC_CQHCI_CRYPTO_H

#include <linux/mmc/host.h>

#include "cqhci.h"

struct cqhci_host_crypto_variant_ops;

#ifdef CONFIG_MMC_CRYPTO

static inline int cqhci_num_keyslots(struct cqhci_host *host)
{
	return host->crypto_capabilities.config_count + 1;
}

static inline bool cqhci_keyslot_valid(struct cqhci_host *host,
				       unsigned int slot)
{
	return slot < cqhci_num_keyslots(host);
}

static inline bool cqhci_host_is_crypto_supported(struct cqhci_host *host)
{
	return host->crypto_capabilities.reg_val != 0;
}

static inline bool cqhci_is_crypto_enabled(struct cqhci_host *host)
{
	return host->caps & CQHCI_CAP_CRYPTO_SUPPORT;
}

int cqhci_crypto_init(struct cqhci_host *host);
int cqhci_crypto_enable(struct cqhci_host *host);
void cqhci_crypto_disable(struct cqhci_host *host);
int cqhci_crypto_suspend(struct cqhci_host *host);
int cqhci_crypto_resume(struct cqhci_host *host);
int cqhci_crypto_reset(struct cqhci_host *host);
int cqhci_crypto_debug(struct cqhci_host *host);
int cqhci_crypto_recovery_finish(struct cqhci_host *host);
void cqhci_crypto_set_vops(struct cqhci_host *host,
			   const struct cqhci_host_crypto_variant_ops *crypto_vops);

/*
 * Returns the crypto bits that should be set in bits 64-127 of the
 * task descriptor.
 */
static inline u64 cqhci_crypto_prep_task_desc(struct mmc_request *mrq)
{
	if (!mrq->crypto_ctx)
		return 0;

	/* We set max_dun_bytes_supported=4, so all DUNs should be 32-bit. */
	WARN_ON_ONCE(mrq->crypto_ctx->bc_dun[0] > U32_MAX);

	return CQHCI_CRYPTO_ENABLE_BIT |
	       CQHCI_CRYPTO_KEYSLOT(mrq->crypto_key_slot) |
	       mrq->crypto_ctx->bc_dun[0];
}

#else /* CONFIG_MMC_CRYPTO */

static inline int cqhci_crypto_init(struct cqhci_host *host)
{
	return 0;
}
static inline int cqhci_crypto_enable(struct cqhci_host *host) { return 0; }
static inline void cqhci_crypto_disable(struct cqhci_host *host) { }
static inline int cqhci_crypto_suspend(struct cqhci_host *host) { return 0; }
static inline int cqhci_crypto_resume(struct cqhci_host *host) { return 0; }
static inline int cqhci_crypto_reset(struct cqhci_host *host) { return 0; }
static inline int cqhci_crypto_debug(struct cqhci_host *host) { return 0; }
static inline int cqhci_crypto_recovery_finish(struct cqhci_host *host) { return 0; }
static inline void cqhci_crypto_set_vops(struct cqhci_host *host,
					 const struct cqhci_host_crypto_variant_ops *crypto_vops) { }

static inline u64 cqhci_crypto_prep_task_desc(struct mmc_request *mrq)
{
	return 0;
}

#endif /* !CONFIG_MMC_CRYPTO */

#endif /* LINUX_MMC_CQHCI_CRYPTO_H */
