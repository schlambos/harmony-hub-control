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
| `protocol` | `{ "major": 1, "minMinor": 0, "maxMinor": 1 }` for this revision. Minor 1 is additive: brokered syscalls, `hello` entropy, lease-carrying sends and the extra capabilities below. A 1.0 worker and a 1.0 manifest are still accepted. |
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

A type may also declare three optional members. `actions` is an array of
`{id,label,params?}` (at most 16) naming the `action` field IDs the type
offers, such as `refresh_choices` or `try_input`; `params` uses the field
schema below without secrets. `discovery` is `{"mode":"lan"|"mdns"|"ssdp"}`
and tells the app which search to run. `pairing` is
`{"mode":"none"|"prompt"|"pin"|"confirm","fields"?}` and tells the app which
pairing steps to expect. Optional generic `instruction` (up to 256 bytes) and
`actionLabel` (up to 48 bytes) strings supply pairing copy and the find button
label for radios and other devices whose search is not network discovery; the
apps render them as text, never HTML. Omit all three for a manually configured device.

### Forms

Fields have an `id`, `label`, `kind`, optional `required` and optional
`visibleWhen` (`fieldId`, `equals`), which compares a sibling value. Use
these field kinds:

| `kind` | Value or behavior |
| --- | --- |
| `text`, `ip`, `mac` | Bounded `maxLength`; `ip` is IPv4 and `mac` is six octets. |
| `number` | Finite number within declared `min`/`max`, optional `step`. |
| `boolean` | JSON Boolean. |
| `enum` | Choice ID from `choices` (`id`, `label`), possibly furnished per device or session. |
| `secret`, `code` | Write-only text; reads indicate `configured` for secrets. Omit an existing secret to retain it. A `code` is transient. |
| `rows` | Bounded array of objects with `fields` and `maxRows`; no nested rows. |
| `readOnly` | Display-only, never accepted on write. |
| `action` | Declared action ID such as `refresh_choices` or `try_input`; returns typed data or a form step. |

The hub validates fields again on write. Plugins supply no HTML, JavaScript,
external assets, URLs for the app to open, or custom API routes.

## Worker IPC

Read and write the inherited `AF_UNIX/SOCK_STREAM` socket on fd 3. The hub
binds identity to that descriptor. Each message is a four-byte unsigned
big-endian length and that many bytes of UTF-8 JSON. The length must be
1–32,768; there is no terminator. Frames may span multiple reads. Bound
outstanding work, reject duplicate keys, and page large catalogs. Use ASCII
object keys without escapes and at most 16 levels of nesting.

```json
{"id":1,"method":"hello","params":{"major":1,"minMinor":0,"maxMinor":1,"entropy":"<64 hex>"}}
{"id":1,"result":{"major":1,"minor":1}}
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

`com.melodious.webos`, `com.melodious.androidtv`, `com.melodious.firetv`
and `com.melodious.xbox` (wake and status only, see `docs/XBOX.md`) ship
inside a release and replace a legacy daemon (Fire TV, Xbox and Denon
never had one). `com.melodious.denon` (Denon/Marantz receivers plus HEOS
players, one plugin with two device types; see `docs/DENON.md`) also
ships inside a release and replaces nothing.
`com.melodious.samsung` (Samsung Tizen TVs, `docs/SAMSUNG_TV.md`) and
`com.melodious.roku` also ship inside a release but replace nothing (the Roku
plugin is how Melodious adds a new Roku, which the stock engine could only
ever route to one already in a hub's setup). `com.melodious.wii` (Nintendo Wii
power over Bluetooth, `docs/WII_POWER.md`) also ships inside a release and
replaces nothing; it is the only bundled plugin that declares `radio`. The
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
| `POST /rollback`, `POST /remove` | `{"id":"example.dimmer"}`. |
| `GET /devices?pluginId=example.dimmer` | Registered devices, current settings revisions and redacted values. |
| `POST /devices` | `pluginId`, `deviceId`, `typeId`, `name`, `values` and, when editing, the current `revision`. Retry a create with the same opaque device ID; never generate one per attempt. |
| `POST /pair` | `{"id":"example.dimmer","action":"start"|"status"|"submit"|"cancel","params":{...}}`; relays the worker's generic pairing session reply. |

From SSH, `plugin-service --inspect FILE`, `--install FILE`, `--ensure FILE`, `--list`,
`--rollback ID` and `--remove ID` use the same package store. The app's initial
control path supports manual device setup, generic pairing sessions and engine
`fire`. Discovery, live schema actions and app gesture leases in the contract
remain extension points without a management implementation in this cut.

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
