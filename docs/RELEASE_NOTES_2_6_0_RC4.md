# Melodious 2.6.0-rc4

Fourth release candidate for 2.6.0, with bug fixes since
[2.6.0-rc3](https://github.com/schlambos/harmony-hub-control/releases/tag/v2.6.0-rc3).
I rebuilt the hub software and all apps (desktop, Android and iOS) for this
release. [2.5.0](https://github.com/schlambos/harmony-hub-control/releases/tag/v2.5.0)
stays the stable release.

**Android users still on 2.5.0: uninstall 2.5.0 first.** The signing key changed
at rc1, so rc4 won't install over 2.5.0. Saved hubs in the app are cleared;
nothing on the hub changes. If you are already on an earlier 2.6.0 candidate,
install rc4 over it directly.

**Update the desktop app first: older apps can't install this hub zip.** The hub
zip no longer contains Dropbear, so older desktop apps refuse it. Install the
rc4 app, then install the hub zip.

## What's fixed

### Install and update

- I removed Dropbear from the downloads, so antivirus products stop
  quarantining them. The computer needs internet once while rooting or on the
  first install, or you can pick a local `dropbearmulti` file (#515).
- Hubs short on memory can now install, using the hub's spare flash (#528).
- I fixed installs failing when the hub's backup folders are empty (#528).

### Favourites

- I made the editor show the full list the remote shows (#516, #518).
- I added favourites for Roku, Sonos and speaker activities (#516, #518).
- I made the editor say when an activity isn't the device's default, so the
  remote won't show the favourites there (#516, #518).

### Screen remotes and sync

- I made a screen remote that missed a change get it offered again, for example
  a new background (#532, #525).
- I stopped the remote setup check reporting an account conflict or suggesting
  a factory reset when nothing changed, and made it show the hub's uptime and
  free memory (#532, #525).

### Apps and desktop

- I fixed the Elite's Home Control buttons to show their light and plug icons
  (#535, #513).
- I fixed background pictures uploading from the desktop app again, which had
  been broken since 2.5.0 (#535).
- I made the pairing pop-up close when you leave the Remotes page (#535).

### Docs

- The docs now say where to find Logitech sign-in: Settings in the app's top
  menu bar, not the sidebar (@andrewjb, #524).

## How to update

Your devices, activities, buttons and settings are kept. Back up your hub first.

1. **Desktop app.** The older release-candidate app may not see rc4 as an
   update. Download `Melodious-2.6.0-rc4` and `melodious-hub-2.6.0-rc4.zip` from
   this release once, install the rc4 app over your old one, then use
   **Reinstall / Repair Hub Software…**, **Choose a Hub Zip…** in the
   **Melodious** menu on Mac or **File** menu on Windows and Linux. After that,
   open **Settings…** in that menu and turn on **Release candidates** to see
   future candidates.
2. **Android.** Install `melodious-2.6.0-rc4.apk` over an earlier candidate (or
   uninstall 2.5.0 first if you are still on 2.5.0; saved hubs in the app are
   cleared, nothing on the hub changes). Turn on **Release candidates** in
   Settings to see future candidates.
3. **iPhone and iPad.** Sideload `melodious-ios-2.6.0-rc4.ipa` (experimental;
   see [IOS_APP.md](https://github.com/schlambos/harmony-hub-control/blob/main/docs/IOS_APP.md)).
4. **Home Assistant.** Keep
   [ha-melodious 0.7.8](https://github.com/schlambos/ha-melodious/releases)
   (pre-release in HACS).

No desktop app? Unzip `melodious-hub-2.6.0-rc4.zip` and run its installer
instead. It needs internet once to fetch Dropbear, or you can give it a local
`dropbearmulti` file.

To go back to 2.5.0, use **Reinstall / Repair Hub Software…** with
`melodious-hub-2.5.0.zip`, then restore your backup.

## Notes

- **New Android signing key** (certificate SHA-256 starts `b2215874`), carried
  over from rc1. Every release from rc1 onward uses it.
- **Windows antivirus:** the downloads no longer contain the Dropbear SSH
  server, so antivirus products stop quarantining them. Dropbear is now its own
  `dropbearmulti` asset, fetched and checked when a hub needs it. See
  [ANTIVIRUS.md](https://github.com/schlambos/harmony-hub-control/blob/main/docs/ANTIVIRUS.md)
  for what was flagged and how to check a download before you allow it.
- **Updating between release candidates:** the desktop and Android update
  checks offer stable releases only unless **Release candidates** is turned on,
  and older rc apps may not see rc4, so download this candidate from the
  releases page. Android users still on 2.5.0 must uninstall the old app first,
  and saved hubs in the app are cleared.
- Report problems on
  [GitHub Issues](https://github.com/schlambos/harmony-hub-control/issues) with
  the version, hub firmware, remote model and steps. See the
  [2.6.0-rc3 release notes](https://github.com/schlambos/harmony-hub-control/releases/tag/v2.6.0-rc3)
  for earlier 2.6.0 changes and known limitations.

## Thanks

Thanks to everyone who reported issues and tested fixes: @andrewjb, @clemon79,
@cweihrauch01, @DrFate09, @HGBaum, @jluc2808, @KCraw, @Khornthael, @kikendo,
@KlausFindus, @MiQ71, @mrklarth, @nephster13, @ps613, @quack3d, @vcolfari,
@way-lo.