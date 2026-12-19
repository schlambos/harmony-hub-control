#!/usr/bin/env python3
"""Release manifest and checksum checks for Melodious releases.

  manifest <dir>  Read the release assets in <dir>, write melodious-update.json
                  (versions, compatibility, and the SHA-256 of every hub payload
                  file) and SHA256SUMS.txt over all assets including that file.
                  A hub release also carries BusyBox's upstream source tarball
                  (and, when asix.ko ships, the GPL-2.0 hub kernel archive),
                  checked against the pins in the hub zip. With --kernel6
                  (3.0 / Linux 6.18 releases) it also requires the one-slot
                  loader, stage-2 bundle and core module set, plus every
                  GPLv3/GPLv2/LGPL upstream tarball those binaries need
                  (wolfSSL, wpa_supplicant, Linux, musl, libnl-tiny), all
                  pinned in the zip's third_party READMEs and in
                  build/kernel6-sprint1/build.sh inside the zip. Every hub
                  release also carries dropbearmulti as its own asset, never
                  inside a download (build/pins/dropbearmulti).
  verify <dir>    Check every checksum, that nothing in <dir> is left out, and
                  that the manifest agrees with the assets. A folder holding
                  only part of the 6.18 set is rejected, never half-shipped.

Releases are not signed: the checksums prove a download is intact, not who
published it. See docs/RELEASING.md.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import re
import subprocess
import sys
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
MANIFEST_NAME = "melodious-update.json"
SUMS_NAME = "SHA256SUMS.txt"
SCHEMA = 1
REPOSITORY_ID = 1313194597
REPOSITORY_NAMES = ("schlambos/harmony-hub-control", "schlambos/Melodious")
RELEASES_URL = f"https://api.github.com/repositories/{REPOSITORY_ID}/releases?per_page=20"
HUB_BREADCRUMB = "payload/scripts/codex_breadcrumb.sh"
# The pinned MIPS Dropbear, attached beside each release instead of shipped
# inside the installers and hub zip. The pin is the one the build script
# checks against; the shipped clients carry the same SHA-256 and refuse a
# mismatch (dropbear_source.py, install_webui.ps1, desktop/src/hub-update.js).
DROPBEAR_ASSET = "dropbearmulti"
DROPBEAR_PIN_FILE = ROOT / "build" / "pins" / "dropbearmulti"
# The Layout R slim root is built on the owner's PC from their own backed-up
# mtd3 (build/kernel6-sprint1/tools/build_slim_root.py): it contains
# Logitech's binaries, so no release asset or hub zip may ever carry it.
SLIM_ROOT_ASSET = "slim-root-extra.sqfs"
BUSYBOX_PIN_FILE = ROOT / "build" / "pins" / "busybox"
# Any of these inside a downloadable asset is the antivirus false positive.
DROPBEAR_INSIDE = ("payload/bin/dropbearmulti", "tools/hub-root/dropbearmulti")

# Certificate SHA-256 of the Android release key (~/.android/melodious-release.jks).
ANDROID_RELEASE_CERT = "b22158748f5948aedfea119219a95968aa8b877372d8dd1e16da200c6eec52da"

# Where each hub payload file goes, as install_webui.py installs it.
# Tier 1: binaries an app may update (restart only). Tier 2: Lua plugins
# (reboot). Tier 3: boot and recovery files, installer only.
HUB_FILES = {
    "payload/bin/codex_webui": ("/data/codex/bin/codex_webui", "755", 1),
    "payload/bin/codex_hbus": ("/data/codex/bin/codex_hbus", "755", 1),
    "payload/bin/codex_hal_ltcp": ("/data/codex/bin/codex_hal_ltcp", "755", 1),
    "payload/bin/codex_bthid_keyboard": ("/data/codex/bin/codex_bthid_keyboard", "755", 1),
    "payload/bin/codex_bt_pair_agent": ("/data/codex/bin/codex_bt_pair_agent", "755", 1),
    "payload/bin/codex_ble": ("/data/codex/bin/codex_ble", "755", 1),
    "payload/bin/codex_hubd": ("/data/codex/bin/codex_hubd", "755", 1),
    "payload/bin/codex_usbeth": ("/data/codex/bin/codex_usbeth", "755", 1),
    "payload/bin/melodious-usbd": ("/data/codex/bin/melodious-usbd", "755", 1),
    "payload/bin/plugin-service": ("/data/codex/bin/plugin-service", "755", 3),
    "payload/activity/codexactivity.lua": ("/pkg/codexactivity/codexactivity.lua", "644", 2),
    "payload/mqtt/codexmqtt.lua": ("/pkg/codexmqtt/codexmqtt.lua", "644", 2),
    "payload/haautomation/haautomation.lua": ("/pkg/haautomation/haautomation.lua", "644", 2),
    "payload/bin/codex_portal": ("/data/codex/bin/codex_portal", "755", 3),
    "payload/bin/codex_dhcpd": ("/data/codex/bin/codex_dhcpd", "755", 3),
    # Dropbear is NOT in the hub zip: antivirus products quarantine it there.
    # It ships as the release asset DROPBEAR_ASSET, fetched in memory only
    # when a hub needs it (dropbear_source.py). release_assets() and
    # check_dropbear_asset() enforce that.
    "payload/scripts/dropbear": ("/usr/sbin/dropbear", "755", 3),
    "payload/scripts/dropbearkey": ("/usr/sbin/dropbearkey", "755", 3),
    "payload/scripts/init.sh": ("/data/codex/init.sh", "755", 3),
    "payload/scripts/offline_egress_guard.sh": ("/data/codex/offline_egress_guard.sh", "755", 3),
    "payload/scripts/recovery_ap.sh": ("/data/codex/recovery_ap.sh", "755", 3),
    "payload/scripts/ble_service.sh": ("/data/codex/ble_service.sh", "755", 3),
    "payload/scripts/hubd_service.sh": ("/data/codex/hubd_service.sh", "755", 3),
    "payload/scripts/codex_breadcrumb.sh": ("/data/codex/codex_breadcrumb.sh", "755", 3),
    # Launched by init.sh / usb_eth_service.sh (6.18 port policy) at
    # /data/codex/usb_port_service.sh; both installers install it, and the
    # drift test requires that of every entry here.
    "payload/scripts/usb_port_service.sh": ("/data/codex/usb_port_service.sh", "755", 3),
    "payload/scripts/matter_usb.sh": ("/data/codex/matter_usb.sh", "755", 3),
    "payload/scripts/bundled_plugins.sh": ("/data/codex/bundled_plugins.sh", "755", 3),
    # The stamp says which first-party plugin package this hub has installed. When it
    # differs, the update also sends the package(s) in HUB_PLUGIN_PACKAGES to the hub's
    # RAM staging folder and runs bundled_plugins.sh; nothing keeps a copy on flash.
    "payload/plugins/com.melodious.webos.stamp": ("/data/codex/plugins/bundled/com.melodious.webos.stamp", "644", 3),
    "payload/plugins/com.melodious.androidtv.stamp": ("/data/codex/plugins/bundled/com.melodious.androidtv.stamp", "644", 3),
    "payload/plugins/com.melodious.roku.stamp": ("/data/codex/plugins/bundled/com.melodious.roku.stamp", "644", 3),
    "payload/plugins/com.melodious.samsung.stamp": ("/data/codex/plugins/bundled/com.melodious.samsung.stamp", "644", 3),
    "payload/plugins/com.melodious.firetv.stamp": ("/data/codex/plugins/bundled/com.melodious.firetv.stamp", "644", 3),
    "payload/plugins/com.melodious.sonos.stamp": ("/data/codex/plugins/bundled/com.melodious.sonos.stamp", "644", 3),
    "payload/plugins/com.melodious.sony.stamp": ("/data/codex/plugins/bundled/com.melodious.sony.stamp", "644", 3),
    "payload/plugins/com.melodious.enigma2.stamp": ("/data/codex/plugins/bundled/com.melodious.enigma2.stamp", "644", 3),
    "payload/plugins/com.melodious.denon.stamp": ("/data/codex/plugins/bundled/com.melodious.denon.stamp", "644", 3),
    "payload/plugins/com.melodious.xbox.stamp": ("/data/codex/plugins/bundled/com.melodious.xbox.stamp", "644", 3),
    "payload/plugins/com.melodious.wii.stamp": ("/data/codex/plugins/bundled/com.melodious.wii.stamp", "644", 3),
    "payload/plugins/com.melodious.http.stamp": ("/data/codex/plugins/bundled/com.melodious.http.stamp", "644", 3),
    "payload/androidtv/input-presets.json": ("/data/codex/androidtv-input-presets.json", "644", 3),
    "payload/scripts/usb_eth_service.sh": ("/data/codex/usb_eth_service.sh", "755", 3),
    "payload/modules/usb-net/r8152.ko": ("/data/codex/modules/usb-net/r8152.ko", "644", 3),
    "payload/modules/usb-net/usbnet.ko": ("/data/codex/modules/usb-net/usbnet.ko", "644", 3),
    "payload/modules/usb-net/asix.ko": ("/data/codex/modules/usb-net/asix.ko", "644", 3),
    "payload/modules/usb-net/cdc_ether.ko": ("/data/codex/modules/usb-net/cdc_ether.ko", "644", 3),
    "payload/modules/usb-net/cdc_ncm.ko": ("/data/codex/modules/usb-net/cdc_ncm.ko", "644", 3),
    "payload/modules/usb-net/ax88179_178a.ko": ("/data/codex/modules/usb-net/ax88179_178a.ko", "644", 3),
    "payload/modules/usb-net/README.md": ("/data/codex/modules/usb-net/README.md", "644", 3),
    "payload/scripts/rcS.local": ("/etc/init.d/rcS.local", "755", 3),
    "payload/scripts/netservicestarter.lua": ("/opt/luaworks/tasks/connectserver/netservicestarter.lua", "644", 3),
}
HUB_INVENTORY_FILES = {"payload/bin/MANIFEST.txt", "payload/bin/FILES"}
# Run by the installers from the hub's RAM staging folder; never installed,
# so no app update ships them.
HUB_INSTALLER_HELPERS = {"payload/helpers/codex_flash_free"}
# First-party device plugins (MPK1). Staged in the hub's RAM, installed by
# plugin-service --ensure through bundled_plugins.sh, never installed as files.
HUB_PLUGIN_PACKAGES = {"payload/plugins/com.melodious.webos.mpk",
                        "payload/plugins/com.melodious.androidtv.mpk",
                        "payload/plugins/com.melodious.roku.mpk",
                        "payload/plugins/com.melodious.samsung.mpk",
                        "payload/plugins/com.melodious.firetv.mpk",
                        "payload/plugins/com.melodious.sonos.mpk",
                        "payload/plugins/com.melodious.sony.mpk",
                        "payload/plugins/com.melodious.enigma2.mpk",
                        "payload/plugins/com.melodious.denon.mpk",
                        "payload/plugins/com.melodious.xbox.mpk",
                        "payload/plugins/com.melodious.wii.mpk",
                        "payload/plugins/com.melodious.http.mpk"}
# Read by install_webui.py when it starts (the hal edits for --multi-remote
# and --two-screen); never installed. Hub zips carry them from 2.5.0.
HUB_PATCH_INPUTS = {"payload/helpers/hal_multiremote_patch.json", "payload/helpers/hal_remotes_patch.json"}
# GPL-2.0 BusyBox is the slim root's /bin/busybox in a 3.0 image, so the hub
# zip must carry its licence and the corresponding source this repository
# holds: the build scripts, and one third_party/busybox-<version>/ folder with
# LICENSE, README.md (which names the upstream tarball), busybox.config,
# applets.txt (the applet link list) and patches/.
HUB_GPL_SOURCE = {"LICENSE", "build/build_harmony_tools_kali.sh", "build/busybox-zig-cc.sh",
                  "build/busybox-zig-ar.sh", "build/discard-mips-pdr.ld"}
BUSYBOX_SOURCE_DIR = re.compile(r"^third_party/busybox-[0-9.]+/")
BUSYBOX_SOURCE_FILES = ("LICENSE", "README.md", "busybox.config", "applets.txt", "busybox")
# A plugin package's source manifest (payload/plugins/<id>/manifest.json)
# rides in the zip beside its .mpk; it is not an installed payload file.
HUB_PLUGIN_MANIFEST_RE = re.compile(r"^payload/plugins/[^/]+/manifest\.json$")
# The upstream tarball itself is a release asset beside the hub zip, so the
# complete source comes from where the binary does (GPLv2 section 3(a)). The
# README names it and pins its SHA-256.
BUSYBOX_UPSTREAM = re.compile(r"\b(busybox-([0-9.]+)\.tar\.bz2)`?, SHA-256 `([0-9a-f]{64})`")
# Licence/notices for binaries that always ship in the hub zip: BearSSL
# (codex_androidtv/codex_webos TLS) and NimBLE+TinyCrypt (codex_ble). Their
# directories ride in the zip so the corresponding source is beside the
# binaries (Apache-2.0 / BSD-3-Clause notices; NimBLE's pin also covers
# TinyCrypt, which has no separate download).
HUB_NOTICE_FILES = {
    "third_party/bearssl-0.6/LICENSE",
    "third_party/nimble-1.8.0/LICENSE", "third_party/nimble-1.8.0/README.md",
    "third_party/tinycrypt/LICENSE", "third_party/tinycrypt/README.md",
}
# GPL-2.0 hub kernel (asix.ko): its archive is a release asset (below) and
# this directory is its licence/config/patches inside the zip.
HARMONY_KERNEL_DIR = "third_party/linux-2.6.31-harmony"
HARMONY_KERNEL_FILES = (
    "LICENSE", "README.md", "harmony-hub-4.15.600.config",
)
HARMONY_UPSTREAM = re.compile(r"\b(Harmony\.hub\.[^\s`|]+\.tar\.zip)[^\n]*`([0-9a-f]{64})`")
# Linux 6.18 (Melodious 3.0) release assets beside the hub zip. Required set
# ships together or not at all; the dongle set and the staging-tools archive
# are optional, but a dongle set brings its firmware licences with it.
KERNEL6_REQUIRED_ASSETS = ("harmony-hub-loader.uImage", "k6s2-stage2.tar", "k6s2-modules.tar",
                           "harmony-hub-loader-layout-r.uImage", "harmony-hub-recovery.uImage",
                           "k6s2-layout-r-stage2.tar", "k6s2-core.sqfs")
KERNEL6_OPTIONAL_ASSETS = ("k6s2-dongle-modules.tar", "k6s2-staging-tools.tar", "k6s2-dongle.sqfs")
KERNEL6_FIRMWARE_LICENCES = ("LICENCE.mediatek", "LICENCE.rtlwifi_firmware.txt", "LICENSE.wireless-regdb")
# wolfSSL notices ride in the zip for a 6.18 release: wpa_supplicant is not
# on wolfSSL's GPLv3 exception list, so the combined binary is GPLv3 and
# both upstream tarballs (wolfSSL and wpa_supplicant) are required assets.
WOLFSSL_DIR_RE = re.compile(r"^third_party/wolfssl-([0-9.]+)/")
KERNEL6_NOTICE_FILES = ("LICENSE", "LICENSING", "README.md")
# build/kernel6-sprint1/ corresponding source that must ride in the zip for
# a 6.18 release (scripts, configs, DTS, validator, staging tools named in
# that README's GPL section), plus one-or-more files under each prefix.
KERNEL6_SOURCE_DIR = "build/kernel6-sprint1"
KERNEL6_SOURCE_FILES = {
    "build.sh", "docker.sh", "Dockerfile", "README.md", "validate.py",
    "ksyms-extmod.txt", "ar9330_logitech_harmony-hub.sprint1.dts",
    "harmony_hub.harmony-ng-v4.config", "loader.config",
    "sprint1b.config", "sprint1b-size.config", "sprint1c.config",
    "sprint1e.config", "sprint2.config",
    "tools/stage-module-set.sh", "tools/stage-dongle-set.sh",
    "tools/stage-stage2.sh", "tools/mtdflash.c", "tools/k6-stage.c",
    "initramfs/wpa.config",
    "ar9330_logitech_harmony-hub.layout-r.dts",
    "ar9330_logitech_harmony-hub.recovery.dts", "recovery.config",
    "tools/stage-pack.sh", "tools/build-slim-root.sh", "tools/build_slim_root.py",
}
KERNEL6_SOURCE_PREFIXES = ("patches/", "initramfs/", "drivers/", "slim-root-files/")
VERSION_RE = re.compile(r"^\d+\.\d+\.\d+$")
RELEASE_VERSION_RE = re.compile(r"\d+\.\d+\.\d+(?:-rc[1-9]\d*(?:\.\d+)?)?")


class ReleaseError(Exception):
    pass


def dropbear_pin() -> tuple[str, int]:
    """(SHA-256, size) from build/pins/dropbearmulti."""
    text = DROPBEAR_PIN_FILE.read_text()
    sha = re.search(r"^SHA256=([0-9a-f]{64})$", text, re.M)
    size = re.search(r"^SIZE=([0-9]+)$", text, re.M)
    if not sha or not size:
        raise ReleaseError(f"{DROPBEAR_PIN_FILE}: expected SHA256= and SIZE= lines")
    return sha.group(1), int(size.group(1))


def busybox_pin() -> tuple[str, int]:
    """(SHA-256, size) from build/pins/busybox."""
    text = BUSYBOX_PIN_FILE.read_text()
    sha = re.search(r"^SHA256=([0-9a-f]{64})$", text, re.M)
    size = re.search(r"^SIZE=([0-9]+)$", text, re.M)
    if not sha or not size:
        raise ReleaseError(f"{BUSYBOX_PIN_FILE}: expected SHA256= and SIZE= lines")
    return sha.group(1), int(size.group(1))


def is_slim_root_name(name: str) -> bool:
    base = name.rsplit("/", 1)[-1].lower()
    return base.endswith(".sqfs") and "slim-root" in base


def check_no_slim_root_assets(folder: Path) -> None:
    """No release may publish the slim root: it holds Logitech's binaries
    and is built locally by the installer from the owner's own backup."""
    for path in sorted(folder.iterdir() if folder.is_dir() else []):
        if path.is_file() and is_slim_root_name(path.name):
            raise ReleaseError(
                f"{path.name} must never be a release asset: the slim root contains "
                "Logitech's binaries and is built on the owner's PC from their own "
                "backed-up mtd3 (build/kernel6-sprint1/tools/build_slim_root.py)")


