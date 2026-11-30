// SPDX-License-Identifier: GPL-2.0-only
/*
 * Xiaomi Venus Qualcomm CQHCI ICE/HWKM inline crypto support.
 * Forward-ported from the Venus 5.4 implementation to ACK 6.1
 * blk_crypto_profile and keyslot callbacks.
 */
#include <linux/blk-crypto.h>
#include <linux/blk-crypto-profile.h>
#include <linux/crypto-qti-common.h>
#include <linux/err.h>
#include <linux/io.h>
#include <linux/log2.h>
#include <linux/mmc/host.h>
#include <linux/platform_device.h>
#include <linux/slab.h>

#include "sdhci.h"
#include "sdhci-pltfm.h"
#include "cqhci-crypto-qti.h"

#define MINIMUM_DUN_SIZE 512
#define MAXIMUM_DUN_SIZE 65536

static int cqhci_crypto_qti_init_crypto(struct cqhci_host *host);
static int cqhci_crypto_qti_enable(struct cqhci_host *host);
static void cqhci_crypto_qti_disable(struct cqhci_host *host);
static int cqhci_crypto_qti_resume(struct cqhci_host *host);
static int cqhci_crypto_qti_debug(struct cqhci_host *host);
static int cqhci_crypto_qti_recovery_finish(struct cqhci_host *host);

static const struct cqhci_host_crypto_variant_ops cqhci_crypto_qti_variant_ops = {
	.host_init_crypto = cqhci_crypto_qti_init_crypto,
	.enable = cqhci_crypto_qti_enable,
	.disable = cqhci_crypto_qti_disable,
	.resume = cqhci_crypto_qti_resume,
	.debug = cqhci_crypto_qti_debug,
	.recovery_finish = cqhci_crypto_qti_recovery_finish,
};

static struct cqhci_host *
cqhci_host_from_crypto_profile(struct blk_crypto_profile *profile)
{
	struct mmc_host *mmc = container_of(profile, struct mmc_host,
					    crypto_profile);

	return mmc->cqe_private;
}

static u8 cqhci_crypto_qti_data_unit_mask(unsigned int data_unit_size)
{
	if (data_unit_size < MINIMUM_DUN_SIZE ||
	    data_unit_size > MAXIMUM_DUN_SIZE ||
	    !is_power_of_2(data_unit_size))
		return 0;

	return data_unit_size / MINIMUM_DUN_SIZE;
}

static int cqhci_crypto_qti_find_cap(struct cqhci_host *host,
				     enum blk_crypto_mode_num mode,
				     u8 data_unit_mask)
{
	int i;

	/* Venus' QTI HWKM backend supports AES-256-XTS for eMMC. */
	if (mode != BLK_ENCRYPTION_MODE_AES_256_XTS)
		return -EOPNOTSUPP;

	for (i = 0; i < host->crypto_capabilities.num_crypto_cap; i++) {
		const union cqhci_crypto_cap_entry *cap =
			&host->crypto_cap_array[i];

		if (cap->algorithm_id == CQHCI_CRYPTO_ALG_AES_XTS &&
		    cap->key_size == CQHCI_CRYPTO_KEY_SIZE_256 &&
		    (cap->sdus_mask & data_unit_mask))
			return i;
	}

	return -EOPNOTSUPP;
}

static int cqhci_crypto_qti_keyslot_program(
		struct blk_crypto_profile *profile,
		const struct blk_crypto_key *key, unsigned int slot)
{
	struct cqhci_host *host = cqhci_host_from_crypto_profile(profile);
	u8 data_unit_mask;
	int cap_idx;

	if (!cqhci_is_crypto_enabled(host) ||
	    !cqhci_keyslot_valid(host, slot))
		return -EINVAL;
	if (!host->crypto_priv)
		return -ENODEV;
	if (IS_ENABLED(CONFIG_QTI_HW_KEY_MANAGER) &&
	    key->crypto_cfg.key_type != BLK_CRYPTO_KEY_TYPE_HW_WRAPPED)
		return -EOPNOTSUPP;

	data_unit_mask = cqhci_crypto_qti_data_unit_mask(
		key->crypto_cfg.data_unit_size);
	if (!data_unit_mask)
		return -EINVAL;

	cap_idx = cqhci_crypto_qti_find_cap(host,
					    key->crypto_cfg.crypto_mode,
					    data_unit_mask);
	if (cap_idx < 0)
		return cap_idx;

	return crypto_qti_keyslot_program(host->crypto_priv, key, slot,
					  data_unit_mask, cap_idx);
}

