# Provenance of the web gateway

This records how `web-gateway/` relates to existing material, as assessed
on 2026-12-05 against base commit `e89251987c7bf194c2f9fe9d9c1aea2a3a1d5ce7`.
It is a working record for review, not a legal clearance.

## Terms

- New code and documentation in this directory by donpablo1010: MIT
  (`LICENSE`).
- The root `LICENSE` is unchanged and still governs the rest of the
  repository: section 1 (upstream code up to
  `d87cebafdee36ec33f1e4ea3055239dbfea6aa09`, all rights reserved),
  section 2 (MIT, Matthew Gibbons) and section 3 (third-party components).
- No code or asset of the legacy web UI and no upstream (section 1) code
  is included in this directory. The one third-party component the
  browser UI uses (Material Icons) is served from the repository with its
  licence ("Browser UI" below).

## What was taken from existing files

Checked by reading the gateway source for every reference to another
file, comparing it with that file, and running `git blame` on the lines
concerned.

| Gateway location | Source | Author (blame) | Nature | Status |
|---|---|---|---|---|
| `catalog.py` `KEY_LABELS` | `tools/webui-sim/public/js/views/remote-model.js` `KEY_LABELS` | Matthew Gibbons (5b9bab5, 8231751, 855af21; Oct-Nov 2026) | translated table of keys and labels | MIT, root LICENSE section 2; notice kept in `LICENSE` |
| `catalog.py` `_ONE_SHOT`, `is_one_shot` | `remote-model.js` `ONE_SHOT_COMMANDS`, `isOneShotCommand` | Matthew Gibbons (8231751, be9aa90) | translated list and rules | MIT, root LICENSE section 2; notice kept in `LICENSE` |
| `catalog.py` `command_key` | `tools/webui-sim/public/js/remote-layout.js` `commandKey` | Matthew Gibbons (5776b07); the two trailing `+`/`-` rules: JI ENGINEERING (d38185e, 2026-11-21) | the same normalisation, implemented for the gateway without regular expressions and checked against the JS function with 30 shared vectors (`tests/fixtures/command-key-vectors.json`); behaviour, including the two trailing rules, is the same, so this is **not** a clean-room claim | **Unresolved**: that contributor is not named in root LICENSE section 2 |
| `holds.py` hold timings (380/200/170 ms, 30 s), `ir_action` JSON shape | `payload/source/codex_webui.c` `hold_run()`, `format_ir_action()` | Matthew Gibbons (5e1b552, 6259663; after the cut) | timing constants and the engine's message format | facts of the hub protocol; no source expression copied |
| `service.py` `ENGINE_CODE_RESTRICTED = 568` | `codex_webui.c` | Daniel Vijge (feee12f) | one engine status code | protocol fact; no expression copied |
| `hbus.py` URL, Origin header, request/response envelope | `docs/PROTOCOLS.md`, Android/iOS `HBusWebSocketClient`, `codex_hbus.c` | various | the stock engine's wire protocol | protocol facts; code written independently |
| `hubhttp.py` provision request | Android `HBusWebSocketClient.fetchHubId` | — | the request the hub expects | protocol fact; code written independently |
| `tests/fixtures/activity-config.json` | — | — | synthetic data written for the tests | new; no real hub data |
| `images.py`, `hubhttp.py` image calls, `app.py` image route, `ui/js/gateway/images.js`, `ui/css/gateway.css`, `tests/fakehub.py` image routes | open upstream PR #237 `feat/remote-user-images` (MirsadOne), head `1960b2b9f3a9e7a694299e965340c8b783657e1d`: `docs/REMOTE_IMAGES.md`, `docs/API.md`, `codex_webui.c` image routes, `activity-icon-picker.js`, `ui/shell.js` `imageTile`, the `.m-tile--image` rules | MirsadOne (not named in root LICENSE section 2) | the documented contract: `ImageKey` form and name pattern, routes, `features` entry, 512 KB / 512×512 limits, `contentVersion` behaviour; the same presentation (an image covering the tile) | protocol facts and a presentation, re-implemented; no PR code or CSS text copied. The two CSS rules (`position`, `inset`, `object-fit: cover`) are the obvious way to cover a box and were written for this file. Nothing of the PR is merged. |
| `catalog.py` `transport_bits`, `command_transport`, network identities; `ui/js/state.js` `viewDevice`; `ui/js/gateway/badges.js` | open upstream PR #286 `fix/transport-bitmask` (apnar), head `48bac81c6f7966cb060c5a2c1b11bed70581dc7f`: `remote-model.js` `transportBits`/`isHaDevice`, `devices.js` "Network" badge, `codex_webui.c` `find_ir_bluetooth_target` | apnar (not named in root LICENSE section 2) | the bitmask meaning (1/32/64, missing = IR, positive integers only), the Home Assistant rule (tag or manufacturer, not the IP bit), the existing `badge-network` style for IP devices | protocol facts, re-implemented in Python and in the adapter; no PR code copied. The badge text and class already exist in the canonical web app. |
| `problems.py`, `ui/js/api.js` `describeEngineRefusal` | open upstream PR #290 `feature/device-pairing` (apnar), head `5150012466ba39743d2662d48ea82450adc63579`: `codex_webui.c` `write_send_problem`, `send-problem-model.js` | apnar (not named in root LICENSE section 2) | which engine answers mean "pair again" (506; 403 whose message contains `Reauthentication`), the `needsPairing` field names, and which engine codes get a plainer sentence (560, 566) | protocol facts; the sentences and code were written for the gateway. None of the PR's pairing flows or routes are used. |

