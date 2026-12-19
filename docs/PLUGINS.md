# Device plugins: v1 contract

A device plugin is a native LAN integration. One worker serves all the
devices of an installed plugin. The hub owns installation, device identity,
remote maps, activity resources and credentials; the worker owns the
conversation with its devices.

## Manifest and package

The v1 package format is ASCII `MPK1`, a four-byte unsigned big-endian
manifest length, the exact manifest bytes, and the executable through
end-of-file. The limit is 256 KiB total and 16 KiB for the manifest. The
executable must be static MIPS32 big-endian Linux o32, soft-float. There are
no hooks, paths, links, extra entries, signatures, keys or digest pins.
The web app displays the name, unverified publisher, version, device types
and package size before confirmation, and says when a package uses the hub's
Bluetooth radio. The hub's configured sign-in and browser Origin checks apply.

The manifest is a UTF-8 JSON object:

| Member | Value |
| --- | --- |
| `id`, `name`, `publisher`, `version` | Immutable namespaced ID, display name, self-reported publisher, release version. |
| `target` | `mips-linux-musleabi` (ABI, not a requirement to use a specific C runtime). |
| `protocol` | `{ "major": 1, "minMinor": 0, "maxMinor": 2 }` for this revision. Minor 1 is additive: brokered syscalls, `hello` entropy, lease-carrying sends and the extra capabilities below. Minor 2 adds row-backed commands and the larger form/settings limits below; a manifest using them must declare `minMinor: 2`. A 1.0/1.1 worker and manifest are still accepted. An older hub refuses a 1.2-only manifest as `bad_manifest` rather than dropping its commands. |
| `capabilities` | Array drawn from `lan`, `discovery`, `pairing`, `wol`, `mdns`, `vault`, `state`, `compat`, `radio`. `lan` documents intent; stock Linux doesn't restrict connections to declared targets. `vault` and `wol` declare use of the hub's brokered credentials and Wake-on-LAN; `compat` marks a first-party plugin that keeps a legacy loopback port. `radio` declares use of the hub's Bluetooth radio and grants only ambient `CAP_NET_RAW` plus the single SDP socket path described below. |
| `types` | Nonempty array of device type descriptors. |

IDs are 1–48 ASCII bytes: lowercase letters, digits, `_` and `-`, starting
with a letter or digit. Plugin IDs additionally require a dot between
nonempty components. IDs never derive from labels, addresses or discovery
order. The hub assigns device instance IDs. Clients render labels as text.
Manifest IDs are lowercase `a-z0-9-_` only; the install-time validator
rejects any other ID, including uppercase.

A device type has `id`, `label`, `commands`, `inputs`, `power`, `state` and
`settings`. Limit four types per plugin; 64 commands, 32 inputs and 32 fields
per type. (`com.melodious.androidtv` declares its fixed 51 commands and the four
HDMI inputs; the engine writer still adds `Input5`-`Input32` per TV, and the
worker accepts all 32 input slots, which the manifest limit cannot express.) A command has `id`, `label`, and `mode`: `once`, `repeatStep` or
`phased`. A `phased` command is app-only unless it declares
`fireFallback: true`. An input has `id`, `label`, and `commandId`. Power's
`mode` is `none`, `wakeOnly` (with `on`), `discrete` (with `on` and `off`),
or `toggle` (with `toggle`). Power and input mappings reference declared
commands that support `fire`. Per-device capabilities can narrow the
declared set or populate bounded choices.

A type may also declare four optional members. `actions` is an array of
`{id,label,params?}` (at most 16) naming the `action` field IDs the type
offers, such as `refresh_choices` or `try_input`; `params` uses the field
schema below without secrets. `discovery` is `{"mode":"lan"|"mdns"|"ssdp"}`
and tells the app which search to run. `pairing` is
`{"mode":"none"|"prompt"|"pin"|"confirm","fields"?}` and tells the app which
pairing steps to expect. Optional generic `instruction` (up to 256 bytes) and
`actionLabel` (up to 48 bytes) strings supply pairing copy and the find button
label for radios and other devices whose search is not network discovery; the
apps render them as text, never HTML. `rowCommands` projects commands from a rows
setting, as described below. Omit all four for a manually configured device with
only fixed commands.

