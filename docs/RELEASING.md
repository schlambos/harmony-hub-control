# Releasing Melodious

A release is a GitHub release `v<version>` ("Melodious <major.minor>") with:
- the hub zip;
- the Android APK;
- the four macOS files;
- the two Windows files (unsigned);
- the unsigned iOS / iPadOS IPA, `melodious-ios-<v>.ipa` (experimental, sideload-only; see [IOS_APP.md](IOS_APP.md));
- BusyBox's upstream source tarball, `busybox-<version>.tar.bz2` (hub releases);
- the GPL-2.0 hub kernel source archive, `Harmony.hub.4.3.48.mips-linux-2.6.31.tar.zip` (hub releases shipping `asix.ko`; see `third_party/linux-2.6.31-harmony/README.md`);
- for a 3.0 / Linux 6.18 release (`--kernel6`): `harmony-hub-loader.uImage` (one-slot
  mtd1 loader), `k6s2-stage2.tar` (stage-2 kernel bundle), `k6s2-modules.tar` (core
  module set + wolfSSL `wpa_supplicant`), optionally `k6s2-dongle-modules.tar` and
  `k6s2-staging-tools.tar`, and — when the dongle set ships — its firmware licences
  `LICENCE.mediatek`, `LICENCE.rtlwifi_firmware.txt`, `LICENSE.wireless-regdb`
  alongside it;
