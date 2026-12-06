#!/bin/sh
# /init of the QEMU hal test (qemu_test.sh hal): run the stock hal from the stock root (mtd3,
# read only, data overlay in RAM) with and without the stock libcrashlog preload, under the
# default top-down mmap layout and under the legacy (2.6.31-style, bottom-up) layout, and record
# how far it gets. Nothing writes the flash copy.
export PATH=/bin
mount -t proc proc /proc
mount -t sysfs sys /sys
mount -t devtmpfs dev /dev
mkdir -p /mnt/ram
mount -t squashfs -o ro /dev/mtdblock3 /mnt/root || echo "RESULT root_mount=FAIL"
mount -t jffs2 -o ro /dev/mtdblock4 /mnt/data || echo "RESULT data_mount=FAIL"
mount -t tmpfs tmpfs /mnt/ram
mkdir -p /mnt/ram/u /mnt/ram/w /mnt/new
mount -t overlay overlay -o lowerdir=/mnt/data:/mnt/root,upperdir=/mnt/ram/u,workdir=/mnt/ram/w /mnt/new
R=/mnt/new
mount -t proc proc $R/proc
mount -t sysfs sys $R/sys
mount -o bind /dev $R/dev
mount -t tmpfs tmpfs $R/var/volatile 2>/dev/null || mount -t tmpfs tmpfs $R/var
mkdir -p $R/var/volatile/watchdog $R/var/volatile/run $R/var/volatile/log $R/var/volatile/tmp 2>/dev/null
echo "=== uname"; uname -a
echo "=== layout sysctl: $(cat /proc/sys/vm/legacy_va_layout 2>&1) randomize: $(cat /proc/sys/kernel/randomize_va_space)"

run_case() {  # $1 name, $2 preload (empty = none), $3 legacy layout 0/1, $4 seconds
    echo "=== CASE $1 preload='$2' legacy=$3"
    echo "$3" > /proc/sys/vm/legacy_va_layout
    dmesg -c > /dev/null
    chroot $R /bin/sh -c "LD_PRELOAD=$2 exec /usr/bin/hal -f -s" > /tmp/hal.$1.out 2>&1 &
    pid=$!
    sleep 2
    echo "--- maps (first 40 lines) of pid $pid"
    head -40 /proc/$pid/maps 2>/dev/null
    sleep "$4"
    if kill -0 $pid 2>/dev/null; then
        echo "RESULT $1 alive_after=$(( $4 + 2 ))s threads=$(ls /proc/$pid/task 2>/dev/null | wc -l)"
        kill -9 $pid; for t in $(pidof hal); do kill -9 $t; done
    else
        wait $pid; echo "RESULT $1 exited status=$?"
    fi
    echo "--- hal output (last 25 lines)"; tail -25 /tmp/hal.$1.out
    echo "--- kernel"; dmesg | grep -E "SIGSEGV|epc|ra  =|hal" | head -12
    echo "RESULT $1 segv=$(dmesg | grep -c 'SIGSEGV to hal')"
    sleep 1
}

run_case crash_topdown /lib/libcrashlog.so 0 6
run_case crash_legacy /lib/libcrashlog.so 1 6
run_case plain_topdown "" 0 6
run_case plain_legacy "" 1 6
echo "=== done"
poweroff -f
