# Melodious 2.6.0-rc5

Fifth release candidate for 2.6.0, with bug fixes since
[2.6.0-rc4](https://github.com/schlambos/harmony-hub-control/releases/tag/v2.6.0-rc4).
The hub software, the desktop app and the Android app are rebuilt for this
release. The iOS app is unchanged since rc4.
[2.5.0](https://github.com/schlambos/harmony-hub-control/releases/tag/v2.5.0)
stays the stable release.

**Android users still on 2.5.0 need to uninstall 2.5.0 first.** The signing key
changed at rc1, so rc5 won't install over 2.5.0. Saved hubs in the app are
cleared and nothing on the hub changes. If you are already on an earlier 2.6.0
candidate, install rc5 over it directly.

**Coming from rc3 or earlier, update the desktop app before the hub zip.** The
hub zip no longer contains Dropbear, so desktop apps older than rc4 refuse it.

## What's new and fixed

### Setup and remotes

- Held steps in sequences and in an activity's start and end steps (a command
  held for a set time) hold right after the hub starts, without a save first.
  In rc4, saving an activity stopped bringing sequence holds back (#634).

### Apps and desktop

- The Companion's + and - keys work again after saving buttons. rc4 broke them
  (#620; #618 reported by @nephster13).
- The desktop app's "Can't reach" bar clears when the hub answers again. It no
  longer appears for one failed request or while the app updates the hub
  (#632).

### Bluetooth

- Typing text from the apps to a Fire TV paired in the Logitech app no longer
  disconnects its keyboard, and the keyboard keys in the app no longer do
  either (#635; #550 reported by @KlausFindus). This was tested against a model
  of the hub's Bluetooth layer only.

### The hub staying up

- A save waits at most 8 seconds for the activity engine before answering, down
  from 25. Saves are faster, but still take 20 to 40 seconds on a busy hub
  (#625; #560 reported by @Gazoonky).

### Favourites

- Roku favourites get their pictures from the Roku itself. The sync names any
  it can't fetch and says why (#616; #614 reported by @andrewjb).

### Editing

- The advanced editor counts the power-on and power-off order from 1 like the
  guided editor, and keeps the activity's own numbering (#619; #560 reported by
  @Gazoonky).
- A step's delay shows in seconds in the advanced editor, so a 2 second wait
  reads "Wait 2 s" (#623).
- The On-Screen Buttons hard-keys tab keeps a key's hold when its press mode
  changes (#636; #629 reported by @vtraveller).

### Smaller fixes

- When Logitech refuses the sign-in for device codes, the message says so and
  links to Logitech's account page (#615, #631; #607 reported by @kikendo).

### Install and update

- The hub's Lua files are smaller, so updates fit on hubs with little free
  flash (#622).

## Known to be untested on a real hub

These have not run on a real hub yet:

- the Fire TV typing fix (#635)
- the Roku pictures (#616)
- held steps inside sequences after the hub starts (#634)

## What was checked on a real hub

On a real 64 MB hub, the rc5 hub software installed over rc4 without downloading Dropbear, and the hub restarted cleanly.

On a real 64 MB hub, the web app, the activity list and the engine came back after the restart, with no new errors in the hub log.

On a real 64 MB hub, the installer gave the expected answer with flash nearly full, memory nearly full, a leftover Extender package and a leftover Harmony-NG link. Two clean updates, one from the installer script and one from the desktop app, both finished.

On a real 64 MB hub, a held start step (Mute held for 1.5 seconds on an IR amplifier) held for 1.4 seconds right after a restart, with no save first. It sent 32 IR frames, where a tap sends one.

On a real 64 MB hub, saving an activity with a change took 40 to 65 seconds on the Setup, Buttons and JSON tabs of the editor.

On a real Harmony 950 and hub, starting and stopping an activity from the remote, long presses on an IR key and on a Bluetooth key, the + and - keys, and syncing the remote all worked. The Companion was not tested.

Not run on a real hub. A held step inside a sequence after a restart.

## How to update

Your devices, activities, buttons and settings are kept. Back up your hub first.

1. **Desktop app.** The older release-candidate app may not see rc5 as an
   update. Download `Melodious-2.6.0-rc5` and `melodious-hub-2.6.0-rc5.zip` from
   this release once, install the rc5 app over your old one, then use
   **Reinstall / Repair Hub Software...**, **Choose a Hub Zip...** in the
   **Melodious** menu on Mac or **File** menu on Windows and Linux. After that,
   open **Settings...** in that menu and turn on **Release candidates** to see
   future candidates.
2. **Android.** Install `melodious-2.6.0-rc5.apk` over an earlier candidate (or
   uninstall 2.5.0 first if you are still on 2.5.0; saved hubs in the app are
   cleared, nothing on the hub changes). Turn on **Release candidates** in
   Settings to see future candidates.
3. **iPhone and iPad.** The iOS app is unchanged since rc4. Keep
   `melodious-ios-2.6.0-rc4.ipa` (experimental; see
   [IOS_APP.md](https://github.com/schlambos/harmony-hub-control/blob/main/docs/IOS_APP.md)).
4. **Home Assistant.** Keep
   [ha-melodious 0.7.10](https://github.com/schlambos/ha-melodious/releases)
   (pre-release in HACS).

No desktop app? Unzip `melodious-hub-2.6.0-rc5.zip` and run its installer
instead. It needs internet once to fetch Dropbear, or you can give it a local
`dropbearmulti` file.

To go back to 2.5.0, use **Reinstall / Repair Hub Software...** with
`melodious-hub-2.5.0.zip`, then restore your backup.

## Notes

- **New Android signing key** (certificate SHA-256 starts `b2215874`), carried
  over from rc1. Every release from rc1 onward uses it.
- **Updating between release candidates.** The desktop and Android update
  checks offer stable releases only unless **Release candidates** is turned on,
  and older rc apps may not see rc5, so download this candidate from the
  releases page. Android users still on 2.5.0 must uninstall the old app first,
  and saved hubs in the app are cleared.
- Report problems on
  [GitHub Issues](https://github.com/schlambos/harmony-hub-control/issues) with
  the version, hub firmware, remote model and steps. See the
  [2.6.0-rc4 release notes](https://github.com/schlambos/harmony-hub-control/releases/tag/v2.6.0-rc4)
  for earlier 2.6.0 changes and known limitations.

## Thanks

Thanks to everyone who reported issues and tested fixes: @andrewjb, @Gazoonky,
@kikendo, @KlausFindus, @nephster13, @vtraveller.
