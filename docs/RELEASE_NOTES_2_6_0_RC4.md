# Melodious 2.6.0-rc4

Fourth release candidate for 2.6.0, with bug fixes since
[2.6.0-rc3](https://github.com/schlambos/harmony-hub-control/releases/tag/v2.6.0-rc3).
The hub software and all apps (desktop, Android and iOS) are rebuilt for this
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

- Dropbear is removed from the downloads, so antivirus products stop
  quarantining them. The computer needs internet once while rooting or on the
  first install, or you can pick a local `dropbearmulti` file (#515, reported
  as #299 by @cweihrauch01).
- All three installers (desktop, Python and PowerShell) share one way of
  working out whether a hub has room, so a hub one installer refused is no
  longer refused by another. Hubs with very little free flash, including 32 MB
  hubs with about 106 KB free, now install instead of stopping partway, and an
  update that cannot finish leaves the hub exactly as it was (#573, #557;
  #83 reported by @danielvijge, #453 by @clemon79, #502 by @KlausFindus).
- Hubs short on memory are no longer refused an install, because the hub's
  spare flash is used, and installs no longer fail when the hub's backup
  folders are empty (#528).
- One log file on the hub no longer fills the flash. The log is cut back to a
  fixed size whatever happens, a hub it already filled recovers at boot, and
  the installers free that space before they measure the hub (#578; #575
  reported by @bazmk2).
- USB rooting settles and retries when the first write after the hub restarts
  fails, which stopped rooting at "Staging Installer Package" on Windows. If it
  still fails, nothing is installed and the wizard says to connect the hub to
  Wi-Fi and use LAN Root in Troubleshooting (#583; #402 reported by
  @mrklarth).
- The desktop app checks that the whole update fits on the hub before it
  writes anything, so an update sent in parts to a hub with little free flash
  no longer stops after the first part and leaves a mix of old and new files
  (#600).

### Setup and remotes

- A hub doctor runs at boot and repairs the setup states that stopped a remote
  from syncing, including a hub the cloud left in the wrong mode. It keeps a
  copy of every file it changes and never removes an account, a remote or a
  config (#572; #278 reported by @keanemachine).
- The hub doctor restarts the hub at most once an hour, so a repair that does
  not stick can't make the hub restart over and over. While that limit holds,
  the setup check says so and hides Repair hub setup, and repairs that need no
  restart still run (#586).
- A hub restart on its own no longer makes every remote sync again, and a
  second screen remote no longer makes the first one sync again (#572; #163
  reported by @legoleigh, #306 by @jluc2808, #525 by @clemon79).
- The setup check says what to do in plain steps. For an account conflict it
  says to lift the remote off the cradle, wait 5 seconds and set it back, and
  it no longer suggests a factory reset for a hub fault (#572; #380 reported
  by @davidh62).
- The web app, the desktop wizard and Android show the cradle order at the
  moment of pairing: pair by holding Menu and Mute for about 5 seconds, lift
  the remote off its cradle and wait 5 seconds, set it back on the cradle near
  the hub, and wait for the sync to finish. Holding Off for about 15 seconds
  is only the fallback when nothing happens (#572, #564).

### The hub staying up

- The waits that could take the web page down during a slow save or a slow
  engine reload are bounded. The status and health pages keep answering while
  a save runs, a busy hub answers "try again" with a time instead of queueing,
  and the first read of the remote list after boot no longer fails (#567;
  #224 reported by @jluc2808, #450 by @daserra23, #525 by @clemon79).
- A removed smart light that kept coming back no longer starves every other
  change, and the wait behind a Bluetooth press is bounded so a few presses no
  longer end in "hub busy" (#561; #549 reported by @nephster13).
- The memory a save uses is bounded, so saving a large activity setup, up to
  the 1 MB limit, no longer runs a 32 MB hub out of memory. When the hub is too
  short of free memory, the save is refused at once, nothing is changed, and
  the message says to try again in a moment and restart the hub if it keeps
  happening. @tingtong5 confirmed on a real 32 MB hub that saving works again
  (#581; Discussion #569 started by @tingtong5).
- The same memory check covers the other heavy changes, such as favourites,
  pictures, Home Assistant devices, device settings and restores. When the hub
  is short of memory the change is refused before anything is written, instead
  of the hub killing its own processes (#598).
- The hub runs the Android TV, LG webOS and Bluetooth keyboard services only
  when the setup has such a device, which frees memory on 32 MB hubs. A new
  device of that kind starts its service without a restart (#595).
- The hub restarts its web server within about 6 seconds if it stops, instead
  of leaving the web page and every app down until the hub is restarted. It
  stays out of the way during updates and when Melodious is turned off (#602).
- A save right after the hub starts answers at once with "The hub is still
  starting" and how long to wait, instead of hanging. The editors keep your
  edits. If Logitech's engine never finishes loading a large change, the hub
  stops answering "busy, try again" after 4.5 minutes and says once that
  nothing was saved and the hub needs a restart (#590).
- On 32 MB hubs, stalls in Logitech's engine are cut: the hub writes fewer
  crash logs, trims old ones a little at a time, gives up on network lookups
  sooner, and loads large changes in smaller parts. On a virtual hub at
  32 MB, the 15-minute stall went from 13 to 14 seconds to 3 seconds (#605).
- Apart from @tingtong5's save test, the 32 MB changes were tested on a
  virtual hub with 32 MB of memory, not on a real one. The restarts reported
  in #525 and Discussion #569 have not been reproduced on a real hub, so they
  are not called fixed.

### Editing

- The advanced editor is rebuilt. It opens with tabs for Setup, Buttons,
  Control groups and JSON, it changes nothing on the hub just by opening, and
  the Save button says what happened beside the button: "Saving", "Saved"
  with the time, or the reason it could not save. Remote-breaking problems are
  listed first under "Fix and save" before anything is changed, and a save
  that meets a newer hub config retries against it instead of failing (#571).
- Save in the advanced editor no longer does nothing when an activity names a
  device the hub no longer has. Save tells you which devices the hub no longer
  has and where they are used, and removes them only when you click "Remove
  these references and save" (#565).
- Clicking Hold or Double press in the button picker opens that tab, so a
  separate hold command can be set on a key's first command. A "Show this
  device's favourites in this activity" switch is added, with a warning before
  it clears the same switch on another activity (#576).
- The desktop app's own settings page is renamed App Settings and has an "Open
  hub Settings" link, so the two Settings pages are harder to mix up (#576).
- Sequences show and can be assigned everywhere a key is listed, any key with
  a command or a sequence lights up in the remote view, and long names are no
  longer cut off with dots in the editor lists (#556; #546, #547 and #548
  reported by @vtraveller, #542 by @jluc2808).
- An activity's start and end steps can use any device on the hub, not only
  the activity's own devices, in the web app and on Android. A device used
  only in a step is not turned on or off by the activity. End steps run when
  the activity ends, and also when you switch straight to another activity
  (#592; Discussion #584 started by @marceskenazi).

### Bluetooth

- Bluetooth keyboard commands no longer fail on rc3 with "bthid.report
  failed" while the link shows connected. The hub now speaks the hub
  software's own framing on the shared connection, the way the stock engine
  does, and a press the hub refuses says why in plain words (#579; #574
  reported by @bfgane and @gjacko197-git, #550 by @KlausFindus).
- A key press from the app or the web remote no longer disconnects or
  re-connects a Bluetooth device the hub's engine looks after itself, such as
  a Fire TV. Only a keyboard pairing saved on the Bluetooth page is connected
  first, as the type it was saved with. This may explain the Fire TV d-pad
  problem, but it has not been checked on a real hub or on the reporter's
  setup (#589; #550 and #288 reported by @KlausFindus).
- Bluetooth keyboard scripts that queue up behind each other run in the order
  they arrived, instead of a later script running ahead of an earlier one. A
  queue that is already full answers "busy" instead of waiting (#585).

### Home Assistant

- A Home Assistant script, scene or button runs as an activity start step, in
  power-on order like any other device. Devices already on the hub pick this
  up the next time Home Assistant pushes them, so restart Home Assistant or
  reload the integration once (#553; #552 reported by @Gazoonky).

### Backup and restore

- A backup carries four settings it used to leave behind: the Bluetooth
  keyboard target and profile, the USB Ethernet setting, and paired Android TV
  and LG webOS TVs. They are restored only to the same hub. A restore to
  another hub skips them and lists them. Web sign-in and SSH settings are never
  in a backup (#593).
- The backup file from the web simulator, which a hub refused to restore, is
  fixed. Nothing on the hub changed (#591).

### Finding the hub from the apps

- The desktop, Android and iOS apps follow a hub that moves address, for
  example from Wi-Fi to USB Ethernet, by its Hub ID. The saved address is
  updated in place and one line tells you the hub moved. A hub that is simply
  off is never swapped for another hub (#565; #563 reported by @Gazoonky).

### Favourites

- The editor shows the full list the remote shows (#516, #518).
- Favourites are added for Roku, Sonos and speaker activities (#516, #518).
- The editor says when an activity isn't the device's default, so the remote
  won't show the favourites there (#516, #518). The new switch under Editing
  above sets that default from the editor (#576).

### Screen remotes and sync

- A screen remote that missed a change gets it offered again, for example a
  new background (#532, #525).

### Apps and desktop

- The Elite's Home Control buttons show their light and plug icons (#535,
  #513).
- Background pictures upload from the desktop app again, after being broken
  since 2.5.0 (#535).
- The pairing pop-up closes when you leave the Remotes page (#535).
- The Android app shows why a key press failed when the hub could not send it,
  for example a Bluetooth device that is off or out of range, instead of
  showing nothing (#597; #550 reported by @KlausFindus).
- The System page shows the hub's memory size, such as 32 MB or 64 MB (#600).

### Smaller fixes

- The hub's DNS servers are routed while the cloud blocker is on, so the hub
  clock can sync when the router hands out a public DNS server, and a failed
  clock sync says what failed (#554; #551 reported by @nephster13).
- Saves on a hub set to a custom discovery server get an answer, and every
  change refused because the cloud blocker is off says so in one plain
  sentence with what to do (#590).
- A "Saving" state shows on the device screen and key sheets while a save
  runs, so a slow save no longer looks stuck (#556; #310 reported by
  @HGBaum).
- Factory remote entries with ButtonId 0 stay unchanged through an editor save
  instead of being treated as activity buttons (#576).
- The README opening is rewritten around keeping your Harmony remote working
  as it does today without Logitech's cloud (#570), and the docs now cover hub
  power, the cradle order, the Logitech catalog being offline and antivirus
  (#564). The docs also say where to find Logitech sign-in: Settings in the
  app's top menu bar, not the sidebar (@andrewjb, #524).

## Known to be untested on a real hub

These have not run on a real hub yet:

- Hub 1 (64 MB): the exact rc4 hub zip is installed and reports 2.6.0-rc4;
  SSH, the engine, the activity list and the setup check all pass, and the
  hub-type matrix passed clean, dummy Extender, Harmony-NG link, low flash,
  low RAM and the final clean upgrade. The advanced editor saved on every
  tab on a throwaway activity, which was then deleted.
- Not run on Hub 1, with no one at the hub: Bluetooth keyboard presses and
  script order, pairing a screen remote and the cradle, the remote's
  favourites, moving the hub to USB Ethernet, the Windows PowerShell
  installer, and USB rooting.
- the Bluetooth framing fix (#579)
- the new advanced editor (#571)
- USB rooting settle and retry (#583)
- Bluetooth script order (#585)
- the hub doctor's once an hour restart limit (#586)
- start and end steps on any device (#592), proven on the stock engine in an
  emulator only
- the settings a backup now carries (#593)
- the Bluetooth key press change (#589)
- the services that start only when the setup uses them (#595)
- the memory check for heavy changes (#598), proven on the virtual hub only
- the desktop whole-update check (#600), proven on the virtual hub only
- the web server restart (#602), proven on the virtual hub only
- the "still starting" answer and the 4.5 minute limit on saves (#590),
  proven on the virtual hub only
- the 32 MB engine stall change (#605), proven on the virtual hub only
- Updating a 32 MB hub with the desktop app: not yet tested on this build.

## Known limits

- If Logitech's engine never finishes loading a very large change, the hub
  has to be restarted. Melodious now says so after 4.5 minutes. Found on the
  virtual hub; no user has reported it.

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
@keanemachine, @Khornthael, @kikendo, @KlausFindus, @legoleigh,
@marceskenazi, @MiQ71, @mrklarth, @nephster13, @ps613, @quack3d, @tingtong5,
@vcolfari, @vtraveller, @way-lo.