static int cqhci_crypto_qti_keyslot_evict(
		struct blk_crypto_profile *profile,
		const struct blk_crypto_key *key, unsigned int slot)
{
	struct cqhci_host *host = cqhci_host_from_crypto_profile(profile);

	if (!cqhci_is_crypto_enabled(host) ||
	    !cqhci_keyslot_valid(host, slot))
		return -EINVAL;
	if (!host->crypto_priv)
		return -ENODEV;

	return crypto_qti_keyslot_evict(host->crypto_priv, slot);
}

static int cqhci_crypto_qti_derive_sw_secret(
		struct blk_crypto_profile *profile,
		const u8 *wrapped_key, size_t wrapped_key_size,
		u8 secret[BLK_CRYPTO_SW_SECRET_SIZE])
{
	struct cqhci_host *host = cqhci_host_from_crypto_profile(profile);

	if (!host->crypto_priv)
		return -ENODEV;
	if (wrapped_key_size > UINT_MAX)
		return -E2BIG;

	return crypto_qti_derive_raw_secret(host->crypto_priv, wrapped_key,
					    (unsigned int)wrapped_key_size,
					    secret,
					    BLK_CRYPTO_SW_SECRET_SIZE);
}

static const struct blk_crypto_ll_ops cqhci_crypto_qti_ll_ops = {
	.keyslot_program = cqhci_crypto_qti_keyslot_program,
	.keyslot_evict = cqhci_crypto_qti_keyslot_evict,
	.derive_sw_secret = cqhci_crypto_qti_derive_sw_secret,
};

static int cqhci_crypto_qti_init_crypto(struct cqhci_host *host)
{
	struct mmc_host *mmc = host->mmc;
	struct device *dev = mmc_dev(mmc);
	struct resource *ice_res, *hwkm_res;
	void __iomem *hwkm_mmio = NULL;
	struct blk_crypto_profile *profile = &mmc->crypto_profile;
	unsigned int cap_idx;
	bool aes_256_xts_supported = false;
	int err;

	if (!(cqhci_readl(host, CQHCI_CAP) & CQHCI_CAP_CS))
		goto no_crypto;

	host->crypto_capabilities.reg_val =
		cpu_to_le32(cqhci_readl(host, CQHCI_CCAP));
	if (!host->crypto_capabilities.num_crypto_cap)
		goto no_crypto;

	host->crypto_cfg_register =
		(u32)host->crypto_capabilities.config_array_ptr * 0x100;
	host->crypto_cap_array = devm_kcalloc(dev,
			host->crypto_capabilities.num_crypto_cap,
			sizeof(host->crypto_cap_array[0]), GFP_KERNEL);
	if (!host->crypto_cap_array)
		return -ENOMEM;

	for (cap_idx = 0;
	     cap_idx < host->crypto_capabilities.num_crypto_cap; cap_idx++) {
		host->crypto_cap_array[cap_idx].reg_val =
			cpu_to_le32(cqhci_readl(host, CQHCI_CRYPTOCAP +
						cap_idx * sizeof(__le32)));
		if (host->crypto_cap_array[cap_idx].algorithm_id ==
				CQHCI_CRYPTO_ALG_AES_XTS &&
		    host->crypto_cap_array[cap_idx].key_size ==
				CQHCI_CRYPTO_KEY_SIZE_256 &&
		    host->crypto_cap_array[cap_idx].sdus_mask)
			aes_256_xts_supported = true;
	}
	if (!aes_256_xts_supported)
		goto no_crypto;

	ice_res = platform_get_resource_byname(host->pdev, IORESOURCE_MEM,
					       "cqhci_ice");
	if (!ice_res) {
		dev_dbg(&host->pdev->dev, "CQHCI ICE resource not present\n");
		goto no_crypto;
	}

	host->icemmio = devm_ioremap(&host->pdev->dev, ice_res->start,
				     resource_size(ice_res));
	if (!host->icemmio)
		return -ENOMEM;

	hwkm_res = platform_get_resource_byname(host->pdev, IORESOURCE_MEM,
						"cqhci_ice_hwkm");
	if (!hwkm_res && IS_ENABLED(CONFIG_QTI_HW_KEY_MANAGER)) {
		dev_err(dev, "QTI HWKM registers missing from Venus platform resources\n");
		return -ENODEV;
	}
	if (hwkm_res) {
		hwkm_mmio = devm_ioremap_resource(&host->pdev->dev, hwkm_res);
		if (IS_ERR(hwkm_mmio))
			return PTR_ERR(hwkm_mmio);
	}

	err = crypto_qti_init_crypto(&host->pdev->dev, host->icemmio,
				     hwkm_mmio, &host->crypto_priv);
	if (err) {
		dev_err(dev, "Qualcomm CQHCI ICE/HWKM init failed: %d\n", err);
		return err;
	}

	err = devm_blk_crypto_profile_init(dev, profile,
					   cqhci_num_keyslots(host));
	if (err) {
		crypto_qti_disable(host->crypto_priv);
		return err;
	}

	profile->ll_ops = cqhci_crypto_qti_ll_ops;
	profile->max_dun_bytes_supported = 4;
	profile->key_types_supported =
		IS_ENABLED(CONFIG_QTI_HW_KEY_MANAGER) ?
		BLK_CRYPTO_KEY_TYPE_HW_WRAPPED : BLK_CRYPTO_KEY_TYPE_RAW;
	profile->dev = dev;
	for (cap_idx = 0;
	     cap_idx < host->crypto_capabilities.num_crypto_cap; cap_idx++) {
		const union cqhci_crypto_cap_entry *cap =
			&host->crypto_cap_array[cap_idx];

		if (cap->algorithm_id == CQHCI_CRYPTO_ALG_AES_XTS &&
		    cap->key_size == CQHCI_CRYPTO_KEY_SIZE_256)
			profile->modes_supported[BLK_ENCRYPTION_MODE_AES_256_XTS] |=
				cap->sdus_mask * MINIMUM_DUN_SIZE;
	}

	mmc->caps2 |= MMC_CAP2_CRYPTO;
	host->caps |= CQHCI_TASK_DESC_SZ_128;
	dev_info(dev, "Venus QTI CQHCI ICE/HWKM crypto initialized (%u keyslots)\n",
		 cqhci_num_keyslots(host));
	return 0;

no_crypto:
	host->crypto_capabilities.reg_val = 0;
	mmc->caps2 &= ~MMC_CAP2_CRYPTO;
	return 0;
}

