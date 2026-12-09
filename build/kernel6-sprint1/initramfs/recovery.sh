#!/bin/sh
# The recovery root is the initramfs. Only these two services are started;
# neither stock rcS nor the Melodious services run without persistent storage.
/sbin/ifconfig lo up
if [ -x /ram/wpa_supplicant ] && [ -s /etc/wpa_supplicant.conf ] &&
    /ram/wpa_supplicant -B -Dnl80211 -iath0 -c/etc/wpa_supplicant.conf; then
    /sbin/udhcpc -b -S -t 5 -T 2 -A 20 -i ath0 -p /var/run/udhcpc.pid
else
    echo '<3>sprint1c-init: recovery Wi-Fi could not start' > /dev/kmsg
fi
if [ -x /ram/dropbear ] && [ -s /etc/recovery-host-key ] &&
    [ -s /home/root/.ssh/authorized_keys ]; then
    exec /ram/dropbear -F -E -s -r /etc/recovery-host-key
fi
echo '<3>sprint1c-init: recovery SSH needs the existing host and authorized keys' > /dev/kmsg
