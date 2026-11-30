# SPDX-License-Identifier: GPL-2.0
ccflags-y += -I$(src)			# needed for trace events

obj-$(CONFIG_ASHMEM)		+= ashmem_exports.o

ifeq ($(CONFIG_ARCH_LAHAINA),y)
obj-$(CONFIG_ASHMEM)		+= ashmem_venus.o
obj-y += ion/
obj-$(CONFIG_ANDROID_VSOC) += vsoc.o
else
obj-$(CONFIG_ASHMEM)		+= ashmem.o
endif
