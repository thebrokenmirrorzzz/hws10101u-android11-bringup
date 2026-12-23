# SPDX-License-Identifier: GPL-2.0-only
#
# Makefile for Hisilicon processors family
#

CFLAGS_platmcpm.o	:= -march=armv7-a

obj-y	+= hisilicon.o
obj-$(CONFIG_ARCH_HI3xxx)	+= hi3620-clkdev.o hi3620-restart.o \
				   k3_fbpaint.o k3_panic_dump.o
obj-$(CONFIG_MCPM)		+= platmcpm.o
obj-$(CONFIG_SMP)		+= platsmp.o hotplug.o headsmp.o
obj-$(CONFIG_ARCH_HI3xxx)	+= hi3620-mcu.o hi3620-edc-probe.o hi3620-gpu-power.o \
				   hi3620-gpu-dcdc.o