def check_no_dropbear_entries(folder: Path, names: list[str]) -> None:
    """No downloadable zip may carry the file: its entry name gives it away."""
    for name in names:
        path = folder / name
        if not path.is_file() or not zipfile.is_zipfile(path):
            continue
        with zipfile.ZipFile(path) as z:
            hits = [n for n in z.namelist() if n.rsplit("/", 1)[-1] == DROPBEAR_ASSET]
        if hits:
            raise ReleaseError(
                f"{name} contains {hits[0]}. Dropbear must be the release's separate asset, "
                "never inside a download (antivirus products quarantine it there)."
            )


def check_dropbear_asset(folder: Path) -> None:
    """The release's own dropbearmulti must be present and be the pinned build."""
    path = folder / DROPBEAR_ASSET
    if not path.is_file():
        raise ReleaseError(
            f"missing asset {DROPBEAR_ASSET} in {folder}: each release carries the pinned "
            "Dropbear separately (see docs/RELEASING.md); it is never inside a download"
        )
    sha, size = dropbear_pin()
    data = path.read_bytes()
    if len(data) != size or sha256_bytes(data) != sha:
        raise ReleaseError(
            f"{DROPBEAR_ASSET}: SHA-256 differs from the pin in {DROPBEAR_PIN_FILE} "
            "(copy the pinned build; do not rebuild it for the release)"
        )


def sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for block in iter(lambda: f.read(1 << 20), b""):
            h.update(block)
    return h.hexdigest()


def asset_names(series: str, version: str, platform_versions: dict[str, str] | None = None) -> dict:
    """Asset file names for a release. `platform_versions` lets a re-attached,
    unchanged app keep its own version (and file name) while hub and desktop
    move on: {"android": "2.6.0-rc2"} in a 2.6.0-rc2.1 release."""
    platform_versions = platform_versions or {}
    android_version = platform_versions.get("android", version)
    ios_version = platform_versions.get("ios", version)
    mac = {
        "dmg": {arch: f"Melodious-{version}-{arch}.dmg" for arch in ("arm64", "x64")},
        "zip": {arch: f"Melodious-{version}-{arch}.zip" for arch in ("arm64", "x64")},
    }
    # Windows is x64 only: the installer and the same app as a zip
    # (desktop/electron-builder.yml).
    win = {
        "setup": {"x64": f"Melodious-{version}-win-x64-setup.exe"},
        "zip": {"x64": f"Melodious-{version}-win-x64.zip"},
    }
    if series == "desktop":
        return {"mac": mac, "win": win}
    return {"hub": f"melodious-hub-{version}.zip",
            "apk": f"melodious-{android_version}.apk",
            "ios": f"melodious-ios-{ios_version}.ipa", "mac": mac, "win": win}


