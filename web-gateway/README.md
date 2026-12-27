# Melodious Web Gateway (optional)

An optional browser remote for phones, tablets, laptops, desktop computers
and other devices with a compatible modern browser. It sits between those
browsers and a Harmony Hub running Melodious. It keeps **one** HBus connection to the hub, loads the hub's
configuration **once**, and shares state and control with every connected
browser, instead of each tab talking to the hub on its own.

It is optional. Nothing in the existing installation, the hub payload or
the root Docker container depends on it or changes because of it.

Status: included since Melodious 2.6. The Docker image includes the
original Melodious browser UI from `tools/webui-sim/public/`, with gateway
transport and state adapters and targeted control overlays. Canonical
styling and layout are retained. [ARCHITECTURE.md](ARCHITECTURE.md) describes the design
and HTTP/WebSocket contract.

## Who it is for

Use the gateway wherever a native Melodious app is unavailable or where
browser access is more convenient: smartphones, iPads and other tablets,
laptops, desktop computers and other devices with a compatible modern
browser. It provides access through a URL without a native app installation.
For iPhone users waiting for an officially available native app, it offers
a practical browser-based remote that can also be added to the Home Screen.
Native apps and the gateway can coexist; its purpose extends beyond iOS.

## Why this gateway exists

This started with an iPhone setup that had no usable native app. Opening
the hub's web UI from Safari or a Home Screen shortcut worked, but view
changes felt slow and some sessions ended in hangs and HTTP 502 errors,
requiring a hub power cycle. The physical Harmony remote remained fast
during normal operation. The repository also contains an experimental iOS
project; this gateway provides a browser-based option without installing
or building a native app.

Overloading the memory-constrained hub with web serving and multiple
browser connections was a **suspected contributor**, not a proven root
cause. No RAM leak has been established. The gateway moves static asset
serving and browser connection handling to another machine, shares a
cached catalog and live state, and uses one persistent HBus connection to
the hub. Configuration changes are refreshed and shared; the cache is not
a permanently frozen copy. Rendering still happens on the phone, so this
architecture alone cannot guarantee that every browser-side delay is gone.

Initial owner testing on an iPhone reports much faster navigation and
smoother control. A follow-up build also corrected quick arrow
taps that previously entered the hold path and could overshoot on Apple
TV; the owner confirms the fix works. Extended stability testing continues.
These are observations from one setup, not a universal performance claim.

## Try the container image

