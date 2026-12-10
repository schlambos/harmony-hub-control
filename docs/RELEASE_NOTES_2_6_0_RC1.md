# Melodious 2.6.0-rc1

This is the first release candidate for 2.6.0. The feature list is frozen. Any
later candidates will fix bugs found in this build. [Melodious 2.5.0][stable]
is still the stable release.

## What's new

- **More control over your remote buttons.** Assign activities and sequences to
  hard-key presses or holds. Edit the steps, waits and holds in a sequence from
  the web or desktop app as well as Android. Edits reach every remote that runs
  the sequence. Timed holds work for IR and Bluetooth commands.
- **More ways to use a screen remote.** Edit favorite TV channels and upload
  logos, or add a favorite that runs a device command, such as turning on a
  Home Assistant scene. Favorites appear on the remote only in the hub's
  default activity for watching TV. The on-screen button picker now shows
  previews of the icons drawn by an Elite.
- **Back up and restore from Android, web or desktop.** Restore a full backup
  from the same hub or move your setup to a different hub. The restore tells
  you what it skips. On another hub, bringing over Logitech account files is
  optional and off by default.
- **Switch hubs in the desktop and Android apps.** Save multiple hubs and
  switch between them without re-entering their addresses. Each hub keeps its
  own sign-in.

## Other changes

- An activity can turn on a device without changing its input. The hub can
  remember inputs across reboots, and you can correct the remembered input
  without sending a command. MQTT can now report whether an activity started
  or stopped successfully.
- The hub now takes a more direct route to the Harmony engine when you use the
  web remote. Melodious keeps its routine logs in RAM to reduce flash writes and
  saves a small record of boots and errors that you can read after a restart.
- Fixes include Bluetooth pairing, offline screen-remote setup, device-screen
  rows that lost edits, and importing Logitech catalog devices with the IR
  protocols they need. If you approve a catalog lookup that needs an IR
  protocol, Melodious briefly adds the device to your Logitech account and
  removes it after the lookup.
- There is an optional [Docker web gateway](https://github.com/schlambos/harmony-hub-control/blob/main/UNRAID.md)
  for browser access through a container. If you run your own reverse proxy,
  pass the browser's original `Host` through so the hub accepts saves.

## rc1: please test

Save a full backup from your current hub before upgrading. Download the
candidate directly from its GitHub release. To try the hub build, unzip
`melodious-hub-2.6.0-rc1.zip` and run the included installer on your rooted hub.
You can also install the matching desktop app or Android APK manually.

**Android users on 2.5.0: uninstall the app before installing this candidate,
then install it fresh.** This build is signed with a new release key (the
previous key was lost), and Android will not install it over the old app.
Uninstalling clears the app's saved hub connections, so you will sign in to
your hubs again; it does not change anything on the hubs themselves.

- **Hub and remote:** After upgrading from 2.5.0, restart the hub. Start and
  stop an activity, then try taps, holds, sequences and Bluetooth pairing.
  Check that your existing button assignments still work.
- **Elite or other screen remote:** Save and sync a changed screen. On an
  Elite, try a channel favorite and an action tile in the activity marked as
  the default for watching TV. The action tile has automated coverage and
  still needs testing on a real remote.
- **Apps:** Switch between saved hubs if you have more than one. On Android,
  try exporting and restoring a backup. If you have a spare hub, check what
  the restore skips when the backup comes from a different hub.

Report problems in [GitHub Issues](https://github.com/schlambos/harmony-hub-control/issues).
Include the candidate version, app and OS, hub firmware, remote model, and
steps to reproduce. If logs help, include the relevant lines from **System →
Logs** with passwords, account files and webhook URLs removed.

## Windows antivirus and Dropbear

Some antivirus scanners flag the Windows download because it contains
`dropbearmulti`, a build of the open-source Dropbear SSH server. Scanners
can flag the embedded executable even though the Windows installer only
copies it to the Harmony Hub. Dropbear runs there and lets the installer and
your computer connect to the hub over SSH. It is not malware. The Windows
installer is unsigned, so SmartScreen can also warn on first launch. See the
[antivirus notes](https://github.com/schlambos/harmony-hub-control/blob/main/docs/ANTIVIRUS.md)
for the source and how to verify the file.

## Going back to 2.5.0

1. Download `melodious-hub-2.5.0.zip` from the [2.5.0 release][stable], extract it
   and run its installer against the same hub. Restart the hub. If you need
   to undo configuration changes, restore the backup you saved on 2.5.0
   before testing.
2. On macOS or Windows, quit the candidate desktop app and replace it with
   the 2.5.0 app for your platform.
3. On Android, Android blocks installing an older APK over a newer one.
   Uninstall the candidate, then install `melodious-2.5.0.apk`. Uninstalling
   clears the app's local settings, including saved hub connections, but does
   not erase the hub.

## Credits

Thanks to @mirsadone for the favorites editor and hub-update cleanup, to
@DonPablo1010 for the web gateway, and to @HGBaum for the CC0 icons and for
co-authoring action tiles. Thanks to everyone who reported problems and tested
fixes.

[stable]: https://github.com/schlambos/harmony-hub-control/releases/tag/v2.5.0
