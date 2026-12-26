# Gentoo ebuild

`app-misc/melodious` installs, under `/opt/melodious`:

| Command | What it is |
| --- | --- |
| `melodious` | The desktop app and Setup Wizard ([desktop/README.md](../../desktop/README.md)), with `USE=gui` (on by default) |
| `melodious-hub-root` | The root tool, [`tools/hub-root/run_harmony_hub_tool.py`](../../tools/hub-root/README.md) |
| `melodious-install` | The hub installer, [`install_webui.py`](../../docs/INSTALL.md), with its payload |
| `melodious-web-gateway` | The optional [web gateway](../../web-gateway/README.md), as an OpenRC service, with `USE=web-gateway` (off by default) |

It also installs a udev rule that gives the logged-in user access to a hub on
USB (`046d:c129`), and with `USE=usb` (on by default) pulls in
`dev-python/hidapi` for the USB setup path.

**Status:** tested on amd64 against a hub: the installed package updated a
hub from Melodious 2.5 to 2.6. The web gateway's own tests pass in the build
and it starts and serves its UI, but its OpenRC service has not been tested
against a hub.

## Install

Copy `app-misc/melodious`, `acct-group/melodious` and `acct-user/melodious`
into a local overlay
([Gentoo wiki: creating an ebuild repository](https://wiki.gentoo.org/wiki/Creating_an_ebuild_repository)),
then as root (with `package.accept_keywords` and `package.license` as directories):

```sh
echo 'app-misc/melodious ~amd64' >> /etc/portage/package.accept_keywords/melodious
echo 'app-misc/melodious all-rights-reserved' >> /etc/portage/package.license/melodious
emerge --ask app-misc/melodious
```

The licence line is needed because part of this repository is all rights
reserved ([LICENSE](../../LICENSE), section 1). For the same reason the ebuild
sets `RESTRICT="bindist mirror"`: don't redistribute the built package.

## Web gateway

`USE=web-gateway` installs the gateway from [`web-gateway/`](../../web-gateway/README.md)
and an OpenRC service for it, run as its own `melodious` user (the two
`acct-*` packages). The gateway only starts on Python 3.15, so the flag needs
`python_single_target_python3_15` for this package and
`python_targets_python3_15` for its four dependencies (`dev-python/fastapi`,
`httpx`, `uvicorn` and `websockets`), set in `package.use`. Then set
`HUB_HOST` in `/etc/conf.d/melodious-web-gateway` and start the service:

```sh
rc-service melodious-web-gateway start
rc-update add melodious-web-gateway default
```

It listens on `127.0.0.1:8090` and logs to syslog. The gateway has no login:
keep it on a trusted network or put authentication in front of it at a
reverse proxy.

## How it is built

- The sources are the `v<version>` tag's GitHub archive. Nothing is compiled:
  the hub payload is the MIPS binaries the repository already carries.
- When a hub needs an SSH server, `melodious-install` downloads Dropbear from
  the release and checks it against the SHA-256 pinned in
  `dropbear_source.py`. To install without internet access, pass the copy the
  package installs: `--dropbearmulti /opt/melodious/tools/hub-root/dropbearmulti`.
- The desktop app runs on the prebuilt Electron that `desktop/package.json`
  pins, downloaded from Electron's GitHub release. `ELECTRON_PV` in the ebuild
  must match that pin.
- The web shell in `desktop/build/shell` is normally staged by
  `desktop/scripts/bundle-shell.sh`, which needs the pinned bun and a git
  checkout. The ebuild instead extracts the same three files from
  `payload/source/harmony_shell_assets.h`, which that script checks its output
  against, so the build needs neither bun nor npm nor network access.
- The app runs from the unpacked tree, not an `app.asar`, because the Setup
  Wizard is enabled on Linux only in source mode. The launcher sets
  `MELODIOUS_WIZARD_PYTHON` to the system Python the package was built for.
- With `USE=web-gateway`, the browser UI is staged at build time with
  `python -m melodious_gateway.webui stage`, as the gateway's Dockerfile does,
  and `USE=test` runs the gateway's test suite against its fake hub.

## New version

Copy the ebuild to `melodious-<version>.ebuild`, set `ELECTRON_PV` to the
Electron version in `desktop/package.json`, check the Electron runtime
dependencies if that changed, point `dodoc` at that version's release notes,
compare the gateway's minimum versions with `web-gateway/requirements.in`, and
regenerate the checksums:

```sh
ebuild melodious-<version>.ebuild manifest
```
