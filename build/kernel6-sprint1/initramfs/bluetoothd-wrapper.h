/* SPDX-License-Identifier: GPL-2.0 */
/*
 * The 6.18 BlueZ "Write Class" wrapper (see init.c: bind_bluetoothd_mgmtops()).
 *
 * Kept in its own header so tests/bluetoothd_wrapper_test.sh can read exactly the bytes
 * /init writes, the same way module-store.h / data-migration.h are shared with their
 * host tests. /init binds this script over /usr/sbin/bluetoothd; it execs the real
 * binary, which /init first bind-mounts to BT_REAL, with "-P mgmtops".
 *
 * BlueZ 4.101: -p/--plugin = "Specify plugins to load", -P/--noplugin = "Specify
 * plugins not to load" (verified against the stock binary's option table). So
 * "-P mgmtops" drops the mgmtops plugin and leaves hciops, which is what the stock
 * 2.6.31 bluetoothd used and the only mode in which hal's Write Class 0x002540
 * sticks on 6.18 (README "Hub 2 validation", proven by hand on Hub 2).
 */
#define BT_WRAPPER_SCRIPT \
	"#!/bin/sh\n" \
	"# 6.18 only: BlueZ 4.101 mgmtops reverts hal's Write Class (0x002540 -> 0x000100).\n" \
	"exec /ram/bluetoothd.real -P mgmtops \"$@\"\n"
