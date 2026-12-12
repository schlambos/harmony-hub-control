# Melodious 2.6.0-rc2.1

A small follow-up to [2.6.0-rc2](https://github.com/schlambos/harmony-hub-control/releases/tag/v2.6.0-rc2).
The hub installers and desktop app are new; the Android and iOS apps are the rc2 files, attached
again unchanged. [2.5.0](https://github.com/schlambos/harmony-hub-control/releases/tag/v2.5.0) stays
the stable release.

## What's fixed

- Updating a hub that is almost out of flash no longer fails partway and rolls back, and if there
  truly isn't room, the update says so before changing anything (#452).
- Hubs with 32 MB of memory can update again: the installer checks memory before sending anything, and uses spare flash when memory is short (#453).

## How to update

Your devices, activities, buttons and settings are kept. Back up your hub first.

1. **Desktop app and hub.** Download `Melodious-2.6.0-rc2.1` and
   `melodious-hub-2.6.0-rc2.1.zip` from this release, install the app over the rc2 app, then use
   **Reinstall / Repair Hub Software…**, **Choose a Hub Zip…** in the **Melodious** menu on Mac or
   **File** menu on Windows and Linux. The rc2 desktop app doesn't show rc2.1 as an update, so download the new app from this page.
2. **Android.** Unchanged from rc2: `melodious-2.6.0-rc2.apk`, the same build attached to the
   rc2 release. Keep the rc2 app you already have, or install this one over it.
3. **iPhone and iPad.** Unchanged from rc2: `melodious-ios-2.6.0-rc2.ipa`, the same build attached
   to the rc2 release.
4. **Home Assistant.** Keep
   [ha-melodious 0.7.8](https://github.com/schlambos/ha-melodious/releases) (pre-release in HACS).

No desktop app? Unzip `melodious-hub-2.6.0-rc2.1.zip` and run its installer instead.

To go back to 2.5.0, use **Reinstall / Repair Hub Software…** with `melodious-hub-2.5.0.zip`, then
restore your backup.

## Thanks

@jluc2808 for reporting the full-hub failure.