### Forms

Fields have an `id`, `label`, `kind`, optional `required`, `default` and
`visibleWhen` (`fieldId`, `equals`). `default` is a form's initial value; the
hub does not inject it during normalization, so a worker also defaults an
omitted value. `visibleWhen` compares a sibling value. Use these field kinds:

| `kind` | Value or behavior |
| --- | --- |
| `text`, `ip`, `mac` | Bounded `maxLength`; `text` and `secret` values are at most 2,048 bytes. `ip` is IPv4 and `mac` is six octets. |
| `number` | Finite number within declared `min`/`max`, optional `step`. |
| `boolean` | JSON Boolean. |
| `enum` | Choice ID from `choices` (`id`, `label`), possibly furnished per device or session. |
| `secret`, `code` | Write-only text; reads indicate `configured` for secrets. Omit an existing secret to retain it. A `code` is transient. |
| `rows` | Bounded array of objects with `fields` and `maxRows` up to 32; no nested rows. |
| `readOnly` | Display-only, never accepted on write. |
| `action` | Declared action ID such as `refresh_choices` or `try_input`; returns typed data or a form step. |

The hub validates fields again on write. Plugins supply no HTML, JavaScript,
external assets, URLs for the app to open, or custom API routes.

### Row-backed commands

A type can project each used row of one top-level `rows` setting as a command.
`rowCommands` names that setting and the row's label and stable slot fields:

```json
{
  "settings": [{
    "id": "commands", "label": "Custom commands", "kind": "rows", "maxRows": 32,
    "fields": [
      {"id": "label", "label": "Command label", "kind": "text", "maxLength": 48},
      {"id": "slot", "label": "Command slot", "kind": "enum", "choices": [
        {"id": "cmd1", "label": "Command 1"},
        {"id": "cmd2", "label": "Command 2"},
        {"id": "cmd3", "label": "Command 3"}
      ]},
      {"id": "value", "label": "Value", "kind": "text", "maxLength": 2048}
    ]
  }],
  "rowCommands": {
    "rowsField": "commands", "labelField": "label", "slotField": "slot", "mode": "once"
  }
}
```

This is the shape used by `tools/plugins/fixtures/row-commands.json` (with 32
slot choices and fixed Power On/Power Off commands beside them). `mode` is
optional and defaults to `once`; `repeatStep` and `phased` are also accepted,
and a phased row command needs `fireFallback: true`. The slot field must be an
enum and neither it nor the label field may be required, so an empty row can be
omitted. Fixed commands plus all declared slot choices count toward the
type's 64-command limit, and a slot cannot reuse a fixed command ID. The fixed
`commands` array may be empty when `rowCommands` is present; a device still
needs at least one projected command.

A row with a missing or empty label is unused: it is omitted from normalized
settings and no empty command reaches the engine. A used row needs a declared
slot. Its label is 1–48 ASCII bytes, starts with a letter or digit, and then
contains only letters, digits, space and `_ . + -`. Labels are unique
case-insensitively across fixed and row-backed commands, and used slots are
unique. Validation failures are returned as plain device-settings errors.

The slot, not the row position, is the command identity and the `commandId` the
worker receives. Reordering rows therefore changes neither the worker ID nor
the engine command's numeric ID. Editing a label renames that command in place
and updates its activity, button, sequence, function and device-screen
references in the same transaction. Adding a row adds its slot; clearing its
label or removing the row removes the slot. A command still referenced by an
activity, button or sequence cannot be removed or have its reference redirected
to another slot. Fixed `inputs` and `power` mappings retain their existing
manifest validation. The web and Android generic forms render and save these
rows directly; the remote's command list comes from the engine.

### Settings and frame limits

