#!/usr/bin/env python3
"""List, verify and (optionally) fetch every pinned GPL upstream source.

The pins live in exactly one place each and are never duplicated here:
BusyBox and the Harmony hub kernel archive in their third_party READMEs,
the Linux 6.18 set (Linux, musl, wpa_supplicant, libnl-tiny, wolfSSL) in
build/kernel6-sprint1/build.sh cross-checked against
third_party/wolfssl-*/README.md, and NimBLE in its third_party README
(which also covers the bundled TinyCrypt: no separate download exists).

  stage_gpl_sources.py                  list name, SHA-256, URL, licence
  stage_gpl_sources.py verify [DIR]     offline: cross-check every duplicate
                                        pin in the repo (tools/repin.sh,
                                        build scripts, READMEs agree), the
                                        licence directories exist, and, with
                                        DIR, checksum the tarballs in DIR
  stage_gpl_sources.py download DIR     fetch the release-asset tarballs
                                        into DIR and verify each SHA-256
                                        (release operator only; CI never
                                        runs this -- no network in tests)
  stage_gpl_sources.py hub-zip-files [--kernel6]
                                        print the exact git-archive path
                                        list for the hub zip

See docs/RELEASING.md. Harmony.hub archive download is manual (linked
from Logitech's wiki), so `download` skips it with instructions.
"""

from __future__ import annotations

import argparse
import hashlib
import re
import sys
import urllib.request
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import release  # noqa: E402

ROOT = release.ROOT


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for block in iter(lambda: f.read(1 << 20), b""):
            h.update(block)
    return h.hexdigest()


def one_glob(pattern: str, label: str) -> Path:
    hits = sorted(ROOT.glob(pattern))
    hits = [p for p in hits if p.is_dir()]
    if len(hits) != 1:
        raise release.ReleaseError(f"expected one {label} matching {pattern}, found {[str(p) for p in hits]}")
    return hits[0]


def _assigns(text: str, name: str) -> str | None:
    m = re.search(rf"^[ \t]*{re.escape(name)}=\"?([0-9a-f]{{64}})\"?$", text, re.M)
    return m.group(1) if m else None


def collect_pins() -> tuple[list[dict], list[str]]:
    """Every pin as {name, url, sha256, licence, pinned_in, release_asset}."""
    pins: list[dict] = []

    bb_dir = one_glob("third_party/busybox-*", "BusyBox third_party directory")
    bb_readme = bb_dir / "README.md"
    name, digest = release.parse_busybox_pin(bb_readme.read_text(), f"third_party/{bb_dir.name}/README.md")
    pins.append({"name": name, "url": f"https://busybox.net/downloads/{name}", "sha256": digest,
                 "licence": "GPL-2.0-only", "pinned_in": f"third_party/{bb_dir.name}/README.md",
                 "release_asset": True})

    hk_readme = ROOT / release.HARMONY_KERNEL_DIR / "README.md"
    hk_rel = f"{release.HARMONY_KERNEL_DIR}/README.md"
    name, digest = release.parse_harmony_kernel_pin(hk_readme.read_text(), hk_rel)
    pins.append({"name": name, "url": "https://opensource.logitech.com/wiki/harmony/ (manual download)",
                 "sha256": digest, "licence": "GPL-2.0-only", "pinned_in": hk_rel, "release_asset": True})

    build_rel = "build/kernel6-sprint1/build.sh"
    build_text = (ROOT / build_rel).read_text()
    kpins = release.parse_kernel6_build_pins(build_text, build_rel)
    wolf_dir = one_glob("third_party/wolfssl-*", "wolfSSL third_party directory")
    wolf_rel = f"third_party/{wolf_dir.name}/README.md"
    wolf_pins = release.parse_wolfssl_pins((ROOT / wolf_rel).read_text(), wolf_rel)
    k6 = release.kernel6_source_assets(kpins, wolf_pins, wolf_rel)
    urls = {
        f"linux-{kpins['KVER']}.tar.xz": (f"https://cdn.kernel.org/pub/linux/kernel/v6.x/linux-{kpins['KVER']}.tar.xz", "GPL-2.0-only (Linux)"),
        f"musl-{kpins['MUSLVER']}.tar.gz": (f"https://musl.libc.org/releases/musl-{kpins['MUSLVER']}.tar.gz", "MIT"),
        f"wpa_supplicant-{kpins['WPAVER']}.tar.gz": (f"https://w1.fi/releases/wpa_supplicant-{kpins['WPAVER']}.tar.gz", "BSD-3-Clause"),
        f"libnl-tiny-{kpins['NLCOMMIT'][:7]}.tar.gz": (f"https://codeload.github.com/openwrt/libnl-tiny/tar.gz/{kpins['NLCOMMIT']}", "LGPL-2.1-or-later"),
        f"wolfssl-{kpins['WOLFVER']}.tar.gz": (f"https://codeload.github.com/wolfSSL/wolfssl/tar.gz/refs/tags/v{kpins['WOLFVER']}-stable", "GPL-3.0-only"),
    }
    for asset, digest in k6.items():
        # The recovery image's BusyBox tarball (build.sh BBVER) is a
        # busybox.net download like the hub BusyBox, under its own pin.
        url, licence = urls.get(asset) or (f"https://busybox.net/downloads/{asset}", "GPL-2.0-only")
        pins.append({"name": asset, "url": url, "sha256": digest, "licence": licence,
                     "pinned_in": f"{build_rel} (cross-checked against {wolf_rel})", "release_asset": True})

    nimble_dir = one_glob("third_party/nimble-*", "NimBLE third_party directory")
    nimble_text = (nimble_dir / "README.md").read_text()
    m = re.search(r"SHA-256: `([0-9a-f]{64})`", nimble_text)
    url_m = re.search(r"^- Tarball: (\S+)$", nimble_text, re.M)
    if not m or not url_m:
        raise release.ReleaseError(f"third_party/{nimble_dir.name}/README.md doesn't pin the NimBLE tarball SHA-256/URL")
    pins.append({"name": Path(url_m.group(1)).name, "url": url_m.group(1), "sha256": m.group(1),
                 "licence": "Apache-2.0 (TinyCrypt inside it: BSD-3-Clause)",
                 "pinned_in": f"third_party/{nimble_dir.name}/README.md", "release_asset": False})
    return pins, build_text


