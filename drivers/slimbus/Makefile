# SPDX-License-Identifier: GPL-2.0
#
# Makefile for kernel SLIMbus framework.
#
obj-$(CONFIG_SLIMBUS)			+= slimbus.o
ifneq ($(CONFIG_SLIMBUS_MSM_NGD),y)
slimbus-y				:= core.o messaging.o sched.o stream.o
endif

#Controllers
obj-$(CONFIG_SLIM_QCOM_NGD_CTRL)	+= slim-qcom-ngd-ctrl.o
slim-qcom-ngd-ctrl-y			:= qcom-ngd-ctrl.o

ifeq ($(CONFIG_ARCH_LAHAINA),y)
obj-$(CONFIG_SLIMBUS_MSM_NGD) += slimbus-ngd.o
slimbus-ngd-y += slim-msm.o slim-msm-ngd.o
endif