For a 1.2 manifest, normalized settings, including `typeId`, `values`, object
keys and JSON escaping, are at most 8,192 bytes per device generation. The
device-write body cap is `3 * 8,192 = 24,576` bytes. These are total per-device
limits, not limits per row: 32 rows filled with maximum-size values do not fit,
and neither do 30 rows with large independent values. For example, 30 rows
containing a 1,024-byte value and a 2,048-byte value already require 92,160
bytes before labels, slots, keys or escaping. Authors must budget the whole
device; the hub rejects an 8,193-byte normalized generation. Pre-1.2 manifests
keep their previous 512-byte text and 2,048-byte settings caps, and their
existing larger `maxLength` declarations remain valid for compatibility. A
manifest whose `maxMinor` includes 2 must also declare `minMinor: 2` to use the
larger limits, so an older hub never accepts a range that would silently drop
the new behavior. Runtime limits follow `minMinor`: a wider range that does not
require 2 keeps the legacy behavior on both old and new hubs.

The worker IPC frame remains 32,768 bytes. A normal `send` carries at most the
8,192-byte settings generation plus its 512-byte envelope allowance and the
small RPC header, so the larger settings fit without changing the wire limit.
Each retained settings file on `/data` can now occupy 8,192 bytes; the current
and previous generations, plus a new generation staged during an edit, must be
included in the free-space budget.

## Worker IPC

Read and write the inherited `AF_UNIX/SOCK_STREAM` socket on fd 3. The hub
binds identity to that descriptor. Each message is a four-byte unsigned
big-endian length and that many bytes of UTF-8 JSON. The length must be
1–32,768; there is no terminator. Frames may span multiple reads. Bound
outstanding work, reject duplicate keys, and page large catalogs. Use ASCII
object keys without escapes and at most 16 levels of nesting.

```json
{"id":1,"method":"hello","params":{"major":1,"minMinor":0,"maxMinor":2,"entropy":"<64 hex>"}}
{"id":1,"result":{"major":1,"minor":2}}
{"id":2,"error":{"code":"unavailable"}}
{"event":"state.changed","params":{"deviceId":"dev1","reachable":true,"level":50}}
```

`hello` may carry `entropy`: 32 bytes of hub-generated seed material in
lowercase hex. Use it to seed your own PRNG; a worker that ignores it must
still work. A worker that negotiated minor 0 never receives it.

Replies echo the positive request ID with exactly one of `result` or `error`.
Events never have request IDs. `error.code` is a stable token such as
`unsupported`, `invalid`, `conflict`, `unavailable`, `busy`, `expired` or
`failed`. Never echo secrets. `hello` must be first. Select the highest
overlapping minor of the same major, or return `unsupported`. Same-major
minor changes are additive and optional; incompatible changes use a new major.

| Method | Contract |
| --- | --- |
| `health` | Empty parameters; success is `{"ready":true}`. Report worker readiness independently of device reachability. The hub asks once and waits a second before asking again, and an install-time probe allows little more than that, so a worker that still has startup work to finish should hold its first reply for a short time (a few hundred milliseconds) rather than answer `ready:false`. |
| `stop` | Stop accepting work, reply and exit. The hub reaps the worker and enforces a deadline. |
| `discover.start/status/cancel` | An explicit bounded session returning typed candidates with opaque candidate IDs. Support manual setup where the type allows it. |
| `pair.start/status/submit/cancel` | Start with type and candidate or manual settings; later calls carry `sessionId`. `submit` provides responses to a prompt. Next steps: `waiting_for_tv`, `enter_code`, `confirm_on_device`, `success` and `error`. Success stages settings/credentials for publication by the hub. |
| `settings.get/validate/apply` | Read by `deviceId`. Validate and stage resulting capabilities; apply using the expected `revision`. Do not return secrets. |
| `unpair` | Idempotent local forget after hub ownership/reference checks. Remote revocation is best effort, with a separate outcome. |
| `send` | `{deviceId,commandId,phase,leaseMs?,gestureId?,deadlineMs,configuration}`. Phases: `fire`, `press`, `hold`, `release`. `deadlineMs` is the remaining time at dispatch, measured with a monotonic clock. A `press` or `hold` may carry `leaseMs` (250–3000, default 1200); the hub then sends a `release` for the same device and command when the lease expires, so a lost app, a dropped connection or a crashed worker never leaves a key down. |
| `state.get` | Typed snapshot by `deviceId`: `reachable`, `power` (`on`, `standby`, `off`, `unknown`), and optional declared values such as input, volume or level. `state.changed` supplies deltas. |