def parse_busybox_pin(text: str, readme: str) -> tuple[str, str]:
    """(tarball name, SHA-256) from a third_party/busybox-<v>/README.md text."""
    m = BUSYBOX_UPSTREAM.search(text)
    if not m:
        raise ReleaseError(f"{readme} doesn't name the upstream busybox-<version>.tar.bz2 and its SHA-256")
    if readme != f"third_party/busybox-{m.group(2)}/README.md":
        raise ReleaseError(f"{readme} names {m.group(1)}, another version")
    return m.group(1), m.group(3)


def parse_harmony_kernel_pin(text: str, readme: str) -> tuple[str, str]:
    """(archive name, SHA-256) from third_party/linux-2.6.31-harmony/README.md."""
    m = HARMONY_UPSTREAM.search(text)
    if not m:
        raise ReleaseError(f"{readme} doesn't name the upstream Harmony.hub archive and its SHA-256")
    return m.group(1), m.group(2)


def parse_wolfssl_pins(text: str, readme: str) -> dict[str, str]:
    """wolfSSL and wpa_supplicant pins from third_party/wolfssl-<v>/README.md.

    Returns {"wolfssl": sha, "wpa_supplicant": sha}. The wolfSSL row's first
    SHA-256 is the GitHub release tarball (the vendor zip on the same line
    carries a different digest and is not the release asset)."""
    wolf = re.search(r"Upstream source[^\n]*?SHA-256 `([0-9a-f]{64})`", text)
    wpa = re.search(r"wpa_supplicant source[^\n]*?SHA-256 `([0-9a-f]{64})`", text)
    if not wolf or not wpa:
        raise ReleaseError(f"{readme} doesn't pin both the wolfSSL tarball and wpa_supplicant-2.11.tar.gz SHA-256s")
    return {"wolfssl": wolf.group(1), "wpa_supplicant": wpa.group(1)}


def parse_kernel6_build_pins(text: str, where: str) -> dict[str, str]:
    """Pinned upstream inputs from build/kernel6-sprint1/build.sh (its header
    assignments are the single source of truth: KVER/KSHA256, MUSLVER/…,
    WPAVER/…, NLCOMMIT/…, WOLFVER/… and the firmware commits)."""
    wanted = ("KVER", "KSHA256", "MUSLVER", "MUSLSHA256", "WPAVER", "WPASHA256",
              "NLCOMMIT", "NLSHA256", "WOLFVER", "WOLFSHA256", "FWCOMMIT", "REGDBCOMMIT",
              "BBVER", "BBSHA256")
    pins: dict[str, str] = {}
    for name in wanted:
        m = re.search(rf"^{name}=\"?([A-Za-z0-9.\-]+)\"?$", text, re.M)
        if not m:
            raise ReleaseError(f"{where}: doesn't pin {name} (build/kernel6-sprint1/build.sh header)")
        pins[name] = m.group(1)
    for name in ("KSHA256", "MUSLSHA256", "WPASHA256", "NLSHA256", "WOLFSHA256", "BBSHA256"):
        if not re.fullmatch(r"[0-9a-f]{64}", pins[name]):
            raise ReleaseError(f"{where}: {name} is not a SHA-256")
    return pins


def kernel6_source_assets(pins: dict[str, str], wolf_readme_pins: dict[str, str], where: str) -> dict[str, str]:
    """Release-asset tarball name -> pinned SHA-256 for the 6.18 set.

    Names are derived from the pins exactly as build.sh names its downloads
    (libnl-tiny keeps build.sh's 7-character short-commit archive name), and
    the wolfSSL README pins must agree with build.sh or the release stops."""
    if wolf_readme_pins["wolfssl"] != pins["WOLFSHA256"]:
        raise ReleaseError(f"{where}: wolfSSL README pin {wolf_readme_pins['wolfssl']} differs from build.sh WOLFSHA256 {pins['WOLFSHA256']}")
    if wolf_readme_pins["wpa_supplicant"] != pins["WPASHA256"]:
        raise ReleaseError(f"{where}: wolfSSL README wpa_supplicant pin {wolf_readme_pins['wpa_supplicant']} differs from build.sh WPASHA256 {pins['WPASHA256']}")
    return {
        f"linux-{pins['KVER']}.tar.xz": pins["KSHA256"],
        f"musl-{pins['MUSLVER']}.tar.gz": pins["MUSLSHA256"],
        f"wpa_supplicant-{pins['WPAVER']}.tar.gz": pins["WPASHA256"],
        f"libnl-tiny-{pins['NLCOMMIT'][:7]}.tar.gz": pins["NLSHA256"],
        f"wolfssl-{pins['WOLFVER']}.tar.gz": pins["WOLFSHA256"],
        # The recovery image embeds its own BusyBox (build.sh BBVER, today
        # 1.36.1, not the slim root's 1.37): its upstream tarball ships too,
        # so the binary in harmony-hub-recovery.uImage has its source beside
        # it. When BBVER catches up with the hub BusyBox this is that same
        # tarball, and source_assets() refuses if the two pins disagree.
        f"busybox-{pins['BBVER']}.tar.bz2": pins["BBSHA256"],
    }


def _zip_rel_readme(names: list[str], top: str, prefix_re, label: str, zip_name: str, required: bool = True) -> str | None:
    found = [n for n in names
             if n.startswith(top) and prefix_re.match(n[len(top):])
             and n[len(top):].count("/") == 2 and n.endswith("/README.md")]
    if len(found) != 1:
        if required:
            raise ReleaseError(f"{zip_name}: expected one {label}, found {len(found)}")
        return None
    return found[0][len(top):]


def source_assets(folder: Path, series: str, version: str, kernel6: bool = False) -> dict[str, str]:
    """GPL source tarballs a hub release carries beside its zip: name -> pinned SHA-256.

    Always BusyBox (from the zip's third_party/busybox-<v>/README.md), plus
    the GPL-2.0 Harmony hub kernel archive when asix.ko ships in the zip,
    plus, for a 6.18 release, the five pinned tarballs build/kernel6-sprint1
    needs (Linux, musl, wpa_supplicant, libnl-tiny, wolfSSL), parsed from
    the zip's own build.sh and cross-checked against its wolfSSL README."""
    if series != "hub":
        return {}
    zip_path = folder / asset_names(series, version)["hub"]
    if not zip_path.is_file():
        raise ReleaseError(f"missing asset {zip_path.name} in {folder}")
    top = f"melodious-hub-{version}/"
    with zipfile.ZipFile(zip_path) as z:
        names = z.namelist()

        def read(rel: str) -> str:
            return z.read(top + rel).decode("utf-8", "replace")

        bb_readme = _zip_rel_readme(names, top, BUSYBOX_SOURCE_DIR, "third_party/busybox-<version>/README.md", zip_path.name)
        sources = dict([parse_busybox_pin(read(bb_readme), bb_readme)])
        has_asix = any(n == top + "payload/modules/usb-net/asix.ko" for n in names)
        if has_asix:
            hk_readme = f"{HARMONY_KERNEL_DIR}/README.md"
            if top + hk_readme not in names:
                raise ReleaseError(f"{zip_path.name}: asix.ko ships but {hk_readme} is missing from the zip")
            sources.update(dict([parse_harmony_kernel_pin(read(hk_readme), hk_readme)]))
        if kernel6:
            wolf_readme = _zip_rel_readme(names, top, WOLFSSL_DIR_RE, "third_party/wolfssl-<version>/README.md", zip_path.name)
            build_rel = f"{KERNEL6_SOURCE_DIR}/build.sh"
            if top + build_rel not in names:
                raise ReleaseError(f"{zip_path.name}: 6.18 release but {build_rel} is missing from the zip")
            pins = parse_kernel6_build_pins(read(build_rel), build_rel)
            k6_sources = kernel6_source_assets(pins, parse_wolfssl_pins(read(wolf_readme), wolf_readme), wolf_readme)
            for name, digest in k6_sources.items():
                if name in sources and sources[name] != digest:
                    raise ReleaseError(f"{zip_path.name}: {name} is pinned twice and the pins "
                                       f"differ ({sources[name]} in the hub zip, {digest} in {build_rel})")
            sources.update(k6_sources)
    return sources