Container images and a deployment guide are published in
[DonPablo1010/melodious-web-gateway](https://github.com/DonPablo1010/melodious-web-gateway).
The image versions follow the Melodious releases; use the one that matches
the version on your hub:

```text
ghcr.io/donpablo1010/melodious-web-gateway:2.6.0
```

Images are available for **linux/amd64** and **linux/arm64**. Native ARM64
hardware operation has not been verified yet.

```sh
docker pull ghcr.io/donpablo1010/melodious-web-gateway:2.6.0
```

Example Compose service; set `HUB_HOST` and `PUBLIC_ORIGIN` in your local
`.env` file to your hub address and the HTTPS origin of your reverse proxy:

```yaml
services:
  web-gateway:
    image: ghcr.io/donpablo1010/melodious-web-gateway:2.6.0
    restart: unless-stopped
    init: true
    ports:
      - "8090:8090"
    environment:
      HUB_HOST: "${HUB_HOST:?Set HUB_HOST to your hub address}"
      PUBLIC_ORIGIN: "${PUBLIC_ORIGIN:?Set PUBLIC_ORIGIN to your HTTPS origin}"
      HUB_HTTP_PORT: "8080"
      HUB_HBUS_PORT: "8088"
      LISTEN_HOST: "0.0.0.0"
      LISTEN_PORT: "8090"
```

The container must be able to reach the hub on ports 8080 and 8088. Proxy
the whole site root to port 8090, including WebSocket upgrades; the proxy
should preserve the public Host header. The gateway has no built-in login:
keep it on a trusted network or protect access at the reverse proxy.

One more proxy case: if you reverse-proxy straight to the hub's own web
UI on port 8080 instead of the gateway, the hub itself refuses every save
with "cross-site request refused" unless the proxy passes the browser's
original `Host` header through unchanged — the hub compares it with the
request's `Origin`. With nginx that is `proxy_set_header Host $host;`
(use `$http_host` when your proxy address carries a non-standard port,
so the port passes through too). Most other proxies pass `Host` through
by default.
Origin validation is not authentication. Check `/readyz`, then open the
proxy's HTTPS address on the iPhone and optionally add it to the Home Screen.
See [Configuration](#configuration) for hub authentication and other settings,
and [PROVENANCE.md](PROVENANCE.md) for existing licensing open points.

It also follows three open upstream pull requests without merging them:
activity icons from the hub (#237), the `Device.Transport` bitmask (#286)
and pairing hints in engine refusals (#290). See ARCHITECTURE.md, "Activity
icons", "Transports", "Engine refusals" and "Open upstream PRs".

A Home Assistant device's page shows the live state the hub keeps for it
(power, source, volume, theater ports), as the hub's own web app does,
without passing entity names to the browser. Older hub software without
`/api/ha-state` keeps showing "State unknown". See ARCHITECTURE.md, "Home
Assistant state".

## Requirements

- Python **3.15.x** (`>=3.15,<3.16`); other versions are refused at start.
  Only the gateway needs 3.15; the rest of the repository keeps its
  Python 3.10 floor.
- Network access from the gateway to the hub's ports 8088 (HBus) and 8080
  (web API).
- No global install: use a virtualenv or a container.

## Configuration

All settings come from environment variables. There is no default hub.

| Variable | Default | Meaning |
| --- | --- | --- |
| `HUB_HOST` | **required** | Hub host name or IP (no scheme, no port; IPv6 as `fd00::1` or `[fd00::1]`) |
| `HUB_HTTP_PORT` | `8080` | Hub web API port |
| `HUB_HBUS_PORT` | `8088` | Hub HBus WebSocket port |
| `HUB_ID` | discovered | The hub's remote ID; discovered with `getProvisionInfo` when unset |
| `HUB_HTTP_USER` | — | Basic-auth user for the hub web API, if it needs one |
| `HUB_HTTP_PASSWORD` / `HUB_HTTP_PASSWORD_FILE` | — | Its password, or a file holding it (preferred) |
| `PUBLIC_ORIGIN` | — | The HTTPS origin the proxy serves, e.g. `https://remote.example.test` (comma-separated for several) |
| `ALLOWED_HOSTS` | — | Extra host names the gateway may be reached under directly (IP literals and `localhost` always work) |
| `REMOTE_FAMILY_ORDER` | `16417,16414,16422,16423` | Which remote family's button map is the default per activity |
| `LISTEN_HOST` / `LISTEN_PORT` | `127.0.0.1` / `8090` | Where the gateway listens |
| `LOG_LEVEL` | `info` | `debug`, `info`, `warning`, `error` |
| `CONTROL_RATE_PER_CLIENT` / `CONTROL_BURST_PER_CLIENT` | `8` / `8` | Commands per second (and burst) one browser may send |
| `CONTROL_RATE_GLOBAL` / `CONTROL_BURST_GLOBAL` | `12` / `16` | The same for all browsers together |
| `CONTROL_QUEUE_MAX` | `4` | Commands that may wait to be sent (all browsers together) |
| `CONTROL_MAX_OPEN` | `2` | Taps that may await the hub's reply at once |
| `CONTROL_MAX_AGE_MS` | `250` | A tap or hold start still unsent after this is refused as `expired` (a maximum, not a delay; activity starts keep their own 3 s) |
| `HUB_HBUS_ORIGIN` | `http://sl.dhg.myharmony.com` | The Origin the hub's HBus expects; change only for testing |

Passwords never appear in logs, in `/api/*` answers or on the WebSocket.

The `CONTROL_*` limits are a pace a person reaches, not a measured limit
of the hub (ARCHITECTURE.md, "Command admission"). They only cover
traffic through the gateway; clients that talk to the hub directly are
not slowed down.

## Run

For the maintained Docker images instead of running from source, see [DonPablo1010/melodious-web-gateway](https://github.com/DonPablo1010/melodious-web-gateway).

```sh
cd web-gateway
python3.15 -m venv .venv
.venv/bin/pip install --only-binary=:all: -r requirements.txt
HUB_HOST=hub.lan PUBLIC_ORIGIN=https://remote.example.test .venv/bin/python -m melodious_gateway
```

`.venv/` is local only; don't commit it. Then:

```sh
curl -s http://127.0.0.1:8090/readyz      # 200 once the hub is connected and the config loaded
curl -s http://127.0.0.1:8090/api/state
```

The gateway starts even when the hub is down; `/readyz` then answers 503
and says why, and the gateway keeps reconnecting with a bounded backoff.

Behind Caddy, proxy the whole site root to the gateway and keep the
original `Host` header (Caddy's default). Sub-path hosting is not
supported. The gateway has **no login**: the Origin check stops other web
sites from driving it, but it is not authentication. Limit who can reach
it (Caddy, network).

## Test

The tests run against a local fake hub (`tests/fakehub.py`). They never
contact a real hub and send nothing to real devices. Short deadlines
replace the real timings, so the whole suite takes under a minute.

In a throwaway container (nothing installed on the host):

```sh
sh web-gateway/scripts/test-in-docker.sh            # all tests, python:3.15-slim
sh web-gateway/scripts/test-in-docker.sh -k holds   # extra pytest arguments
```

Or in a local virtualenv:

```sh
cd web-gateway
python3.15 -m venv .venv
.venv/bin/pip install --only-binary=:all: -r requirements-test.txt
.venv/bin/python -m pytest
```

Browser tests (development only, Playwright in its container, against
`tests/devserver.py`, the gateway with a fake hub on 127.0.0.1) are in
`ui-tests/`: `model.test.mjs` and `model-resync.test.mjs` (the browser
model and transport, no browser; the latter: PowerOff and release
admission, hub state freshness, catalog retirement),
`model-gesture.test.mjs` (a repeat key's tap and hold phases over the
real transport on a manual clock, no browser), `gesture.test.mjs` (the
same in a browser down to the fake hub's engine frames: short taps,
quick tap series, holds, the 380 ms threshold, slow, refused and
unanswered taps, cancellation, click, keyboard and touch), `gateway.test.mjs`
(navigation timing, warm and right after the page opens, live hidden
views, reconnects, holds, refusals),
`resync.test.mjs` (the same three cases in a browser: PowerOff while
commands wait, a reconnected hub without a fresh report, a restarted
gateway still loading or failing to load its catalog), `images.test.mjs`
(activity icons), `compat.test.mjs` (transports and engine refusals),
`ha-state.test.mjs` (Home Assistant state) and
`screenshots.mjs`
(pixel comparison with the original web app) and `coldnav.mjs` (cold and
warm view changes of the original web app and the gateway UI under the
same conditions; `navprobe.mjs` is its timing probe, shared with
`gateway.test.mjs`). Their `node_modules` are not part of the repository.

WebKit in the Playwright container composites with Mesa's software GL:
the first frames that need a shader missing from Mesa's on-disk cache
(`$HOME/.cache/mesa_shader_cache`, empty in a new container) wait for it
to compile, which can hold a view change for hundreds of milliseconds on
a slow host, in the original web app as much as in the gateway UI. Keep
that cache between runs (for example `MESA_SHADER_CACHE_DIR` on a mounted
directory) when comparing timings, and say which state a number was
measured in.

### Checking view changes on an iPhone

Desktop and container browsers are not iPhone Safari; the target (a view
change on screen within 100 ms of the tap, the first visit included) has
to be checked on the phone. The app already marks every view change
(`performance.measure("melodious:view")`: from the route to the first
task after the next frame); nothing extra is shown in the app.

1. On the iPhone: Settings → Apps → Safari → Advanced → Web Inspector on.
   Connect it to a Mac, open Safari's Develop menu → the iPhone → the
   gateway page.
2. Cold: close the gateway's tab (or the Home Screen app), open it again,
   and tap as soon as the Activities list shows: Devices, a device, the
   app bar's back arrow, Activities, Remote. Then in the Web Inspector
   console:
   `performance.getEntriesByName("melodious:view").map(m => [m.detail.name, Math.round(m.duration)])`
3. Warm: repeat the same taps two or three times, then read the list again
   (`performance.clearMeasures("melodious:view")` first, to keep the rounds
   apart).
4. For a frame-level view, record the same taps in the Web Inspector's
   Timelines tab (JavaScript & Events, Layout & Rendering) and look at the
   time from the tap's event to the next paint.
5. Note the iPhone model, iOS version, catalog size, whether activity
   images are shown, and Low Power Mode. The measure is the page's own
   frame scheduling; whether the change looked immediate is a separate,
   visual judgement.

CI runs the same suite on Python 3.15 (the `web-gateway` job in
`.github/workflows/ci.yml`).

## Dependencies

`requirements.in` and `requirements-test.in` list the direct dependencies;
`requirements.txt` and `requirements-test.txt` pin the whole tree (made with
`pip freeze` in `python:3.15-slim`). To update, change the `.in` file,
install it into a fresh 3.15 virtualenv and regenerate the pins.

## License

The newly written code and documentation in `web-gateway/` are offered
under the MIT License, copyright (c) 2026 donpablo1010 (see
[LICENSE](LICENSE)). That covers this directory only. The repository's
root [LICENSE](../LICENSE) still governs everything else, including the
upstream code that stays all rights reserved and the third-party
components with their own terms.

`melodious_gateway/catalog.py` translates parts of `remote-model.js`
written by Matthew Gibbons; they stay under his MIT notice, which
[LICENSE](LICENSE) reproduces. One small rule in `command_key()` comes
from a contribution whose terms are not settled yet. The browser UI serves
the repository's web app files unchanged, under their own terms, with the
root licence and the Material Icons licence at `/licenses/`.
[PROVENANCE.md](PROVENANCE.md) lists what was taken from where, and the
open points.
