# Melodious Web Gateway: architecture

Status: backend stage (protocol 1). The browser UI, asset bundling, the
Docker image and the Caddy deployment come in later stages; this document
fixes the contract they build on.

## Why a gateway

The Harmony Hub's HBus engine (port 8088) serves few WebSocket clients
well, and every browser tab that opens its own socket, polls the
configuration or drives a key repeat adds load and races. The gateway holds
**one** HBus connection per hub, loads the configuration **once**, and fans
state out to every browser. It is optional: the hub, the existing
`codex_webui` web app and the root Docker container keep working unchanged
without it.

```
Browser / iPhone ──HTTPS/WSS──▶ Caddy (existing, TLS) ──HTTP/WS──▶ Web Gateway ──HBus WS (8088)──▶ Harmony Hub
                                                                     │
                                                                     └──HTTP (8080) GET /api/activity-config
```

One process, one asyncio event loop, one ASGI worker (FastAPI under
uvicorn). Python 3.15.x only (see "Python version" below).

## Components

| Module | Role |
| --- | --- |
| `config.py` | Settings from the environment, `Timing` (all deadlines) and `Limits` (all caps). No built-in hub: `HUB_HOST` is required. `repr()` never shows a password. |
| `security.py` | Host and Origin policy (DNS-rebinding guard, WebSocket Origin check). |
| `hbus.py` | `HubBus`: the persistent HBus WebSocket. Request IDs, reply matching, notifications, timeouts, ping, bounded reconnect backoff, the pending-request cap. |
| `hubhttp.py` | `HubHttp`: the HTTP calls the gateway makes: `GET /api/activity-config`, `GET /api/version`, `GET /api/remote-images/image?name=` and `GET /api/ha-state?since=` (8080, optional Basic auth, size-capped, no redirects) and hub-ID discovery (`POST /` on 8088, `setup.account?getProvisionInfo`). |
| `catalog.py` | Turns the hub configuration into the minimal browser model (activities, devices, commands, key maps). Strips everything else. |
| `images.py` | `ActivityImages`: activity icons from the hub, checked, cached and shared ("Activity icons"). |
| `ha_state.py` | `HaStateRelay`: the hub's Home Assistant state, read once for every browser and cut down to what the web app shows ("Home Assistant state"). |
| `problems.py` | What an engine refusal says about the device (pairing hints, "Engine refusals"). |
| `webui.py` | The browser UI's files: canonical web app files, the gateway's overlays, the derived `index.html` ("Browser UI"). |
| `admission.py` | `Admission`: the one ordered, bounded, rate-limited queue every control command passes (taps, hold starts, activity starts). |
| `holds.py` | `HoldManager`: press, heartbeats and release for press-and-hold, with global arbitration. |
| `metrics.py` | Light counters, gauges and reply-time buckets for `GET /api/state`. |
| `service.py` | `Gateway`: ties it together: state digest, config cache and refresh, browser sessions, the operations. |
| `protocol.py` | The typed `/ws` message contract (pydantic, strict, `extra=forbid`). |
| `app.py` | FastAPI app: HTTP endpoints, `/ws`, Host middleware, per-connection reader/writer. |
| `__main__.py` | `python -m melodious_gateway`. |

## Hub side

**Connection.** `ws://HUB_HOST:HUB_HBUS_PORT/?domain=svcs.myharmony.com&hubId=<id>`
with `Origin: http://sl.dhg.myharmony.com` (override: `HUB_HBUS_ORIGIN`),
no compression, a 2 MiB frame cap, WebSocket ping every 20 s (10 s
timeout). The hub ID is `HUB_ID` or, when unset, discovered with
`setup.account?getProvisionInfo` (`data.activeRemoteId`) before each
connect until it is known; a refused handshake forgets a discovered ID so
the next attempt re-discovers it.

**Requests.** Envelope `{"hubId", "timeout", "hbus": {"id", "cmd", "params"}}`
with IDs `gw<epoch>-<n>`. Replies (`{"cmd","id","code","msg","data"}`) are
matched by `id` only, so notifications and replies may interleave and
arrive in any order. `code` may be a number or a string; `100` is progress
and doesn't settle a request. `data` may be a JSON string and is decoded.
Frames that match no pending request are counted and dropped.

**Notifications.** `{"type": "connect.stateDigest?notify", "data": …}` (and
any frame whose `cmd` ends in `notify`) go to the state handler.

**Limits.** At most `max_pending_requests` (64) requests wait for a reply;
beyond that a send fails at once with `busy`. Hold releases and
heartbeats may use a reserve of 8 more, so a hub that stopped answering
ordinary requests can't block a release. Every request has a deadline
(8 s; 60 s for `startactivity`). Nothing is ever re-sent: a request that
timed out or whose connection dropped is reported to the browser as
"outcome unknown".

**Writes.** Frames go out one at a time over the one connection. A write
that doesn't finish within `hub_write_timeout` (2 s; the hub stopped
reading) aborts the connection: that frame may be half sent and is
reported as `hub_disconnected` (outcome unknown), every send waiting
behind it fails at once with `hub_offline`, and the reconnect logic takes
over. No send can wait behind a stuck one for longer than that.

**Reconnect.** On a drop every pending request fails with
`hub_disconnected`, the connection epoch ends, the state is marked stale,
any hold ends. Reconnects back off `1 s × 2ⁿ` up to 30 s with 80–100 %
jitter; a successful connect resets it. After a reconnect the gateway asks
for a fresh `connect.statedigest?get`; until it (or a notification) arrives
in the new epoch, the activity is reported as `fresh: false`. Nothing
queued before the drop is replayed: there is no queue.

