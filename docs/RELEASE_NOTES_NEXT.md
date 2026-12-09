# Changes since 2.5

Collected here for the next release notes.

- The Logitech catalog briefly adds a device to your Logitech account, with your OK, when it needs that
  device's IR protocol, then removes it.
- Coming from Harmony-NG: the installer finds the files Harmony-NG leaves behind before it changes
  anything. It backs up and removes the `/usr/sbin/dropbearkey` link that stopped the install (#303),
  and stops with what to do when Harmony-NG is still installed. Everything else is listed and left alone.
- Key-only SSH is a setting: `--ssh-key-only on` (`-SshKeyOnly on`) starts Dropbear with `-s -g`, and
  reboots and updates keep it. Password logins stay on by default (#299).
- The security docs no longer tell you to run `passwd`, which the hub doesn't have; they show how to set
  a root password, and a new page covers the antivirus detections on the bundled Dropbear (#299).
- Setup Wizard: the Wi-Fi network field stays empty until you pick a network, and the erase screen says
  that erasing unpairs the remote. The Linux steps for USB access, Electron's sandbox and building from a
  git clone are in `desktop/README.md` (#302).
- The Setup Wizard ran end to end on Ubuntu with three hubs (#302). The Linux desktop app still runs from source.
