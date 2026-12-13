# Releasing Melodious

A release is a GitHub release `v<version>` ("Melodious <major.minor>") with:
- the hub zip;
- the Android APK;
- the four macOS files;
- the two Windows files (unsigned);
- the unsigned iOS / iPadOS IPA, `melodious-ios-<v>.ipa` (experimental, sideload-only; see [IOS_APP.md](IOS_APP.md));
- `dropbearmulti`, the pinned MIPS Dropbear, as its own asset (never inside another download; see [ANTIVIRUS.md](ANTIVIRUS.md));
- BusyBox's upstream source tarball, `busybox-<version>.tar.bz2` (hub releases);
- the GPL-2.0 hub kernel source archive, `Harmony.hub.4.3.48.mips-linux-2.6.31.tar.zip` (hub releases shipping `asix.ko`; see `third_party/linux-2.6.31-harmony/README.md`);
- `melodious-update.json`;
- `SHA256SUMS.txt`.

An app-only hotfix may go out as `desktop-v<version>` with the Mac and Windows
files. Untick "Set as latest" on those releases, so GitHub's "latest" stays on
the full release.

Releases are not signed. `SHA256SUMS.txt` proves a download is intact, not who
published it, so the GitHub account is what protects a release. The APK is
still signed with the Android release key (`melodious-release.jks`, certificate
SHA-256 `b2215874…ec52da`). Android refuses an update signed with any other
key, so losing that key means users uninstall and reinstall.

## Release candidates

Use `v<version>-rc<N>` for a candidate and mark the GitHub draft as a
pre-release. The desktop and Android update checks only offer stable releases.
Testers download the candidate directly. After rc1, later candidates contain
bug fixes only.

A fix to a candidate that only touches some platforms may use
`v<version>-rc<N>.<fix>` (for example `v2.6.0-rc2.1`). The version is still a
pre-release: `2.6.0-rc2` < `2.6.0-rc2.1` < `2.6.0-rc3` < `2.6.0`. Unchanged
apps are attached under their own version, so an app on rc2 is not offered the
rc2 APK again from the rc2.1 release.

The public release title is "Melodious <version>", the same as for rc1 and rc2
(for example "Melodious 2.6.0-rc2.1"); tags, file names and version strings
stay `2.6.0-rc2.1`.

For such a release, give the manifest each app's own version (repeatable):

```sh
python3 tools/releases/release.py manifest <folder> --version 2.6.0-rc2.1 \
  --min-hub <oldest hub the apps support> \
  --platform-version android=2.6.0-rc2 --platform-version ios=2.6.0-rc2
```

`melodious-update.json` then carries `versions` for all four platforms, the
APK's own versionCode, and the rc2 APK's file name.

## Each release

1. **Build the assets** into one folder:
   - `melodious-hub-<v>.zip`;
     build it from the release commit. Include the installer-only HAL patch data with the flash probe. The complete archive command is:

     ```sh
     git archive --format=zip --prefix="melodious-hub-$v/" -o "$folder/melodious-hub-$v.zip" HEAD \
       Install_Harmony_Control.cmd install_webui.py install_webui.ps1 dropbear_source.py \
       payload/bin payload/helpers payload/activity payload/mqtt payload/scripts payload/androidtv payload/modules \
       LICENSE third_party/busybox-1.37.0 build/build_harmony_tools_kali.sh \
       build/busybox-zig-cc.sh build/busybox-zig-ar.sh build/discard-mips-pdr.ld \
       ':(exclude)payload/bin/dropbearmulti'
     ```

     The exclusion keeps Dropbear out of the hub zip: it goes out as the
     release's own `dropbearmulti` asset, and the installers fetch it only
     when a hub needs it. `release.py` fails if the zip still contains it.
   - the owner signs the APK with `apksigner` → `melodious-<v>.apk`;
   - `Melodious-<v>-{arm64,x64}.{dmg,zip}`;
   - `Melodious-<v>-win-x64-setup.exe` and `Melodious-<v>-win-x64.zip`, from
     the `melodious-windows-x64` artifact of the `Desktop (Windows)` workflow
     run on the release commit, or from `npm run dist:win` on a Windows PC
     (`desktop/README.md`). Check the two files against the artifact's
     `SHA256SUMS-windows.txt`, then leave that file out of the folder. They
     are unsigned,
     so SmartScreen warns before the first launch; say so in the release notes;
   - for a hub release, the BusyBox tarball that
     `third_party/busybox-<version>/README.md` names, as downloaded from
     busybox.net (`busybox-1.37.0.tar.bz2` today). `busybox-extra` is GPL-2.0,
     so its complete source goes out from the same place as the binary;
   - for a hub release shipping `asix.ko`, the GPL-2.0 hub kernel source
     archive `Harmony.hub.4.3.48.mips-linux-2.6.31.tar.zip` (its origin and
     pinned SHA-256 are in `third_party/linux-2.6.31-harmony/README.md`), so
     the complete corresponding kernel source is attached beside the binary;
   - `melodious-ios-<v>.ipa`, built on macOS with Xcode via
     `./ios/build-ipa.sh` (unsigned sideload IPA; see [IOS_APP.md](IOS_APP.md));
   - `dropbearmulti`: copy `payload/bin/dropbearmulti` (the pinned build,
     `build/pins/dropbearmulti`) into the folder unchanged. Do not rebuild it
     for the release; `release.py` checks its SHA-256 and size against the pin.