def check_source_assets(folder: Path, sources: dict[str, str]) -> None:
    for name, digest in sources.items():
        path = folder / name
        if not path.is_file():
            raise ReleaseError(f"missing asset {name} in {folder}: a GPL upstream source tarball a hub "
                               "release carries beside its binaries with their licence (see docs/RELEASING.md; "
                               "tools/releases/stage_gpl_sources.py lists every pin and download URL)")
        if sha256_file(path) != digest:
            raise ReleaseError(f"{name}: SHA-256 differs from the pin in the hub zip (third_party README / build/kernel6-sprint1/build.sh)")


def kernel6_assets_present(folder: Path) -> list[str]:
    return [n for n in KERNEL6_REQUIRED_ASSETS + KERNEL6_OPTIONAL_ASSETS if (folder / n).is_file()]


def resolve_kernel6(folder: Path, kernel6: bool | None) -> bool:
    """True when this release ships the 6.18 set. Explicit True/False wins;
    None auto-detects from the folder and refuses a half-baked mix."""
    present = kernel6_assets_present(folder)
    missing = [n for n in KERNEL6_REQUIRED_ASSETS if n not in present]
    if kernel6 is None:
        if not present:
            return False
        if missing:
            raise ReleaseError(f"half-baked Linux 6.18 set in {folder}: found {', '.join(present)}, missing "
                               f"{', '.join(missing)}; ship the complete set (--kernel6) or remove the 6.18 assets")
        return True
    if kernel6 and missing:
        raise ReleaseError(f"--kernel6 but missing 6.18 assets in {folder}: {', '.join(missing)}")
    if not kernel6 and present:
        raise ReleaseError(f"6.18 assets in {folder} ({', '.join(present)}) but this is not a --kernel6 release; "
                           "refusing a half-baked mix")
    return bool(kernel6)


def kernel6_release_assets(folder: Path) -> list[str]:
    """6.18 assets present in the folder, required first then optional, plus
    the firmware licences a dongle set must carry alongside it."""
    out = [n for n in KERNEL6_REQUIRED_ASSETS + KERNEL6_OPTIONAL_ASSETS if (folder / n).is_file()]
    dongle = next((n for n in ("k6s2-dongle-modules.tar", "k6s2-dongle.sqfs") if n in out), None)
    if dongle:
        missing = [n for n in KERNEL6_FIRMWARE_LICENCES if not (folder / n).is_file()]
        if missing:
            raise ReleaseError(f"{dongle} ships firmware but its licences are missing from "
                               f"{folder}: {', '.join(missing)} (LICENCE.mediatek and LICENCE.rtlwifi_firmware.txt "
                               "from linux-firmware at the pinned commit, wireless-regdb's ISC licence)")
        out += list(KERNEL6_FIRMWARE_LICENCES)
    return out


def ios_asset(folder: Path, version: str, platform_versions: dict[str, str] | None = None) -> str | None:
    """The optional sideload IPA, handled as a first-class asset when present."""
    ios_version = (platform_versions or {}).get("ios", version)
    name = f"melodious-ios-{ios_version}.ipa"
    return name if (folder / name).is_file() else None


def release_assets(folder: Path, series: str, version: str,
                   platform_versions: dict[str, str] | None = None,
                   kernel6: bool | None = None) -> list[str]:
    """Every asset SHA256SUMS.txt covers, apart from the manifest."""
    out = ordered_assets(series, version, platform_versions) + [DROPBEAR_ASSET]
    is_k6 = resolve_kernel6(folder, kernel6) if series == "hub" else False
    if series == "hub":
        ipa = ios_asset(folder, version, platform_versions)
        if ipa:
            out.append(ipa)
        if is_k6:
            out += kernel6_release_assets(folder)
    out += sorted(source_assets(folder, series, version, kernel6=is_k6))
    return out


def ordered_assets(series: str, version: str, platform_versions: dict[str, str] | None = None) -> list[str]:
    """SHA256SUMS order used since 1.0: hub, apk, dmgs, zips; then the Windows installer and zip.

    The iOS IPA is not listed here: release_assets() adds it when it is in the folder."""
    names = asset_names(series, version, platform_versions)
    out = []
    if series == "hub":
        out += [names["hub"], names["apk"]]
    out += [names["mac"]["dmg"]["arm64"], names["mac"]["dmg"]["x64"]]
    out += [names["mac"]["zip"]["arm64"], names["mac"]["zip"]["x64"]]
    out += [names["win"]["setup"]["x64"], names["win"]["zip"]["x64"]]
    return out


# ---------------------------------------------------------------- hub zip

def hub_zip_archive_paths(kernel6: bool = False, root: Path = ROOT) -> list[str]:
    """The exact `git archive` path list for the hub zip (docs/RELEASING.md
    prints the same list built from this; tools/releases/stage_gpl_sources.py
    `hub-zip-files` prints it). Versioned third_party directories are found
    by glob so a pin bump renames them in one place."""
    def one(pattern: str, label: str) -> str:
        hits = sorted(p.name for p in root.glob(pattern) if p.is_dir())
        if len(hits) != 1:
            raise ReleaseError(f"expected one {label} matching {pattern} under {root}, found {hits}")
        return hits[0]

    paths = [
        "Install_Harmony_Control.cmd", "install_webui.py", "install_webui.ps1", "dropbear_source.py",
        "payload/bin", "payload/helpers", "payload/activity", "payload/mqtt",
        "payload/scripts", "payload/androidtv", "payload/modules", "payload/plugins",
        "LICENSE",
        f"third_party/{one('third_party/busybox-*', 'BusyBox third_party directory')}",
        HARMONY_KERNEL_DIR,
        "third_party/bearssl-0.6", "third_party/nimble-1.8.0", "third_party/tinycrypt",
        "build/build_harmony_tools_kali.sh", "build/busybox-zig-cc.sh",
        "build/busybox-zig-ar.sh", "build/discard-mips-pdr.ld",
    ]
    if kernel6:
        paths += [f"third_party/{one('third_party/wolfssl-*', 'wolfSSL third_party directory')}",
                  KERNEL6_SOURCE_DIR]
    # Dropbear is the release's own asset, never inside the zip.
    paths.append(f":(exclude){DROPBEAR_INSIDE[0]}")
    # Apple TV is not release-ready: its package and stamp stay out of the
    # hub zip until the plugin ships (the other plugins' lists in this file,
    # install_webui.py/.ps1 and hub-update.js gain it then, together).
    paths.append(":(exclude)payload/plugins/com.melodious.appletv.mpk")
    paths.append(":(exclude)payload/plugins/com.melodious.appletv.stamp")
    return paths