def firmware_licences(build_text: str) -> list[dict]:
    """Dongle firmware licences: fetched at the pinned commits, no digest pin
    in this repo (their presence beside the dongle set is what release.py
    checks, and SHA256SUMS.txt then covers them)."""
    def val(name: str) -> str:
        m = re.search(rf'^{name}="?([^"\s]+)"?$', build_text, re.M)
        if not m:
            raise release.ReleaseError(f"build/kernel6-sprint1/build.sh doesn't set {name}")
        return m.group(1)

    fwbase, fwcommit = val("FWBASE"), val("FWCOMMIT")
    regbase, regcommit = val("REGDBBASE"), val("REGDBCOMMIT")
    return [
        {"name": "LICENCE.mediatek", "url": f"{fwbase}/LICENSES/LICENCE.mediatek?h={fwcommit}"},
        {"name": "LICENCE.rtlwifi_firmware.txt", "url": f"{fwbase}/LICENSES/LICENCE.rtlwifi_firmware.txt?h={fwcommit}"},
        {"name": "LICENSE.wireless-regdb", "url": f"{regbase}/LICENSE?h={regcommit}"},
    ]


def cross_checks(pins: list[dict]) -> list[str]:
    """Every other place a pin is duplicated must agree with its home.
    Returns problems; empty means the repo pins are consistent."""
    problems: list[str] = []
    by_name = {p["name"]: p for p in pins}

    def compare(label: str, rel: str, pattern_name: str, want_name: str) -> None:
        path = ROOT / rel
        if not path.is_file():
            problems.append(f"{rel}: missing (used to cross-check {label})")
            return
        got = _assigns(path.read_text(), pattern_name)
        if got is None:
            problems.append(f"{rel}: no {pattern_name} pin found to cross-check {label}")
        elif want_name in by_name and got != by_name[want_name]["sha256"]:
            problems.append(f"{rel}: {pattern_name}={got} differs from {by_name[want_name]['pinned_in']} pin {by_name[want_name]['sha256']}")

    bb = next((p for p in pins if p["name"].startswith("busybox-")), None)
    if bb:
        for rel, var in (("tools/repin.sh", "_bb_sha"), ("build/build_harmony_tools_kali.sh", "BUSYBOX_TARBALL_SHA256")):
            compare(bb["name"], rel, var, bb["name"])
    hk = next((p for p in pins if p["name"].startswith("Harmony.hub.")), None)
    if hk:
        compare(hk["name"], "build/build_usb_eth_asix.sh", "KERNEL_SHA256", hk["name"])
    nimble = next((p for p in pins if not p["release_asset"]), None)
    if nimble:
        compare(nimble["name"], "build/build_codex_ble.sh", "NIMBLE_SHA256", nimble["name"])

    for rel in ("LICENSE", "third_party/bearssl-0.6/LICENSE",
                "third_party/nimble-1.8.0/LICENSE", "third_party/nimble-1.8.0/README.md",
                "third_party/tinycrypt/LICENSE", "third_party/tinycrypt/README.md",
                f"{release.HARMONY_KERNEL_DIR}/LICENSE", f"{release.HARMONY_KERNEL_DIR}/README.md"):
        if not (ROOT / rel).is_file():
            problems.append(f"{rel}: licence/notice file missing from the repo")
    for pattern, label in (("third_party/busybox-*", "BusyBox"), ("third_party/wolfssl-*", "wolfSSL")):
        try:
            d = one_glob(pattern, label)
        except release.ReleaseError as exc:
            problems.append(str(exc))
            continue
        for f in ("LICENSE", "README.md"):
            if not (d / f).is_file():
                problems.append(f"third_party/{d.name}/{f}: licence/notice file missing from the repo")
    wolf = one_glob("third_party/wolfssl-*", "wolfSSL")
    if not (wolf / "LICENSING").is_file():
        problems.append(f"third_party/{wolf.name}/LICENSING: wolfSSL exception list missing")
    return problems


