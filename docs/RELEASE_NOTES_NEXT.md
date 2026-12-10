# Changes since 2.5

Collected here for the next release notes.

- Melodious's own logs moved to RAM. The startup log, the recovery AP log, the Bluetooth keyboard log and
  the IR event log now live in `/var/volatile`, each capped with one rotation, instead of on the hub's
  flash — where `/cache/codex-init.log` had no rotation at all (312 KB on one hub) and every write costs
  the partition the hub boots from. The System page's Logs section reads the new paths, and the RAM logs
  only cover the current boot.
- A new flash breadcrumb, `/data/codex/last-boot.log` (32 KB), keeps what a reboot would otherwise take
  with it: one line per boot (time, Melodious version, kernel) and every error-level Melodious line. It
  is written once per boot and then in batches every five minutes, never on an IR send or a state poll,
  and it is shown on the System page under "Before the last reboot".
- The first boot after this update folds the last 32 KB of the old flash logs into that breadcrumb and
  deletes them, so `mtd4` and `mtd5` get the space back.
- Fixed an undefined-behaviour left shift in the web server's base64 decoder, reachable through Basic
  sign-in and PNG upload. It wrapped benignly on the hub but is undefined C; the fuzzing corpus that
  found it now replays with UBSan fully on.

- The Logitech catalog briefly adds a device to your Logitech account, with your OK, when it needs that
  device's IR protocol, then removes it.
- Coming from Harmony-NG: the installer finds the files Harmony-NG leaves behind before it changes
  anything. It backs up and removes the `/usr/sbin/dropbearkey` link that stopped the install (#303),
  and stops with what to do when Harmony-NG is still installed. Everything else is listed and left alone.
- Key-only SSH is a setting: `--ssh-key-only on` (`-SshKeyOnly on`) starts Dropbear with `-s -g`, and
  reboots and updates keep it. Password logins stay on by default (#299).
- The security docs no longer tell you to run `passwd`, which the hub doesn't have; they show how to set
  a root password, and a new page covers the antivirus detections on the bundled Dropbear (#299).
- Setup Wizard: the Wi-Fi network field stays empty until you pick a network, and the erase screen says
  that erasing unpairs the remote. The Linux steps for USB access, Electron's sandbox and building from a
  git clone are in `desktop/README.md` (#302).
- The Setup Wizard ran end to end on Ubuntu with three hubs (#302). The Linux desktop app still runs from source.
- Android: Settings has a Back up and restore screen. It saves the hub's full backup to a file, and
  restores one: it says whether the backup is from this hub or another one and what will be skipped,
  offers "Also bring the Logitech account files" (off by default) for another hub's backup, and then
  shows what the hub restored and skipped and whether to restart it.
- Web and desktop: sequences can be created, edited and deleted in the On-screen buttons editor's new
  Sequences tab, as in the Android app: add, remove and reorder steps, set waits, and hold a command
  (Hold for, 0.5 to 5 s, IR and Bluetooth devices). An edit reaches the copy of the sequence each
  remote's keys run.
- Android: editing or deleting a sequence now reaches the copy each remote's keys run. Before, a Smart
  Control or Companion key that ran the sequence kept its old steps until the activity was saved again.
- The icon picker for on-screen buttons and device screen rows shows a picture of each of the 98 icons a
  Harmony Elite draws, on the web, desktop and Android, with a description of each. The pictures and
  descriptions are by @HGBaum, who redrew them and gave them to the project (CC0). They add 24 KB to
  the hub's web server, and the picker no longer asks the hub for a file per icon (#310).
- Action tiles in the TV favorites grid: a favorite that runs a device command, such as a Home
  Assistant action, instead of tuning. "Add action tile" in the favorites editor takes a picture, a
  device and a command, and gives the tile a number no channel uses (900 and up). The idea and the hub
  hook are @HGBaum's (#310). Not yet tried on a real remote by the project.
- Android: a favorite channels editor (Activities → ⋮ → Favorite channels), with action tiles. The
  running activity's card has a ⋮ menu for it and for Buttons & sequences.
- The favorites editor says that a remote shows favorites in one activity only, the hub's default for
  watching TV (#310).
