// SPDX-License-Identifier: GPL-2.0-only
/*
 * mtd-rw - make Hub 2's cache partition (mtd5) writable until the next reboot.
 *
 * Modified from mtd-rw by Joseph C. Lehner, https://github.com/jclehner/mtd-rw at
 * commit e87767395a6d27380196702f5f7bf98e92774f3f (the commit OpenWrt's packages
 * feed pins in kernel/mtd-rw/Makefile), GPL-2.0:
 *
 *   Copyright (C) 2016 Joseph C. Lehner <joseph.c.lehner@gmail.com>
 *
 *   This program is free software; you can redistribute it and/or modify
 *   it under the terms of the GNU General Public License as published by
 *   the Free Software Foundation; version 2 of the License.
 *
 *   This program is distributed in the hope that it will be useful,
 *   but WITHOUT ANY WARRANTY; without even the implied warranty of
 *   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *   GNU General Public License for more details.
 *
 * Changes from upstream (2026-12-07, for build/kernel6-sprint1):
 * - Only mtd index 5 is touched, and only if it is labelled "cache", is
 *   0x500000 bytes and is currently read-only. Every other partition is left
 *   alone; there is no "unlock all" mode and no i_want_a_brick parameter.
 * - The kernel this targets (ce123215, CONFIG_TRIM_UNUSED_KSYMS=y) does not
 *   export get_mtd_device/put_mtd_device. They are called at their addresses
 *   in that kernel, from kernel-check.h, which tools/mtd-rw/gen-kernel-check.py
 *   generates from the image's own bytes and System.map. Before any call the
 *   module compares the code of get_mtd_device, __get_mtd_device,
 *   put_mtd_device and __put_mtd_device (and linux_banner) with those bytes
 *   and refuses to load on any difference.
 * - The flag change lives in RAM only. ce123215 has no CONFIG_MODULE_UNLOAD,
 *   so the module stays loaded and a reboot restores the read-only flag.
 */

#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/mtd/mtd.h>
#include <linux/err.h>

#include "kernel-check.h"

#define MOD_INFO KERN_INFO "mtd-rw: "
#define MOD_ERR KERN_ERR "mtd-rw: "

#define TARGET_INDEX 5
#define TARGET_NAME "cache"
#define TARGET_SIZE 0x500000ULL

typedef struct mtd_info *(*get_mtd_device_t)(struct mtd_info *, int);
typedef void (*put_mtd_device_t)(struct mtd_info *);

static int same_bytes(const struct kernel_check *check)
{
	const unsigned char *code = (const unsigned char *)check->address;
	unsigned long i;

	for (i = 0; i < check->size; i++)
		if (code[i] != check->bytes[i])
			return 0;
	return 1;
}

static int same_string(const char *a, const char *b)
{
	while (*a && *a == *b) {
		a++;
		b++;
	}
	return *a == *b;
}

static int __init mtd_rw_init(void)
{
	get_mtd_device_t get = (get_mtd_device_t)KERNEL_GET_MTD_DEVICE;
	put_mtd_device_t put = (put_mtd_device_t)KERNEL_PUT_MTD_DEVICE;
	struct mtd_info *mtd;
	unsigned int i;
	int err = -EPERM;

	for (i = 0; i < ARRAY_SIZE(kernel_checks); i++) {
		if (!same_bytes(&kernel_checks[i])) {
			printk(MOD_ERR "%s at 0x%08lx differs from " KERNEL_CHECK_IMAGE
			       "; not loading\n", kernel_checks[i].name, kernel_checks[i].address);
			return -ENOEXEC;
		}
	}
	printk(MOD_INFO "kernel code matches " KERNEL_CHECK_IMAGE " (%u ranges)\n",
	       (unsigned int)ARRAY_SIZE(kernel_checks));

	mtd = get(NULL, TARGET_INDEX);
	if (IS_ERR(mtd)) {
		printk(MOD_ERR "mtd%d: error %ld\n", TARGET_INDEX, PTR_ERR(mtd));
		return PTR_ERR(mtd);
	}
	if (mtd->index != TARGET_INDEX || !mtd->name || !same_string(mtd->name, TARGET_NAME) ||
	    mtd->size != TARGET_SIZE) {
		printk(MOD_ERR "mtd%d is not the 5 MiB cache partition; not changed\n", TARGET_INDEX);
	} else if (mtd->flags & MTD_WRITEABLE) {
		printk(MOD_ERR "mtd%d is already writable; not changed\n", TARGET_INDEX);
		err = -EEXIST;
	} else {
		mtd->flags |= MTD_WRITEABLE;
		printk(MOD_INFO "mtd%d (%s): writable until the next reboot\n", TARGET_INDEX,
		       mtd->name);
		err = 0;
	}
	put(mtd);
	return err;
}

module_init(mtd_rw_init);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("Joseph C. Lehner <joseph.c.lehner@gmail.com>");
MODULE_DESCRIPTION("Make Hub 2's mtd5 (cache) writable until reboot; from jclehner/mtd-rw e877673");
MODULE_VERSION("1-hub2");