2. **Write the manifest and checksums** (the agent runs this):

   ```sh
   python3 tools/releases/release.py manifest <folder> --version <v> --min-hub <oldest hub the apps support>
   ```

   This writes:
   - `melodious-update.json`: version, the APK's versionCode and certificate,
     the Mac zips, the Windows installer and zip, and each hub payload file
     with its install destination, tier and SHA-256;
   - `SHA256SUMS.txt`: every published asset — the hub zip, APK, iOS IPA,
     the four macOS files, the two Windows files, `dropbearmulti` and both
     GPL source tarballs — plus `melodious-update.json`. Build all of them
     into `<folder>` before this step; `verify` rejects the folder when any
     is missing and when anything unexpected is there.

   It also checks:
   - the APK is signed with the release key;
   - the hub zip's `MANIFEST.txt` matches its binaries, and the zip does not
     contain `payload/bin/dropbearmulti` (it is the separate release asset);
   - `dropbearmulti` is in the folder and matches the pin;
   - every payload file has a known destination;
   - the hub zip carries the installers' flash probe,
     `payload/helpers/codex_flash_free`. Add `payload/helpers` to the
     `git archive` path list. The probe runs only from the hub's RAM, so
     `melodious-update.json` doesn't list it;
   - the hub zip carries the GPL-2.0 BusyBox's corresponding source:
     `LICENSE`, `third_party/busybox-1.37.0/` (licence, patch, `.config`,
     and the README naming the upstream tarball) and the build scripts
     (`build/build_harmony_tools_kali.sh`, `build/busybox-zig-cc.sh`,
     `build/busybox-zig-ar.sh`, `build/discard-mips-pdr.ld`). Add them to the
     `git archive` path list;
   - the BusyBox tarball is in the folder and matches the SHA-256 that README
     pins;
   - the iOS IPA (`melodious-ios-<v>.ipa`, or the re-attached app's own
     version with `--platform-version ios=<v>`) is in the folder;
   - the GPL hub kernel archive
     `Harmony.hub.4.3.48.mips-linux-2.6.31.tar.zip` is in the folder and
     matches the SHA-256 pinned in
     `third_party/linux-2.6.31-harmony/README.md`.
3. **Verify** (the agent runs this):

   ```sh
   python3 tools/releases/release.py verify <folder>
   ```

   It checks every checksum, that nothing in the folder is left out or
   missing (the Windows files included), and that the manifest matches the
   assets.
4. **Upload everything in the folder**, including `melodious-update.json`,
   then publish.
