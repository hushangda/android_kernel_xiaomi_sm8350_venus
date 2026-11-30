# SPDX-License-Identifier: GPL-2.0-only
ccflags-y += -I$(src)			# needed for trace events

obj-$(CONFIG_ANDROID_BINDERFS)		+= binderfs.o
obj-$(CONFIG_ANDROID_BINDER_IPC)	+= binder.o binder_alloc.o binder_netlink.o binder_pick.o
obj-$(CONFIG_ANDROID_BINDER_ALLOC_KUNIT_TEST)	+= tests/
obj-y	+= binder/
obj-$(CONFIG_ANDROID_VENDOR_HOOKS) += vendor_hooks.o
obj-$(CONFIG_ANDROID_DEBUG_KINFO)	+= debug_kinfo.o
obj-$(CONFIG_ANDROID_WRAPFD) += wrapfd/
obj-$(CONFIG_ANDROID_WRAPFD_KUNIT_TEST)	+= tests/

ifeq ($(CONFIG_ARCH_LAHAINA),y)
obj-$(CONFIG_ANDROID_VENDOR_FREEZER_COMPAT) += vendor_freezer_compat.o
obj-$(CONFIG_OPLUS_FEATURE_HANS) += oplus_hans.o
obj-$(CONFIG_OPLUS_FEATURE_LINKPOWER) += oplus_linkpower.o
obj-$(CONFIG_OPLUS_FEATURE_STABILITY_HELPER) += oplus_stability.o
obj-y += hwui_mon.o
obj-y += jank_detect_demo.o
endif