static int cqhci_crypto_qti_enable(struct cqhci_host *host)
{
	int err;

	if (!cqhci_host_is_crypto_supported(host))
		return 0;
	if (!host->crypto_priv)
		return -ENODEV;

	err = crypto_qti_enable(host->crypto_priv);
	if (err) {
		dev_err(mmc_dev(host->mmc), "QTI CQHCI crypto enable failed: %d\n", err);
		crypto_qti_disable(host->crypto_priv);
		return err;
	}

	host->caps |= CQHCI_CAP_CRYPTO_SUPPORT;
	return 0;
}

static void cqhci_crypto_qti_disable(struct cqhci_host *host)
{
	host->caps &= ~CQHCI_CAP_CRYPTO_SUPPORT;
	if (host->crypto_priv)
		crypto_qti_disable(host->crypto_priv);
}

static int cqhci_crypto_qti_resume(struct cqhci_host *host)
{
	if (!cqhci_host_is_crypto_supported(host))
		return 0;
	if (!host->crypto_priv)
		return -ENODEV;
	return crypto_qti_resume(host->crypto_priv);
}

static int cqhci_crypto_qti_debug(struct cqhci_host *host)
{
	if (!host->crypto_priv)
		return -ENODEV;
	return crypto_qti_debug(host->crypto_priv);
}

static int cqhci_crypto_qti_recovery_finish(struct cqhci_host *host)
{
	if (!host->mmc->crypto_profile.num_slots)
		return 0;
	blk_crypto_reprogram_all_keys(&host->mmc->crypto_profile);
	return 0;
}

void cqhci_crypto_qti_set_vops(struct cqhci_host *host)
{
	cqhci_crypto_set_vops(host, &cqhci_crypto_qti_variant_ops);
}
EXPORT_SYMBOL_GPL(cqhci_crypto_qti_set_vops);

MODULE_DESCRIPTION("Xiaomi Venus Qualcomm CQHCI ICE/HWKM Crypto Support");
MODULE_LICENSE("GPL v2");
