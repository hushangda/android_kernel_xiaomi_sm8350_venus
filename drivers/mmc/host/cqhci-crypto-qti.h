/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _CQHCI_CRYPTO_QTI_H
#define _CQHCI_CRYPTO_QTI_H

#include "cqhci-crypto.h"

#if IS_ENABLED(CONFIG_MMC_CQHCI_CRYPTO_QTI)
void cqhci_crypto_qti_set_vops(struct cqhci_host *host);
#else
static inline void cqhci_crypto_qti_set_vops(struct cqhci_host *host) { }
#endif

#endif /* _CQHCI_CRYPTO_QTI_H */
