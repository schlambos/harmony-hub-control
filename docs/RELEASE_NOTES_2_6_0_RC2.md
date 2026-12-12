# Melodious 2.6.0-rc2

Second release candidate for 2.6.0. Bug fixes and setup tools since
[2.6.0-rc1](https://github.com/schlambos/harmony-hub-control/releases/tag/v2.6.0-rc1);
[2.5.0](https://github.com/schlambos/harmony-hub-control/releases/tag/v2.5.0) stays the stable
release.

**Android users still on 2.5.0: uninstall 2.5.0 first.** The signing key changed at rc1, so rc2
won't install over 2.5.0. Saved hubs in the app are cleared; nothing on the hub changes. If you
are already on 2.6.0-rc1, install rc2 over it directly.

## What's new

- **Release candidates switch** in Desktop and Android Settings lets you opt in to candidate update
  notices (#424, #441). Update hints now name the **Melodious** (Mac) or **File** (Windows and
  Linux) menu and its Settings window (#441).
- **Remote setup diagnostics** under Settings, Remotes in the web and desktop apps checks the hub's
  saved setup, runs a 5-minute check while a screen remote tries to sync, gives a plain-language
  verdict, and downloads a redacted report (#427).
- **Docker web gateway docs** point to the release container images (@DonPablo1010, #410).

## What's fixed

- Installing or updating on hubs with little free flash now writes one file at a time and prunes
  old backup copies when needed instead of blocking (#411, #414, #436).
- Saved boot error logs on the hub now trim to size and stop counting normal status checks as
  errors (#436).
- Setup Wizard and root tool get past hubs stuck on error 203 over LAN and USB without requiring
  router or DNS changes (#402, #377, #417, #425).
- Setup Wizard Troubleshooting now includes Wi-Fi fields so USB Wi-Fi Connect works, and adds an
  Enable XMPP button used during guided setup (#402, #419).
- LAN rooting no longer fails when two XMPP replies arrive together (@MiQ71, #438).
- Setting up a second hub in one desktop session or from the installers no longer reuses the first
  hub's Hub ID, and verifies the ID against the hub before writing (#428, #442).
- Closed a cloud-blocker gap where Logitech lookups could wait up to 60 seconds when Logitech's
  servers are unreachable, while keeping Wi-Fi checks working for LAN devices (#429).
- Roku, Sonos and HEOS devices added in the Logitech app now work after an offline hub reboot
  (@sjbowden, #420).
- Existing Philips Hue integrations initialize automatically after an offline hub reboot (@SausCode,
  #415).
- The Home Control device list no longer times out on hubs with many Hue lights or scenes (#352,
  #440).
- Remembered device inputs now appear right after a reboot instead of returning empty until a
  reload (#307, #439).
- Rebooting a hub with a running activity no longer replays Bluetooth keyboard power-on commands
  (@SausCode, #416).
- Assigning a key's first command in the activity editor on web, desktop and Android keeps the
  editor open so you can set Hold right away (#384, #443).
- Switching to 24-hour clock format on a Harmony Ultimate or other screen remote now sticks across
  syncs (#412, #446).

## How to update

Your devices, activities, buttons and settings are kept. Back up your hub first.

1. **Desktop app.** The rc1 desktop app can't see release candidates. Download
   `Melodious-2.6.0-rc2` and `melodious-hub-2.6.0-rc2.zip` from this release once, install the
   rc2 app over your old one, then use **Reinstall / Repair Hub Software…**, **Choose a Hub Zip…**
   in the **Melodious** menu on Mac or **File** menu on Windows and Linux. After that, open
   **Settings…** in that menu and turn on **Release candidates** to see future candidates.
2. **Android.** Install `melodious-2.6.0-rc2.apk` over rc1 (or uninstall 2.5.0 first if you are
   still on 2.5.0). Turn on **Release candidates** in Settings to see future candidates.
3. **Home Assistant.** Keep
   [ha-melodious 0.7.8](https://github.com/schlambos/ha-melodious/releases) (pre-release in HACS).

No desktop app? Unzip `melodious-hub-2.6.0-rc2.zip` and run its installer instead.

To go back to 2.5.0, use **Reinstall / Repair Hub Software…** with `melodious-hub-2.5.0.zip`, then
restore your backup.

## Notes

- **New Android signing key** (certificate SHA-256 starts `b2215874`), carried over from rc1. Every
  release from rc1 onward uses it.
- Some antivirus tools flag the Windows download because it contains Dropbear, an open-source SSH
  server copied to the hub. It isn't malware
  ([details](https://github.com/schlambos/harmony-hub-control/blob/main/docs/ANTIVIRUS.md)).
- Report problems on
  [GitHub Issues](https://github.com/schlambos/harmony-hub-control/issues) with the version, hub
  firmware, remote model and steps. See the
  [2.6.0-rc1 release notes](https://github.com/schlambos/harmony-hub-control/releases/tag/v2.6.0-rc1)
  for everything added earlier in 2.6.0 and known limitations.

## Thanks

@ayh20, @davidh62, @DonPablo1010, @Fietspomp86, @jluc2808, @keanemachine, @MiQ71, @mrklarth,
@nephster13, @Orange-GT3, @raffe1234, @SausCode, @sjbowden, @ToMoHH, @whoinow, @yoyotogblo