- for a 6.18 release, every GPL upstream tarball those binaries need, each pinned
  twice (the zip's `third_party` README and `build/kernel6-sprint1/build.sh`) and
  checked by `release.py`: `wolfssl-5.9.4.tar.gz` (GPLv3 — `wpa_supplicant` is not
  on wolfSSL's exception list, so the combined supplicant is GPLv3 and needs
  **both** tarballs), `wpa_supplicant-2.11.tar.gz` (BSD-3-Clause),
  `linux-6.18.65.tar.xz` (GPL-2.0), `musl-1.2.5.tar.gz` (MIT — recorded as musl's
  own licence, not inferred from the linked binary), and the pinned
  `libnl-tiny-<short-commit>.tar.gz` (LGPL);
- `melodious-update.json`;
- `SHA256SUMS.txt` (covers every asset above, the source tarballs and, when
  present, `melodious-ios-<v>.ipa` included).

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

     The path list is generated, not hand-kept — `tools/releases/stage_gpl_sources.py
     hub-zip-files` (add `--kernel6` for a 3.0 zip) prints exactly the paths
     `release.py` expects, including the `third_party/` notices
     (BusyBox, the 2.6.31 hub kernel, BearSSL, NimBLE/TinyCrypt; plus wolfSSL and
     `build/kernel6-sprint1/` for 6.18). The non-6.18 command is:

     ```sh
     git archive --format=zip --prefix="melodious-hub-$v/" -o "$folder/melodious-hub-$v.zip" HEAD \
       Install_Harmony_Control.cmd install_webui.py install_webui.ps1 \
       payload/bin payload/helpers payload/activity payload/mqtt payload/scripts payload/androidtv payload/modules payload/plugins \
       LICENSE third_party/busybox-1.37.0 third_party/linux-2.6.31-harmony \
       third_party/bearssl-0.6 third_party/nimble-1.8.0 third_party/tinycrypt \
       build/build_harmony_tools_kali.sh \
       build/busybox-zig-cc.sh build/busybox-zig-ar.sh build/discard-mips-pdr.ld
     ```

     For a 3.0 zip append `third_party/wolfssl-5.9.4 build/kernel6-sprint1` (the
     helper's `--kernel6` list says the same; build the list from the helper so a
     version bump renames the versioned directories in one place).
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
     busybox.net (`busybox-1.37.0.tar.bz2` today). BusyBox is GPL-2.0,
     so its complete source goes out from the same place as the 3.0 slim-root binary;
   - for a hub release shipping `asix.ko`, the GPL-2.0 hub kernel source
     archive `Harmony.hub.4.3.48.mips-linux-2.6.31.tar.zip` (its origin and
     pinned SHA-256 are in `third_party/linux-2.6.31-harmony/README.md`), so
     the complete corresponding kernel source is attached beside the binary;
   - for a 3.0 release, the 6.18 assets `harmony-hub-loader.uImage`,
     `k6s2-stage2.tar` and `k6s2-modules.tar` from `build/kernel6-sprint1/out/`
     (plus the optional `k6s2-dongle-modules.tar` / `k6s2-staging-tools.tar`),
     the five pinned tarballs above, and, with the dongle set, the three
     firmware licences. Stage them with the helper (it lists every pin and
     URL from the repo, offline, and can download + checksum the tarballs):
     `python3 tools/releases/stage_gpl_sources.py` /
     `... verify <folder>` / `... download <folder>`;
   - `melodious-ios-<v>.ipa` (optional), built on macOS with Xcode via
     `./ios/build-ipa.sh` (unsigned sideload IPA; see [IOS_APP.md](IOS_APP.md)).
     When present it is a first-class asset: `release.py` checksums it into
     `SHA256SUMS.txt` and records it in `melodious-update.json` — no
     move-out-then-back hack.
2. **Write the manifest and checksums** (the agent runs this):

   ```sh
   python3 tools/releases/release.py manifest <folder> --version <v> --min-hub <oldest hub the apps support>
   ```

   Everything in `<folder>` must be a known asset: `verify` rejects extra
   unlisted files. That includes the Harmony kernel archive, the optional
   IPA, and (for 3.0) the 6.18 assets, the five GPL tarballs and any dongle
   firmware licences — all get checksummed by `manifest`, no separate
   handling needed. For a 3.0 release add `--kernel6` (a complete 6.18 set
   in the folder is also auto-detected; a partial set is refused):

   ```sh
   python3 tools/releases/release.py manifest <folder> --version <v> --kernel6 --min-hub <oldest hub the apps support>
   ```

   This writes:
   - `melodious-update.json`: version, the APK's versionCode and certificate,
     the Mac zips, the Windows installer and zip, and each hub payload file
     with its install destination, tier and SHA-256. Additive-only fields:
     `sources` (pinned GPL tarball digests) on hub releases, `ios` when the
     IPA ships, `kernel6` (asset + firmware-licence lists) on 3.0 releases.
     Schema stays 1, so 2.x updater clients keep parsing it;
   - `SHA256SUMS.txt`: every asset — BusyBox and Harmony tarballs, the 6.18
     set and its five GPL tarballs, firmware licences, the IPA when present
     — plus `melodious-update.json`.

   It also checks:
   - the APK is signed with the release key;
   - the hub zip's `MANIFEST.txt` matches its binaries;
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
     pins, as is the Harmony kernel archive when `asix.ko` ships (pinned in
     the zip's `third_party/linux-2.6.31-harmony/README.md`);
   - the zip carries the BearSSL, NimBLE and TinyCrypt licence notices for
     the binaries that link them (`codex_androidtv`, `codex_webos`,
     `codex_ble`);
   - for a 6.18 release: the zip carries `third_party/wolfssl-5.9.4/`
     (licence, exception list, README) and `build/kernel6-sprint1/`
     (build/docker scripts, configs, DTS, patches, `initramfs/`, `drivers/`,
     staging tools, validator), and the folder carries all five pinned
     tarballs — `linux-6.18.65.tar.xz`, `musl-1.2.5.tar.gz`,
     `wpa_supplicant-2.11.tar.gz`, `libnl-tiny-<short>.tar.gz`,
     `wolfssl-5.9.4.tar.gz` — each matching the pin parsed from the zip's
     own `build.sh`/wolfSSL README (the two must agree with each other).
     A dongle set without its three firmware licences, or any 6.18 asset
     without the rest of the set, fails here instead of shipping half-baked.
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

For a `desktop-v<v>` release, add `--series desktop --commit <sha>` in step 2.

## 3.0 / Linux 6.18 checklist

1. Build the hub zip from the release commit with
   `stage_gpl_sources.py hub-zip-files --kernel6` as the `git archive` path
   list (wolfSSL notices + `build/kernel6-sprint1/` included).
2. Copy `harmony-hub-loader.uImage`, `k6s2-stage2.tar`, `k6s2-modules.tar`
   (and optionally `k6s2-dongle-modules.tar`, `k6s2-staging-tools.tar` with
   the dongle firmware licences) from `build/kernel6-sprint1/out/` into the
   folder.
3. Stage the GPL tarballs: `stage_gpl_sources.py download <folder>` (or by
   hand from its `list` output), then `stage_gpl_sources.py verify <folder>`.
4. `release.py manifest <folder> --version <v> --kernel6 --min-hub <...>`,
   then `release.py verify <folder>`. A missing/mismatched tarball, a
   missing licence directory in the zip, or a half-baked 6.18 set fails.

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
