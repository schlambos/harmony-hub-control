#!/bin/sh
# Host test of the Harmony-NG kernel6 port (source level, no kernel build):
# the AR9330 ath9k patches are present in our sequence, harmony_cc2544 has
# the drain loop / 128-frame ring / dc check / drop warning with /dev/rffw
# kept, build.sh defaults to LZMA1 lc=1,lp=2,pb=2, and the config trims
# that were genuinely missing are in the hub, loader and recovery fragments.
#
#   sh build/kernel6-sprint1/tests/kernel6_ng_port_test.sh
#
# It fails on next before the port and passes after.
set -u
HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
K6="$HERE/.."
fail=0
ok() { echo "ok   - $1"; }
bad() { echo "FAIL - $1"; fail=1; }
check() { if [ "$1" = 0 ]; then ok "$2"; else bad "$2"; fi; }
has() { grep -q "$1" "$2"; }

# 1. ath9k AR9330 patches, renumbered after our 0009.
[ -f "$K6/patches/0010-ath9k-ar9330-radio-write-settle.patch" ]
check $? "patch 0010 (radio write settle) is present"
has 'ar9330_radio_settle' "$K6/patches/0010-ath9k-ar9330-radio-write-settle.patch"
check $? "patch 0010 settles AR9330 radio writes"
[ -f "$K6/patches/0011-ath9k-ar9330-keep-crystal-caps.patch" ]
check $? "patch 0011 (keep crystal caps) is present"
has 'ar9003_hw_write_xtal' "$K6/patches/0011-ath9k-ar9330-keep-crystal-caps.patch"
check $? "patch 0011 keeps the crystal load capacitors"
has 'hci_dev_test_flag(hdev, HCI_USER_CHANNEL)' "$K6/patches/0012-bluetooth-raw-socket-respects-user-channel.patch"
check $? "patch 0012 keeps raw sockets off a user-channel controller (codex_ble's hci1)"

# 2. harmony_cc2544: the four ported fixes, with /dev/rffw kept.
CC="$K6/drivers/harmony_cc2544.c"
has '^#define QUEUE_LEN	128' "$CC"
check $? "cc2544 QUEUE_LEN is 128"
has '^#define DRAIN_MAX	32' "$CC"
check $? "cc2544 DRAIN_MAX is 32"
has 'for (n = 0; n < DRAIN_MAX && gpiod_get_value_cansleep(c->dc); n++)' "$CC"
check $? "cc2544 irq thread drains while dc stays high"
has 'if (!tx && !gpiod_get_value_cansleep(c->dc))' "$CC"
check $? "cc2544 xfer checks dc inside xfer_lock"
has 'dropped = ++c->q_dropped' "$CC"
check $? "cc2544 counts dropped frames"
has 'rx ring full, oldest frame dropped' "$CC"
check $? "cc2544 warns on a full rx ring"
has 'fw_misc' "$CC"
check $? "cc2544 keeps /dev/rffw"

# 3. LZMA1 props 0x6d by default in both hub image paths.
[ "$(grep -c 'LZMA_EXTRA:-,lc=1,lp=2,pb=2' "$K6/build.sh")" = 2 ]
check $? "build.sh defaults both LZMA paths to lc=1,lp=2,pb=2"

# 4. Config trims: wpa trims already shipped; the kernel ones that were
#    still on in a final .config are now off in that image's fragment.
for o in CONFIG_NO_ROBUST_AV CONFIG_NO_RRM CONFIG_NO_WMM_AC; do
	has "^$o=y" "$K6/initramfs/wpa.config"
	check $? "wpa.config has $o"
done
has '^# CONFIG_SGETMASK_SYSCALL is not set' "$K6/sprint2.config"
check $? "hub fragment turns SGETMASK_SYSCALL off"
has '^# CONFIG_DEBUG_MISC is not set' "$K6/loader.config"
check $? "loader fragment turns DEBUG_MISC off"
has '^# CONFIG_SGETMASK_SYSCALL is not set' "$K6/recovery.config"
check $? "recovery fragment turns SGETMASK_SYSCALL off"
has '^# CONFIG_DEBUG_MISC is not set' "$K6/recovery.config"
check $? "recovery fragment turns DEBUG_MISC off"

[ "$fail" = 0 ] && echo "kernel6 Harmony-NG port: all checks passed"
exit "$fail"