### Brokered calls (minor 1)

A worker never touches `/data/codex` and never needs a privilege it does not
have. It asks the hub on the same descriptor with its own request IDs
(`{"id":…,"method":"…","params":{…}}`); the hub answers with the matching
`result` or `error`. Keep those IDs distinct from the ones the hub sends you,
and keep handling hub requests while you wait for a reply.

| Method | Parameters | Result |
| --- | --- | --- |
| `vault.get` | `key`, optional `encoding` (`base64`) | `{"found":true,"encoding":"utf8"\|"base64","data":"…"}` or `{"found":false}` |
| `vault.set` | `key`, `data`, `encoding` | `{"ok":true}`; `low_flash`, `quota_exceeded`, `storage_error` |
| `vault.delete` | `key` | `{"ok":true}` (idempotent) |
| `vault.list` | optional `prefix` | `{"keys":[…]}` |
| `system.arp` | `ip` | `{"found":true,"mac":"aa:bb:cc:dd:ee:ff"}` or `{"found":false}` |
| `system.wol` | `mac` | `{"ok":true,"sent":N}`; `rate_limited`, `invalid_mac`, `wol_failed` |

Vault keys are 1–64 characters of `[A-Za-z0-9_.-]`, start alphanumerically and
never contain `..`. A record is at most 16 KiB and a plugin's whole vault at
most 128 KiB; the hub refuses a write that would take logical `/data` below its
1,536 KiB floor. The hub is the only writer and keeps records 0600 under its
own state directory, so a worker running as an install-time health probe may
read but not write. `system.wol` is rate limited per worker: treat
`rate_limited` as "already waking it".

The hub keeps the last snapshot per device in RAM and marks it stale after
30 seconds or whenever the worker is unavailable. It records `reachable`,
`fresh`, the booleans `on`, `mute`, `muted`, `paired`, `connected`,
`quickStart`, `appLinks` and `app_links`, the numbers `volume`, `volume_max`,
`volumeMax`, `level`, `appCount`, `keysSent`, `keys_sent` and `connects`
(older workers may still send the camelCase `appLinks`, `volumeMax` and
`keysSent`, which are also recorded), and the strings `power`, `input`, `app`,
`vendor`, `model`, `host`, `mac`, `proto`, `error` and `name`. Other fields are
dropped, so declare what the app should show.

Sessions belong to the initiating admin and plugin/device, expire, and are
cancelable. Cancelling, timing out or restarting discards a staged pairing
without replacing an existing one. Idempotent publication avoids duplicate
devices. Only the hub writes `/data/codex/plugins/state/`; workers receive
their own credentials over IPC. Keep secrets out of engine resources,
ordinary backups, events, and logs.

## Engine commands

Use the existing Harmony resource writer to project transport-64 devices.
Each device receives a stable `melodious-plugin-…` ownership tag and a
protocol with this `ControlSection`:

```text
POST http://127.0.0.1:8097/cmd
Content-Type: application/json

{"plugin":"example.dimmer","device":"{d}","command":"{c}"}
```

The writer also inserts `"revision":"{pluginRevision}"` on configured
devices. The hub uses it to select the matching private settings generation.
The worker receives `configuration: {typeId, values}` with `send`; a stored
secret is represented as `{"secret":"…"}` in this private envelope and as
`{"configured":true}` to the app. Rows do not accept secrets by position.
Interpolate only validated IDs. Every stock POST is a `fire`; release is
suppressed and repeats are separate POSTs. A self-long binding protects
`once` commands on supported buttons. Touch gestures cannot guarantee
one-shot behavior. An app using real phases owns the gesture and its lease;
phased workers must stop on release, lease expiry or socket disconnect.