Protocol facts, field names and timing constants describe how the hub
behaves; on their own they do not show that protected source text was
copied. Where the gateway follows them, its code was written for this
directory.

## Browser UI

The gateway serves the original Melodious web app; it does not copy it
into this directory. `ui/assets.json` lists every served file:

- **37 canonical files**, read at run time from `tools/webui-sim/public/`
  and served byte for byte (the hash of each is checked by the tests). They
  stay under the root `LICENSE`, and the gateway serves that licence at
  `licenses/melodious-license.txt` and links it from its Settings page.
  `git blame` at the base commit: 81 commits, none at or before the
  section 1 cut, so no upstream (all rights reserved) code is served. Lines
  by authors other than Matthew Gibbons/schlambos, who root `LICENSE`
  section 2 does not name: Josh Lukens (1,658 lines: Android TV inputs and
  sheet, device settings, devices list, CSS), Daniel Vijge (414:
  activity time restrictions), Mugga (89: wizard CSS, disabled tabs),
  "Claude" (63, commits c1dce65 and 865c6e8 under that author name:
  Bluetooth model, devices list), Bergasha (58: remote background CSS),
  MirsadOne (51: device settings IR output), JI ENGINEERING (24:
  `remote-layout.js`, `wizard-model.js`). Their terms are the repository's
  to settle; the gateway serves those files unchanged and does not
  relicense them.
- **Material Icons** glyphs are embedded in the canonical `js/ui/icons.js`:
  Apache License 2.0, served at `licenses/material-icons-license.txt` from
  `third_party/material-icons/LICENSE`.
- **On-screen button icon pictures** are embedded in the canonical
  `js/views/screen-icon-art.js`: redrawn by @HGBaum and dedicated to the
  public domain (CC0 1.0), `third_party/hgbaum-screen-icons/README.md`.
- **Overlays in `ui/`** (same paths as the hub versions): `js/app.js` is
  adapted from the canonical `js/app.js` (Matthew Gibbons, MIT; the header
  says so); `js/state.js`, `js/api.js` and `js/views/key-repeat.js` keep
  the canonical modules' export names and interfaces so the unchanged
  views link against them, with new bodies (the hub's `key-repeat.js` is
  served unchanged as `key-repeat.hub.js` and its key list is re-exported
  from there). `js/gateway/*`, `css/gateway.css` and
  `manifest.webmanifest` are new. The derived `index.html` is built at run
  time from the canonical one.

## Open points

1. `command_key`'s trailing `+`/`-` rules (JI ENGINEERING, d38185e): ask
   the maintainer or the contributor to confirm MIT terms, or replace the
   rules with an independently designed normalisation, before this
   directory is distributed.
2. The ported `remote-model.js` portions rely on root LICENSE section 2;
   their MIT notice must travel with this directory.
3. The served web app includes lines by contributors not named in root
   `LICENSE` section 2 ("Browser UI" above); the repository's maintainer
   decides their terms. The gateway doesn't change or relicense them.
4. The image, transport and pairing-hint behaviour follows three open
   PRs (#237, #286, #290) as inspected at the heads above. Their authors
   are not named in root `LICENSE` section 2 either; only facts and
   presentation were taken. If a PR changes before it is merged, the
   gateway follows its merged contract, not the inspected head.
