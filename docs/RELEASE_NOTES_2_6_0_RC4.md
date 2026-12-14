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

## What's new and fixed

### Install and update

- I removed Dropbear from the downloads, so antivirus products stop
  quarantining them. The computer needs internet once while rooting or on the
  first install, or you can pick a local `dropbearmulti` file (#515, reported
  as #299 by @cweihrauch01).
- I gave all three installers (desktop, Python and PowerShell) one shared way
  of working out whether a hub has room, so a hub one installer refused is no
  longer refused by another. Hubs with very little free flash, including 32 MB
  hubs with about 106 KB free, now install instead of stopping partway, and an
  update that cannot finish leaves the hub exactly as it was (#573, #557;
  #83 reported by @danielvijge, #453 by @clemon79, #502 by @KlausFindus).
- I fixed hubs short on memory being refused an install, using the hub's spare
  flash, and installs failing when the hub's backup folders are empty (#528).
- I stopped one log file on the hub from filling the flash. The log is now cut
  back to a fixed size whatever happens, a hub it already filled recovers at
  boot, and the installers free that space before they measure the hub (#578;
  #575 reported by @bazmk2).

### Setup and remotes

- I added a hub doctor that runs at boot and repairs the setup states that
  stopped a remote from syncing, including a hub the cloud left in the wrong
  mode. It keeps a copy of every file it changes and never removes an account,
  a remote or a config (#572; #278 reported by @keanemachine).
- I stopped a hub restart on its own from making every remote sync again, and
  stopped a second screen remote from making the first one sync again (#572;
  #163 reported by @legoleigh, #306 by @jluc2808, #525 by @clemon79).
- I made the setup check say what to do in plain steps. For an account
  conflict it now says to lift the remote off the cradle, wait 5 seconds and
  set it back, and it no longer suggests a factory reset for a hub fault
  (#572; #380 reported by @davidh62).
- I put the cradle order at the moment of pairing, in the web app, the desktop
  wizard and Android: pair by holding Menu and Mute for about 5 seconds, lift
  the remote off its cradle and wait 5 seconds, set it back on the cradle near
  the hub, and wait for the sync to finish. Holding Off for about 15 seconds
  is only the fallback when nothing happens (#572, #564).

### The hub staying up

- I bounded the waits that could take the web page down during a slow save or
  a slow engine reload. The status and health pages keep answering while a
  save runs, a busy hub answers "try again" with a time instead of queueing,
  and the first read of the remote list after boot no longer fails (#567;
  #224 reported by @jluc2808, #450 by @daserra23, #525 by @clemon79).
- I stopped a removed smart light that kept coming back from starving every
  other change, and bounded the wait behind a Bluetooth press so a few presses
  no longer end in "hub busy" (#561; #549 reported by @nephster13).

### Editing

- I rebuilt the advanced editor. It opens with tabs for Setup, Buttons,
  Control groups and JSON, it changes nothing on the hub just by opening, and
  the Save button now says what happened beside the button: "Saving", "Saved"
  with the time, or the reason it could not save. Remote-breaking problems are
  listed first under "Fix and save" before anything is changed, and a save
  that meets a newer hub config retries against it instead of failing (#571).
- I fixed Save in the advanced editor doing nothing when an activity named a
  device the hub no longer has. Save now tells you which devices the hub no
  longer has and where they are used, and removes them only when you click
  "Remove these references and save" (#565).
- I made clicking Hold or Double press in the button picker open that tab, so
  a separate hold command can be set on a key's first command, and added a
  "Show this device's favourites in this activity" switch with a warning
  before it clears the same switch on another activity (#576).
- I renamed the desktop app's own settings page to App Settings and added an
  "Open hub Settings" link to it, so the two Settings pages are harder to mix
  up (#576).
- I made sequences show and assign everywhere a key is listed, made any key
  with a command or a sequence light up in the remote view, and stopped long
  names being cut off with dots in the editor lists (#556; #546, #547 and
  #548 reported by @vtraveller, #542 by @jluc2808).

### Bluetooth

- I fixed Bluetooth keyboard commands failing on rc3 with "bthid.report
  failed" while the link showed connected. The hub now speaks the hub
  software's own framing on the shared connection, the way the stock engine
  does, and a press the hub refuses now says why in plain words (#579;
  #574 reported by @bfgane and @gjacko197-git, #550 by @KlausFindus).

### Home Assistant

- I made a Home Assistant script, scene or button run as an activity start
  step, in power-on order like any other device. Devices already on the hub
  pick this up the next time Home Assistant pushes them, so restart Home
  Assistant or reload the integration once (#553; #552 reported by
  @Gazoonky).

### Finding the hub from the apps

- I made the desktop, Android and iOS apps follow a hub that moves address,
  for example from Wi-Fi to USB Ethernet, by its Hub ID. The saved address is
  updated in place and one line tells you the hub moved. A hub that is simply
  off is never swapped for another hub (#565; #563 reported by @Gazoonky).

### Favourites

- I made the editor show the full list the remote shows (#516, #518).
- I added favourites for Roku, Sonos and speaker activities (#516, #518).
- I made the editor say when an activity isn't the device's default, so the
  remote won't show the favourites there (#516, #518). The new switch under
  Editing above sets that default from the editor (#576).

### Screen remotes and sync

- I made a screen remote that missed a change get it offered again, for
  example a new background (#532, #525).

### Apps and desktop

- I fixed the Elite's Home Control buttons to show their light and plug icons
  (#535, #513).
- I fixed background pictures uploading from the desktop app again, which had
  been broken since 2.5.0 (#535).
- I made the pairing pop-up close when you leave the Remotes page (#535).

### Smaller fixes

- I routed the hub's DNS servers while the cloud blocker is on, so the hub
  clock can sync when the router hands out a public DNS server, and made a
  failed clock sync say what failed (#554; #551 reported by @nephster13).
- I showed a "Saving" state on the device screen and key sheets while a save
  runs, so a slow save no longer looks stuck (#556; #310 reported by
  @HGBaum).
- I kept factory remote entries with ButtonId 0 unchanged through an editor
  save instead of treating them as activity buttons (#576).
- I rewrote the README opening around keeping your Harmony remote working as
  it does today without Logitech's cloud (#570), and the docs now cover hub
  power, the cradle order, the Logitech catalog being offline and antivirus
  (#564). The docs also say where to find Logitech sign-in: Settings in the
  app's top menu bar, not the sidebar (@andrewjb, #524).

## Still to come before this release

This work has not merged yet, so I have left a placeholder for each instead
of release text. Nothing below is in this build.

- PENDING: PR #581 (32 MB program, stage 1: saving must not reboot a 32 MB hub)
- PENDING: FIX_SAVE_AFTER_BOOT_V2_PROMPT.md (saves right after boot)
- PENDING: FIX_BT_SCRIPT_ORDER_FLAKE_PROMPT.md (Bluetooth script order fix)

## Known to be untested on a real hub

These have not run on a real hub yet:

- the Bluetooth framing fix (#579)
- the new advanced editor (#571)
- the 32 MB work (PENDING: PR #581)

## How to update

Your devices, activities, buttons and settings are kept. Back up your hub first.

1. **Desktop app.** The older release-candidate app may not see rc4 as an
   update. Download `Melodious-2.6.0-rc4` and `melodious-hub-2.6.0-rc4.zip` from
   this release once, install the rc4 app over your old one, then use
   **Reinstall / Repair Hub Software...**, **Choose a Hub Zip...** in the
   **Melodious** menu on Mac or **File** menu on Windows and Linux. After that,
   open **Settings...** in that menu and turn on **Release candidates** to see
   future candidates.
2. **Android.** Install `melodious-2.6.0-rc4.apk` over an earlier candidate (or
   uninstall 2.5.0 first if you are still on 2.5.0; saved hubs in the app are
   cleared, nothing on the hub changes). Turn on **Release candidates** in
   Settings to see future candidates.
3. **iPhone and iPad.** Sideload `melodious-ios-2.6.0-rc4.ipa` (experimental;
   see [IOS_APP.md](https://github.com/schlambos/harmony-hub-control/blob/main/docs/IOS_APP.md)).
4. **Home Assistant.** Keep
   [ha-melodious 0.7.9](https://github.com/schlambos/ha-melodious/releases)
   (pre-release in HACS).

No desktop app? Unzip `melodious-hub-2.6.0-rc4.zip` and run its installer
instead. It needs internet once to fetch Dropbear, or you can give it a local
`dropbearmulti` file.

To go back to 2.5.0, use **Reinstall / Repair Hub Software...** with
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

Thanks to everyone who reported issues and tested fixes: @andrewjb, @bazmk2,
@bfgane, @clemon79, @cweihrauch01, @danielvijge, @daserra23, @davidh62,
@DrFate09, @Gazoonky, @gjacko197-git, @HGBaum, @jluc2808, @KCraw,
@keanemachine, @Khornthael, @kikendo, @KlausFindus, @legoleigh, @MiQ71,
@mrklarth, @nephster13, @ps613,
@quack3d, @vcolfari, @vtraveller, @way-lo.
