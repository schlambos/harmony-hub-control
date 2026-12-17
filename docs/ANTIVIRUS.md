# Antivirus detections on the bundled Dropbear

Some antivirus products flag Melodious downloads. In
[#299](https://github.com/schlambos/harmony-hub-control/issues/299),
Microsoft Defender removed `Melodious-2.5.0-win-x64-setup.exe` as
`Trojan:Win32/Wacatac.H!ml`, and VirusTotal showed the detections centred on
the bundled MIPS Dropbear, the hub's SSH server:

| File | Detections reported in #299 |
| --- | ---: |
| `Melodious-2.5.0-win-x64-setup.exe` | 10/65 |
| `app-64.7z` inside it | 8/58 |
| Melodious's `dropbearmulti` | 6/63 |
| Harmony-NG's Dropbear | 5/63 |

Names reported include `ELF:Specter-C [Bot]` (Avast, AVG),
`TR/LINUX.Specter.C` (Avira, WithSecure) and `Trojan:Script/Wacatac.C!ml`
(Microsoft). The `!ml` suffix marks Microsoft's machine-learning detections.

## The file

| | SHA-256 |
| --- | --- |
| Melodious `dropbearmulti` (535,652 bytes), as reported in #299 | `3403183654a48993dcf66d7180954c88664b7044747276b617640aebe7a43ff2` |
| The same file pinned in the repository: [`build/pins/dropbearmulti`](../build/pins/dropbearmulti), `payload/bin/dropbearmulti`, `tools/hub-root/dropbearmulti` and [`tools/hub-root/SHA256SUMS.txt`](../tools/hub-root/SHA256SUMS.txt) | `3403183654a48993dcf66d7180954c88664b7044747276b617640aebe7a43ff2` |
| Upstream Dropbear 2025.89 source tarball it is built from, pinned in [`build/build_harmony_tools_kali.sh`](../build/build_harmony_tools_kali.sh) | `0d1f7ca711cfc336dc8a85e672cab9cfd8223a02fe2da0a4a7aeb58c9e113634` |
| `melodious-hub-2.5.0.zip`, as reported in #299 and listed in the release's `SHA256SUMS.txt` | `fbfdec63bf359a8e40393ebe952333ffac1dc2bee707b70764a5851b4888ab20` |
| Harmony-NG's Dropbear, as reported in #299 (a different build, not ours) | `65c53c9534be562c0335138489ddd5712782898f1c93e85608f393dc4f54604f` |

## Where the file is now

**Releases before 2.6.0-rc4 still contain it.** That is 2.5.0 and the 2.6.0
release candidates up to rc3. In those releases the Windows installer and zip,
the macOS app and the hub zip all carry `dropbearmulti`, and Defender and other
scanners have flagged the Windows installer and zip. Besides
[#299](https://github.com/schlambos/harmony-hub-control/issues/299), the same
detections were reported in
[#327](https://github.com/schlambos/harmony-hub-control/issues/327),
[#389](https://github.com/schlambos/harmony-hub-control/issues/389)
(`FileRepMalware`, a reputation-based detection) and
[#543](https://github.com/schlambos/harmony-hub-control/issues/543).

From 2.6.0-rc4 onward, Melodious does not put `dropbearmulti` inside any
download. The Windows
installer and zip, the macOS app and the hub zip do not contain it. It is
attached to each GitHub release as its own asset, and Melodious fetches it
only when a hub actually needs it: while rooting, or when the hub does not
already run one of our builds. A hub that already has it downloads nothing.

The file runs on the hub, not on the PC. That is why the computer never
stores it: the bytes are held in memory, checked against the SHA-256 pinned
in Melodious, and streamed to the hub over the same SSH, USB or XMPP
connection the install already uses. The computer never writes
`dropbearmulti` to its disk as a standalone file, so there is nothing for a
scanner to quarantine. This is the fix for the false positives below.

If the computer is offline, choose a local `dropbearmulti` file instead:
`--dropbearmulti <file>` on the root tool and `install_webui.py`,
`-DropbearMulti <file>` on `install_webui.ps1`. Melodious checks that file
against the same pinned SHA-256 and refuses a different build with a plain
message. The release's own copy comes from a repository that the shipped
code allows by id (`1313194597`), and only those download links are used.

## Questions from #299

**Are the detections known?** They weren't recorded in the repository before
#299. The docs only noted that the Windows app is unsigned and that
SmartScreen warns about it. This page is the record now.

**Has the bundled Dropbear been reproduced or audited?**

- It is upstream Dropbear 2025.89, built from the release tarball with the
  checksum above, with the pinned Bootlin MIPS toolchain and the options in
  `build/build_harmony_tools_kali.sh`, then stripped (`strip -R .pdr`). The
  output is pinned by SHA-256 and size in `build/pins/dropbearmulti`.
- CI rebuilds it from source on every pull request
  ([`tools/ci/rebuild_check.sh`](../tools/ci/rebuild_check.sh), in a pinned
  Debian container) and fails unless the result matches the committed file
  byte for byte ([CI.md](CI.md)).
- Outside the project, @apnar reported in
  [#302](https://github.com/schlambos/harmony-hub-control/issues/302) that
  they rebuilt the 2.5.0 binaries before installing and that they matched
  the published release.
- There is no third-party security audit of the Dropbear build or of
  Melodious.

**Have false-positive reports been sent to the vendors?** No. None have been
submitted to Microsoft or the other vendors.

**Are releases signed?** No.

- The Windows installer and zip are unsigned
  ([`desktop/electron-builder.yml`](../desktop/electron-builder.yml)), so
  SmartScreen warns before the first launch.
- The macOS app is ad-hoc signed, with no Developer ID and no notarisation.
- The Android APK is signed with the project key
  ([SECURITY.md](SECURITY.md#checking-a-download)).
- Each release's `SHA256SUMS.txt` proves a download is intact, but not who
  published it.

**How do I install if my antivirus blocks the Windows installer?** Use
2.6.0-rc4 or later. Its downloads no longer contain `dropbearmulti`, so there
is nothing in them for a scanner to quarantine.

If you are on an earlier release (2.5.0 or a release candidate up to rc3),
every download of it carries the file, including the zip and the hub zip, so
a scanner can flag any of them. Your options there:

1. **Allow the file** after checking its SHA-256 against the values above.
   Whether to allow it is your call.
2. **Run the installer from macOS or Linux.** The root tool and
   `install_webui.py` run there too, and these Windows detections don't apply
   ([INSTALL.md](INSTALL.md); the root tool is in the repository, in
   `tools/hub-root/`, see [FRESH_HUB_ACTIVATION.md](FRESH_HUB_ACTIVATION.md)).
3. **Wait for rc4** and use its Windows installer or zip,
   `Melodious-<version>-win-x64-setup.exe` or `Melodious-<version>-win-x64.zip`
   ([SETUP_GUIDE.md](SETUP_GUIDE.md)).

Before you allow a flagged file, compare its SHA-256 with the values above
(`Get-FileHash <file>` in PowerShell, `shasum -a 256 <file>` on macOS and
Linux). Whether to allow it is your call. A `dropbearmulti` from any other
source is refused unless it matches the pinned SHA-256.