def hub_zip_files(zip_path: Path, version: str, kernel6: bool = False) -> tuple[list[dict], str]:
    """Per-file entries for the hub payload, and the commit in the zip comment.

    Also proves the zip carries every licence/corresponding-source file its
    binaries need: BusyBox always, the GPL-2.0 hub kernel directory when
    asix.ko ships, the BearSSL/NimBLE/TinyCrypt notices, and for a 6.18
    release the wolfSSL notices plus build/kernel6-sprint1/.

    Fails if the zip carries Dropbear: the hub downloads it as its own release
    asset, so no downloadable package contains the file antivirus flags."""
    top = f"melodious-hub-{version}/"
    files = []
    seen = set()
    with zipfile.ZipFile(zip_path) as z:
        commit = z.comment.decode("ascii", "replace").strip()
        contents = {}
        for info in z.infolist():
            if not info.filename.startswith(top):
                raise ReleaseError(f"{zip_path.name}: {info.filename} is outside {top}")
            rel = info.filename[len(top):]
            if rel in DROPBEAR_INSIDE:
                raise ReleaseError(
                    f"{zip_path.name}: {rel} is inside this download. Dropbear must be attached as "
                    f"the release asset {DROPBEAR_ASSET}, fetched in memory when a hub needs it "
                    "(antivirus products quarantine it inside downloads)."
                )
            if is_slim_root_name(rel):
                raise ReleaseError(
                    f"{zip_path.name}: {rel} is inside this download. The slim root contains "
                    "Logitech's binaries and must never be published: the installer builds it "
                    "on the owner's PC from their own backed-up mtd3."
                )
            if HUB_PLUGIN_MANIFEST_RE.match(rel):
                if not info.is_dir():
                    contents[rel] = z.read(info)
                continue
            if not info.is_dir() and (rel in HUB_GPL_SOURCE or rel in HUB_NOTICE_FILES
                                      or BUSYBOX_SOURCE_DIR.match(rel)
                                      or rel.startswith(HARMONY_KERNEL_DIR + "/")
                                      or (kernel6 and (WOLFSSL_DIR_RE.match(rel)
                                                       or rel.startswith(KERNEL6_SOURCE_DIR + "/")))):
                contents[rel] = z.read(info)
                continue
            if info.is_dir() or not rel.startswith("payload/"):
                continue
            data = z.read(info)
            contents[rel] = data
            if rel in HUB_INVENTORY_FILES or rel in HUB_INSTALLER_HELPERS or rel in HUB_PATCH_INPUTS or rel in HUB_PLUGIN_PACKAGES:
                continue
            if rel not in HUB_FILES:
                raise ReleaseError(
                    f"{zip_path.name}: {rel} has no install destination in tools/releases/release.py HUB_FILES"
                )
            dest, mode, tier = HUB_FILES[rel]
            seen.add(rel)
            files.append({
                "path": rel, "dest": dest, "mode": mode, "tier": tier,
                "size": len(data), "sha256": sha256_bytes(data),
            })
    base_version = tuple(map(int, version.partition("-")[0].split(".")))
    required = set(HUB_FILES)
    if base_version < (2, 6, 0):
        required.remove(HUB_BREADCRUMB)
    missing = (sorted(required - seen) + sorted(HUB_INSTALLER_HELPERS - set(contents)) +
               sorted(HUB_PLUGIN_PACKAGES - set(contents)))
    if base_version >= (2, 5, 0):
        missing.extend(sorted(HUB_PATCH_INPUTS - contents.keys()))
    if missing:
        raise ReleaseError(f"{zip_path.name}: missing payload files {', '.join(missing)}")
    missing = sorted(HUB_GPL_SOURCE - set(contents))
    dirs = sorted({BUSYBOX_SOURCE_DIR.match(rel).group(0) for rel in contents if BUSYBOX_SOURCE_DIR.match(rel)})
    if len(dirs) != 1:
        missing.append("third_party/busybox-<version>/ (found %d)" % len(dirs))
    else:
        missing += [dirs[0] + f for f in BUSYBOX_SOURCE_FILES if dirs[0] + f not in contents]
        if not any(rel.startswith(dirs[0] + "patches/") and rel.endswith(".patch") for rel in contents):
            missing.append(dirs[0] + "patches/*.patch")
    if missing:
        raise ReleaseError(f"{zip_path.name}: missing BusyBox licence/source files {', '.join(missing)}")
    bb_data = contents.get(dirs[0] + "busybox") if dirs else None
    if bb_data is not None:
        pin_sha, pin_size = busybox_pin()
        if len(bb_data) != pin_size or sha256_bytes(bb_data) != pin_sha:
            raise ReleaseError(
                f"{zip_path.name}: {dirs[0]}busybox differs from the pin in {BUSYBOX_PIN_FILE} "
                "(copy the pinned build; do not rebuild it for the release)")
    missing = sorted(HUB_NOTICE_FILES - set(contents))
    if "payload/modules/usb-net/asix.ko" in seen:
        missing += [f"{HARMONY_KERNEL_DIR}/{f}" for f in HARMONY_KERNEL_FILES
                    if f"{HARMONY_KERNEL_DIR}/{f}" not in contents]
        if not any(rel.startswith(HARMONY_KERNEL_DIR + "/patches/") and rel.endswith(".patch") for rel in contents):
            missing.append(HARMONY_KERNEL_DIR + "/patches/*.patch")
    if missing:
        raise ReleaseError(f"{zip_path.name}: missing licence/notice files {', '.join(missing)}")
    if kernel6:
        wolf_dirs = sorted({WOLFSSL_DIR_RE.match(rel).group(0) for rel in contents if WOLFSSL_DIR_RE.match(rel)})
        missing = []
        if len(wolf_dirs) != 1:
            missing.append("third_party/wolfssl-<version>/ (found %d)" % len(wolf_dirs))
        else:
            missing += [wolf_dirs[0] + f for f in KERNEL6_NOTICE_FILES if wolf_dirs[0] + f not in contents]
        prefix = KERNEL6_SOURCE_DIR + "/"
        missing += [prefix + f for f in sorted(KERNEL6_SOURCE_FILES) if prefix + f not in contents]
        for p in KERNEL6_SOURCE_PREFIXES:
            if not any(rel.startswith(prefix + p) for rel in contents):
                missing.append(prefix + p + "*")
        if not any(rel.startswith(prefix + "patches/") and rel.endswith(".patch") for rel in contents):
            missing.append(prefix + "patches/*.patch")
        if missing:
            raise ReleaseError(f"{zip_path.name}: missing 6.18 GPL licence/corresponding-source files {', '.join(missing)}")
    check_bin_manifest(contents, zip_path.name)
    files.sort(key=lambda f: (f["tier"], f["path"]))
    return files, commit


