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
and package size before confirmation. The hub's configured sign-in and
browser Origin checks apply.

The manifest is a UTF-8 JSON object:

| Member | Value |
| --- | --- |
| `id`, `name`, `publisher`, `version` | Immutable namespaced ID, display name, self-reported publisher, release version. |
| `target` | `mips-linux-musleabi` (ABI, not a requirement to use a specific C runtime). |
| `protocol` | `{ "major": 1, "minMinor": 0, "maxMinor": 0 }` for this revision. |
| `capabilities` | Array drawn from `lan`, `discovery`, `pairing`. `lan` documents intent; stock Linux doesn't restrict connections to declared targets. |
| `types` | Nonempty array of device type descriptors. |

IDs are 1–48 ASCII bytes: lowercase letters, digits, `_` and `-`, starting
with a letter or digit. Plugin IDs additionally require a dot between
nonempty components. IDs never derive from labels, addresses or discovery
order. The hub assigns device instance IDs. Clients render labels as text.

A device type has `id`, `label`, `commands`, `inputs`, `power`, `state` and
`settings`. Limit four types per plugin; 64 commands, 16 inputs and 32 fields
per type. A command has `id`, `label`, and `mode`: `once`, `repeatStep` or
`phased`. A `phased` command is app-only unless it declares
`fireFallback: true`. An input has `id`, `label`, and `commandId`. Power's
`mode` is `none`, `wakeOnly` (with `on`), `discrete` (with `on` and `off`),
or `toggle` (with `toggle`). Power and input mappings reference declared
commands that support `fire`. Per-device capabilities can narrow the
declared set or populate bounded choices.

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
{"id":1,"method":"hello","params":{"major":1,"minMinor":0,"maxMinor":0}}
{"id":1,"result":{"major":1,"minor":0}}
{"id":2,"error":{"code":"unavailable"}}
{"event":"state.changed","params":{"deviceId":"dev1","reachable":true,"level":50}}
```

Replies echo the positive request ID with exactly one of `result` or `error`.
Events never have request IDs. `error.code` is a stable token such as
`unsupported`, `invalid`, `conflict`, `unavailable`, `busy`, `expired` or
`failed`. Never echo secrets. `hello` must be first. Select the highest
overlapping minor of the same major, or return `unsupported`. Same-major
minor changes are additive and optional; incompatible changes use a new major.

| Method | Contract |
| --- | --- |
| `health` | Empty parameters; success is `{"ready":true}`. Report worker readiness independently of device reachability. |
| `stop` | Stop accepting work, reply and exit. The hub reaps the worker and enforces a deadline. |
| `discover.start/status/cancel` | An explicit bounded session returning typed candidates with opaque candidate IDs. Support manual setup where the type allows it. |
| `pair.start/status/submit/cancel` | Start with type and candidate or manual settings; later calls carry `sessionId`. `submit` provides responses to a prompt. Next steps: `waiting_for_tv`, `enter_code`, `confirm_on_device`, `success` and `error`. Success stages settings/credentials for publication by the hub. |
| `settings.get/validate/apply` | Read by `deviceId`. Validate and stage resulting capabilities; apply using the expected `revision`. Do not return secrets. |
| `unpair` | Idempotent local forget after hub ownership/reference checks. Remote revocation is best effort, with a separate outcome. |
| `send` | `{deviceId,commandId,phase,gestureId?,deadlineMs}`. Phases: `fire`, `press`, `hold`, `release`. `deadlineMs` is the remaining time at dispatch, measured with a monotonic clock. |
| `state.get` | Typed snapshot by `deviceId`: `reachable`, `power` (`on`, `standby`, `off`, `unknown`), and optional declared values such as input, volume or level. `state.changed` supplies deltas. |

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

Under `/data/codex/plugins/`, use versioned slots and a same-filesystem atomic
activation after the candidate passes negotiation and `health`. Retain one
known-good previous version and keep the last published generation on
interruption. Budget for both slots and staging overhead above a 1,536 KiB
floor on logical `/data`. Worker failure or package removal never removes
devices or maps; deliberate device removal checks references.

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

From SSH, `plugin-service --inspect FILE`, `--install FILE`, `--list`,
`--rollback ID` and `--remove ID` use the same package store. The app's initial
control path supports manual device setup and engine `fire`. Discovery,
pairing, live schema actions and app gesture leases in the contract are
extension points without a management implementation in this cut.

### Offline verification

The conformance fixtures are in `tools/plugins/fixtures/`.
`tools/plugins/test_ingress.py` drives the pinned MIPS service under QEMU
user mode in a disposable Linux container, with a fault fixture worker.
`tools/plugins/malta-init.sh` runs the storage and RAM checks in a full
MIPS guest, using real MIPS workers. The test capacity mount is tmpfs.
These checks don't establish exact stock JFFS2 or physical remote behavior.
