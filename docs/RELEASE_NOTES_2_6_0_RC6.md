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
3. The command-line LAN root keeps its connection alive and retries timed-out
   writes so the Dropbear upload no longer times out. This passed on a 64 MB
   virtual hub and in transport tests, not on a real unrooted hub yet (#654).
4. Provider-lineup PVR favourites show every chosen station, and saving keeps
   them. This was tested in hub Lua and web UI tests, not on a real PVR yet
   (#655).
5. The advanced editor opens the activity whose menu you used. This passed in
   web UI tests and on a real 64 MB hub (#652).
6. The hard-keys tab can remove a key's hold. This was tested in web UI tests
   (#653).
7. Remote setup diagnostics can send the hub account to a paired screen remote
   with no cradle, after you confirm. The send logic passed in diagnostics and
   web UI tests, and a real 64 MB hub loaded diagnostics and refused an
   unconfirmed send, with a real screen remote still untested (#656).

## Known to be untested on a real hub

These have not run on a real hub yet:

- the Setup Wizard on a hub that isn't rooted yet (#647)
- the command-line LAN root on a real unrooted hub (#654)
- the VPN client range with the cloud blocker on (#648)
- provider-lineup PVR favourites on a real PVR (#655)
- sending the hub account to a real screen remote (#656)

## What was checked on a real hub

On a real 64 MB hub:

- The installer script installed the release hub zip without downloading
  Dropbear, and the hub came back ready with the existing setup intact, no
  new errors in the system log and the boot log under its size limit.
- The installer checks all passed for a clean baseline, a dummy extender
  package, a leftover setup link, low free flash (253,952 bytes free) and low
  free memory using cache staging. Clean updates from the installer script
  and from the desktop app both finished.
- Opening the advanced editor from a second activity's menu opened that
  activity.
- Saving a throwaway copy of an activity took 36 to 59 seconds across all four
  editor tabs, and deleting the copy restored the original five activities.
- Fetching Dropbear returned the pinned build from the published rc5 release.
- With the cloud blocker on, the hub kept a route for `100.64.0.0/10` through
  its gateway before and after the checks.
- Remote setup diagnostics loaded as ready, and requesting a hub account send
  without confirmation was refused with nothing sent.

With a Harmony 950:

- Starting and stopping an activity passed.
- A long press on an IR key passed.

On a virtual hub:

- The 64 MB boot, install, desktop update and reboot check passed.
- The 32 MB boot, install, desktop update and reboot check needed a re-run. The
  first run failed the reboot stage when a final process probe missed a line,
  even though the web server, SSH, the hub engine and Dropbear were running and
  no out-of-memory lines appeared in the serial log. The re-run passed every
  stage and rebooted cleanly.
- Both low-flash install checks passed and completed cleanly, at 184 KB free
  and at 108 KB free (with the flash check skipped).
- The oversized log recovery check passed. Flushing trimmed a 7,303,168-byte
  log to 32,601 bytes in 18 seconds with 368 KB peak memory while the engine
  stayed running, and the installer trimmed a refilled 7,192,576-byte log to
  32,655 bytes on its first command.
- The full multi-state installer matrix and the full screen-remote setup
  matrix were not run.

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
