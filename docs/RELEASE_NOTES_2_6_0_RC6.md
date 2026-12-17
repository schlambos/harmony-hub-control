# Melodious 2.6.0-rc6

Sixth release candidate for 2.6.0, with bug fixes since
[2.6.0-rc5](https://github.com/schlambos/harmony-hub-control/releases/tag/v2.6.0-rc5).
The hub software, the desktop app and the Android app are rebuilt for this
release. The iOS app is unchanged since rc4.
[2.5.0](https://github.com/schlambos/harmony-hub-control/releases/tag/v2.5.0)
stays the stable release.

**Android users still on 2.5.0 need to uninstall 2.5.0 first.** The signing key
changed at rc1, so rc6 won't install over 2.5.0. Saved hubs in the app are
cleared and nothing on the hub changes. If you are already on an earlier 2.6.0
candidate, install rc6 over it directly.

**Coming from rc3 or earlier, update the desktop app before the hub zip.** The
hub zip no longer contains Dropbear, so desktop apps older than rc4 refuse it.

## What's fixed

1. The desktop app's Setup Wizard can set up a hub that isn't rooted yet. On rc4
   and rc5 it stopped at "Setting up local hub access" because it couldn't
   download Dropbear. The Python and PowerShell installers download it correctly
   too (#647; #644 reported by @jellmers).
2. With the cloud blocker on, the hub answers VPN clients on `100.64.x`
   addresses, the range many VPNs hand out. Clients on other addresses outside
   your home network still can't reach it while the blocker is on (#648; #645
   reported by @KlausFindus).

## Known to be untested on a real hub

These have not run on a real hub yet:

- the Setup Wizard on a hub that isn't rooted yet (#647)
- the VPN client range with the cloud blocker on (#648)

## What was checked on a real hub

On a real 64 MB hub:

- The update installed over rc5 without downloading Dropbear, and the hub
  restarted with no new errors.
- Clean updates from the installer script and from the desktop app both
  finished.
- Saving an activity took 42 to 67 seconds.
- The Dropbear download returned the pinned build from the published rc5
  release.
- With the cloud blocker on, the hub had a route for `100.64.0.0/10` through
  its gateway, before and after a restart.
- No held step was saved on the hub, so the held-step reload check did not
  apply.

With a Harmony 950:

- Starting and stopping an activity passed.
- A long press on an IR key passed.
- Not run: the Setup Wizard on a hub that isn't rooted yet, and a VPN client
  on a `100.64.x` address.

## How to update

Your devices, activities, buttons and settings are kept. Back up your hub first.

1. **Desktop app.** The older release-candidate app may not see rc6 as an
   update. Download `Melodious-2.6.0-rc6` and `melodious-hub-2.6.0-rc6.zip` from
   this release once, install the rc6 app over your old one, then use
   **Reinstall / Repair Hub Software...**, **Choose a Hub Zip...** in the
   **Melodious** menu on Mac or **File** menu on Windows and Linux. After that,
   open **Settings...** in that menu and turn on **Release candidates** to see
   future candidates.
2. **Android.** Install `melodious-2.6.0-rc6.apk` over an earlier candidate (or
   uninstall 2.5.0 first if you are still on 2.5.0; saved hubs in the app are
   cleared, nothing on the hub changes). Turn on **Release candidates** in
   Settings to see future candidates.
3. **iPhone and iPad.** The iOS app is unchanged since rc4. Keep
   `melodious-ios-2.6.0-rc4.ipa` (experimental; see
   [IOS_APP.md](https://github.com/schlambos/harmony-hub-control/blob/main/docs/IOS_APP.md)).
4. **Home Assistant.** Keep
   [ha-melodious 0.7.10](https://github.com/schlambos/ha-melodious/releases)
   (pre-release in HACS).

No desktop app? Unzip `melodious-hub-2.6.0-rc6.zip` and run its installer
instead. It needs internet once to fetch Dropbear, or you can give it a local
`dropbearmulti` file.

To go back to 2.5.0, use **Reinstall / Repair Hub Software...** with
`melodious-hub-2.5.0.zip`, then restore your backup.
