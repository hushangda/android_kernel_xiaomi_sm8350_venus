# SPDX-License-Identifier: GPL-2.0
obj-$(CONFIG_ION_SYSTEM_HEAP) += ion_sys_heap.o
ion_sys_heap-y := ion_system_heap.o ion_page_pool.o
obj-$(CONFIG_ION_MSM_HEAPS) += msm_ion_heaps.o
msm_ion_heaps-objs += msm_ion.o msm_ion_dma_buf.o ion_msm_page_pool.o \
		ion_msm_system_heap.o ion_carveout_heap.o \
		ion_system_secure_heap.o ion_cma_heap.o ion_secure_util.o
msm_ion_heaps-$(CONFIG_DMABUF_HEAPS_MSM_ION) += ion_dma_heap.o

msm_ion_heaps-$(CONFIG_XIAOMI_DMA_EXTENT_POOL) += mi_extent_pool.o
msm_ion_heaps-$(CONFIG_XIAOMI_DMABUF_HUGETLB) += mi_dmabuf_hugetlb.o