**Configuration.** `GET /api/activity-config` once at start (after the
first digest, or after `config_initial_wait` if the hub is unreachable),
then only when the digest's `configVersion` moves, on `config.reload`, or
on retry after a failure (backoff 2–60 s; a digest repeating a
`configVersion` whose fetch already failed doesn't add a fetch of its own). Concurrent triggers join the one fetch in flight;
if `configVersion` moved while a fetch ran, one more fetch follows. A
failed refresh keeps the last good catalog (`config.status: "stale"`,
with the error) and keeps serving it. Browsers never cause a hub fetch of
their own, except via the explicit, single-flight `config.reload`.

**Periodic resync.** Every 60 s the gateway re-reads the state digest, in
case a notification was lost. That is the only polling, and only the
gateway does it.

## Catalog (the browser's model)

`GET /api/catalog` and the `hello`/`catalog` events carry:

```jsonc
{
  "catalogVersion": 3,            // bumps on every successful load
  "revision": "…",                // the hub's revision string, as given
  "powerOff": {"id": "-1", "name": "PowerOff"},
  "remoteFamilies": [{"id": "16417", "label": "Remote with a screen (Touch, Ultimate, Ultimate One/Home, Elite, 950)"}, …],
  "activities": [{
    "id": "2001", "hubIndex": 0, "name": "Watch TV", "type": 1, "order": 1,
    "deviceIds": ["101", "102"], "roles": […],
    "image": "66036252-0247-11E7-93AE-92361F002671"|null,   // its own icon ("Activity icons"), the checked name only
    "defaultFamily": "16417", "familyOrder": ["16417", "16414"],
    "families": {
      "16417": {
        "source": "16417Activity2001",
        "keys": {"VolumeMute": {"label": "Mute",
                                "press": <target>, "longPress": <target>|null, "doublePress": <target>|null}},
        "softButtons": [{"slot": 0, "label": "…", "functionGroup": 0|null, "press": <target>, "longPress": <target>|null}],
        "numberPad":   [{"slot": 0, "label": "1", "functionGroup": 2, "press": <target>, "longPress": null}],
        "gesturesOmitted": 1
      }
    }
  }],
  "devices": [{"id": "101", "hubIndex": 0, "name": "…", "manufacturer": "…", "model": "…", "type": "…",
               "deviceType": 1|"…",
               "transport": "ir"|"ip"|"bluetooth"|"other",   // one word, for protocol 1 readers
               "transportBits": 65|null,                      // the hub's whole Device.Transport mask
               "transports": ["ir", "ip"],
               "network": "home_assistant"|"android_tv"|"webos_tv"|"switch2_wake"|"hub_bluetooth"|null,
               "supported": true, "unsupportedReason": null,
               "power": {…}|null, "inputs": [{…}],
               "commands": [{"name": "VolumeUp", "label": "Volume Up", "oneShot": false, "holdable": true,
                             "learned": false, "transportBits": 1|null,
                             "supported": true, "unsupportedReason": null}]}],
  "warnings": ["…"]
}
```

Targets:

| `kind` | Fields | Sent as |
| --- | --- | --- |
| `command` | `deviceId`, `command`, `supported`, `reason`, `holdable` | `command.send` / `hold.start` |
| `activity` | `activityId`, `supported` | `activity.start` |
| `sequence` | `sequenceId`, `name`, `supported: false`, `reason: "sequence_not_supported"` | — |
| `unsupported` | `actionType`, `supported: false`, `reason` | — |

**Left out on purpose:** IR codes (`KeyCode`), device tokens and
parameters, Bluetooth addresses, account IDs, Home Assistant entity
names, diagnostics, function maps. Nothing of the raw configuration is
passed through; the model is built field by field. A Home Assistant
device's `{d}` token (its entity) stays in the gateway, which relays the
device's state on its own ("Home Assistant state").

**Remote families.** Button maps are named `<family>Activity<id>`:
`16417` (screen remotes: Touch, Ultimate, Elite, 950), `16414` (Smart
Control), `16422`/`16423` (Companion). Each family is kept as its own
map; keys are never merged across families, because the same key can be
bound to a different device per family. `defaultFamily` is the first
family in `REMOTE_FAMILY_ORDER` (default `16417,16414,16422,16423`) that has
a map for the activity. The fallback is therefore **whole-map**: an Elite
user sees the 16417 map; an activity with no 16417 map shows its 16414
map as a whole, and the UI can offer the other families. A key missing in
the chosen family is not borrowed from another.

**Keys.** Hard keys use their `ButtonKey`, canonicalized the way the web
app does (`DVR` → `Dvr`, `Dash` → `NumberPlus`, `Enter` → `NumberEnter`);
short press, long press and double press stay separate targets. Soft
buttons (`MenuItem.IndexInMenu`) and the number pad
(`FunctionGroupType` 2) are separate lists. Gestures are counted, not
mapped. A key that appears twice keeps its first binding, with a warning.

**Unsupported, marked not replaced.** Sequences (`ButtonSequenceAction`:
they need delays and ordering the engine runs on the remote, not over
HBus), Bluetooth commands (they need `codex_webui`'s Bluetooth
pre-connect, which the gateway doesn't do), unknown or invalid transports,
and unknown action types are listed with `supported: false` and a reason;
the gateway refuses them with `unsupported` and that `reason`. Nothing is
substituted silently.

**Transports** (upstream PR #286, `fix/transport-bitmask`, inspected at
`48bac81c6f7966cb060c5a2c1b11bed70581dc7f`). `Device.Transport` is a
bitmask: 1 IR, 32 Bluetooth, 64 IP. A stock Sony TV is 65 (IP with an IR
fallback), a Roku 64, a Bluetooth and IR device 33. A missing (or null)
value is the stock IR default; `true`, text such as `"65"`, `64.5`, 0 or a
negative number have no bits and are **not** coerced: the device is
`invalid_transport`. Every command has its own `TransportType` with the
same bits, read the same way, and the decision is made per command:

| Command transport | Sent by the gateway? | `reason` when not |
| --- | --- | --- |
| IR (1) or IP (64), or both | yes: `harmony.engine?holdaction`, as `/api/ir-send` does | |
| has the Bluetooth bit (32), on any device | no | `bluetooth_preconnect_required` |
| has an unknown bit | no | `unknown_transport` |
| not readable (missing, `true`, `"64"`, `2.5`): the device's own transport when that is one of 1, 32, 64; on a device with only IR and IP bits it is sent; on a device with the Bluetooth bit it can't be told from a Bluetooth command | as that, or no | `command_transport_unknown`, or `unknown_transport` for a device with unknown bits |
| the device's transport is invalid | no | `invalid_transport` |

So a mixed 33 device keeps its IR commands and its Bluetooth ones are
refused, not blindly sent; one Bluetooth failure can never block an IR
command. (`codex_webui` pre-connects only for a device whose Transport is
exactly 32 and whose address is the hub's Bluetooth keyboard pairing's saved
target; the gateway pre-connects for none.) A device is `supported`
when at least one of its commands is; `unsupportedReason` then is `null`,
and otherwise the reason its commands share. `transport` stays one word for
protocol 1 readers (Bluetooth if that bit is set, then IP, then IR,
`other` for an invalid or unknown mask); `transportBits` and
`transports` keep the whole mask, so later support needn't reconstruct it.

Home Assistant is the hub's tag (`AutoDetectedDevice.Id` `melodious-ha-…`)
or a Home Assistant manufacturer, never the IP bit: a Roku is not Home
Assistant. The hub's own network targets keep their identities
(`android_tv`, `webos_tv`, `switch2_wake`, `hub_bluetooth`). The web app
shows any other IP device with its existing "Network" badge, as PR #286
does ("Browser UI").

**Command semantics** follow `remote-model.js`: `oneShot` (power, input,
mute, play/pause, `BrightnessPct` presets, …) commands are never held;
`holdable` excludes one-shot, power and input commands.

## HTTP endpoints

| Path | Answer |
| --- | --- |
| `GET /healthz` | `200 {"ok": true}` while the process runs |
| `GET /readyz` | `200 {"ready": true, "notReady": []}`, or `503` with `notReady` ⊆ `["hub_offline", "config_unavailable"]` |
| `GET /api/state` | `{"gateway": {"version", "startedAt", "metrics"}, "state": <state>}` |
| `GET /api/catalog` | the catalog, or `503 {"error": "config_unavailable"}` |
| `GET /activity-images/<version>/<name>.png` | an activity's own icon ("Activity icons"), or a plain `404` |
| `WS /ws` | the browser channel |
| `GET /`, `GET /<file>` | the browser UI, one explicit route per file ("Browser UI") |

API answers are `Cache-Control: no-store`; the UI's files are `no-cache`
with an `ETag`; an icon is `private, max-age=31536000, immutable`, because
its URL names one image generation. There is no `/docs`, no
OpenAPI, no proxy route to the hub. A hub that is down never stops the
gateway from starting: `/healthz` is up at once and `/readyz` says why it
isn't ready.

`<state>`:

```jsonc
{
  "hub": {"connection": "online"|"connecting"|"offline", "lastError": "…"|null, "retryInMs": 1200|null},
  "activity": {"id": "2001"|null, "status": "off"|"starting"|"on"|"stopping"|"unknown", "statusCode": 2,
               "fresh": true, "stateVersion": 41, "updatedAt": 1764892800000, "staleSince": null},
  "config": {"status": "loading"|"ready"|"stale"|"error", "catalogVersion": 3, "revision": "…",
             "configVersion": 7, "loadedAt": 1764892800000, "error": {"code", "message"}|null},
  "images": {"version": "mxa7339e-3", "status": "unknown"|"supported"|"unsupported"|"auth_failed"|"unreachable"},
  "haState": {"status": "unknown"|"supported"|"unsupported"|"auth_failed"|"unreachable"|"invalid"},
  "ready": true, "notReady": []
}
```

`transition` (between `activity` and `config`) follows activity starts
sent through the gateway: `{"active": {"targetId", "phase":
"queued"|"sent"|"accepted", "since"}|null, "last": {"targetId", "outcome",
"at"}|null}` ("Activity switches" below).

`GET /api/state` also carries `gateway.images` (the icon counters: requests,
served, cache hits, joined requests, hub fetches, feature checks, missing,
invalid, refused, generations, cache size), `gateway.haState` (Home
Assistant state reads and failures) and `gateway.metrics` (HTTP only, never pushed to
browsers): counters (`admission.accepted`, `admission.rejected.<code>`,
`admission.expired`, `admission.cancelled`, `admission.cancelledByPowerOff`,
`admission.failedHubDisconnected`, `admission.droppedClientGone`,
`hub.sent`, `hub.timeouts`, `hub.writeTimeouts`, `hub.expiredBeforeWrite`, `hub.unmatchedReplies`,
`hold.heartbeats`, `hold.heartbeatsSkipped`, `hold.heartbeatsCoalesced`,
`hold.releases`, `hold.renewalsRateLimited`, `transition.<outcome>`, …),
gauges (`queueDepth`, `queueDepthMax`, `openCommands`,
`hubPendingRequests`, `holdActive`, `clients`) and reply times per hub
command kind (`holdaction`, `startactivity`, `statedigest`, `other`: count,
average, maximum and fixed buckets up to 5 s). Fixed keys, no history, no
device, command, client or hub names.

`fresh` is true only when the activity was confirmed by the hub over the
current connection. After a drop the last known activity stays visible
with `fresh: false` and `staleSince`; an old activity never shows as
freshly confirmed. Within one connection a digest with a lower
`stateVersion` than the last one is ignored.

## Browser contract (`/ws`, protocol 1)

Text frames, one JSON object each, at most 16 KiB (larger: close 1009).
Server → browser:

| `type` | When | Body |
| --- | --- | --- |
| `hello` | first frame | `protocol`, `clientId`, `gateway`, `state`, `catalog` (or `null`), `haState` (or `null`), `limits` (`maxMessageBytes`, `maxInflight`, `commandRatePerSecond`, `commandBurst`, `commandMaxAgeMs`, `holdRenewEveryMs`, `holdLeaseMs`, `holdMaxMs`) |
| `state` | the state changed | `state` |
| `catalog` | a new catalog loaded | `catalog` |
| `haState` | the Home Assistant state changed ("Home Assistant state") | `haState`: `{"version", "stale", "states"}` or `null` |
| `hold.ended` | this browser's hold ended (`released`, `client_gone`, `lease_expired`, `max_duration`, `superseded`, `engine_error`, `hub_disconnected`, `slow_client`, `shutdown`) | `holdId`, `reason`, `error?` |
| `ack` | answer to a request | `id`, `ok`, `result` or `error` |

Browser → server: `{"id": "<1–64 of [A-Za-z0-9_.:-]>", "op": "…", …}`.
Unknown fields are refused; IDs and device IDs are strings.

| `op` | Fields | Result |
| --- | --- | --- |
| `state.get` | — | `{"state"}` |
| `catalog.get` | — | `{"catalog"}` |
| `config.reload` | — | `{"catalogVersion"}` (joins a fetch in flight) |
| `activity.start` | `activityId` (`"-1"` = PowerOff) | `{"activityId", "accepted": true, "confirmed"}`: the engine took the start on; `confirmed` only if the state already shows the target |
| `command.send` | `deviceId`, `command` | `{"deviceId", "command"}`: one `pressrelease` |
| `hold.start` | `holdId` (8–40 alphanumerics, new per hold), `deviceId`, `command` | `{"holdId", "confirmed", "renewEveryMs", "leaseMs", "maxMs"}` |
| `hold.renew` | `holdId` | `{"leaseMs"}` |
| `hold.release` | `holdId` | `{"released": true}` (`beforePress: true` if nothing was sent) |

`state.get`, `catalog.get` and `hold.renew` are answered in order on the
reader; the others run concurrently. `command.send`, `hold.start` and
`activity.start` go through the command admission ("Command admission"
below). A per-browser token bucket over all messages (40/s) answers
floods with `rate_limited` (`scope: "messages"`); `hold.release` is exempt
from it. Nothing else reaches the hub: there is no raw HBus op and no
generic proxy; devices, commands and activities must exist in the loaded
catalog.

**Errors** (`ack.error.code`):

| Code | Meaning | Sent to the hub? |
| --- | --- | --- |
| `bad_request`, `unknown_op` | invalid message | no |
| `unknown_activity`, `unknown_device`, `unknown_command`, `unsupported`, `not_holdable` | not in the catalog / not possible | no |
| `config_unavailable`, `hub_offline`, `already_in_progress`, `shutdown` | refused before sending | no |
| `busy` (`reason`: `client_limit`, `queue_full`, `activity_switching` + `targetId`, `hub_switching`) | no room, or a switch is running | no |
| `rate_limited` (`scope`: `client`, `global`, `renew`, `messages`; `retryAfterMs`) | over a rate | no |
| `expired` (`waitedMs`, `outcome: "not_sent"`) | accepted, but its write had not begun when its maximum age ran out | no |
| `cancelled` (`reason: "power_off"`, `outcome: "not_sent"`) | a PowerOff took over before it was sent (still queued, or taken from the queue and not yet written) | no |
| `cancelled` (`outcome: "not_sent"`) | the hold was released before its press went out | no |
| `hub_disconnected` (`outcome: "not_sent"`) | still queued when the connection dropped | no |
| `hold_not_active`, `hold_id_reused` | hold bookkeeping | no |
| `engine_error` (`engineCode`, `engineMessage`, `needsPairing?`), `restricted` (568) | the hub answered and refused ("Engine refusals") | yes, refused |
| `timeout` (`outcome: "unknown"`) | no answer in time | yes, **may have run** |
| `hub_disconnected` (`outcome: "unknown"`) | connection lost while waiting for the answer, or while the write was under way (write timeout or close mid-write) | yes, **may have run** |

A `timeout` never means "not executed", and the gateway never retries a
command, a power or toggle command, or an activity start by itself.

**What a success means.** A `command.send` result and a confirmed
`hold.start` mean the hub's engine accepted the command: not that a network
TV received it or acted on it. An `activity.start` result means the engine
took the start on; what is running is what the state digests report
("Activity switches"). The web app's status line says "sent", as it does
on the hub.

## Engine refusals

The gateway's evidence is the engine's HBus reply (`code`, `msg`,
`data`), not `codex_webui`'s HTTP `/api/ir-send` answer; there is no second
send path and no proxy to that API. `engine_error` always carries the
engine's `engineCode` and printable `engineMessage` (200 characters at
most); nothing else of the reply passes. `problems.py` adds `needsPairing`
`{"deviceId", "kind", "reason"}` only on the evidence upstream PR #290
(`feature/device-pairing`, inspected at
`5150012466ba39743d2662d48ea82450adc63579`, `codex_webui.c`
`write_send_problem`) reads from the same reply:

| Engine answer | `needsPairing` |
| --- | --- |
| `506` (Bluetooth connection timeout) | `{"kind": "bluetooth", "reason": "bt-not-connected"}` |
| `403` whose message contains `Reauthentication` (an IP device registered with a PIN, such as a Sony TV, no longer accepts the hub) | `{"kind": "ip-register", "reason": "ip-reauth"}` |
| any other `403`, any other code, a timeout, a lost connection | none |

`deviceId` is the engine's `data.deviceId` when that is a plain ID, else
the device the tap or hold was for; an activity start has only the
engine's. It is sent with taps, the first press of a hold and activity
starts. No PIN, cookie or credential is read or passed. The gateway keeps
no pairing state and offers no pairing: that stays in the hub's own web
app (and PR #290's pairing flows, `GET /api/pairing` and registration
writes are not used). The web app's status line and snackbar say what the
engine said ("Browser UI"); a later send shows its own result and claims
nothing about the device's pairing.

Close codes: 1008 Origin/Host refused, 1009 message too big, 1013 slow
client (its queue of 64 events overflowed) or too many clients (32),
1001 gateway shutting down.

## Command admission

One hub connection does not by itself bound how many commands reach the
hub, or how fast. Every control command of every browser (a tap, a hold's
press, an activity start) passes one central gate (`admission.py`):

| Limit | Default | Setting | Over it |
| --- | --- | --- | --- |
| Rate per browser | 8/s, burst 8 | `CONTROL_RATE_PER_CLIENT`, `CONTROL_BURST_PER_CLIENT` | `rate_limited`, `scope: "client"` |
| Rate, all browsers | 12/s, burst 16 | `CONTROL_RATE_GLOBAL`, `CONTROL_BURST_GLOBAL` | `rate_limited`, `scope: "global"` |
| Waiting to be sent, all browsers | 4 | `CONTROL_QUEUE_MAX` | `busy`, `reason: "queue_full"` |
| Queued or awaiting the hub, per browser | 4 | — | `busy`, `reason: "client_limit"` |
| Taps sent and awaiting the reply | 2 | `CONTROL_MAX_OPEN` | the next waits its turn |
| Maximum age before the write begins, taps and hold starts | 250 ms | `CONTROL_MAX_AGE_MS` | `expired` |
| Maximum age before the write begins, activity starts (PowerOff too) | 3 s | — | `expired` |

The rates are a pace a person reaches when tapping fast, chosen so that a
human passes and a flood doesn't. They are **not** a measured limit of
the hub, and nothing here claims that any rate is safe for it; measure
on the hardware before raising them. They cover traffic through this
gateway only: other clients connected to the hub directly (the hub's own
web app, the remote, the apps) are outside its reach.

- **Order.** Accepted commands are sent one after another in the order
  they were accepted, across all browsers. Taps are never merged or
  dropped for looking alike: digits, toggles and navigation each go out
  exactly as sent.
- **No silent loss, no trailing backlog.** Every refused command gets an
  explicit answer. A command that waited past its maximum age is refused
  as `expired` and never sent, not even when capacity frees up later, so
  a slow or silent hub can't make the gateway play key presses late. The
  maximum age is no delay: with a free slot a command is sent at once.
- **One deadline, end to end.** The deadline is set once, from the
  monotonic loop clock, when the command is accepted, and never reset.
  It covers the whole way to the socket: the queue, the release of a
  previous hold (release before the new command), the hold lock and the
  hub connection's write lock. Each of these waits ends at the deadline,
  a per-command timer answers `expired` the moment it passes wherever the
  command waits, and `Admission.begin_write` checks it once more,
  synchronously, immediately before the write begins. The deadline is
  for the start of the write; it says nothing about when the hub receives
  or runs the command. Once the write has begun, a write timeout or a
  connection closing mid-write is reported as `outcome: "unknown"`,
  never as "not sent". Hold releases and heartbeats carry no deadline
  and keep their priority; PowerOff keeps its 3 s and its abort priority.
  With a silent hub, at most `CONTROL_MAX_OPEN` taps are outstanding and
  the rest expire.
- **No replay.** A sent command is never sent again (not after a
  timeout, not after a reconnect). When the connection drops, everything
  still queued is refused (`hub_disconnected`, `outcome: "not_sent"`).
  A browser that disconnects takes its unsent commands with it.
- **Outside the queue.** `hold.release`, a hold's end (lease, cap,
  disconnect, superseding) and shutdown never wait in this queue or use
  its rates, and the release uses the priority reserve on the hub
  connection (above). Heartbeats are paced by the gateway (below).
  `hold.renew` has its own per-browser rate (20/s, burst 10; 5/s needed)
  and never reaches the hub.