def check_bin_manifest(contents: dict, label: str) -> None:
    """payload/bin/MANIFEST.txt must match the binaries next to it."""
    text = contents.get("payload/bin/MANIFEST.txt")
    if text is None:
        raise ReleaseError(f"{label}: payload/bin/MANIFEST.txt is missing")
    for line in text.decode("utf-8", "replace").splitlines():
        m = re.match(r"^([0-9a-f]{32})\s+(\S+)$", line)
        if not m:
            continue
        data = contents.get(f"payload/bin/{m.group(2)}")
        if data is None or hashlib.md5(data).hexdigest() != m.group(1):
            raise ReleaseError(f"{label}: payload/bin/MANIFEST.txt md5 for {m.group(2)} does not match the file")


# ---------------------------------------------------------------- APK

def build_tools_dir() -> Path:
    home = os.environ.get("ANDROID_HOME") or os.environ.get("ANDROID_SDK_ROOT") or str(Path.home() / "Library/Android/sdk")
    root = Path(home) / "build-tools"
    versions = sorted((p for p in root.glob("*") if (p / "apksigner").exists()),
                      key=lambda p: [int(x) if x.isdigit() else 0 for x in p.name.split(".")])
    if not versions:
        raise ReleaseError(f"no Android build-tools with apksigner under {root} (set ANDROID_HOME)")
    return versions[-1]


def apk_info(apk: Path) -> dict:
    """Package, versionCode and signing certificate, read from the APK itself."""
    tools = build_tools_dir()
    badging = subprocess.run([str(tools / "aapt2"), "dump", "badging", str(apk)],
                             capture_output=True, text=True, check=False)
    m = re.search(r"package: name='([^']+)' versionCode='(\d+)' versionName='([^']*)'", badging.stdout)
    if badging.returncode != 0 or not m:
        raise ReleaseError(f"{apk.name}: aapt2 could not read the package: {badging.stderr.strip()[:200]}")
    certs = subprocess.run([str(tools / "apksigner"), "verify", "--print-certs", str(apk)],
                           capture_output=True, text=True, check=False)
    digests = re.findall(r"certificate SHA-256 digest: ([0-9a-f]{64})", certs.stdout)
    if certs.returncode != 0 or not digests:
        raise ReleaseError(f"{apk.name}: apksigner verify failed: {(certs.stderr or certs.stdout).strip()[:200]}")
    return {"package": m.group(1), "versionCode": int(m.group(2)), "versionName": m.group(3), "certs": digests}


def check_apk(info: dict, version: str, label: str) -> None:
    if info["package"] != "app.melodious":
        raise ReleaseError(f"{label}: package is {info['package']}, expected app.melodious")
    if info["versionName"] != version:
        raise ReleaseError(f"{label}: versionName is {info['versionName']}, expected {version}")
    if info["certs"] != [ANDROID_RELEASE_CERT]:
        raise ReleaseError(f"{label}: signed by {info['certs']}, expected the release key {ANDROID_RELEASE_CERT}")


# ---------------------------------------------------------------- manifest

def build_manifest(folder: Path, series: str, version: str, min_hub: str | None,
                   commit: str | None, apk_reader=apk_info,
                   platform_versions: dict[str, str] | None = None,
                   kernel6: bool | None = None) -> dict:
    if not RELEASE_VERSION_RE.fullmatch(version):
        raise ReleaseError(f"version {version!r} is not MAJOR.MINOR.PATCH or MAJOR.MINOR.PATCH-rcN[.N]")
    platform_versions = dict(platform_versions or {})
    unknown = sorted(set(platform_versions) - {"hub", "desktop", "android", "ios"})
    if unknown:
        raise ReleaseError(f"unknown platform version(s) {', '.join(unknown)}; use hub, desktop, android, ios")
    for platform, platform_version in platform_versions.items():
        if not RELEASE_VERSION_RE.fullmatch(platform_version):
            raise ReleaseError(f"{platform} version {platform_version!r} is not MAJOR.MINOR.PATCH or MAJOR.MINOR.PATCH-rcN[.N]")
    check_no_slim_root_assets(folder)
    names = asset_names(series, version, platform_versions)
    for name in ordered_assets(series, version, platform_versions):
        if not (folder / name).is_file():
            raise ReleaseError(f"missing asset {name} in {folder}")
    # Additive only: schema stays 1, kernel6/ios/sources appear only when
    # the release ships them, so 2.x updater clients keep parsing it.
    is_k6 = resolve_kernel6(folder, kernel6) if series == "hub" else False
    if series == "desktop" and kernel6:
        raise ReleaseError("--kernel6 is only for hub releases")
    check_dropbear_asset(folder)
    check_no_dropbear_entries(folder, ordered_assets(series, version, platform_versions))
    manifest = {
        "schema": SCHEMA,
        "product": "melodious",
        "series": series,
        "version": version,
        "tag": f"v{version}" if series == "hub" else f"desktop-v{version}",
        "commit": commit or "",
        "repository": {
            "id": REPOSITORY_ID,
            "names": list(REPOSITORY_NAMES),
            "releasesUrl": RELEASES_URL,
        },
        "macos": {
            "assets": dict(names["mac"]["zip"]),
            "minSystem": "13.0",
        },
        # "assets" is the installer, the file the Windows app's update notice
        # looks for (desktop/src/updates.js appAssetName).
        "windows": {
            "assets": dict(names["win"]["setup"]),
            "zip": dict(names["win"]["zip"]),
            "minSystem": "10.0",
        },
    }
    if platform_versions:
        # A release may re-attach unchanged app builds (2.6.0-rc2.1 keeps the
        # rc2 Android APK and iOS IPA). Say each platform's own version so an
        # app can tell that build is not newer than the one it already has.
        manifest["versions"] = {
            platform: platform_versions.get(platform, version)
            for platform in ("hub", "desktop", "android", "ios")
        }
    if min_hub:
        if not VERSION_RE.match(min_hub):
            raise ReleaseError(f"--min-hub {min_hub!r} is not MAJOR.MINOR.PATCH")
        manifest["macos"]["minHub"] = min_hub
        manifest["windows"]["minHub"] = min_hub
    if series == "hub":
        if not min_hub:
            raise ReleaseError("--min-hub is required for a hub release")
        files, zip_commit = hub_zip_files(folder / names["hub"], version, kernel6=is_k6)
        if commit and zip_commit and commit != zip_commit:
            raise ReleaseError(f"--commit {commit} differs from the hub zip's commit {zip_commit}")
        manifest["commit"] = commit or zip_commit
        sources = source_assets(folder, series, version, kernel6=is_k6)
        check_source_assets(folder, sources)
        info = apk_reader(folder / names["apk"])
        android_version = platform_versions.get("android", version)
        check_apk(info, android_version, names["apk"])
        manifest["android"] = {
            "asset": names["apk"],
            "package": "app.melodious",
            "versionCode": info["versionCode"],
            "certSha256": ANDROID_RELEASE_CERT,
            "minHub": min_hub,
        }
        manifest["hub"] = {
            "asset": names["hub"],
            "updateProtocol": 0,
            "files": files,
        }
        manifest["sources"] = dict(sorted(sources.items()))
        ipa = ios_asset(folder, version, platform_versions)
        if ipa:
            manifest["ios"] = {"asset": ipa}
        if is_k6:
            k6_assets = kernel6_release_assets(folder)
            manifest["kernel6"] = {
                "assets": [a for a in k6_assets if a in KERNEL6_REQUIRED_ASSETS + KERNEL6_OPTIONAL_ASSETS],
                "firmwareLicences": [a for a in k6_assets if a in KERNEL6_FIRMWARE_LICENCES],
            }
    if not manifest["commit"]:
        raise ReleaseError("no commit: pass --commit (desktop releases have no hub zip to read it from)")
    return manifest