5. **Before publishing, run the hub-type matrix** on the spare hub
   (Hub 1, `192.168.0.123`) from the release commit:

   ```sh
   python3 tools/hub1-matrix/run_matrix.py --apply
   ```

   It puts the hub into each user hub type in turn (flash filled to about
   260 KB free, RAM filled to about 5 MB free, a dummy Extender package,
   a Harmony-NG leftover link, and a clean upgrade), runs the Python
   installer and the desktop Update path against each, and undoes every
   simulation afterwards, verifying each undo. It never rolls back the
   installed software. Every write it makes goes to
   `../onboarding-matrix/WRITES.md` beside the repo; keep that log and
   the run outputs with the release evidence. See
   [`tools/hub1-matrix/README.md`](../tools/hub1-matrix/README.md). Do
   not publish with an unexplained FAIL in the summary.
6. **Run the virtual hub VM gate on Linux 2.6.31** (`tools/hub-vm`, Path A):

   ```sh
   HUBVM_RAM=64 sh tools/hub-vm/check.sh --kernel 2631
   HUBVM_RAM=32 sh tools/hub-vm/check.sh --kernel 2631
   sh tools/hub-vm/lowflash.sh --kernel 2631 --free-kb 184
   sh tools/hub-vm/lowflash.sh --kernel 2631 --free-kb 106 --skip-flash-check
   ```

   All four must report `RESULT PASS`, with one known exception:
   `check.sh` at 32 MB (`HUBVM_RAM=32`) currently reports `RESULT FAIL`
   at the Python stage — the rc3 zip's installer refuses at faithful
   32 MB RAM levels (`BLOCKED_ROLLBACK_CAPACITY`, usable RAM 5505024 B
   vs #453's real 5513216 B) because its `/cache` probe never enables
   cache staging; the desktop Update stage in the same run installs
   and passes, as on a real 32 MB hub. Treat that stage failure as
   expected/faithful, not as a gate regression, until check.sh drives
   a fixed installer. Separately: the VM is **known more generous than
   a real 32 MB hub for rc2-class RAM verdicts** — rc2 measures RAM
   after staging, and in the VM the staging allocation OOM-kills
   residents, inflating the measured sum past rc2's threshold. An
   rc2-style ALLOWED at 32 MB in the VM proves nothing; see the
   Calibration section of `tools/hub-vm/README.md`. Use `--kernel 2631`
   (the default) for Path A releases; `--kernel 618` is reserved for
   Path B kernel/userland work.

For a `desktop-v<v>` release, add `--series desktop --commit <sha>` in step 2.

## Release notes: include these lines

Every release's notes include the antivirus line next to the Windows
downloads, and the release candidate lines when the release is a candidate:

```md
**Windows antivirus:** some antivirus products flag or quarantine the
Windows download because it bundles the Dropbear SSH server. See
[ANTIVIRUS.md](docs/ANTIVIRUS.md) for what is flagged and how to check a
download before you allow it.

**Updating between release candidates:** the desktop and Android update
checks offer stable releases only, so download each candidate from the
releases page. If the Android signing key changed since the last release,
say plainly that Android users must uninstall the old app first, and that
saved hubs in the app are cleared.
```

## Hub version

`MELODIOUS_VERSION` in `payload/source/webui/config_paths.h` is the release the hub
software belongs to. `GET /api/version` reports it. Bump it in the release
commit and rebuild `codex_webui` (`docs/BUILD.md`), even if nothing else in
the hub changed.

## Renaming the repo later

Desktop and Android builds with dual-name support fetch the release list by
numeric repository id (`https://api.github.com/repositories/1313194597/releases?per_page=20`)
and accept release pages and downloads under both
`schlambos/harmony-hub-control` and `schlambos/Melodious`, case-insensitively,
including the id-based API path. New `melodious-update.json` files record the
repository id, both names, and that id-based releases URL. GitHub forwards
the old web and download URLs after a rename, so display-only links (the hub
`repo` string, docs and iOS links, the Gentoo metadata unless its source URL
stops forwarding, the Docker source label, and the unRAID project link) still
resolve.

Apps older than this version fetch by the old repository name with redirects
refused and accept only old-name GitHub URLs, so after a rename they lose
in-app update notices and downloads. Users on those builds can still reach
the forwarded release page manually and install a newer build from there.