def do_list(pins: list[dict], build_text: str) -> None:
    for p in pins:
        kind = "release asset" if p["release_asset"] else "repo pin only"
        print(f"{p['name']}\t{p['sha256']}\t{p['licence']}\t[{kind}; pinned in {p['pinned_in']}]\t{p['url']}")
    print("# firmware licences (only with a dongle set, k6s2-dongle-modules.tar or k6s2-dongle.sqfs; pinned commits in build.sh):")
    for f in firmware_licences(build_text):
        print(f"{f['name']}\t(no digest pin)\t{f['url']}")


def do_verify(pins: list[dict], folder: Path | None) -> list[str]:
    problems = cross_checks(pins)
    if folder is not None:
        for p in pins:
            if not p["release_asset"]:
                continue
            path = folder / p["name"]
            if not path.is_file():
                problems.append(f"{p['name']}: missing from {folder} (release asset; pinned in {p['pinned_in']})")
            elif sha256_file(path) != p["sha256"]:
                problems.append(f"{p['name']}: SHA-256 in {folder} differs from pin {p['sha256']}")
        if (folder / "k6s2-dongle-modules.tar").is_file() or (folder / "k6s2-dongle.sqfs").is_file():
            for name in release.KERNEL6_FIRMWARE_LICENCES:
                if not (folder / name).is_file():
                    problems.append(f"{name}: dongle firmware licence missing from {folder}")
    return problems


def do_download(pins: list[dict], folder: Path) -> list[str]:
    problems: list[str] = []
    folder.mkdir(parents=True, exist_ok=True)
    for p in pins:
        if not p["release_asset"]:
            continue
        if p["name"].startswith("Harmony.hub."):
            print(f"{p['name']}: manual download from {p['url']} (SHA-256 {p['sha256']})")
            continue
        dest = folder / p["name"]
        if dest.is_file() and sha256_file(dest) == p["sha256"]:
            print(f"{p['name']}: already present and matches the pin")
            continue
        print(f"{p['name']}: downloading {p['url']}")
        try:
            with urllib.request.urlopen(p["url"], timeout=120) as r, dest.open("wb") as f:  # noqa: S310 (pinned URL)
                for block in iter(lambda: r.read(1 << 20), b""):
                    f.write(block)
        except Exception as exc:  # operator tool: report and continue with the rest
            problems.append(f"{p['name']}: download failed: {exc}")
            continue
        if sha256_file(dest) != p["sha256"]:
            problems.append(f"{p['name']}: downloaded file does not match pinned SHA-256 {p['sha256']}")
    return problems


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = parser.add_subparsers(dest="cmd")
    sub.add_parser("list", help="list every pin (default)")
    v = sub.add_parser("verify", help="offline pin cross-checks; optional folder checksum check")
    v.add_argument("dir", type=Path, nargs="?", help="release folder to checksum the tarballs in")
    d = sub.add_parser("download", help="fetch release-asset tarballs into DIR (operator only, uses network)")
    d.add_argument("dir", type=Path)
    h = sub.add_parser("hub-zip-files", help="print the git-archive path list for the hub zip")
    h.add_argument("--kernel6", action="store_true", help="3.0 list including build/kernel6-sprint1/ and wolfSSL notices")
    args = parser.parse_args(argv)
    try:
        if args.cmd == "hub-zip-files":
            for path in release.hub_zip_archive_paths(kernel6=args.kernel6):
                print(path)
            return 0
        pins, build_text = collect_pins()
        if args.cmd == "verify":
            problems = do_verify(pins, getattr(args, "dir", None))
            for problem in problems:
                print(f"problem: {problem}", file=sys.stderr)
            if problems:
                return 1
            print(f"stage_gpl_sources verify: ok ({len(pins)} pins cross-checked)")
            return 0
        if args.cmd == "download":
            problems = do_download(pins, args.dir)
            for problem in problems:
                print(f"problem: {problem}", file=sys.stderr)
            return 1 if problems else 0
        do_list(pins, build_text)
        return 0
    except release.ReleaseError as exc:
        print(f"error: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
