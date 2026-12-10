# Melodious 2.6.0-rc1

First release candidate for 2.6.0. Features are frozen; later candidates only fix bugs.
[2.5.0](https://github.com/schlambos/harmony-hub-control/releases/tag/v2.5.0) stays the stable
release. Anything not yet tried on real hardware is listed under
[Known limitations](#known-limitations).

**Android users: uninstall 2.5.0 first.** The app is signed with a new key, so it won't install
over the old one. Saved hubs in the app are cleared; nothing on the hub changes.

## What you will notice

- **Holds and sequences on any key.** Hard keys and on-screen buttons can start an activity or run
  a sequence on press or hold (#248, #369).
- **Favorites and action tiles.** Edit favorite channels with logos (@mirsadone, #240), and add
  tiles that run a command (@HGBaum, #310).
- **Screens and keys keep your edits** when they rebuild or Home Assistant pushes (#276, #310).
- **Full backup and restore**, to the same hub or a new one, now on Android too (#360).
- **Switch between hubs** in the desktop and Android apps (#282).
- **Faster web remote**, and the 60-second engine freeze is gone.

## What's new

### Setup and install

- The root tool gets past hubs stuck on error 203 (#377).
- The installers clean up Harmony-NG leftovers before installing (#303).
- `--ssh-key-only on` turns off SSH password logins (#299).
- Melodious logs live in RAM. A small file on flash keeps the last boot's errors (System → Logs →
  Before the last reboot).
- Backups now include everything: time zone, NTP, two-screen settings, backgrounds and images.
- The Linux Setup Wizard is confirmed on Ubuntu (@apnar, #302). Gentoo ebuild added (@SDNick484).

### Remotes

- Activity icons from a symbol or your own image, and a sync of your Logitech images (@mirsadone).
- Favorite channels with logos, and action tiles that run a command (@mirsadone, #240; @HGBaum,
  #310). Favorites show only in the default Watch TV activity.
- Icon picker with the 98 Elite icons (@HGBaum, #310).
- Rename, reorder, hide and set icons on device screen rows (#310). Set device-mode hard keys (#276).
- Sequences on hard keys (#369), and a Sequences editor on web and desktop.
- Hold a command for 0.5 to 5 s as an activity start step, for example to open an LG app (#248).

### Devices

- The hub remembers each device's input across reboots, and Fix it corrects it without sending
  anything (#307).
- Remove Hue and other devices added in the Logitech app (#352).
- Re-pair Sony, Shield, network TVs and Bluetooth devices from the device page (@apnar, #290, #315).

### Activities

- "Also turn on with this activity": a device that only powers on and off (#292).
- MQTT reports whether each activity start or stop worked (#291).

### Apps

- Hub switcher in desktop and Android (#282).
- Android: Back up and restore, and a Favorite channels editor.
- Optional Docker web gateway (@DonPablo1010, #320, #332).

### Home Assistant

- [ha-melodious 0.7.8](https://github.com/schlambos/ha-melodious/releases) (pre-release in HACS).

## What's fixed

- Home Assistant and network TV commands were never sent on firmware 4.11.6 (#326, ha-melodious#36).
- The hub engine could freeze for 60 seconds, and `main` builds briefly failed to start (#362).
- One failed activity step stopped the rest (#294).
- Screen remotes refused stock Bluetooth devices (#308, #288).
- Bluetooth keyboard on Android 14 hosts (@OrganoidSchnitzel, #264).
- Screen remote sync loops and stuck setup screens (#300, #296).
- Device screens on hubs without a Touch map (#297).
- Leftover Logitech Home Control bindings overrode yours (#301).
- Android number and color keys were unreachable (#277, #337).
- Android Bluetooth keyboard setup matches the web app (#287).
- Roku fell back to IR (#324). Sony BRAVIA didn't wake from standby (#326).
- LG webOS fixes from a live OLED C4 test, including dropped connections (#335).
- IR learning saved broken commands (ha-melodious#30).
- The IR editor could break Home Assistant devices (ha-melodious#32).
- Catalog devices needing a new IR protocol couldn't be imported (#285, #289, #325).
- Saves failed through the Docker or Unraid proxy.
- Restore started before the hub was ready (@apnar, #283).
- Desktop update leftovers stayed in hub memory (@mirsadone, #338).
- The Android build script failed on some Macs (#391).
- The home-control device list failed on hubs with many lights (#352).
- Security: other websites can no longer change hub settings, and passwords stay out of backups.

## rc1: please test

Back up your hub first. Then try activities, taps, holds, sequences, Bluetooth pairing, and your
existing buttons. On an Elite, try favorites and an action tile. If you're on firmware 4.11.6, try
Home Assistant and network TV commands.

Report problems on [GitHub Issues](https://github.com/schlambos/harmony-hub-control/issues) with the
version, hub firmware, remote model and steps.

## How to update

Your devices, activities, buttons and settings are kept.

1. **Desktop app.** Install `Melodious-2.6.0-rc1` over the old one.
2. **Hub.** In the desktop app, open Settings → Updates → Reinstall / repair hub software…, choose
   `melodious-hub-2.6.0-rc1.zip` from this release, and let it run. (Update hub… only offers
   stable releases, so it won't show a release candidate.)
3. **Android.** Uninstall 2.5.0, then install `melodious-2.6.0-rc1.apk`.
4. **Home Assistant.** Turn on pre-releases for Melodious in HACS and update to 0.7.8.

No desktop app? Unzip `melodious-hub-2.6.0-rc1.zip` and run its installer instead.

To go back, use Reinstall / repair hub software… with `melodious-hub-2.5.0.zip`, then restore your
backup.

## Upgrade notes

- **New Android signing key** (certificate SHA-256 starts `b2215874`). Every release from now on
  uses it.
- On first boot, old flash logs are folded into the new log file and deleted, which frees flash.
- Some antivirus tools flag the Windows download because it contains Dropbear, an open-source SSH
  server copied to the hub. It isn't malware ([details](https://github.com/schlambos/harmony-hub-control/blob/main/docs/ANTIVIRUS.md)).

## Known limitations

| Feature | Status |
| --- | --- |
| Desktop app and Setup Wizard (Windows, macOS, Linux) | Tested |
| Nintendo Switch 2 wake | Tested |
| LG webOS over the network | Experimental |
| `--turn-off` / `--turn-on`, multi-remote, USB Ethernet | Experimental |
| iPhone and iPad app | Experimental, sideload only |
| Docker web gateway | Optional, no built-in sign-in |

**Not yet tried on real hardware:** holds and sequences on keys, action tiles, icon previews,
device screen edits, backup and restore v3, the hub switcher, remembered inputs, the power-only
job, MQTT outcomes, RAM logs, the faster web remote, the 4.11.6 fix, the 203 fix, and the
Bluetooth repair.

**Still open:** Elite long press (#384), Account Conflict (#380), Elite pairing (#278).

## Thanks

@apnar, @AXEBro, @cweihrauch01, @davidh62, @DonPablo1010, @EDelsman, @Fietspomp86, @gaetan-petit,
@HGBaum, @jeffp92, @jluc2808, @jongyrocka, @jupbek, @keanemachine, @KlausFindus, @Lupick, @migsun,
@mirsadone, @nephster13, @OrganoidSchnitzel, @papillou, @PlastikSchmelzer, @poudenes, @raffe1234,
@saucep, @SDNick484, @simoncarrington1973-maker, @smokeymount, @tbowmo, @timothyallan, @way-lo,
@yoyotogblo