def write_sums(folder: Path, names: list[str]) -> str:
    lines = [f"{sha256_file(folder / n)}  {n}" for n in names]
    text = "\n".join(lines) + "\n"
    (folder / SUMS_NAME).write_text(text)
    return text


def parse_sums(text: str) -> dict[str, str]:
    out = {}
    for line in text.splitlines():
        m = re.match(r"^([0-9a-f]{64})  (\S+)$", line)
        if not m:
            raise ReleaseError(f"bad {SUMS_NAME} line: {line!r}")
        if m.group(2) in out:
            raise ReleaseError(f"{SUMS_NAME} lists {m.group(2)} twice")
        out[m.group(2)] = m.group(1)
    return out


# ---------------------------------------------------------------- verify

def verify_release(folder: Path, apk_reader=apk_info, kernel6: bool | None = None) -> list[str]:
    sums = parse_sums((folder / SUMS_NAME).read_text())
    for name, digest in sums.items():
        path = folder / name
        if not path.is_file():
            raise ReleaseError(f"{SUMS_NAME} lists {name}, which is not in {folder}")
        if sha256_file(path) != digest:
            raise ReleaseError(f"{name}: SHA-256 does not match {SUMS_NAME}")
    unlisted = sorted(p.name for p in folder.iterdir()
                      if p.is_file() and not p.name.startswith(".")
                      and p.name not in sums and p.name != SUMS_NAME)
    if unlisted:
        raise ReleaseError(f"assets not covered by {SUMS_NAME}: {', '.join(unlisted)}")
    if MANIFEST_NAME not in sums:
        raise ReleaseError(f"{SUMS_NAME} does not cover {MANIFEST_NAME}")
    manifest = json.loads((folder / MANIFEST_NAME).read_text())
    if manifest.get("schema") != SCHEMA:
        raise ReleaseError(f"{MANIFEST_NAME}: schema {manifest.get('schema')}, expected {SCHEMA}")
    series, version = manifest.get("series"), manifest.get("version", "")
    if series not in ("hub", "desktop"):
        raise ReleaseError(f"{MANIFEST_NAME}: unknown series {series!r}")
    # A manifest that claims the 6.18 set must ship it whole; one that does
    # not claim it is rebuilt by auto-detection, so a folder carrying a
    # complete (or half-baked) 6.18 set without the manifest field fails.
    k6_mode = True if (kernel6 or manifest.get("kernel6")) else None
    platform_versions = manifest.get("versions")
    if platform_versions is not None and not isinstance(platform_versions, dict):
        raise ReleaseError(f"{MANIFEST_NAME}: versions is not an object")
    expected = set(release_assets(folder, series, version, platform_versions, kernel6=k6_mode)) | {MANIFEST_NAME}
    if set(sums) != expected:
        missing = sorted(expected - set(sums))
        unexpected = sorted(set(sums) - expected)
        detail = []
        if missing:
            detail.append(f"missing {', '.join(missing)}")
        if unexpected:
            detail.append(f"unexpected {', '.join(unexpected)}")
        raise ReleaseError(
            f"{SUMS_NAME} covers the wrong set (expected {sorted(expected)}): {'; '.join(detail)}")
    min_hub = (manifest.get("android") if series == "hub" else manifest.get("macos", {})).get("minHub")
    rebuilt = build_manifest(folder, series, version, min_hub, manifest.get("commit"),
                             apk_reader=apk_reader, platform_versions=platform_versions, kernel6=k6_mode)
    if rebuilt != manifest:
        raise ReleaseError(f"{MANIFEST_NAME} does not match the assets it describes")
    return [f"{len(sums)} files match {SUMS_NAME}; {MANIFEST_NAME} matches the assets "
            f"({manifest['tag']}, commit {manifest['commit'][:12]})"]


# ---------------------------------------------------------------- CLI

def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = parser.add_subparsers(dest="cmd", required=True)
    m = sub.add_parser("manifest", help="write melodious-update.json and SHA256SUMS.txt")
    m.add_argument("dir", type=Path)
    m.add_argument("--version", required=True)
    m.add_argument("--series", choices=("hub", "desktop"), default="hub")
    m.add_argument("--min-hub", help="oldest hub software the apps in this release work with")
    m.add_argument("--commit", help="release commit (read from the hub zip comment when omitted)")
    m.add_argument("--kernel6", action="store_true",
                   help="3.0 release shipping the Linux 6.18 set (loader, stage-2, module set); "
                        "without it a complete set in the folder is auto-detected, a partial set is refused")
    m.add_argument("--no-kernel6", action="store_true",
                   help="explicitly a non-6.18 release; refuses if any 6.18 asset is in the folder")
    m.add_argument("--platform-version", action="append", default=[], metavar="PLATFORM=VERSION",
                   help="an unchanged re-attached app's own version, e.g. android=2.6.0-rc2 "
                        "or ios=2.6.0-rc2 (repeatable)")
    v = sub.add_parser("verify", help="check the checksums and manifest")
    v.add_argument("dir", type=Path)
    v.add_argument("--kernel6", action="store_true", help="expect the 6.18 set (also read from the manifest)")
    args = parser.parse_args(argv)
    try:
        if args.cmd == "manifest":
            if args.kernel6 and args.no_kernel6:
                raise ReleaseError("--kernel6 and --no-kernel6 are mutually exclusive")
            k6 = True if args.kernel6 else (False if args.no_kernel6 else None)
            platform_versions = {}
            for item in args.platform_version:
                platform, sep, platform_version = item.partition("=")
                if not sep or not platform or not platform_version:
                    raise ReleaseError(f"--platform-version {item!r} must be PLATFORM=VERSION")
                if platform in platform_versions:
                    raise ReleaseError(f"--platform-version {platform} given twice")
                platform_versions[platform] = platform_version
            manifest = build_manifest(args.dir, args.series, args.version, args.min_hub,
                                      args.commit, platform_versions=platform_versions, kernel6=k6)
            (args.dir / MANIFEST_NAME).write_text(json.dumps(manifest, indent=2) + "\n")
            write_sums(args.dir, release_assets(args.dir, args.series, args.version,
                                                platform_versions, kernel6=k6) + [MANIFEST_NAME])
            print(f"wrote {args.dir / MANIFEST_NAME} and {args.dir / SUMS_NAME}")
        else:
            for line in verify_release(args.dir, kernel6=True if args.kernel6 else None):
                print(line)
            print("release verified")
    except ReleaseError as exc:
        print(f"error: {exc}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
