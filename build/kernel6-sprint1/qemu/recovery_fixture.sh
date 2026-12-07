#!/bin/sh
# Prepare a private mtd4 copy with the recovery services' real inputs and test-only keys.
set -eu
export PATH=/bin
mount -t proc proc /proc
mount -t devtmpfs dev /dev
mount -t jffs2 /dev/mtdblock4 /mnt/data
cd /mnt/data
if [ ! -d upper ]; then
    mkdir upper work
    for name in * .[!.]* ..?*; do
        [ -e "$name" ] || [ -L "$name" ] || continue
        case "$name" in upper|work) continue ;; esac
        mv "$name" upper/
    done
fi

mkdir -p upper/data/kernel6/6.18.65-harmony-k6s1e upper/home/root/.ssh upper/etc/dropbear
cp /fixture/supplicant upper/data/kernel6/6.18.65-harmony-k6s1e/wpa_supplicant
# Malta has the Wi-Fi stack built in. An empty load.list selects the same module/supplicant path.
: > upper/data/kernel6/6.18.65-harmony-k6s1e/load.list
cat > upper/etc/wpa_supplicant.conf <<'EOF'
ctrl_interface=/var/run/wpa_supplicant
network={
    ssid="Sprint1f-QEMU"
    psk="sprint1f-fixture-only"
    proto=RSN
}
EOF
db=/fixture/dropbearmulti
"$db" dropbearkey -t ed25519 -f upper/.qemu-client-key > /tmp/client-key
grep '^ssh-ed25519 ' /tmp/client-key > upper/home/root/.ssh/authorized_keys
rm -f upper/etc/dropbear/dropbear_ed25519_host_key
"$db" dropbearkey -t ed25519 -f upper/etc/dropbear/dropbear_ed25519_host_key > /tmp/host-key
mkdir -p upper/data/rootssh/bin
rm -f upper/data/rootssh/bin/dropbearmulti
cp "$db" upper/data/rootssh/bin/dropbearmulti

# One entry fully moved and one rename with both links surviving, as after an interrupted move.
echo completed > .qemu-already-flat
echo resume > upper/.qemu-resume
ln upper/.qemu-resume .qemu-resume
ln -s /nonexistent upper/.qemu-dangling
echo upper > upper/.qemu-collision
echo top > .qemu-collision
: > .restore-stock-data
sync
cd /
umount /mnt/data
echo 'RESULT recovery_fixture=OK'
while :; do sleep 60; done
