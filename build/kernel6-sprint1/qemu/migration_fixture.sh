#!/bin/sh
# Build disposable layouts from the already staged and provisioned QEMU copy.
set -eu
export PATH=/bin
mount -t proc proc /proc
mount -t devtmpfs dev /dev
mount -t jffs2 /dev/mtdblock4 /mnt/data
cd /mnt/data
mode=$(cat /fixture/migration-mode)

mkdir -p upper/data/resources
printf 'upper map\n' > upper/data/resources/MapList.json
printf 'upper-only sibling\n' > upper/data/resources/keep
case "$mode" in
    clean|cut)
        for name in upper/* upper/.[!.]* upper/..?*; do
            [ -e "$name" ] || [ -L "$name" ] || continue
            mv "$name" .
        done
        rmdir upper work
        printf 'flat map\n' > data/resources/MapList.json
        ln -s /nonexistent data/resources/dangling
        mkdir data/resources/empty
        chmod 710 data/resources/empty
        ;;
    mixed|collision|floor)
        mkdir -p data/resources
        printf 'flat-only sibling\n' > data/resources/unique
        if [ "$mode" = collision ]; then
            printf 'flat map\n' > data/resources/MapList.json
            mkdir data/resources/tree
            printf 'inside flat directory\n' > data/resources/tree/child
            printf 'upper leaf\n' > upper/data/resources/tree
            # A file rename interrupted between link and unlink leaves two
            # directory entries referring to the exact same inode.
            printf 'torn rename\n' > upper/data/resources/alias
            ln upper/data/resources/alias data/resources/alias
        fi
        ;;
    *) exit 1 ;;
esac

if [ "$mode" = floor ]; then
    target=$(cat /fixture/migration-free-kib)
    last=5121
    while :; do
        free=$(df -k . | awk 'NR == 2 { print $4 }')
        [ "$free" -gt "$target" ] || break
        [ "$free" -lt "$last" ] || exit 1
        last=$free
        blocks=$(((free - target + 3) / 4))
        [ "$blocks" -lt 32 ] || blocks=32
        dd if=/dev/urandom bs=4096 count="$blocks" >> upper/.migration-space 2>/dev/null
        sync
    done
fi
df -k .
sync
cd /
umount /mnt/data
echo 'RESULT migration_fixture=OK'
while :; do sleep 60; done
