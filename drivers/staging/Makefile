# SPDX-License-Identifier: GPL-2.0
# Makefile for staging directory

obj-y				+= media/
obj-$(CONFIG_RTL8723BS)		+= rtl8723bs/
obj-$(CONFIG_OCTEON_ETHERNET)	+= octeon/
obj-$(CONFIG_VME_BUS)		+= vme_user/
obj-$(CONFIG_IIO)		+= iio/
obj-$(CONFIG_FB_SM750)		+= sm750fb/
obj-$(CONFIG_MFD_NVEC)		+= nvec/
obj-$(CONFIG_FB_TFT)		+= fbtft/
obj-$(CONFIG_MOST)		+= most/
obj-$(CONFIG_GREYBUS)		+= greybus/
obj-$(CONFIG_BCM2835_VCHIQ)	+= vc04_services/
obj-$(CONFIG_XIL_AXIS_FIFO)	+= axis-fifo/
obj-$(CONFIG_GPIB)	 	+= gpib/

ifneq ($(filter y,$(CONFIG_ASHMEM) $(CONFIG_ION) $(CONFIG_ANDROID_VSOC)),)
obj-y				+= android/
else
obj-$(CONFIG_ASHMEM)		+= android/
endif

ifeq ($(CONFIG_ARCH_LAHAINA),y)
obj-$(CONFIG_QCA_CLD_WLAN) += qcacld-3.0/
obj-$(CONFIG_CAM_RECLAIM) += cam-reclaim/
obj-$(CONFIG_MI_RECLAIM) += mi-reclaim/
endif