The ingress acknowledges recognizable engine requests with HTTP 200 whether
the worker is available, missing, saturated or restarting. It never waits for
flash or a worker. Work is bounded, ordered and expires; an ambiguous send
is never replayed. App controls distinguish `queued`, `sent`, `observed`,
`expired` and `failed`. The hub timestamps and revisions state in RAM;
unreachable, stale, unsupported and unknown are distinct from off.

## Supervision and management

Bind the loopback listener before looking at installed workers. Workers run
with separate non-root UIDs in root-owned read-only executable directories,
without `/proc`, devices, or an inherited shell environment. Apply memory,
descriptor and process limits, exponential backoff and quarantine. A worker
that fails five times is reported as quarantined and retried once a minute, so
a repaired slot recovers without a reinstall while a broken one costs one
launch attempt a minute. This provides fault and file isolation. Workers can
still open LAN sockets under the kernel's existing policy. Use a trusted admin
connection; the hub's HTTP UI does not encrypt settings in transit.

A manifest that declares `radio` is the only exception: the supervisor keeps
ambient `CAP_NET_RAW` across `setuid` and the following `exec`, with no other
effective, permitted, inheritable or ambient capability. Its UID, chroot,
8 MiB address-space limit, 24 descriptors, one-process limit and zero file-size
limit are unchanged. Before `chroot`, a private mount namespace bind-mounts
only bluetoothd's `/var/run/sdp` socket, read-only, over a placeholder at the
same path in that worker's slot. No other host path is exposed, and workers
without `radio` get no capability or mount.

Under `/data/codex/plugins/`, use versioned slots and a same-filesystem atomic
activation after the candidate passes negotiation and `health`. Retain one
known-good previous version and keep the last published generation on
interruption. Budget for both slots and staging overhead above a 1,536 KiB
floor on logical `/data`. Worker failure or package removal never removes
devices or maps; deliberate device removal checks references.

### Compatibility ingress and legacy migration

The hub owns the loopback ports a first-party plugin replaces. While such a
plugin is installed, `plugin-service` binds the legacy port and answers the
engine's `{"device","command"}` record itself — HTTP 200 with
`{"ok":true}` — then hands the work to the worker, so `ipmanager` never stalls
while a worker restarts, rolls back or is quarantined. The listener follows
the registry: it appears when the plugin is installed and disappears when it
is removed, and the legacy daemon must not be running at the same time. The
service only binds the port when nothing else holds it, retrying every half
second, so a legacy daemon that is still running keeps serving until it exits
or is retired, and a daemon started later cannot bind: at no moment do two
processes answer. Nothing in this framework starts the legacy daemon again.

Installing one of those plugins also migrates its old store in place. The hub
copies `/data/codex/webos/tvs.tsv` and the Android TV files
(`client.key.der`, `client.crt.der`, `tvs.tsv`, `tv-<id>.crt.der`,
`inputs-<id>.tsv`) into the plugin's vault **without touching the originals**,
probes the candidate worker, and only then writes a `migrated.v1` marker. A
failed probe or a refused install removes the staged copies and leaves the
legacy store exactly as it was; once committed, the legacy files are never
read again. Existing device IDs, ownership tags, input maps, activity
references and button overrides are untouched, so nobody re-pairs a TV.

### Bundled first-party plugins

