#!/bin/sh
# /init of the QEMU file system test (qemu_test.sh fs): mounts the stock root (mtd3) and the
# stock data and cache (mtd4, mtd5) READ ONLY from the 16 MB flash dump (phram, stock mtdparts),
# reads every file, and writes a tar of all three to the disk (/dev/sda). MD5 of every partition
# before the mounts and after the unmounts (qemu_test.sh compares them with the backup).
export PATH=/bin
mount -t proc proc /proc
mount -t sysfs sys /sys
mount -t devtmpfs dev /dev
echo "=== uname"; uname -a
echo "=== /proc/mtd"; cat /proc/mtd
echo "=== /proc/cmdline"; cat /proc/cmdline
for i in 0 1 2 3 4 5 6; do echo "MD5before $(md5sum /dev/mtd$i)"; done

echo "=== mount -t squashfs -o ro /dev/mtdblock3 (stock root)"
if mount -t squashfs -o ro /dev/mtdblock3 /mnt/root; then echo "RESULT root_mount=OK"; else echo "RESULT root_mount=FAIL"; fi
grep mtdblock /proc/mounts
ls -l /mnt/root/sbin/init /mnt/root/bin/busybox
echo "--- /etc/init.d"; ls -l /mnt/root/etc/init.d
echo "--- hal"; find /mnt/root -name 'hal*' -exec ls -l {} \;
echo "--- luaworks"; find /mnt/root -iname '*luaworks*' -exec ls -ld {} \;
f=0; n=0
for x in $(find /mnt/root -type f); do
    n=$((n + 1)); cat "$x" > /dev/null || { f=$((f + 1)); echo "READ ERROR $x"; }
done
echo "RESULT root_files=$n read_errors=$f"
find /mnt/root -type f -exec md5sum {} \; > /tmp/root.md5 2>/tmp/root.md5.err
echo "RESULT root_md5_lines=$(wc -l < /tmp/root.md5) md5_errors=$(wc -l < /tmp/root.md5.err)"

for p in 4:data 5:cache; do
    i=${p%%:*}; d=${p#*:}
    echo "=== mount -t jffs2 -o ro /dev/mtdblock$i (stock $d)"
    if mount -t jffs2 -o ro /dev/mtdblock$i /mnt/$d; then echo "RESULT ${d}_mount=OK"; else echo "RESULT ${d}_mount=FAIL"; fi
    grep "mtdblock$i" /proc/mounts
    ls -la /mnt/$d
    f=0; n=0
    for x in $(find /mnt/$d -type f); do
        n=$((n + 1)); cat "$x" > /dev/null || { f=$((f + 1)); echo "READ ERROR $x"; }
    done
    echo "RESULT ${d}_files=$n read_errors=$f"
done

echo "=== kernel messages (squashfs, jffs2, mtd, errors)"
dmesg | grep -iE "squashfs|jffs2|mtd|phram|error|fail|warn|bug|oops" | grep -v "Unknown kernel command line"
echo "RESULT dmesg_squashfs_jffs2_errors=$(dmesg | grep -iE '(squashfs|jffs2).*(error|fail)|Failed to read block' | wc -l)"

# sd_mod is a module in the Malta test kernel; load it so the IDE disk is
# /dev/sda (without it tar would silently write a regular file in devtmpfs).
insmod /fixture/sd_mod.ko 2>/dev/null
sleep 1
tar -cf /dev/sda -C /mnt root data cache && echo "RESULT tar=OK"
umount /mnt/cache /mnt/data /mnt/root
sync
for i in 0 1 2 3 4 5 6; do echo "MD5after $(md5sum /dev/mtd$i)"; done
echo "=== done"
poweroff -f
