# Melodious 2.6.0-rc3

Third release candidate for 2.6.0, with bug fixes since [2.6.0-rc2](https://github.com/schlambos/harmony-hub-control/releases/tag/v2.6.0-rc2). Hub software and all apps (desktop, Android and iOS) are rebuilt for this release. [2.5.0](https://github.com/schlambos/harmony-hub-control/releases/tag/v2.5.0) stays the stable release.

**Android users still on 2.5.0: uninstall 2.5.0 first.** The signing key changed at rc1, so rc3 won't install over 2.5.0. Saved hubs in the app are cleared; nothing on the hub changes. If you are already on 2.6.0-rc1 or 2.6.0-rc2, install rc3 over it directly.

## What's fixed

### Install and update

- Full-storage installs no longer fail partway and check space before writing anything (#452, #455).
- Hubs with 32 MB of memory can update by staging on spare flash or in smaller batches (#453, #456, #466, #502, #460).
- A dropped Wi-Fi link during hub uploads retries instead of failing (#456, #503).
- Setup Wizard, desktop updater and installers show plain-English errors with a next step (#479, #505).
- The Setup Wizard now installs the hub software from its own release and always passes the SSH key from the root step, instead of stopping before the install starts (#509).
- Before-you-start checks in the Setup Wizard show detected hubs and power or cable steps upfront (#480).
- Setup no longer gets stuck when a hub stops at firmware update status 4 (#402, #497).

### Screen remotes

- Screen remote pairing guides you through the first sync with the cradle step and live status (#481, #505).
- Custom remote backgrounds now reach the remote on sync (#462, #505).
- Large backgrounds are sized small enough so syncing no longer reboots the hub (#463, #505).
- Screen remote settings such as brightness and timeout stay put across syncs (#473, #496).
- Favourites made in the Harmony app now keep their names so favourites and action tiles save (#310, #505).
- Home Assistant devices with a screen offer Remote screen rows (#310, #505).
- Editing a device's screen rows keeps existing rows instead of appending every remaining command (#310, #505).
- Updated icon 215 in @HGBaum's CC0 icon set (#310, #505).

### Activities and devices

- Home Assistant and other network device commands in activity end steps now run (#464, #485).
- Bluetooth streamer arrow and OK keys work on the activity remote (#461, #494).
- Sequences can be assigned to on-screen buttons on web and desktop (#465, #499, #505).
- Home Control buttons on Companion remotes are no longer overridden by leftover Logitech settings (#468, #486).
- Devices with hidden references can be deleted, and real uses are named plainly (#469, #505).
- Removed Hue and other Logitech-added home-control devices stay removed across reboots and can be added back (#504, #506).

### Catalog

- Logitech sign-in and device codes work again after Logitech switched off a server (#470, #478).

### Apps

- Android notification icons are readable in dark mode (#476, #488).
- The activity's MQTT state shows the activity it is starting during transitions (@MiQ71, #474).
- The README now lists the community Web Gateway (Docker), a browser remote maintained by @DonPablo1010.

### Behind the scenes

- Pre-release hub-type gate verifies clean, low-flash, low-memory, Extender and Harmony-NG upgrades before publishing (#482).
- Installer parity checks keep Python, PowerShell and desktop update decisions identical (#483).
- Desktop and Android update checks work across a future repository rename (#501).

## How to update

Your devices, activities, buttons and settings are kept. Back up your hub first.

1. **Desktop app.** The older release-candidate app may not see rc3 as an update. Download `Melodious-2.6.0-rc3` and `melodious-hub-2.6.0-rc3.zip` from this release once, install the rc3 app over your old one, then use **Reinstall / Repair Hub Software…**, **Choose a Hub Zip…** in the **Melodious** menu on Mac or **File** menu on Windows and Linux. After that, open **Settings…** in that menu and turn on **Release candidates** to see future candidates.
2. **Android.** Install `melodious-2.6.0-rc3.apk` over rc1 or rc2 (or uninstall 2.5.0 first if you are still on 2.5.0; saved hubs in the app are cleared, nothing on the hub changes). Turn on **Release candidates** in Settings to see future candidates.
3. **iPhone and iPad.** Sideload `melodious-ios-2.6.0-rc3.ipa` (experimental; see [IOS_APP.md](https://github.com/schlambos/harmony-hub-control/blob/main/docs/IOS_APP.md)).
4. **Home Assistant.** Keep [ha-melodious 0.7.8](https://github.com/schlambos/ha-melodious/releases) (pre-release in HACS).

No desktop app? Unzip `melodious-hub-2.6.0-rc3.zip` and run its installer instead.

To go back to 2.5.0, use **Reinstall / Repair Hub Software…** with `melodious-hub-2.5.0.zip`, then restore your backup.

## Notes

- **New Android signing key** (certificate SHA-256 starts `b2215874`), carried over from rc1. Every release from rc1 onward uses it.
- **Windows antivirus:** some antivirus products flag or quarantine the Windows download because it bundles the Dropbear SSH server. See [ANTIVIRUS.md](https://github.com/schlambos/harmony-hub-control/blob/main/docs/ANTIVIRUS.md) for what is flagged and how to check a download before you allow it.
- **Updating between release candidates:** the desktop and Android update checks offer stable releases only unless **Release candidates** is turned on, and older rc apps may not see rc3, so download this candidate from the releases page. Android users still on 2.5.0 must uninstall the old app first, and saved hubs in the app are cleared.
- Report problems on [GitHub Issues](https://github.com/schlambos/harmony-hub-control/issues) with the version, hub firmware, remote model and steps. See the [2.6.0-rc2 release notes](https://github.com/schlambos/harmony-hub-control/releases/tag/v2.6.0-rc2) and [2.6.0-rc1 release notes](https://github.com/schlambos/harmony-hub-control/releases/tag/v2.6.0-rc1) for earlier 2.6.0 changes and known limitations.

## Thanks

Thanks to everyone who reported issues and tested fixes: @clemon79, @DrFate09, @HGBaum, @jluc2808, @KCraw, @Khornthael, @kikendo, @KlausFindus, @MiQ71, @mrklarth, @nephster13, @ps613, @quack3d, @vcolfari, @way-lo.