`com.melodious.webos`, `com.melodious.androidtv`, `com.melodious.firetv`,
`com.melodious.enigma2`, `com.melodious.roku`, `com.melodious.samsung`,
`com.melodious.denon` and `com.melodious.xbox` ship inside a release.
Fire TV, Enigma2, Xbox and Denon never had a legacy daemon; Enigma2 is new in
3.0 (see [ENIGMA2.md](ENIGMA2.md)), Xbox is wake and status only (see
`docs/XBOX.md`), and `com.melodious.denon` covers Denon/Marantz receivers plus
HEOS players (see `docs/DENON.md`). `com.melodious.samsung` (Samsung Tizen TVs,
`docs/SAMSUNG_TV.md`), `com.melodious.sony` (Sony Bravia TVs, `docs/SONY.md`)
and `com.melodious.roku` also ship inside a release but replace nothing (the
Roku plugin is how Melodious adds a new Roku, which the stock engine could only
ever route to one already in a hub's setup).
`com.melodious.sonos` (Sonos speakers, `docs/SONOS.md`) also ships inside a
release but replaces nothing: stock-config Sonos devices stay on the engine's
own path, and this plugin is how Melodious adds a new one.
`com.melodious.wii` (Nintendo Wii power over Bluetooth, `docs/WII_POWER.md`)
also ships inside a release and replaces nothing; it is the only bundled plugin
that declares `radio`. `com.melodious.http` (generic private-LAN HTTP devices
with discrete power and 30 row-backed custom commands, see
`docs/HTTP_DEVICES.md`) also ships inside a release and replaces nothing. The
installers and the app's hub update install them, with these rules.

- **Delivery.** The package is never kept on flash. The installer or the update
  sends it to the hub's RAM staging folder and runs
  `/data/codex/bundled_plugins.sh ensure <dir>`, which calls
  `plugin-service --ensure FILE`. A small stamp file
  (`/data/codex/plugins/bundled/<id>.stamp`, the package's MD5) is what an update
  compares: only when it differs are the packages sent and `ensure` run, so a
  plugin the owner removed stays removed.
- **`--ensure FILE`** installs a package only when the hub does not already run
  exactly those bytes (or a newer version); it writes nothing when there is nothing
  to do and prints `{"ok":true,"changed":false}`. Otherwise it is `--install`: stage
  a copy of the old store in the vault, probe the new worker, publish, commit the
  migration marker.
- **The old daemon is touched last.** `bundled_plugins.sh retire` stops its service
  loop and itself, and deletes its files, only after the update has otherwise
  succeeded (after the restart and the health check, or just before the reboot).
  A refused `ensure`, or any later failure, rolls the whole update back with the
  daemon and its store exactly as they were. `bundled_plugins.sh undo` removes a
  plugin the update installed fresh, or steps an upgraded one back one generation,
  before the files are restored.
- **Flash.** Installing replaces a daemon, so it is a swap, not growth. A bundled
  replacement installed through `--ensure` needs `package size + 128 KiB` free
  while both exist (`PLUGIN_SWAP_MARGIN`), and each vault write it makes needs
  32 KiB beyond the record (`PLUGIN_VAULT_SWAP_MARGIN`), instead of the 1,536 KiB
  floor. Third-party plugins, and `--install` of anything, keep the floor. A
  refusal reports `{"error":"low_flash","required":N,"available":M}`. Measured for
  the webOS swap (`tools/plugins/measure_swap.py`): removed `codex_webos` 218,600
  bytes and `webos_service.sh` 947; added the installed worker 197,240, its
  manifest 3,788, the vault record about 150, the stamp 33 and
  `bundled_plugins.sh` 4,144: **net -14,192 bytes raw, about -10,024 bytes in the
  JFFS2 model**. `plugin-service` itself (150,088 bytes) is the framework, not the swap.
- **Removing a plugin** stops its worker first (the supervisor is told before the
  state is deleted), then deletes its slots and its state tree: the vault, the
  migration marker and every credential saved through it. Reinstalling a plugin
  that replaced a legacy daemon migrates the legacy store again, as it was when the
  daemon was retired.

### Management routes

Paths below are relative to `/api/plugins/v1`. Use the normal hub sign-in
credentials if configured.

| Method/path | Payload |
| --- | --- |
| `GET /` | Installed `plugins` with their manifests and rollback availability. |
| `GET /health` | Worker health and counters, with bounded recent device state, outcome and staleness. |
| `POST /inspect` | Package bytes (`application/octet-stream`); returns the manifest and total size. |
| `POST /install` | The same package bytes following user confirmation. |
| `POST /install-from-repo` | `{"url":"...","sha256":"...","size":N}` (same-origin JSON, behind sign-in). The hub downloads the package itself via `--fetch`, verifies size and SHA-256 in RAM, and installs it. Extra fields are ignored. |
| `POST /rollback`, `POST /remove` | `{"id":"example.dimmer"}`. |
| `GET /devices?pluginId=example.dimmer` | Registered devices, current settings revisions and redacted values. |
| `POST /devices` | `pluginId`, `deviceId`, `typeId`, `name`, `values` and, when editing, the current `revision`. Retry a create with the same opaque device ID; never generate one per attempt. |
| `POST /pair` | `{"id":"example.dimmer","action":"start"|"status"|"submit"|"cancel","params":{...}}`; relays the worker's generic pairing session reply. |

From SSH, `plugin-service --inspect FILE`, `--install FILE`, `--ensure FILE`, `--fetch URL SHA256 SIZE`, `--list`,
`--rollback ID` and `--remove ID` use the same package store. The app's initial
control path supports manual device setup, generic pairing sessions and engine
`fire`. Discovery, live schema actions and app gesture leases in the contract
remain extension points without a management implementation in this cut.

#### Repository fetch

`--fetch URL SHA256 SIZE` is request-driven (no background polling) and
downloads a single plugin package into RAM staging (`/var/volatile`), checks
its exact size and SHA-256, and only then passes it to `--install`. Nothing is
written to flash until those checks pass. The 256 KiB package limit, 16 KiB
manifest limit and 1,536 KiB flash floor are unchanged.

- **Allowlist.** The entry URL must be
  `https://github.com/schlambos/melodious-plugins/releases/download/<tag>/<asset>`
  with no port, userinfo, query string, fragment or `..` segment. At most three
  redirects are followed, each `https` and only to
  `release-assets.githubusercontent.com`, `objects.githubusercontent.com` or
  `github-releases.githubusercontent.com`. Any resolved IPv4 address in
  `0.0.0.0/8`, `127.0.0.0/8`, `10.0.0.0/8`, `172.16.0.0/12`, `192.168.0.0/16`
  or `169.254.0.0/16` is refused before connecting.
- **TLS.** BearSSL TLS 1.2 with SNI and hostname verification against four
  embedded root certificates (USERTrust ECC, USERTrust RSA, ISRG Root X1 and
  ISRG Root X2, generated from `payload/source/plugins/fetch_roots.pem` into
  `fetch_roots.h` by `tools/plugins/gen_fetch_roots.py`). The hub clock must
  be set (`>= 2026-01-01`).
- **Limits.** 8 s connect timeout, 60 s total timeout, one retry on transient
  network or TLS errors. `Transfer-Encoding: chunked` is refused.
- **Routing.** When the cloud blocker is active (no default route), the fetch
  adds one `/32` host route for the resolved server address through the saved
  LAN gateway for the length of the connection and removes it afterwards; it
  never adds a default route. A route left by a killed fetch is swept by the
  next fetch. When a default route is already present, no host route is added.

### Offline verification

The conformance fixtures are in `tools/plugins/fixtures/`.
`tools/plugins/test_ingress.py` drives the pinned MIPS service under QEMU
user mode in a disposable Linux container, with a fault fixture worker.
`tools/plugins/test_compat.py` drives the same service with
`tools/plugins/compat_worker.c`: compatibility ingress, the control socket,
brokered vault and system calls, and lease-expiry releases.
`tools/plugins/vault_test.c` is a host unit test for the vault and the legacy
migration. `tools/plugins/malta-init.sh` runs the storage and RAM checks in a
full MIPS guest, using real MIPS workers. The test capacity mount is tmpfs.
These checks don't establish exact stock JFFS2 or physical remote behavior.