- **Hold start.** A hold's press is a user action: it takes a place in
  the queue and a token like a tap. A `hold.release` that arrives while
  the start is still queued cancels it (`cancelled`, nothing sent).

### Activity switches

At most one activity switch runs at a time:

- While a start sent through the gateway is unconfirmed, another
  `activity.start` is refused with `busy` (`reason: "activity_switching"`,
  `targetId`); the same target again is `already_in_progress`. While the
  hub itself reports `starting`/`stopping` (someone used the remote), a
  start is refused with `busy` (`reason: "hub_switching"`).
- The engine's reply (ACK) means the start was **accepted, not finished**.
  The switch is then followed in the state digests and ends as
  `confirmed` (the state reached the target: `on` for an activity, `off`
  for PowerOff), `different` (after the ACK the hub settled on another
  state for `transition_settle`, 3 s), `unconfirmed` (no confirmation
  within 60 s, the start request timed out, or the connection dropped),
  `refused` (engine error or restriction), `not_sent` or `superseded`.
  `state.transition` shows the running switch and the last outcome.
- **PowerOff (`-1`) has abort priority.** It is accepted during a switch
  (ours or the hub's), skips the queue and its rate and room limits,
  ends a running hold first (release before PowerOff), refuses every
  queued, unsent command with `cancelled` (`reason: "power_off"`), including
  one the dispatcher has already taken from the queue but not begun to
  write (it can't slip out after the PowerOff), and
  takes over the tracked switch (which ends as `superseded`). It is sent
  once. Whether the engine cuts a running start short is the engine's
  business; the gateway only reports what the state then shows. A second
  PowerOff while one is pending is `already_in_progress`; an activity
  start during a PowerOff is `busy`.

## Press and hold

The engine command is `harmony.engine?holdaction` with
`action = {"type":"IRCommand","deviceId","command"}` as a JSON string and
`status` `press` → `hold` … → `release` (a tap is one `pressrelease`). The
timings come from `codex_webui.c` `hold_run()`:

- `press`, then wait up to 150 ms for an engine refusal; the ack says
  `confirmed: true` if the press reply came, `false` if it is still
  outstanding (the hold runs; a late refusal ends it).
- first `hold` heartbeat 380 ms after the press, then every 200 ms, paced
  from the actual send time: overdue heartbeats are replaced by one, so a
  stalled loop never sends a burst (the hardware stops repeating after
  500 ms without one). While 2 heartbeats are unanswered the next is
  skipped. Heartbeats come from the gateway's own clock, never from the
  browser's renewals: they neither use the tap rate nor can a browser
  speed them up, and one hold at a time with its 30 s cap bounds them.
- the browser renews a lease (`hold.renew`) at least every 200 ms; the
  lease is 700 ms. A browser that goes silent but keeps its socket open
  (half-open, backgrounded tab) loses the hold when the lease runs out.
- hard cap 30 s; the release goes out no earlier than 170 ms after the press.

A hold ends, and its `release` is sent over the same connection, on
`hold.release`, browser disconnect, lease expiry, max duration, an engine
refusal of a heartbeat, a new hold or command from any browser
(`superseded`; the release goes out before the new press), or shutdown.
If the hub connection itself dropped, there is nothing to release on: the
hold ends with `hub_disconnected` and is **not** resumed after the
reconnect; a renewal of it gets `hold_not_active`.

**Tap or hold in the browser** (`js/views/key-repeat.js`, `js/api.js`).
The web app starts a repeat key's gesture (volume, channel, D-pad) on its
pointerdown, before it can know whether the key will be tapped or held.
The gateway UI therefore never starts a hold for a tap:

1. At the pointerdown, the gesture sends **one discrete `command.send`**
   (one `pressrelease`, `count` 1), at once.
2. 380 ms after the pointerdown (measured from the gesture, not from the
   tap's answer), a key that is still held and whose tap succeeded is
   **promoted once** with `hold.start`. That hold's press is the first
   intentional repeat; no further tap is sent. If the tap is still
   unanswered then, nothing more is sent; its later success promotes the
   gesture only if the same key is still held at that moment.
3. After the promotion the hold runs as above (renewals, gateway-paced
   heartbeats). Letting go sends `hold.release` at once, also while
   `hold.start` is unanswered.

Letting go before the promotion sends nothing more. A refused tap or one
with an unknown outcome, letting go, sliding off, a view change, a hidden
or closed page, a catalog change or a lost connection end the gesture,
stop its timers and keep it from being promoted later; nothing is
replayed. Commands the catalog marks not holdable, and keys with a
long-press action of their own, stay one-shot. Quick taps are never
merged: each is its own `command.send`. The 380 ms tells a tap from a
hold in the page; it is not `hold_min_press` (170 ms), which only keeps a
real hold's release from following its press too closely, and is
unchanged.

Arbitration is global: at most one hold runs at a time, across all
browsers. A hold belongs to one browser and one `holdId`; another
browser's `hold.release` or `hold.renew` with that ID gets
`hold_not_active`. `holdId`s cannot be reused (the last 64 per browser
are remembered), so a late `hold.release` of an old interaction can never
stop a newer hold. A `hold.release` that arrives before the press went
out cancels it: nothing is sent. There is no repeat backlog and no
one-shot command is ever held.

## Security

- **No login, no authentication.** The gateway adds no login UI; whoever
  can reach it can control the hub, as with the hub's own web app. Put it
  behind the existing Caddy and whatever access control that has; keep
  `LISTEN_HOST=127.0.0.1` (the default) or a private network.
- **Origin check (CSRF for WebSockets, not authentication).** `/ws` accepts
  an `Origin` that equals one of `PUBLIC_ORIGIN` (the HTTPS origin Caddy
  serves, e.g. `https://remote.example.test`), or that is same-origin with
  the request's `Host` when that host is an allowed one. A missing Origin
  is refused.
- **Host check (DNS rebinding).** Every HTTP and WebSocket request needs a
  `Host` that is an IP literal, `localhost`, a `PUBLIC_ORIGIN` host or in
  `ALLOWED_HOSTS`; otherwise 421 (HTTP) or a refused handshake.
- **Forwarded headers are ignored.** `X-Forwarded-*` and `Forwarded` play
  no part (uvicorn runs with `proxy_headers=False`). Caddy must pass the
  original `Host` (its default) so the Origin and Host agree.
- **Credentials.** `HUB_HTTP_USER` with `HUB_HTTP_PASSWORD` or
  `HUB_HTTP_PASSWORD_FILE` are only sent to the hub's 8080 API. They never
  appear in `repr(settings)`, logs, HTTP answers or browser messages;
  errors name the setting, never the value.
- **Root hosting only.** The gateway is served at the root of its own
  origin (custom host names are fine); hosting under a sub-path is not
  supported.

## Activity icons

An activity's own icon (upstream PR #237, `feat/remote-user-images` by
MirsadOne, open, inspected at `1960b2b9f3a9e7a694299e965340c8b783657e1d`;
`docs/REMOTE_IMAGES.md` and `docs/API.md` "Remote images" there) is shown
in the web app's activity tiles. The hub is the one source: the gateway
keeps no icon registry and edits nothing.

- **Contract.** An activity's `ImageKey` `Activity/<name>.png`, `<name>`
  1–96 of `[A-Za-z0-9_-]`; `<name>_small` is the remote's thumbnail. A
  hub with the feature lists `remote-images` in `GET /api/version`
  `features` and serves a stored PNG at `GET
  /api/remote-images/image?name=<name>` (`404` when it doesn't hold it).
  Storing icons (the activity editor's `POST /api/activity-icon` with its
  next save, or the desktop app's Logitech sync, `POST
  /api/remote-images`) moves the state digest's `contentVersion`.
- **Catalog.** `activities[].image` is the checked name, or `null` for any
  other `ImageKey` (a URL, a path, a thumbnail name). Nothing else of the
  key or the hub's `BaseImageUri` is passed.
- **Route.** `GET /activity-images/<version>/<name>.png` serves only a
  name in the current catalog and only the current version; anything
  else, and every failure, is a plain `404` with `no-store`. The hub is
  asked only at its own documented route on the configured host and
  port, with the configured credentials, without following redirects.
- **Checks.** `200`, `Content-Type: image/png`, at most 512 KB counted while
  it arrives (the hub's own limit), a complete PNG (signature, every chunk's
  length and CRC, `IHDR` first, `IEND` last, nothing after it), at most
  512×512. An HTML login page, a truncated or corrupt file is never
  served. One request, the version check included, has a 5 s deadline.
- **Sharing and bounds.** Requests for one image join one fetch; one
  download runs at a time (`image_downloads`); the cache keeps at most 64
  images and 4 MB; missing or refused images are remembered (at most 256)
  and asked again after 30 s, doubling to 15 min, or at once when the
  generation moves. A tile redrawn by a view comes from the browser's
  cache; nothing is fetched on navigation.
- **Support** is learned from `features`, once per hub connection, when an
  icon is first asked for. `unsupported` (no feature, or no `/api/version`:
  older hub software), `auth_failed` (the hub refused the sign-in) and
  `unreachable` (its web API didn't answer) are told apart and shown in
  `state.images.status`; the gateway asks the hub again after 10 min, or
  after 5 s doubling to 2 min, by itself. A missing image is just missing:
  it says nothing about the feature. None of this touches the control
  path or the hub's `connection` state. A container can't add the feature
  to an older hub: such a hub keeps the symbols.
- **Generations.** `version` is `<gateway start>-<n>`. It moves when
  `contentVersion` moves (the same name can now have content), on every
  new hub connection (nothing learned before is trusted), and differs per
  gateway start. The cache and the memory of missing images are cleared
  with it; a fetch still running for an old version is handed to whoever
  asked and not kept. The new version reaches every browser in the next
  `state` event, with no configuration reload of its own (an icon change
  from the editor also moves `configVersion`, so its new `ImageKey` comes
  with the reloaded catalog as usual).
- **Browser.** `js/gateway/images.js` lays the image over the web app's
  own tile (`iconTile`: same size, rounding and symbol) in the Remote
  tab's cards, the activity switcher, and the Activities list and running
  card, as PR #237 does; the symbol shows while it loads and stays when it
  can't. Views draw at once; when the version moves, only the image's
  `src` changes (no view is rebuilt, a held key isn't touched). A URL that
  failed isn't asked for again until the version or the status changes.
- **Not here.** Setting, uploading or syncing icons stays in the hub's web
  app and the desktop app. Favorite channel logos (PR #240) aren't shown;
  the cache takes names only from the catalog's activities, so no other
  resource name can be asked for.

## Home Assistant state

A Home Assistant device's live state (power, source, volume, the theater
ports) is pushed to the hub by the Melodious integration and kept there
in memory (`docs/API.md`, "Home Assistant device state";
`render_ha_state_get_json()`).
The hub's web app polls it every 3 s; the gateway reads it for its
browsers, so the device page shows the same state instead of "State
unknown". Nothing is written: the gateway never pushes state or talks to
Home Assistant.

- **Reading.** `GET /api/ha-state?since=<version>` on the configured
  host and port, with the configured credentials, every 3 s with a 5 s
  deadline and a 96 KiB cap. One read serves every browser, and nothing is
  read while no browser is connected or the catalog has no Home Assistant
  device with a `{d}` token. The state in `activity-config`'s `haState`
  is shown at once when a catalog loads.
- **What passes.** Only the fields the web app shows: `available`,
  `power`, `source`, `volume`, `muted`, `playing`, `activity`, `theater`
  (`ports`, `active_input`, `sound`, each field checked and bounded) and
  `theater_links`, at most 64 states. The key becomes `device:<hub device
  ID>` (one state per hub device using the entity), so no entity name
  reaches a browser; a state for no hub device is dropped unless it links
  hub devices (`key: null`). Anything else the hub stores is left out.
- **Staleness.** A state is `stale` when the hub says so (no push from
  Home Assistant for 90 s), when the last read failed, or when the last
  good read is older than three intervals. While the gateway connection
  isn't live the browser shows every state as stale. A stale state shows
  as "State unknown", as in the hub's web app; it is never shown as current.
- **Support.** `404` (older hub software) is `unsupported`, asked again
  after 10 min; a refused sign-in is `auth_failed`, a missing hub
  `unreachable`, an answer that isn't the hub's JSON `invalid`, each asked
  again after 5 s doubling to 2 min. A new hub connection asks again at
  once (the hub may have been updated). The status is
  `state.haState.status`; none of this touches the control path or
  readiness.
- **Browser.** `js/state.js` keeps the envelope from the hello and the
  `haState` events, and gives each Home Assistant device `haKey:
  "device:<id>"`, so the web app's own `describeHaDeviceState` and theater
  views show it unchanged. Every browser is sent the same envelope; a new
  browser first brings the others up to date, so a change is never
  compared with a baseline only one of them has.

## Browser UI

`/` serves the original Melodious web app (`tools/webui-sim/public/`, the
hub UI's canonical source) with its files byte for byte, and the
gateway's own versions of four modules at the same paths (`js/app.js`,
`js/api.js`, `js/state.js`, `js/views/key-repeat.js`) plus `js/gateway/*`
and `css/gateway.css` from `web-gateway/ui/` (`ui/assets.json` lists every
file; `webui.py` checks the module graph and refuses dynamic or external
imports). `index.html` is derived from the canonical page. Each file has
an explicit route; nothing else is read from disk. `WEB_UI=off` serves no
UI; a staged copy (`python -m melodious_gateway.webui stage DIR`, checked
against its `SHA256SUMS`) can be served with `WEB_UI_DIR`.

- One shared model (`js/state.js`) and one gateway WebSocket per page;
  views read the model, so a change made elsewhere is on screen the moment
  a view is shown, with no request.
- Setup that needs the hub's own API (learning, importing, editing,
  pairing, network and Bluetooth settings) is disabled with the web app's
  own disabled styles, or leads to an honest "Not available through the
  web gateway" page.
- Adapters for the hub version of the web app: `state.js` builds its
  devices as the hub version does (Home Assistant by its tag or
  manufacturer, `isNetwork` for a stock IP device, no `transport`) and
  keeps the hub's mask in `transportBits`; `js/gateway/badges.js` gives a
  stock IP device the existing "Network" badge (`badge-network`), as PR
  #286 does.
- The gateway's DOM adapters (`js/gateway/guard.js`, `images.js`,
  `badges.js`) watch the page with a MutationObserver and change the
  views' markup in the same task, before it is painted. A mutation is
  handled where it happened: only the added elements (and, for an icon
  tile or a device row, the activity or row they belong to) are looked
  at, so a view change costs what that view drew, not a pass over every
  view in the page. A change of the icons themselves (the image
  generation or status, a state event) still updates every tile.
- Refusals are worded in `js/api.js` (`describeGatewayError`): the engine's
  message and code, PR #290's plainer sentences for engine codes 560 and
  566, a pairing hint that points to the hub's own web app (there is no
  "Pair now" button: the gateway has no pairing page), "may have been
  sent" for an unknown outcome. The refusal reaches the views without
  `engineCode` and `needsPairing`, which the hub version's views (upstream
  #315, `send-problem-model.js`) read as the hub's HTTP send-failure
  contract, so this wording is what they show and no pairing banner is
  raised. Upstream #315's pairing controls ("Pair again…", "Pair…", a
  banner's "Pair now") are disabled like the other setup controls, and its
  pairing calls (`getPairing`, `startPairing`, …) are refused by `api.js`.
- Requests waiting for their ack are bounded per class in the page
  (`js/gateway/client.js`), never queued and never retried: taps, hold
  starts and activity starts share the gateway's `maxInflight` (a waiting
  PowerOff counts there too, as on the gateway); PowerOff
  (`activity.start` with `-1`) has one reserved slot of its own, so it
  still goes out when ordinary commands fill `maxInflight` (a second one
  while it waits is refused locally as `already_in_progress`, reason
  `power_off_pending`, not sent); `hold.release` has its own bound (16),
  apart from renewals and reads (32). An unanswered request keeps its
  "may have been sent" outcome.
- Reachable is not current: `state.js` keeps `hubConnected` (the socket is
  live and the gateway is connected to the hub) apart from `stateFresh`
  (the hub reported its state on that connection: `activity.fresh`).
  `reachable`, which the views read, needs both. Until the report arrives,
  in a `state` event or in a `hello`, the last known activity stays on
  screen (never replaced by an invented "off"), `confirmedId` is empty,
  the views' "Couldn't read what's on" note gives the reason
  (`state_syncing`) and the web app's banner says "Waiting for your hub's
  current state…". PowerOff and releases are not held back meanwhile.
- A `hello` is the complete snapshot: one without a catalog retires the
  catalog the page had (command lookups, icon names, derived lists, the
  configuration the views draw from); the views show their loading page,
  or the web app's error page if the gateway reports a load error, until
  that gateway's own catalog arrives. A held key is let go with it; no
  request is replayed.

## Open upstream PRs (2026-12-05)

Nine PRs were open: #309, #290, #286, #284, #283, #281, #240, #237, #205.
Only these are reflected here, each as described above: #286 (transports),
#290 (engine refusals; its pairing flows are not), #237 (activity icons).
Bounded decisions for the others:

- **#240 (favorites).** Favorites belong to the channel-changing device and
  are shared by its activities; their logos use the same remote-image
  store and `contentVersion`. The icon cache would take logo names from
  the catalog the same way; today it accepts activity icons only. Tuning
  is not built: before it is, the engine's own channel change has to be
  inspected instead of queuing digits one by one through the bounded tap
  queue, and a save by another client must reach every open page live
  (PR #240 notes a page left open doesn't see it).
- **#283 (`/api/config-ready`)** gates resource import and restore. It is
  not a condition for sending commands and is never polled; the gateway
  has no restore flow.
- **#205 (webOS frame, standby and wake fixes)** is hub-side service work.
  The gateway can't repair that service, and neither a live session nor an
  engine ACK tells it that a TV is on.
- **#309** fixes generated device-mode maps for screen remotes on the
  hub. The gateway's command path doesn't depend on it.
- **#281** (Gentoo packaging) and **#284** (test-harness backup location)
  ask nothing of the gateway.

## Python version

The gateway supports Python 3.15.x only (`requires-python = ">=3.15,<3.16"`;
`python -m melodious_gateway` refuses any other version), and only the gateway: the rest of
the repository keeps its Python 3.10 floor (`tools/ci/check_python_floor.py`
is unchanged and does not include `web-gateway/`). The gateway has its own
CI job on Python 3.15.
