# Local Control API

`codex_webui` serves the web UI and its API on one port (8080). The route
table comes from `handle_client()` in `payload/source/codex_webui.c`; each
route below names the handler that implements it.

HTTP Basic authentication is optional. When enabled from the System view,
the same global check protects every page, API route and export; otherwise
the interface is open on the local network (`handle_client()`,
`webui_auth_ok()`).

Most write endpoints accept `application/x-www-form-urlencoded` bodies.
The transactional activity save endpoint and the catalog import accept
`application/json`. JSON responses use `ok: true` on success and
`ok: false` with `error` on failure. Request bodies are limited to
1 MiB (`MAX_REQUEST_BODY`); an oversized body gets
`413 Payload Too Large`. The one exception is `POST /api/import`, which takes
a backup as a raw JSON body of up to 2 MiB (`MAX_IMPORT_BODY`; see
[Backup bundle](#backup-bundle-and-restore)).

## Pages and assets

| Method | Path | Handler | Response |
| --- | --- | --- | --- |
| GET | `/`, `/index.html` | `render_harmony_shell()` | The web UI shell (HTML). |
| GET | `/assets/harmony-shell.css`, `/assets/harmony-shell.js` | `send_embedded_asset()` | Embedded shell assets. |
| GET | `/assets/activity-ui.css`, `/assets/activity-ui.js` | `send_embedded_asset()` | The legacy form-result page's activity panel (`html_legacy.c`). The web UI's advanced editor is inside `harmony-shell.js`. |

An unmatched route gets `404 Not Found`.

## Activities

Load the native activity, remote-button-map, activity-function-map and
device resources plus a conflict revision (`render_activity_config_json()`):

```text
GET /api/activity-config
```

Returns `200` with `revision`, `activityList`, `mapList`, `functionList`,
`deviceList`, `haStateVersion` and `haState` (`version`, `stale`, `states`).
A resource file that cannot be read gives `503`.

A hub that was never set up has none of these resources. On such a hub the
`codexactivity` plugin creates `ProtocolList`, `DeviceList`, `ActivityList`,
`FunctionList` and `MapList` when it starts, each as its empty list
(`{"Protocols":[]}`, `{"DevicesWithFeatures":[]}`, `{"Activities":[]}`,
`{"FunctionMaps":[]}`, `{"ButtonMaps":[]}`), through the firmware's resource
manager so each gets its index entry. It writes only when every one of the
five is absent or already empty, in local mode (cloud blocker on) and with no
sync running: a hub with any setup is left as it is, and a resource that
exists is never rewritten. It then sends `config_new` with `"all"`, so the
firmware initializes its account by loading all five lists; if that load does
not succeed, later reloads in the same boot keep requesting `"all"`.

Read or start the current activity (`render_activity_state_json()`,
`render_activity_run_json()`):

```powershell
Invoke-RestMethod "http://<hub-ip>:8080/api/activity-state"

Invoke-RestMethod "http://<hub-ip>:8080/api/activity-run" -Method Post -Body @{
  activityId = "<activity-id>"
}
```

`/api/activity-run` takes the form field `activityId`. Use `-1` as the
activity ID to run `PowerOff`. An invalid ID gives `400`; an engine failure
gives `502`, with the engine's code and, when pairing a device again is the
fix, the device (see [Send failures](#send-failures)). A start the hub
refuses because of the activity's
[time restrictions](#activity-time-restrictions) gives `409` with
`"ok": false, "restricted": true`, an `error` text, and the engine's own
answer (code `568`) in `reply`.

Save the three activity resources as one transaction
(`render_activity_save_json()`):

```json
{
  "baseRevision": "01234567-89abcdef-fedcba98",
  "syncRemote": true,
  "activityList": {"Activities": []},
  "mapList": {"ButtonMaps": [], "FunctionMaps": null},
  "functionList": {"FunctionMaps": []}
}
```

```text
POST /api/activity-save
Content-Type: application/json
```

`baseRevision` must match the value returned by `/api/activity-config`. A
stale editor receives `409 Conflict`, preventing another local editor from
being overwritten. A body missing any of the three resources, or a resource
that fails validation, gives `400`; unreadable stored resources give `503`.
If the plugin hasn't answered within 120 s, the reply is `504` with
`"pending": true`: the save may still land, so nothing is rolled back.
Reload `/api/activity-config` a minute later to see whether it did.

The web server is up about 20 s into a boot and the plugin about a minute
after it. Until the plugin is up, this route, `/api/activity-sync` and
every other request that needs the plugin answer `503` within a second,
before anything is staged:

```json
{"ok":false,"saved":false,"localOnly":true,"starting":true,"retryAfter":45,
 "error":"The hub is still starting. Try again in 45 seconds."}
```

The `Retry-After` header carries the same number. The server reads the
plugin's own heartbeat for this (`/var/volatile/codex-config-ready.json`,
rewritten about every 2 s and stamped with the boot uptime; the file `GET
/api/config-ready` reports from). No heartbeat in the first 300 s of a boot
is `"starting": true`. No heartbeat after that, or one that has not moved
for 150 s, is `"starting": false` with `"retryAfter": 60` and an `error`
that says to restart the hub: the plugin never came up, or it stopped.
Before writing, the Hub snapshots all resource files (see Backup retention).
The endpoint compares parsed JSON rather than serialized bytes, so
whitespace, object-key order, escaped characters and equivalent number
formatting do not turn an unchanged browser payload into a resource write.
Changed data is passed over a root-only volatile file channel to
`codexactivity.lua`. That plugin refuses every write unless
`/data/codex/cloud_blocker.conf` is exactly enabled.

The plugin calls the firmware resource manager's local `saveResource`
method directly. It does not call the resource proxy, create an offline
request, invoke the firmware sync task, or contact an account service. It
writes and verifies all three resources, reloads `ActivityList`,
`FunctionList` and `MapList` in the local activity engine, increments the
local configuration digest, and notifies connected local clients. All three
resource etags are refreshed for every transaction so role, hard-button and
control-group-only edits all create a new paired-remote configuration
revision.

When the paired handset later performs its own synchronization, the guarded
network-service layer serves `proxy.resource?get` from the Hub's local
resource manager, acknowledges `proxy.resource?put` without changing
Hub-owned files or creating a cloud queue entry, and answers `setup.sync*`
locally. A separate egress guard removes the WAN default route while
preserving LAN and multicast routes. This prevents firmware conflict
reconciliation from downloading an older Logitech ActivityList, MapList
and FunctionList over the local edits. Without a default route the stock
`netmonitor` can't find the gateway to ping, so the guard also does its
job: on Wi-Fi, once the saved gateway has answered a ping, five missed
pings in a row make it run `wpa_cli reassociate`.

If any resource write, read-back, engine reload or digest update fails, the
plugin restores all three previous resources and their metadata. The web
endpoint performs a second semantic read-back and requests another local
compensation if needed. Successful responses include `activityChanged`,
`mapChanged`, `functionChanged`, `localOnly: true` and `remoteRefreshed`.

### Activity time restrictions

Times when an activity can't be started. They are kept in
`/data/codex/activity-restrictions.json`, and `netservicestarter.lua`
refuses a start inside one of an activity's times, whatever sent it (the
paired remote, the Touch, this API, MQTT, the apps). An activity that is
already on when a time begins keeps running, PowerOff is never refused,
and nothing is refused while the hub's clock or time zone is unknown. A
refused start answers with engine code `568`, which `/api/activity-run`
turns into `409` with `"restricted": true`.

```powershell
Invoke-RestMethod "http://<hub-ip>:8080/api/activity-restrictions"
```

```json
{
  "ok": true,
  "activities": {
    "32923238": [
      { "days": ["sat", "sun"], "start": "06:00", "end": "09:00" },
      { "days": ["fri"], "start": "22:00", "end": "02:00" }
    ]
  }
}
```

`POST /api/activity-restrictions` replaces one activity's times and answers
with every activity's restrictions in the same shape:

```powershell
Invoke-RestMethod "http://<hub-ip>:8080/api/activity-restrictions" -Method Post `
  -ContentType "application/json" `
  -Body '{"activityId":"32923238","windows":[{"days":["sat","sun"],"start":"06:00","end":"09:00"}]}'
```

- `days`: any of `mon` `tue` `wed` `thu` `fri` `sat` `sun`, at least one.
- `start`, `end`: `HH:MM` in the hub's time zone. `end` is exclusive and
  may be `24:00`; an `end` before `start` runs past midnight and belongs to
  the day it starts. `start` and `end` can't be equal.
- Up to 8 times per activity and 64 activities. An empty `windows` list
  lifts the activity's restrictions; with none left the file is removed.
- The activity id is digits (PowerOff, `-1`, can't be restricted).
- Like the radio routes, the POST takes only `application/json`, and a
  browser `Origin`, when sent, must be the hub itself (else `403`). A bad
  request answers `400` with an `error` naming the time that is wrong, and
  leaves the file alone. The file is always rewritten from the checked
  values, never stored as sent.

### Activity map identity rules

Harmony stores one `ActivityButtonMap` for every activity on every
compatible paired-remote surface. The map's `ActivityId-` and the numeric
suffix of `ButtonMapIdentifier` must identify the same activity. Deleting
an activity must delete all of its activity maps.

This deployment is strictly offline: Logitech cloud is blocked and no
server or cloud allocator ever assigns identities. The offline
implementation must allocate persistent map and button identities itself,
locally, at creation time.

Genuine Logitech configs set a positive `ButtonMapId-` on every map and a
positive unique `ButtonId` plus `ButtonState: 1` on every button. Omitting
those or writing zeros breaks the paired physical remote (hub firmware
does not read `ButtonId` / `ButtonMapId-` / `ButtonState`, but the remote's
separate firmware does).

**Allocate locally (offline only):**

- Map IDs and button IDs use two disjoint bands. Genuine map IDs occupy
  40,550,459 to 52,944,089; genuine button IDs occupy 1,357,129,005 to
  1,878,029,713. Allocate new map IDs above 52944089 and new button IDs
  above 1878029713 so a value Logitech once issued is never reused.
  Signed-int32 ceiling is 2147483000.
- Build the ID pool by scanning all four resources: `activityList`,
  `mapList`, `functionList`, and `deviceList` (`deviceList` holds 168
  `Id-` values spanning 1,933,417 to 81,897,247).
- Only these keys are identities to allocate: `Id`, `Id-`, `ButtonId`,
  `ButtonMapId`, `ButtonMapId-`.
- These keys are foreign-key references and must never be allocated or
  rewritten: `FunctionId-`, `DeviceId-`, `ActivityId-`, `RemoteId-`,
  `SurfaceId-`, `ButtonMapSurfaceId-`, `AccountId-`, `ParentDevice-`,
  `GlobalDeviceVersionId-`, `ContentProfileKey`, `ProtocolId`.
- Allocation is idempotent: allocate only when a value is absent, null,
  non-integer, or `<= 0`; never renumber a valid positive ID; a second pass
  changes nothing.
- Set every button's `ButtonState` to `1`. Use `Sequences: []`, not `null`.
  Never invent `SequenceId` / `SequenceId-` (absent from all real configs).
- Nested action `Id` stays `0` for `ButtonCommandAction` and
  `ButtonActivityAction` (genuine configs keep all of these at 0). A nonzero
  `ButtonClientAction.Id` must be preserved, never zeroed.
- Retain the remote and surface references.
- Use the new activity ID in `ActivityId-` and `ButtonMapIdentifier`.
- An `ActivityButtonMap` must contain **only** buttons that carry an action.
  Never persist a button whose `ButtonAction`, `ButtonLongPressAction` and
  `ButtonDoublePressAction` are all null, and never pad a map to a fixed
  size. Genuine Logitech configs contain zero action-less buttons in all 19
  maps, and their activity map button counts vary (15 to 54) because
  Logitech includes only the buttons an activity can actually drive; a
  two-device activity legitimately has 15 buttons rather than a padded 36.

  This is not cosmetic. The hub tolerates action-less buttons and silently
  drops them (`getButtonMaps` only registers a button when its parsed
  action list is non-empty), so every hub-side check passes. The paired
  physical remote does not: starting an activity whose maps contain an
  action-less button makes the remote flash "starting activity", return to
  its home screen, and stop responding to every button until it is
  power-cycled. Verified on hardware — pruning the action-less buttons from
  two affected activities restored full remote control immediately.

  Pruning is scoped to activity maps. `RootButtonMap` legitimately ships
  action-less shortcut buttons, and activity selection and power-off work
  through it, so it is neither pruned nor rejected.

Firmware identity keys (from `harmony-userconfigreader.decompiled.lua`):
maps are keyed by the string `ButtonMapIdentifier` (lines 11574/11578/11585);
buttons are keyed by the string `ButtonKey` (line 11602); any button with no
parsed action is dropped (line 11629). `ButtonId`, `ButtonMapId-`, and
`ButtonState` are read by zero hub firmware modules. Genuine parity still
matters because the physical remote runs separate, undecompiled firmware
that fails without them.

The editor reloads after every save. On load it also repairs the
recoverable split state left by older builds: orphaned activity maps are
removed and missing per-surface maps are recreated with locally allocated
positive identities, then presented as an unsaved repair for review.

Every activity must also have exactly one `ActivityFunctionMap` in
`FunctionList.json`. These maps produce the command/control groups returned
by `harmony.engine?config`; a button map alone can make an activity appear
while leaving it with no generated controls. The editor removes orphaned
function maps, creates a missing one from current device roles, and exposes
the selected activity's full FunctionMap under **Advanced JSON**. The
Hub-side writer rejects orphaned activities, deleted device references,
duplicate activity function maps, or a missing function map before writing
anything.

`syncRemote: true` is retained for API compatibility, but it never selects
a network path. It forces a local etag/configuration-digest refresh even
when the resource bodies are unchanged. Refresh the currently stored
configuration without an edit using (`render_activity_sync_json()`):

```text
POST /api/activity-sync
```

This endpoint is also strictly local. It returns `syncQueued: false` and
`synced: false`; `remoteRefreshed: true` means the Hub published a new
local configuration revision for paired remotes. The deployed writer
publishes that revision as soon as the resources are saved and reloaded; it
does not wait for the activity-execution task to finish rebuilding, so a
paired remote can see the new revision slightly before the activity engine
is ready. Unreadable or invalid stored resources give `503`.

Save one device's settings (`render_device_settings_json()`):

```text
POST /api/device-settings
Content-Type: application/json
```

The body carries a numeric `deviceId` and a `settings` object (at most
16 KiB). The settings go to the offline writer as a
`CommitDeviceSettings` operation after a resource backup.

`settings.irOutput` is optional and picks which IR emitter sends the
device's commands, stored as the stock `Device.ControlPort`:

| `irOutput` | Emitter |
| --- | --- |
| `7` | All Hub outputs: built-in emitters and both external mini-blasters (not the remote) |
| `0` | The paired remote's IR blaster |
| `1` | The Hub's built-in emitters |
| `2` | External mini-blaster 1 |
| `4` | External mini-blaster 2 |

Any other value, or `irOutput` on a device without the IR bit (1) in its
`Transport` bitmask, is refused. A missing `Transport` counts as IR; a Sony
TV's 65 (IP with an IR fallback) has the bit, a Roku's 64 does not. When it is absent the stored value is left unchanged.

Writer requests from every route take turns. Each connection is served
by its own `codex_webui` child, and all of them share one request file
and one response file, so each request takes an exclusive lock on
`/var/volatile/codex-activity.lock` first. A request that can't get the
lock within 50 s gives `503` with "another change is still being saved
on the hub". Success is `200`
with `saved: true` and `localOnly: true`. An invalid body gives `400`; a
writer refusal gives `422`; a writer that cannot be reached gives `503`.

## Tracked device input (what the hub believes a device is on)

The hub only tracks what it believes each device is doing; a TV that walks
its inputs step by step sends the wrong number of steps when that belief is
wrong. The hub saves each device's Input when it changes
(`/data/codex/device-state.json`, written atomically and only on a change)
and puts it back after a restart.

Read what the hub believes (`render_device_state_get_json()`):

```text
GET /api/device-state
```

```json
{"ok":true,"localOnly":true,"trackedInputs":{"12345678":"HDMI 2","87654321":null}}
```

`trackedInputs` has one entry per device the hub tracks: its input, or
`null` when the hub has no input for it yet. Devices that report their own
state (Home Assistant, network TVs, anything on transport 64) are not in it.
Before the engine has handed the plugin its device table, the saved file's
entries are the answer. The route asks the offline writer's dedicated
`TrackedState` operation; an older hub whose plugin does not know it
answers with an empty map.

Correct it without sending anything (`render_device_state_json()`):

```text
POST /api/device-state
Content-Type: application/json

{"deviceId":"12345678","state":"Input","value":"HDMI 2"}
```

All three fields are top-level plain strings: a numeric `deviceId`, the
state `"Input"`, and the name of one of the device's own inputs (1 to 64
printable bytes, no quote and no backslash). The request goes to the
offline writer as `SetTrackedState`, which sets the engine's tracked input
and saves it. **No infrared, Bluetooth or network command is sent.**
A device that is unknown, has no inputs, or reports its own state is
refused with `422` and the writer's reason; a malformed body gives `400`.
Before the engine has handed the plugin its device table there is no live
device to check against, so the correction is saved to the file unchecked
and validated when the device is next asked for its state commands.

## Home Assistant devices

Replace the hub's Home Assistant devices (`render_ha_devices_json()`):

```text
POST /api/ha-devices
Content-Type: application/json
```

```json
{
  "webhook": "http://<ha-host>:8123/api/webhook/<webhook-id>",
  "dryRun": false,
  "devices": [{
    "entity": "media_player.living_room",
    "name": "Living Room Speaker",
    "commands": [
      {"name": "PowerOn", "value": "turn_on"},
      {"name": "PowerOff", "value": "turn_off"},
      {"name": "InputTv", "value": "select_source:TV"}
    ],
    "power": {"on": "PowerOn", "off": "PowerOff"},
    "inputs": [{"name": "TV", "command": "InputTv"}]
  }]
}
```

Each device becomes an ordinary Harmony device whose commands are IP
commands (`TransportType` 64). They can sit in activities and on buttons
like any other device. When one runs, the Hub engine posts
`{"device":"<key>","command":"<value>"}` to the webhook, where `<key>` is
the device's key and `<value>` is the command value. The body goes
to the offline writer as a `CommitHaDevices` operation (at most 256 KiB),
after a resource backup unless `dryRun` is true.

Two spec shapes are accepted, and may be mixed in one set:

- **v1** (as above): `entity` names the device's single Home Assistant
  entity; command values are bare actions (`turn_on`).
- **v2** (one Harmony device from N entities): `key` is the stable device
  key, `entities` lists up to 32 `{alias, entity}` objects, and each
  command value is `<entity-alias>:<action>` naming an alias from the
  table (`ha-devices-v2` in `GET /api/version`):

```json
{
  "key": "media_player.living_room_tv",
  "name": "Living Room TV",
  "entities": [
    {"alias": "media_player.living_room_tv", "entity": "media_player.living_room_tv"},
    {"alias": "remote.living_room_tv", "entity": "remote.living_room_tv"}
  ],
  "commands": [
    {"name": "PowerOn", "value": "media_player.living_room_tv:turn_on"},
    {"name": "DirectionUp", "value": "remote.living_room_tv:send_command:DPAD_UP"}
  ],
  "power": {"on": "PowerOn", "off": "PowerOff"}
}
```

- The writer owns the devices whose `AutoDetectedDevice.Id` starts with
  `melodious-ha-`. It matches a spec by its key first, else by any of its
  entities (v1 migration), adds, updates and removes only those, and
  keeps device and command IDs across updates. It never touches other
  devices.
- A v1 device absorbed into a merged v2 device is removed when nothing
  references it, and **retained** (reported in `retained` with its users)
  when an activity, button or sequence still uses it. Re-point the
  activity to the merged device and it is removed on the next push.
- `power` is `{"on","off"}`, `{"toggle"}` or absent. Each input names
  one of the device's commands.
- `webhook` must be plain `http://`: the Hub cannot verify Let's Encrypt
  certificates. An empty `devices` list needs no webhook; it removes
  every Home Assistant device and their protocol.
- Command values (and v2 aliases) may not contain quotes, backslashes, `%`
  or braces; a v2 value must start with a known alias.
- It refuses to remove a device, command or input that an activity,
  button or sequence still uses (except via retention above). It also
  refuses a name another device already has, and an entity listed in two
  devices of the same set.
- A changed set saves DeviceList and ProtocolList with new etags, reloads
  the engine and publishes a new revision, so a paired Touch pulls it. An
  unchanged set saves nothing.

- On a hub with a Harmony Touch, each device also gets a Touch screen
  built from its commands (see [Touch device screens](#touch-device-screens)),
  rebuilt when its commands change and removed with the device. Its own
  screen doesn't count as a use. MapList is saved after DeviceList and
  reloaded with it.

The writer's reply is the body: `200` with `ok`, `changed`, `dryRun`,
`screensChanged`, the `added`, `updated`, `removed`, `unchanged` and
`retained` device names, and `devices` (`key` or `entity`, `entities`,
`deviceId`, `name`, `migratedFrom`). A non-object body gives `400`;
a writer refusal gives `422` with `error`; a writer that cannot be
reached gives `503`. See [HOME_ASSISTANT.md](HOME_ASSISTANT.md).

### Home Assistant device state

Push or read live state for Home Assistant-backed devices
(`render_ha_state_post_json()`, `render_ha_state_get_json()`, `ha-state`
in `GET /api/version`):

```text
POST /api/ha-state
Content-Type: application/json
```

```json
{
  "states": [{
    "key": "media_player.living_room_tv",
    "available": true,
    "power": "on",
    "source": "HDMI 1",
    "volume": 0.35,
    "muted": false,
    "playing": "playing",
    "activity": "Netflix",
    "seq": 17,
    "updated": 1762500000,
    "entities": {
      "media_player.living_room_tv": "on",
      "remote.living_room_tv": "on"
    }
  }]
}
```

Response:

```json
{"ok": true, "version": 42, "stored": 1}
```

Read:

```text
GET /api/ha-state?since=<version>
```

```json
{"ok": true, "code": 200, "version": 42, "changed": true, "stale": false, "states": [...]}
```

- Stored only in `/var/volatile/codex-ha-state.json` (tmpfs, never flash)
  via temp file + rename.
- A body over 64 KiB gives `413`; a non-object body, missing `states`
  array or more than 64 state objects gives `400`.
- Rate-limited to at most one push per second per source IP; faster pushes
  get `429` with `Retry-After: 2`.
- Marked `stale: true` after 90 s without a push (by the hub's receive
  clock). When `since` matches the current version and the snapshot is not
  stale, `GET /api/ha-state?since=<version>` answers `code: 304` and
  `changed: false`.
- `GET /api/activity-config` also includes `haStateVersion` and `haState`
  (`version`, `stale`, `states`).
- Optional top-level `"automation"` object (`ha-automation` in
  `GET /api/version`): compact per-entity map keyed by `entity_id` (at most
  128 entries within the same 64 KiB body cap), carrying
  `{"on": bool, "brightness254"?: 0..254}` or `{"available": false}`.
  `POST /api/ha-state` adds `"automationStored"` when present;
  `GET /api/ha-state` returns `"automation"` (default `{}`).
- `POST /api/ha-devices` accepts an optional `"automation"` array (up to
  128 `light`, `switch` or `input_boolean` entries with `entity`, `name`,
  `type`, `class`, `dimLevel`, `model`) to reconcile the `haautomation`
  gateway in `AutomationConfig.json` (retaining entries referenced by
  `maps`, `MapList` buttons, activity steps or triggers) and store the
  webhook URL in `/data/codex/ha-automation.json`.
- The `haautomation` plugin posts
  `{"device":"<entity_id>","command":"automation-set","state":{...}}` to
  that webhook when a remote changes a lamp or plug.

## Home control devices added in the Logitech app

Smart-home devices the Logitech app added (Hue lamps and scenes, SmartThings
plugs, and emulated Hue devices from Home Assistant) live in
`/data/resources/AutomationConfig.json`, not in `DeviceList`. Melodious lists
them and removes one with every reference to it
(`render_home_control_devices_json()`, `render_home_control_remove_json()`),
and adds a removed one back (`render_home_control_restore_json()`):

```text
GET  /api/home-control/devices
POST /api/home-control/remove
POST /api/home-control/restore
Content-Type: application/json
```

```json
{"deviceId":"hue-00:17:88:01:0d:67:e5:c8-0b","dryRun":false}
```

`GET /api/home-control/devices` answers the hub's whole set, so an app can show
what a removal would change before asking for one:

```json
{"ok":true,"localOnly":true,"devices":[{
  "id":"hue-00:17:88:01:0d:67:e5:c8-0b",
  "name":"Living Room 1",
  "type":"lamp",
  "manufacturer":"Philips",
  "model":"LCA007",
  "gatewayId":"2f402f80-da50-11e1-9b23-0017884d56a3",
  "gatewayName":"Philips hue (192.168.0.247:80)",
  "gatewayLastDevice":false,
  "alsoClears":["Ha2 on the Elite",
                "the Watch TV start step that turns on Living Room 1",
                "the LIGHTS group"]
}]}
```

`alsoClears` names every reference the removal clears, in a fixed order:
the `Ha1`-`Ha4` binding in `AutomationConfig.maps`, a `MapList` home-control or
program button, an activity start or end step, a trigger watching the device,
the group it sits in, and the bridge or account entry when it is the last
device on it. It is empty when nothing else refers to the device.

`POST /api/home-control/remove` takes one `deviceId` (`dryRun: true` answers
the same `alsoClears` without writing). It goes to the offline writer as
`CommitRemoveAutomationDevice`; the writer's JSON answer is the response body.
The writer refuses while the cloud blocker is off or a Harmony sync is in
progress, backs `AutomationConfig.json` and `MapList.json` up first, saves
both, reloads the engine and publishes a new config revision so screen remotes
resync. Any failed save or a rejected reload puts both files back, so a device
is never left half removed. An unknown `deviceId` is a quiet no-op that writes
nothing; a body without a usable `deviceId` gives `400`.

The stock engine keeps no matching cloud record for these devices: the hub
reads `AutomationConfig.json` from disk and the local save is all the removal
needs. A device the bridge still reports would be re-imported by the stock
plugin the next time the hub re-initialises that bridge's plugin (at reboot,
or on an explicit `harmony.automation?refresh`), back into the LIGHTS group
(#504). So the removal also records the device on a small
persisted ignore list (`/data/codex/home-control-ignored.json`, written in
the same step and rolled back with the resources if the removal fails), and
the offline writer sweeps any ignored device the plugin has put back out of
`AutomationConfig.json` again — device, group seats and references — leaving
the bridge entry in place. Removing the last device on a bridge still
removes the bridge too.

`POST /api/home-control/restore` takes one `deviceId` and goes to the writer
as `CommitRestoreAutomationDevice`: it clears the device's ignore record and
puts the snapshot from removal time back (device entry, bridge entry when
the removal took it, and its group seats, recreating the stock auto group
when none survive). A device the plugin has already re-added simply keeps
its place. References the removal cleared (home-control buttons, activity
steps) are not recreated. An unknown `deviceId` is a quiet no-op, like the
removal's. In the `GET` answer a removed device stays listed with
`"ignored":true` and an empty `alsoClears`, so an app can offer to add it
back; a device the plugin has just re-added carries the flag until the
sweep takes it out again.

Melodious's own Home Assistant devices are not in this set: they are ordinary
`DeviceList` devices managed by `/api/ha-devices`.

## Network TVs

Android TV and Google TV sets the hub controls over the network. The `com.melodious.androidtv`
(127.0.0.1:8095) keeps the TV connections; codex_webui relays these routes to
it unchanged (`render_androidtv_proxy()`). Every answer is HTTP 200 with JSON, a
refusal as `{"ok":false,"error":...}`; `503` means the plugin's worker isn't answering.
See [ANDROID_TV.md](ANDROID_TV.md).

Every POST takes only a JSON request (`Content-Type: application/json`) whose
`Origin`, when the browser sends one, is the hub itself; anything else gets
`403`, so another web page can't start a pairing, forget a TV or replace the
devices. `/api/switch2/devices` follows the same rule.

| Method | Path | Body | Answer |
| --- | --- | --- | --- |
| GET | `/api/androidtv/status` | | `identity` (`ready`, `preparing` or `none`) and `tvs`: each `id`, `name`, `vendor`, `model` (as the TV reports them once connected; empty before), `host`, `mac`, `connected`, `on`, `volume`, `volume_max`, `muted`, `keys_sent`, `connects`, `app_links` (the TV takes app links, so input links can work), `inputs` (how it switches inputs: `keys`, `link`, `menu`, `none`, or `builtin` when nothing has been saved), `error` |
| GET | `/api/androidtv/discover` | | Starts a 2.5 s mDNS search and answers what has been found so far: `found`, each `name`, `host` and `paired` (the TV's id when the hub already has it). Ask again to see more |
| POST | `/api/androidtv/pair-start` | `{"host":"192.168.1.40","name":"Den TV"}` | The pairing state (below). The TV shows a code once the state is `code` |
| GET | `/api/androidtv/pair-status` | | `state`: `idle`, `preparing` (the hub is making its key, first time only), `connecting`, `code`, `checking`, `paired` (with `tvId`) or `failed` (with `error`) |
| POST | `/api/androidtv/pair-finish` | `{"code":"A1B2C3"}` | The state, now `checking`; or a refusal when the code doesn't match. The hub checks the code against the TV's key first, so a typo never reaches the TV and can be corrected |
| POST | `/api/androidtv/pair-cancel` | `{}` | Stops a pairing. The answer is the pairing state; its `tvId` names the TV when the pairing had already finished, so a caller can tidy up a pairing it no longer wants |
| POST | `/api/androidtv/forget` | `{"id":"androidtv1a2b3c4d"}` | Unpairs a TV (its pinned certificate is deleted). Remove its device first |
| POST | `/api/androidtv/devices` | `{"devices":[{"entity":"androidtv1a2b3c4d","name":"Den TV","manufacturer":"Sony","model":"XR-65A80L"}],"dryRun":false}` | Replaces the hub's whole set of network TV devices, like `/api/ha-devices` (same writer, `CommitAndroidTvDevices`, same reply). `entity` is the TV's id from pairing; `manufacturer` and `model` are optional. The commands and power are fixed. A device may also give `inputs` (`[{"name":"Shield","command":"InputHdmi2"}]`, each command an input slot, `InputHdmi1`-`4` or `Input5`-`Input32`; `[]` for no input switching) and `inputDelay` (ms); without `inputs` the TV keeps its current ones (a new TV gets HDMI 1-4). Input5 and up exist while an input uses them |
| GET | `/api/androidtv/inputs?device=<id>` | | `profile`: how the TV switches inputs, the worker's `inputs-<id>.tsv` as text ([ANDROID_TV.md](ANDROID_TV.md#what-the-hub-stores)), or `null` for the built-in behaviour |
| POST | `/api/androidtv/inputs` | `{"device":"androidtv1a2b3c4d","profile":"method\tkeys\nslot\t1\t243\tuntested\t-\n"}` | Checks and saves the profile; a refusal says which line. `""` goes back to the built-in behaviour. A JSON request from the hub's own web app only |
| POST | `/api/androidtv/try` | `{"device":"androidtv1a2b3c4d","method":"link","pattern":"content://…{n}","value":"3","home":"1"}` | Sends one input target now, unsaved: Home first unless `home` is `"0"`, then the input 1.5 s later. `method` `keys`/`link`/`menu` with `value` (and `pattern` or `gap`), all strings; refused when the TV isn't connected or is off, or for links to a TV without app links. `{"method":"power","value":"on"}` turns the TV on. A JSON request from the hub's own web app only |
| GET | `/api/androidtv/input-presets` | | The brand presets file (`/data/codex/androidtv-input-presets.json`) as it is, or `{"ok":false}` when there is none |

Network TV devices carry `AutoDetectedDevice.Id` `melodious-androidtv-<deviceId>`
and the `{d}` token of their TV id. When one runs, the engine posts
`{"device":"<tv id>","command":"<Name>"}` to `http://127.0.0.1:8095/cmd`.

### LG webOS TVs (native)

Native LG webOS TVs follow the same pattern via the webOS device plugin: the engine posts to
`127.0.0.1:8096/cmd`, which `plugin-service` answers. The `/api/webos/*` routes below are RPCs to the
plugin's worker over a root-only control socket, with the same shapes the old `codex_webos` daemon had.
See [WEBOS_TV.md](WEBOS_TV.md). Non-loopback mutating routes require Web UI auth
and same-origin JSON (`Origin`/`Host` + `application/json`). Pairing
`client-key`s stay in the plugin's vault (`0600`) and are masked as
`paired: true|false` in all replies.

| Method | Path | Body | Answer |
| --- | --- | --- | --- |
| GET | `/api/webos/status` | | `tvs`: each `id`, `name`, `host`, `mac`, `proto`, `paired`, `connected`, `pointerReady`, `volume`, `muted`, `activeInput`, `inputs`, `apps`, `error` |
| POST | `/api/webos/save` | `{"id":"webos1a2b3c4d","name":"Living Room LG","host":"192.168.1.40","mac":"AA:BB:CC:11:22:33"}` | Creates/updates TV config in the webOS plugin without wiping its pairing key |
| POST | `/api/webos/pair-start` | `{"id":"webos1a2b3c4d","host":"192.168.1.40","name":"Living Room LG","mac":"..."}` | Starts SSAP `register` pairing (`wss:3001`, fallback `ws:3000`); TV shows Accept/Deny prompt |
| GET | `/api/webos/pair-status` | | `state`: `idle`, `connecting`, `prompt`, `paired`, `denied`, `failed` (+ `tvId`, `paired`, `error`) |
| POST | `/api/webos/pair-cancel` | `{}` | Cancels an in-flight pairing |
| POST | `/api/webos/refresh` | `{"id":"webos1a2b3c4d"}` | Re-queries `getExternalInputList`, `listLaunchPoints`, and `getVolume` on a connected TV |
| POST | `/api/webos/forget` | `{"id":"webos1a2b3c4d"}` | Removes a TV and erases its stored `client-key` |
| POST | `/api/webos/cmd` | `{"device":"webos1a2b3c4d","command":"VolumeUp"}` | Sends a command (loopback allowed without Web UI auth; non-loopback requires auth + same-origin JSON) |
| POST | `/api/webos/devices` | `{"devices":[{"entity":"webos1a2b3c4d","name":"Living Room LG","host":"192.168.1.40","mac":"AA:BB:CC:11:22:33","paired":true}],"dryRun":false}` | Replaces the hub's native LG webOS TV device set (`CommitWebOsDevices`); refuses plaintext `clientKey`/`client-key` |

### Bluetooth LE devices (USB dongle, W7)

BLE devices on the USB dongle follow the same pattern via `codex_ble`
(`127.0.0.1:8098`, `hci1` only; `hci0` is never touched). See
[USB_BLUETOOTH_BLE.md](USB_BLUETOOTH_BLE.md). Mutating routes require Web
UI auth and same-origin JSON. Bond key material is never returned: bonds
list identities and flags only. `GET /api/version` lists the
`ble-devices` feature only when `codex_ble` is bound on `hci1` (6.18
kernel); on stock hubs these routes answer `503` and the apps show the
settings disabled.

| Method | Path | Body | Answer |
| --- | --- | --- | --- |
| GET | `/api/ble/enable` | | `{supported, enabled, bound}` for the dongle switch (`/data/codex/usb_ble_dongle.conf`) |
| POST | `/api/ble/enable` | `{"enabled":true}` | Saves the switch (next restart); `409` on the stock kernel |
| GET | `/api/ble/status` | | codex_ble status: `hci`, `bound`, `bonds`, HOGP state, `lastError` |
| GET | `/api/ble/scan?secs=5&active=1` | | Bounded discovery: `devices` with `address`, `addrType`, `name`, `rssi`, `uuids` |
| POST | `/api/ble/pair` | `{"address":"AA:BB:CC:DD:EE:FF","addrType":1}` | Connects and starts LE Secure Connections bonding |
| POST | `/api/ble/unpair` | `{"address":"AA:BB:CC:DD:EE:FF","addrType":1}` | Drops the bond and disconnects |
| GET | `/api/ble/bonds` | | Bonded peers: `address`, `addrType`, `secureConnections`, `authenticated` |
| POST | `/api/ble/hogp/start` / `stop` | `{}` | Advertise (or stop) as a BLE HID keyboard/remote (service `0x1812`) |
| POST | `/api/ble/hogp/key` | `{"key":"Select"}` | One HOGP key press + release |
| POST | `/api/ble/gatt/connect` / `disconnect` | `{"address":...}` / `{"conn":64}` | GATT central connection control |
| GET | `/api/ble/gatt/services?conn=64` | | Discovered `services` and `characteristics` (UUID, handle) |
| POST | `/api/ble/gatt/read` / `write` / `subscribe` | `{"conn":64,"handle":3,"value":"64"}` | ATT read (answers `value` hex), write, or CCCD subscribe (`lastNotify`) |
| POST | `/api/ble/devices` | `{"devices":[{"entity":"bleaabbccddeeff","name":"BLE remote"}],"dryRun":false}` | Replaces the hub's Bluetooth LE device set (`CommitBleDevices`, `melodious-ble-`, Transport 64) |

BLE devices carry `AutoDetectedDevice.Id` `melodious-ble-<deviceId>`; when
one runs, the engine posts `{"device":"<id>","command":"<Name>"}` to
`http://127.0.0.1:8098/cmd`, which answers `{"ok":true,"queued":true}` at
once. A Switch 2 `Wake` posted to `/api/switch2/cmd` goes out over `hci1`
through `codex_ble` when the dongle is active, and over the existing
`hci0` path otherwise.

## Touch device screens

On the Harmony Touch, Devices then a device opens that device's screen.
The Touch builds it from the device's `16417Device<id>` map in MapList
alone: its sync never pulls FunctionList, so no `DeviceFunctionMap` is
needed. A device without the map is listed but opens nothing.

Make, rebuild, remove or edit the hard keys of one device's screen
(`render_device_screen_json()`):

```text
POST /api/device-screen
Content-Type: application/json
```

```json
{"deviceId": "40000001", "remove": false, "dryRun": false}
```

The request goes to the offline writer as a `CommitDeviceScreen`
operation, after a resource backup unless `dryRun` is true. The writer
builds the screen from the device's commands:

- A hard key takes the first command named exactly as one of the
  activity wizard's aliases for it (`VolumeUp`, `Mute`, `Return` for
  Back, `Select`, the arrows, transport and colour keys, and so on). The
  volume keys also take `BrightnessUp` and `BrightnessDown`. If those
  aliases find nothing, obvious fallbacks fill the otherwise dead key:
  prefixed Rewind/FastForward names, `PlayPause` on Play and Pause,
  `List` on DVR, `Display` on Info, `Return`/`Back` on Exit, and
  `ChannelPrev` on PrevChannel. On a normal rebuild, a fallback
  does not remove a row already on an existing screen.
- Every command not taken by a hard key is an ordinary on-screen button
  in the device's command order. Default labels are CamelCase-split and
  broken at words before the firmware's 14-byte split, using printable
  spaces; an overlong word ends in a period. Custom row names are kept.
- A visible digit or pad variant uses FGT 2 and its stock pad slot, and
  the screen gains a `123` row (FGT 36, `ButtonClientAction` `Numpad`).
  Ordinary rows and `123` have unique indexes in the shared non-pad
  space; pad indexes are separate. The web and Android ordinary-row
  editors leave pad digits and `123` out.
- The map copies its surface and remote IDs from a Touch map the hub
  already has. A hub with none, such as one set up offline where no
  cloud sync ever wrote a Logitech 16417 map, still gets the screen when
  hal's `rf.info` lists a paired remote with a screen (EquadID 16417, any
  skin): the map is built from nothing with null surface and remote IDs,
  like the activity maps the wizard makes for that remote. Without a
  paired screen remote the request is refused (`no remote with a screen
  is paired to this hub`), and so is one where `rf.info` doesn't answer.
  New map and button IDs come from above Logitech's floors, and a
  rebuild keeps the IDs of the buttons it keeps.
- A screen Logitech made (map ID at or below 52944089) is never edited,
  rebuilt or removed.

For a screen made on the hub, `hardKeys` patches the specified physical
keys. Use the exact name of a command on that device, or `clear: true`
to leave the key unassigned. The hub looks up the function ID itself.
Screenless remotes have no device screen and are outside this operation.

```json
{"deviceId": "40000001", "hardKeys": {"Menu": {"command": "Hdmi1"}, "Info": {"clear": true}}}
```

Rebuilds re-derive the soft buttons and reapply individual hard-key choices
from `MelodiousDeviceKeyOverrides` in the device map. A choice whose command
is no longer present leaves that key unassigned until the command returns,
the key is edited again, or the choices are reset. To drop all choices and
rebuild with the default assignments, send `{"deviceId":"40000001","resetKeys":true}`.
Editing, resetting and removing the screen are separate operations.

### Rows: name, icon, place and hidden (#310)

`rows` edits the on-screen rows of a screen made on the hub: what each row is
called, which icon the remote draws for it, where it sits, and whether it is
on the screen at all. The hub rebuilds the screen from the device's commands
and applies the edits, so they survive the next rebuild and every Home
Assistant push. A managed device's rows and hard keys can be edited.

```json
{"deviceId": "40000001", "rows": [
  {"commandName": "PowerOn", "text": "Lights on", "functionId": 195, "index": 0},
  {"commandName": "PowerOff", "hidden": true}
]}
```

Each entry names a command that has a row on this device's screen
(`commandName`, matched without regard to case) and changes at least one of:

| Field | Meaning |
| --- | --- |
| `text` | The row's name on the remote: 1 to 64 printable characters, no escape sequences |
| `functionId` | The icon the remote draws, an integer from 0 to 300. 0 draws none |
| `hidden` | `true` keeps the row off the screen, `false` shows it again |
| `index` | The ordinary row's place, an integer from 0 to 255 and below the number of ordinary rows. Pad commands keep their stock pad slots |

The list is sent on as it came in. Only these fields are accepted; an unknown
field, a missing `commandName`, an entry that changes nothing, a command with
no row on the screen, two entries for one command, two rows on one index or
an index past the last row are all refused with `400` (the parser) or `422`
(the writer), and nothing is saved. `rows` may be combined with `hardKeys`
(both are edits); it cannot be combined with `resetKeys` or `remove`, and a
device with no screen yet must have one made first.

The hub answers with `rowsEdited: true` as well as the usual fields; an older
hub answers without it, and the apps then say the hub needs updating.

What a rebuild keeps, for each row whose command still exists: its name, its
icon when above 0 (on the long-press action too) and its place. New commands
go at the end with default rows, and rows whose command is gone are dropped.
A detectable on-remote reorder (`IndexInMenu` renumbered and `ButtonState: 3`)
keeps its order, including `123`. Saving ordinary row edits places `123` after
the editable rows. A row that is hidden is recorded on the map in
`MelodiousDeviceHiddenRows`, keyed by the lower case command name, so it
stays off the screen across a rebuild; showing it again gives it a default
row back in its own place. A hidden pad entry also records its pad slot so
the ordinary-row editors can omit it.

Only MapList is saved, with a new etag, then the engine reloads it and
the hub publishes a new revision, so the Touch pulls the screen by
itself. An unchanged screen saves nothing. Home Assistant devices get
their screens from `/api/ha-devices` instead.

The writer's reply is the body: `200` with `ok`, `changed`, `dryRun`,
`removed`, `deviceId`, `hardKeys` (the keys used) and `onScreen` (how
many visible non-pad buttons, including `123`); key edits and resets also
return `keysEdited: true`, and row edits `rowsEdited: true`.
A missing or non-numeric `deviceId` gives
`400`; a writer refusal gives `422` with `error`; a writer that cannot be
reached gives `503`.

## Inventory

```powershell
Invoke-RestMethod "http://<hub-ip>:8080/api/inventory"
```

Returns hub limits, configured devices, command names, keycode/raw flags,
and local command counts (`render_inventory_json()`).

List runnable commands for one device (`render_device_commands_json()`).
Both GET (query field `deviceId`) and POST (form field `deviceId`) are
accepted:

```powershell
Invoke-RestMethod "http://<hub-ip>:8080/api/device-commands?deviceId=<device-id>"
```

An invalid device ID gives `400`; an unknown device gives `404`.

## IR control

Send one saved command (`render_ir_send_json()`):

```powershell
Invoke-RestMethod "http://<hub-ip>:8080/api/ir-send" -Method Post -Body @{
  deviceId = "<device-id>"
  command  = "PowerOff"
}
```

Hold a command down, as a remote does while a key is held. Add `status`
and a `holdId` you choose (8 to 40 letters and digits, new for each hold):

- `press` starts the hold: the hub sends the command and, from 380 ms on,
  keeps repeating it. The answer comes once the press is out
  (`ok: false` with HTTP 502 if it failed).
- `hold` keeps it going: send one at least every 700 ms (the web app sends
  one every 200 ms). It answers `ok: false` with 502 if the engine refused
  the command, or 410 once the hold has ended.
- `release` ends it. A hold also ends 700 ms after its last `hold`, and
  after 30 s. A quick press and release sends the command once.

The hub runs one hold at a time; a new `press` releases the previous one.
An invalid device, command, status or `holdId` gives `400`.

### Send failures

A plain send always answers `200` with `"ok": true`, whatever happened,
because the apps rely on it. `"sent"` says whether the command went out
(the engine answered with code 200), and `reply` holds the engine's own
answer:

```json
{"ok":true,"deviceId":"<device-id>","command":"VolumeUp","sent":false,
 "engineCode":403,
 "needsPairing":{"deviceId":"<device-id>","kind":"ip-register","reason":"ip-reauth"},
 "reply":"{\"cmd\":\"harmony.engine?holdaction\",\"code\":403,...,\"msg\":\"Request Forbidden Reauthentication Required\"}\n"}
```

A failed hold `press` or `hold` (`502`) and a failed `/api/activity-run`
(`502`) keep their `error` and add the same two members:

- `engineCode`: the engine's code, when the engine answered. `560` means the
  engine hasn't loaded its configuration yet; `566` means the device has no
  such command.
- `needsPairing`: present when pairing the device with the hub again is the
  likely fix (for `bt-not-connected`, the device may also just be off or out
  of range). `deviceId` is the device (for an activity start, the member device the
  engine names, when it names one). `kind` and `reason` are one of:

| `kind` | `reason` | When |
| --- | --- | --- |
| `ip-register` | `ip-reauth` | An IP device registered with a PIN (a Sony TV) answers `403` "Reauthentication Required": the hub was replaced, or the device refused to renew the hub's registration. |
| `bluetooth` | `bt-not-connected` | The hub couldn't connect a Bluetooth keyboard pairing's device before sending, a Bluetooth (`Transport` 32) device has no valid `BTAddress`, or the engine answered `506` "Bluetooth connection timeout". For one of the hub's Bluetooth keyboard targets, `kind` is `bt-keyboard`. A stock Bluetooth device the engine can't reach answers `505` "Bluetooth device not reachable" in `reply`, with `engineCode` 505. |

Older hubs send neither member and no `sent`; treat a missing `sent` as
unknown, not as a failure.
The Android client treats `"sent": false` as a failed send.

### Pairing status

`GET /api/pairing` lists the devices that pair with the hub, and what the
hub's files say about each. It reads files only and probes nothing, so a page
can ask whenever it draws:

```json
{"ok":true,"devices":[
  {"deviceId":"<device-id>","kind":"ip-register","state":"not-paired","name":"Sony TV"},
  {"deviceId":"<device-id>","kind":"bluetooth","state":"needs-attention","reason":"bt-not-connected","name":"Shield"},
  {"deviceId":"<device-id>","kind":"androidtv","state":"unknown","name":"Den TV"}]}
```

| `kind` | Which devices | `state` from files |
| --- | --- | --- |
| `androidtv`, `webos` | the hub's network TVs (`AutoDetectedDevice.Id` `melodious-androidtv-…`, `melodious-webos-…`) | `unknown`: ask `/api/androidtv/status` or `/api/webos/status` |
| `bt-keyboard` | the hub's Bluetooth keyboard targets (`melodious-bt-…`) | `unknown` |
| `ip-register` | an IP device with a registration template (`Transport` has 64 and `RegisterSection` is an object: a Sony TV) | `paired` when the engine holds a registration for it, else `not-paired` (after a hub swap, or a renewal the device refused). Only presence is reported, never the registration itself |
| `bluetooth` | a stock Bluetooth device (`Transport` has 32) | `not-paired` without a `BTAddress`; `paired` when the engine's own record (`harmonyengine/settings` `btAddresses`, not in a backup) has the device at that address; otherwise `unknown`, since it may be another hub's |

Any of them is `needs-attention`, with the `reason` from
[Send failures](#send-failures), after a send from this web app failed with
`needsPairing`; it goes back once the command that failed works again (a
hold, once it has run its course). One an activity start left names no
command, and a Bluetooth connect failure says nothing about one command (the
device may only have been off), so for those any send to the device that
works clears it. Dismissing the web
app's banner doesn't. That note lives in RAM
(`/var/volatile/codex-pairing/<deviceId>`) and doesn't see the paired remote's
presses. Other devices (IR, Home Assistant, Switch 2) aren't listed.

### Pairing

The stock engine keeps the pairing for two kinds, and these routes pair them
the way the Harmony app did, writing the engine's own files. Network TVs and
LG TVs pair through their own routes (`/api/androidtv/pair-*`,
`/api/webos/pair-*`); a Bluetooth keyboard target through `/api/bt-call`.

| Route | Body | Answers |
| --- | --- | --- |
| `GET /api/pairing/find?deviceId=` | | `{"ok":true,"searched":true,"found":[{"host":"<tv-ip>","match":true}]}`: an SSDP search (2.5 s) for the device's search target, from its `AutoDetectedDevice.USN`; only answers that name that search target count (some devices answer every search); `match` is true for the address whose USN carries the device's UDN. `searched` is false when the device has no USN, so there's nothing to search for |
| `POST /api/pairing/start` | `{"deviceId", "host"}` (`host` for `ip-register` only) | `{"ok":true,"step":"code"}` (the TV shows a code), `{"ok":true,"step":"select"}` (the hub offers itself as "Harmony Keyboard"), or `{"ok":true,"step":"done"}` when it paired at once (a TV that knows the hub already, below; a Bluetooth device that connected straight away) |
| `POST /api/pairing/finish` | `{"deviceId", "host", "code"}` (`host` and `code` for `ip-register` only) | `{"ok":true,"step":"done"}`; for `bluetooth`, `{"ok":true,"step":"select","waiting":true}` until the device picks the hub |
| `POST /api/pairing/cancel` | `{"deviceId"}` | `{"ok":true}`; for `bluetooth`, the hub stops being discoverable. Start's `bluetoothunpairing` made the engine forget the device, but the device keeps its bond, so cancel asks `bluetoothpairing` once more (when the link has dropped, first connecting to the DeviceList address by the same rule as before a send: only a device the Bluetooth page saved as one of its keyboards, never a stock device): when that answers 200, the engine saves the address again and cancel answers `{"ok":true,"step":"done"}`; otherwise the device stays unpaired until it is paired again |

All three POSTs take a same-origin JSON request only. Errors are
`{"ok":false,"error"}` with 400 (a bad body), 404 (no such device), 409 (a
kind these routes don't pair, a template the hub won't send or that is too
long, a wrong code, or a TV that knows the hub already but there's no code to
keep), 502 (the TV or the engine didn't answer as it should; a Bluetooth
failure adds the engine's `engineCode`) or 500. Each call stands alone: no
process lives between start and finish, so finish takes `host` again and
checks it again.

**`ip-register` (a Sony TV).** The hub sends the device's own
`RegisterSection` request, filling `{IP}` with `host`, `{clientId}` with the
hub's Wi-Fi MAC and `{clientName}` with `Logitech Harmony`, as the engine
does: the TV binds the registration to that client id, and the engine renews
with it. Without a code the TV answers 401 and shows one; with
`Authorization: Basic base64(":" + code)` it answers 200 and
`Set-Cookie: auth=…`. The hub then stores the cookie and the code in the
engine's `/data/luaworks/harmonyengine/cookies` (keeping every other
device's entry; the engine renews the cookie with the code) and asks for a
full engine reload, so `finish` answers `"reloading":true`: the paired remote
resyncs, as after any full reload. A wrong code is 409 with
`"wrongCode":true`; a Sony shows a new code after one, so start again. A TV
that knows this hub already answers the first request with 200 and a cookie,
and shows no code: the hub keeps the code the engine already holds for the
device and answers `done`, or, with none, answers 409 with
`"alreadyRegistered":true` (remove "Logitech Harmony" from the TV's remote
devices, then start again). Only a cookie named `auth`, first in its
`Set-Cookie` header and made of cookie characters, is taken.
- `host` must be a private (RFC 1918) dotted-quad address, and the template's
  `Url` must begin `http://{IP}` (an optional `:port`, then the path): the
  request goes to the address the person chose and nowhere else.
- No answer carries the cookie, the code or the `Authorization` header, and
  nothing logs them: the code is a long-lived credential. The cookies file
  isn't in exports or bundles, which is why a restored or replaced hub has to
  pair again.
- A 403 from the TV says its IP control (or its authentication) is off.
- The engine's own `harmony.engine?startippair`/`finishippair` aren't used:
  `finishippair` never finished (607; the TV answered 401).

**`bluetooth` (a stock Bluetooth device, such as a Shield).** `start` asks
the engine for `harmony.engine?bluetoothunpairing`, which clears the old
target, then `bluetoothpairing`: the hub advertises "Harmony Keyboard" and the
engine answers 401, meaning waiting. The person picks it on the device; then
`finish` asks `bluetoothpairing` again, which answers 200 with the address
once the device has paired, and the engine saves it. The hub also writes that
address to the device's `BTAddress` in DeviceList, which the engine and the
reconnect in `cancel` use (and reloads DeviceList, as other device edits do), and
stops being discoverable; a failed finish stops it too, and so does a time
limit of 3 minutes after `start` (for a tab that closed without cancelling;
the web app also cancels as the page goes away). `finish` doesn't run by
itself (each call makes the engine advertise again), so the web app asks once
the person says they picked the hub. A paired device's `needs-attention` note
goes on `done`, for either kind.

Send a cancellable batch (`render_ir_batch_send_json()`):

```powershell
Invoke-RestMethod "http://<hub-ip>:8080/api/ir-batch-send" -Method Post -Body @{
  deviceId = "<device-id>"
  commands = "PowerOff`nInputHdmi1"
  delayMs  = "80"
  dryRun   = "0"
  runId    = "example-run-1"
}
```

`delayMs` is clamped to 40–10000 ms. The response includes `sent`,
`attempted`, `skipped`, `failed`, `elapsedMs`, and `lastReply`. `failed`
is incremented when the hub rejects a stored command, so large sweeps can
keep going while still showing unsupported names clearly. A batch with no
valid commands gives `400`.

Cancel a running batch (`render_ir_cancel_json()`):

```powershell
Invoke-RestMethod "http://<hub-ip>:8080/api/ir-cancel" -Method Post -Body @{
  runId = "example-run-1"
}
```

Create or reuse the temporary IR sweep target (`render_ir_lab_target_json()`):

```powershell
Invoke-RestMethod "http://<hub-ip>:8080/api/ir-lab-target" -Method Post
```

Remove every command from the temporary IR sweep target
(`render_ir_lab_clear_json()`). The form field `deviceId` is optional; it
must name the sweep target when present:

```powershell
Invoke-RestMethod "http://<hub-ip>:8080/api/ir-lab-clear" -Method Post -Body @{
  deviceId = "<sweep-device-id>"
}
```

A different device gives `400`.

Import commands from database-converted lines (`render_irdb_import_json()`):

```powershell
Invoke-RestMethod "http://<hub-ip>:8080/api/irdb-import" -Method Post -Body @{
  deviceId = "<device-id>"
  payload  = "PowerOff|G:Toshiba 32 Bit:(0xE0E040BF)(Repeat)():3"
}
```

Raw timing imports use:

```text
CommandName|raw|F9470P20D0S1068...
```

A KeyCode is stored with the protocol it names (`G:<protocol>:`), looked
up in the hub's ProtocolList; a KeyCode for a protocol the hub doesn't have
is refused. IRDB CSV lines (`name,protocol,device,subdevice,function`) are
accepted for NEC, NEC1, NEC1-f16 and NEC2. The web app converts other IRDB
protocols to Raw itself (NECx1/2, Samsung32, Pioneer, Sony12/15/20, RC5,
RC6, Panasonic, JVC, Denon, Sharp), with each frame padded to its full
period and three frames for Sony, because the hub plays a Raw code once
per press and loops all of it while a key is held. So a held NECx1 or JVC
key repeats its full frame rather than the protocol's short repeat, and
RC5/RC6 codes keep the same toggle bit on every press. The response counts
submitted, imported, skipped-existing and rejected rows in its `message`;
a refused import gives `400`.

Import catalog rows (`render_catalog_import_json()`):

```text
POST /api/catalog-import
Content-Type: application/json
```

The body carries `deviceId`, a `commands` list of rows with `name` and
either `keycode` or `raw`, and optionally `protocols`: `IrProtocol`
records bundled with the set. Bundled records are validated and appended
to the hub's ProtocolList before the rows are stored (append-only: an
existing `Id-` is never replaced; ProtocolList is backed up first). The
hub's seven built-in protocols (Toshiba 32 Bit, Sony 15 Bit, Sony 20 Bit,
Cambridge 32 Bit Dual, Saitek 11 Bit, MemorexO1 32 Bit, Samsung 16 and
20 Bit) are written to ProtocolList automatically when a row names one,
so imports also work on
a blank hub. Each KeyCode is stored with the protocol named in its
`G:<name>:` prefix, looked up in the hub's ProtocolList; a KeyCode for a
protocol the hub still lacks is refused, and the `message` names that
protocol and suggests learning or an IRDB/Flipper import. A row whose name
already exists on the device is skipped. The response `message` counts
submitted, imported, skipped-existing and rejected rows. Apps read
`catalogProtocols` from `/api/version` to know which protocols a hub adds by
itself before they preview. An empty body, an invalid device, a
missing commands list or an empty list gives `400`; an oversized body
gives `413`.

Fetch a RemoteCentral code page (`render_remotecentral_fetch_json()`).
Both GET (query field `path`) and POST (form field `path`) are accepted.
The path must start with `/cgi-bin/codes/`; a full RemoteCentral address
has its host prefix stripped:

```powershell
Invoke-RestMethod "http://<hub-ip>:8080/api/remotecentral-fetch?path=/cgi-bin/codes/..."
```

Success is `200` with `ok: true`, `source: "remotecentral"`, the path and
the page `html`. A fetch failure is also `200`, with `ok: false` and an
`error`. An invalid path gives `400`.

## IR learning

Capture from a remote (`render_capture_json()`). Both GET and POST are
accepted; the hub listens for one frame:

```powershell
Invoke-RestMethod "http://<hub-ip>:8080/api/capture" -Method Post
```

The response carries the raw capture plus its analysis: `mode`,
`protocolId`, `keycode`, `nec` and `analysis`.

Test a learned signal before saving (`render_ir_test_learned_json()`):

```powershell
Invoke-RestMethod "http://<hub-ip>:8080/api/ir-test-learned" -Method Post -Body @{
  deviceId = "<device-id>"
  name     = "PowerToggle"
  mode     = "raw"
  raw      = "F9470P20D0S1068..."
}
```

The form fields are `deviceId`, `name`, `mode`, `protocol`, `nec`,
`keycode` and `raw`. The hub adds the signal as a temporary command, sends
it, then deletes it; the response reports `addMessage`, `reply`,
`cleanupOk` and `cleanupMessage`. A missing device gives `400`, as does a
request with no signal in any of `raw`, `keycode` or `nec`.

## Bluetooth HID

One endpoint carries every Bluetooth action (`render_bluetooth_call_json()`):

```powershell
Invoke-RestMethod "http://<hub-ip>:8080/api/bt-call" -Method Post -Body @{
  action = "pairing_on"
  type   = "btkeyboard"
  name   = "Harmony Keyboard"
}
```

The `action` field selects the operation: `adapter_status`, `pairing_on`,
`pairing_off`, `scan`, `classic_scan`, `status`, `connect`, `disconnect`,
`report` and `reportseq`. An unknown action gives `400`.

Make the hub discoverable and pairable as a keyboard with
`action = "pairing_on"` as above. Use `btkeyboard` for Google TV, Android
TV, and NVIDIA SHIELD. The `btkeyboard-nexus` profile is for the original
Nexus Player, not generic Android TV devices. Pairing mode registers the
selected HID profile before making the hub discoverable. If a target was
bonded under the wrong profile, forget the keyboard on both the target and
the hub before pairing again.

Pairing is completed entirely on the LAN. The endpoint starts Logitech's
local HID listener without a placeholder address, then starts
`codex_bt_pair_agent`, which confirms Secure Simple Pairing through the
Hub's controller and stores the resulting link key in BlueZ's local
`linkkeys` file. No Logitech account or cloud relay participates. The
helper keeps pairing available for ten minutes or exits after a stable
bond. A successful response includes `pairAgent: true`,
`profileSettled: true`, and `profileSettleMs`; clients should wait for that
response before selecting the keyboard.

Profile registration also resets the adapter's display name. The pairing
endpoint reapplies the requested name after registration settles and
before enabling discoverability, so the target sees the name entered in
the WebGUI.

Check adapter and connection state:

```powershell
Invoke-RestMethod "http://<hub-ip>:8080/api/bt-call" -Method Post -Body @{
  action = "adapter_status"
}
```

`paired` and `connected` are different states. Report and text endpoints
reject the request unless `hcitool con` shows the target with both `AUTH`
and `ENCRYPT`; a saved bond or unauthenticated ACL alone is not considered
a working connection. A `report` or `reportseq` against a target that is
not on an authenticated encrypted link gives `409`. Before reconnecting,
the WebGUI reloads the local link key into the controller and discards a
stale unauthenticated ACL. The Bluetooth page checks both the
authenticated connection and keyboard runtime when it opens, then shows
the connected address in the page header and pairing status box.

Android HID hosts query several input reports while opening a keyboard.
The stock Harmony handler emits a truncated response for report `0xAC`,
which can leave Android bonded but unable to accept keys. The persistent
`codex_bt_pair_agent --hid-control-daemon` runtime supplies the complete
zero-valued report through the local HCI control channel. It also reloads
saved link keys at startup, so this compatibility path survives a Hub
reboot without cloud access.

That reply can still lose the race, because HAL answers first on its own
L2CAP socket. Some hosts then time the request out and retry forever
without creating the keyboard: an Amlogic Android 14 box (Homatics Box R
4K Plus) did. Report `0xAC` exists only because the `btkeyboard` HID
descriptor has a top-level collection whose sole input is Battery
Strength. So the agent removes that collection from the HID record in the
Hub's local SDP database (`/var/run/sdp`, BlueZ `SDP_SVC_UPDATE_REQ`), and
the host never sees a battery to ask about. It only cuts a collection when
the rest of the descriptor parses the same without it. Hosts cache the
descriptor when they bond, so a host that bonded earlier must forget the
keyboard and pair again.

The same box then froze its whole Bluetooth stack: a Google service on
it connects GATT over BR/EDR to the new keyboard, the box reads the Hub's
ATT records from SDP, and its Bluetooth thread spins until it reboots.
bluetoothd registers three such records at adapter init: GAP `0x1800`,
GATT `0x1801` and the Harmony BLE setup service. The agent removes exactly
those (ATT on L2CAP PSM `0x1F`) from SDP. LE GATT, the Harmony app's BLE
setup and bluetoothd's ATT listener are untouched.

Both edits run only for a `btkeyboard` target: a saved Bluetooth device of
that type, `/data/codex/bthid_target` saying so, or the pairing helper in
that mode. On a Hub without one the agent never opens `/var/run/sdp`. There
is no timer; they run on events:

- The battery strip runs at start, after HAL registers its HID record
  again (it then sends HCI Write Class Of Device `0x0C24` and Write Current
  IAC LAP `0x0C3A`), and on every incoming or completed connection.
- The GATT records go once per bluetoothd start. The daemon keeps an idle
  connection to bluetoothd's SDP socket. A new connection, made at start,
  when that socket closes, or on HCI LE Set Advertising Data `0x2008`, is a
  new bluetoothd, and the records are removed within a 5 s settle. A
  daemon that started before any `btkeyboard` target existed makes that
  connection when it first sees one.

To inspect or apply them by hand:

```sh
/data/codex/bin/codex_bt_pair_agent btkeyboard 10 --sdp-hid-check
/data/codex/bin/codex_bt_pair_agent btkeyboard 10 --sdp-hid-strip-battery
/data/codex/bin/codex_bt_pair_agent btkeyboard 10 --sdp-att-check
/data/codex/bin/codex_bt_pair_agent btkeyboard 10 --sdp-att-hide
```

The `check` modes change nothing. They print each record as hex, each HID
collection with whether it would be cut, and each record an ATT search
returns, with its service, PSM and handle range. The daemon logs to
`/var/volatile/codex-bt-hid-control.log`: `sdp-hid active`/`idle`,
`sdp-hid battery-report-removed …`, `sdp-att record … removed` and
`sdp-hid bluetoothd-sdp-closed` lines.

The WebGUI remote-control endpoint also recognizes DeviceList entries
whose transport is Bluetooth HID (`Transport: 32`). A stock Bluetooth
device (a Fire TV, a Shield paired in the Logitech setup) belongs to the
engine: it connects the device with the device's own type when an activity
starts and sends each key over the hub's HID link, as it does for the
physical remote. `/api/ir-send` hands the command to the engine and leaves
that link and its profile alone, so it never drops a link or connects the
device as another profile (#550). Only one of the hub's own Bluetooth
keyboard pairings is connected first, and two records must both name the
device's `BTAddress`: a device saved on the Bluetooth page
(`/data/codex/bt-devices.json`) and the saved target
(`/data/codex/bthid_target`). When that device is disconnected,
`/api/ir-send` establishes and verifies a stable link to it as the type it
was saved with, then submits the requested Harmony command. This avoids
losing the first key while the native HAL is still connecting. The saved
target alone is not enough: builds up to 2.6.0-rc3 wrote it after any
Bluetooth connect that worked, so it can name a stock device. Such a target
is ignored; nothing deletes or rewrites it on a key press. A device with no
valid `BTAddress` is refused with `bt-not-connected`.

Physical Harmony remotes require more configuration than direct WebGUI
control. A device needs a `16417Device<id>` button map; otherwise it can
appear in the remote's Devices list but tapping it has no selectable
menu (see [Touch device screens](#touch-device-screens), which builds
one). `tools/bluetooth_device_bridge.mjs`
clones both device maps from a known working Bluetooth template,
allocates unique map and button identities, and rewrites the
`Device.<id>` menu keys for the target.

Activity soft-button maps have the same constraint: every
`MenuItem.MenuName` must be `Activity.<ActivityId->`. The activity editor
repairs stale cloned menu keys during reconciliation and validates them
before saving, because a mismatched key can make a visible activity ignore
taps on a paired remote.

Harmony also represents a Bluetooth HID device twice inside an activity:
once for its normal playback/game responsibility and once as a
`KeyboardTextEntryActivityRole` for the same device ID. The paired
handheld uses that second role as its keyboard-routing and pairing marker.
The activity editor creates the role automatically for every
`Transport: 32` keyboard device and rejects an incomplete graph before
saving.

Check the FIFO keyboard runtime (`render_bluetooth_text_status_json()`):

```powershell
Invoke-RestMethod "http://<hub-ip>:8080/api/bt-text-status"
```

Send exact text through the keyboard FIFO runtime
(`render_bluetooth_text_json()`):

```powershell
Invoke-RestMethod "http://<hub-ip>:8080/api/bt-text" -Method Post -Body @{
  text = "Hello World`n"
}
```

`/data/codex/bin/codex_bthid_keyboard` runs on a hub that has a Bluetooth
keyboard target: it starts at boot and after an install when one is saved, and
the moment one is paired or connected. `/cache/bin/bthid_keyboard` is a
friendly symlink to it. On a hub with no target yet,
`/api/bt-text-status` answers `"runtime":false,"state":"no_target"`. The runtime
reads `/tmp/bthid_input`, sends exact press/release reports for ASCII
text, and uses the paired target saved by the Bluetooth controls. Text the
runtime refuses gives `400`.

Send a named key or shortcut through the low-level HID report path:

```powershell
Invoke-RestMethod "http://<hub-ip>:8080/api/bt-call" -Method Post -Body @{
  action = "report"
  type   = "btkeyboard"
  code   = "ctrl+l"
}
```

Send multiple named keys. Each key is encoded as a press and release pair:

```powershell
Invoke-RestMethod "http://<hub-ip>:8080/api/bt-call" -Method Post -Body @{
  action = "reportseq"
  type   = "btkeyboard"
  code   = "enter`nspace`nalt+f4"
  gapMs  = "35"
}
```

### Consumer-page TV keys

The hub's `btkeyboard` HID report descriptor already declares report ID 3 as
a Consumer Control collection (Usage Page `0x0C`, two 16-bit usages).  These
names send that report, so they need no re-pairing:

| Name | Usage | Key |
| --- | --- | --- |
| `achome` | `0x223` | AC Home |
| `acback` | `0x224` | AC Back |
| `acmenu` | `0x040` | Menu |
| `acsearch` | `0x221` | AC Search |
| `acguide` | `0x08D` | Media Select Program Guide |
| `acinfo` | `0x1BD` | AL OEM Features/Tips/Tutorial Browser (INFO) |
| `acsettings` | `0x096` | Media Select Tape (Google TV SETTINGS) |
| `acexit` | `0x204` | AC Exit |
| `acvoice` | `0x0CF` | Voice Command |
| `acpanel` | `0x2A2` | AC Desktop Show All Applications |

`achome` and `acback` are the two usages the Chromecast with Google TV remote
sends and are the verified Home/Back path.  On the Chromecast, `acmenu`,
`acguide`, `acvoice`, and `acpanel` are also mapped by the Google TV key
layout; `acsearch`, `acinfo`, `acsettings`, and `acexit` are the standard
usages but the Chromecast may ignore them (other Android TV hosts map some of
them).  The keyboard-page names (`home`, `menu`, `escape`, ...) are unchanged
and still produce the old report ID 1 keyboard report.

The press report is exactly six bytes: `A1 03` + the usage as two
little-endian bytes + two zero bytes (the second usage field).  The release is
`A1 03 00 00 00 00`.  Do not add padding; the descriptor's consumer report is
four payload bytes after the report ID.

A stock Bluetooth HID device profile (for example the NVIDIA Shield template
in the repo fixtures) already carries `Home` (`0C000223`) and `Back`
(`0C000224`) commands, so a physical remote button bound to those commands
sends the same consumer reports.  The `ac*` script names are for the web UI,
Android keyboard surface, and HTTP API; they are not new device command names.

More Consumer keys use the same report. An Android TV box without its own
key layout for the hub's keyboard (it reports vendor `0xFFFF`) maps them
through `Generic.kl`, where the keyboard-page `home` (`0x07/0x4A`) only
moves the cursor:

| Name | Usage | Android key |
| --- | --- | --- |
| `select` (`ok`) | `0x041` | DPAD_CENTER |
| `playpause` | `0x0CD` | MEDIA_PLAY_PAUSE |
| `stop` | `0x0B7` | MEDIA_STOP |
| `nexttrack` / `previoustrack` | `0x0B5` / `0x0B6` | MEDIA_NEXT / MEDIA_PREVIOUS |
| `fastforward` / `rewind` | `0x0B3` / `0x0B4` | MEDIA_FAST_FORWARD / MEDIA_REWIND |
| `channelup` / `channeldown` | `0x09C` / `0x09D` | CHANNEL_UP / CHANNEL_DOWN |
| `mute` | `0x0E2` | VOLUME_MUTE |
| `volumeup` / `volumedown` | `0x0E9` / `0x0EA` | VOLUME_UP / VOLUME_DOWN |
| `tvsleep` (`sleep`) | `0x032` | SLEEP (standby, never wakes) |
| `tvpower` (`power`) | `0x030` | POWER (toggles) |
| `tvwake` | `0x223` | HOME, used to wake the box (see below) |

HAL's system-control collection (report `0x04`) carries only System Sleep
(`0x01/0x82`), not System Wake Up (`0x01/0x83`), so the hub cannot send
WAKEUP. `tvwake` sends AC Home instead: any key over Bluetooth wakes an
Android TV box, and Home does no harm when it is already on.

`tvhome`, `tvback` and `tvmenu` are the same keys as `achome`, `acback` and
`acmenu`; the hub's [Bluetooth Harmony devices](#a-saved-target-as-a-harmony-device)
send those names. `consumer` plus a hex usage (`consumer221`,
`consumer:0x2FF`) sends any other usage from `0x001` to `0x2FF`.

Every name in both tables goes out in report 3, whatever its usage number:
`bt_consumer_usage()` in `codex_webui.c` is the one list. (Before, only
usages from `0x200` up did, so `acmenu`, `acguide`, `acinfo`, `acsettings`
and `acvoice` went out as keyboard keys; `acmenu` was keyboard `0x40`, F7.)
Consumer keys take no modifiers. They work in `report`/`reportseq` codes,
in saved-device scripts, and on the Bluetooth page.

Send a saved device's Bluetooth command (`render_bt_saved_command_json()`):

```powershell
Invoke-RestMethod "http://<hub-ip>:8080/api/bt-saved-command" -Method Post -Body @{
  deviceId = "<device-id>"
  command  = "<command-name>"
}
```

A command that cannot be sent gives `400` with the reason in `message`.

### A saved target as a Harmony device

A saved Bluetooth device with the `btkeyboard` profile (the Standard keyboard
profile used for Android TV, SHIELD, Google TV, and computers/laptops) can
become a Harmony device, so the Harmony remote, the Touch and activities can
use its keys and saved keyboard scripts like any other device's:

```powershell
Invoke-RestMethod "http://<hub-ip>:8080/api/bt-harmony-device" -Method Post -Body @{
  deviceId = "<saved-device-id>"
  publish  = "1"      # "0" removes it
}
```

The offline writer (`codexactivity` `CommitBtDevices`) adds an IP device
named after the saved device. It is built like the
[Home Assistant devices](#home-assistant-devices), but has its own tag
(`melodious-bt-`) and protocol, and one writer never touches the other's
devices. Its commands:

- `PowerOn` (`tvwake`), `PowerOff` (`tvsleep`), `PowerToggle` (`tvpower`)
- `DirectionUp`/`Down`/`Left`/`Right`: keyboard arrows
- `Select`, `Back`, `Home`, `Menu`
- `PlayPause`, `Play` and `Pause` (all three send Play/Pause), `Stop`,
  `NextTrack`, `PreviousTrack`, `FastForward`, `Rewind`
- `ChannelUp`, `ChannelDown`, `Mute`, `VolumeUp`, `VolumeDown`
- `0` to `9`
- Every publishable saved keyboard-script command stored on that Bluetooth
  device, appended after the fixed set. Its `{c}` token is `savedid<id>` using
  the saved command's stable ID. Scripts created before stable IDs used
  `saved<hex>` (UTF-8 hex of the saved command name up to 45 bytes) or
  `savedh<16-hex-fnv1a64><4-hex-len>` for longer names; those original tokens
  remain executable after an upgrade and rename. Accented Latin letters are
  transliterated (`é` -> `e`, `ß` -> `ss`, `œ` -> `oe`), disallowed punctuation
  becomes spaces, names over 48 characters are shortened, and clashes with
  built-in keys or earlier saved commands get a unique suffix (` Saved`, ` 2`,
  ...). A saved name with no ASCII letters or digits after transliteration is
  skipped and flagged on the Bluetooth page.

The protocol posts each press to `http://127.0.0.1:8080/api/bt-webhook`
(`render_bt_webhook_json()`) as `{"device":"<saved-device-id>",
"command":"<key or saved-script token>"}`. The hub answers `200 OK` at once
and executes the key or saved script (including `WAIT` and `TEXT` steps) in a
detached background worker serialized by `/var/run/codex-bt-webhook.lock`, so
neither the Harmony engine nor the web server blocks and concurrent presses
cannot interleave. Like the Home Assistant devices, a press is sent once;
holding a button does not repeat it. With Web UI sign-in on, the engine's
calls from 127.0.0.1 need no credentials (as for `/api/switch2/cmd` and
`/api/webos/cmd`); calls from anywhere else do.

Adding, editing, renaming or deleting a saved command on a published device
re-commits the Harmony device automatically. If a deleted or renamed command
is still referenced by an activity, button or sequence, `CommitBtDevices`
retains that command on the Harmony device (reported in `retainedCommands`)
instead of refusing the sync or leaving a dangling reference. The hub also
keeps the deleted script in a hidden `retained` record (and the original name
token on legacy renames), so the retained Harmony command still executes it.
Once the last reference is removed, the next update drops both the Harmony
command and its hidden script record cleanly.

Publishing a device that is already on Harmony again (`publish = "1"`, or
**Update Harmony device** on the Bluetooth page) brings it up to the hub's
current command set. Its device and command IDs stay, so activities,
buttons and anything that sends its commands by name keep working.

The device has discrete power: its PowerFeature uses `PowerOn` and
`PowerOff`, so it can take an activity role. `PowerOff` sends Sleep, which
only ever puts the box in standby. `PowerOn` wakes it with Home. While the
box sleeps, its Bluetooth link may be down; the webhook reconnects first,
which can take a few seconds, so give the device a power-on delay in its
settings if an activity sends keys right after waking it.

The reply is the writer's JSON (`added`, `removed`, `changed`, …); `422`
carries its refusal. It refuses to remove a device that an activity or
button still uses. The saved device records `"harmony": true`. Deleting
it, or changing its keyboard type, is refused until it is removed from
Harmony. Renaming it renames the Harmony device.

## Restore readiness

Whether the hub may take a restore of a bundle or a resource list yet
(`render_config_ready_json()`). The Backup view polls it and keeps those
restores locked until it answers `ready: true`.

```text
GET /api/config-ready
```

```json
{"ok": true, "ready": false, "reason": "starting", "message": "The hub is still starting up. ..."}
```

`POST /import` writes resource files straight to `/data/resources` and then
asks the codexactivity plugin to reload them. A file written before the
plugin's first-boot check of a never-set-up hub has no resource-index entry,
so the check takes the hub for one that was set up, never creates the
entries, and the engine boots without an account: every command then fails
with `560 "Account config data is not available"`. So `POST /import` of
`bundle`, `devices`, `functions`, `protocols`, `activities`, `maps` or
`automation` answers `503` with `message` until the hub is ready. The
settings targets (`mqtt`, `wifi`, `cloud`, `bluetooth`, `restrictions`) are
accepted at any time.

The form field `force=1` restores anyway. It is the way out when the hub can
never become ready (its engine or plugin won't start): the Backup view offers
it as "Restore without waiting", behind its usual confirmation, and the result
then says the hub was not ready. On a hub that is still preparing its first
start, a forced restore leaves the files without index entries; to recover,
move the restored files out of `/data/resources`, reboot, wait for `ready` and
restore again.

The blank-hub check only runs in local mode (cloud blocker on). A bundle that
turns the blocker on for a hub in cloud mode saves the blocker first and waits
up to 30 s for the plugin to report local mode and `ready`, then writes the
rest; if that takes longer it answers `503` with the blocker saved and nothing
else written, and the restore can simply be repeated. Restoring lists one at a
time onto a fresh hub in cloud mode has no such ordering: restore `cloud`
first.

A save that makes the engine reload has a limit on how long the hub may
answer "busy". The plugin waits 90 s for the engine to finish the reload.
If it has not, every change is refused with `500`, `rolledBack` and "The hub
is still loading its last change. Nothing was saved: try again in a minute.",
and the report says `reload-pending`. The engine then has 180 s more to come
back. After that (4.5 minutes from the start of the reload) every change gets
the same one answer for as long as the hub is up: `500`, `rolledBack`,
`restartNeeded: true` and "The hub has not finished loading its last change
and is not going to. Nothing was saved. Restart the hub (unplug it for ten
seconds), wait two minutes and try again." The editors show that sentence
next to Save and keep the edits; they do not count down to another try. The
report says `reload-stuck` meanwhile. (Measured in the 32 MB virtual hub:
inside a reload the engine waits for Logitech's hal task to answer a request
of its own, and when another request reaches that task while it waits, the
answer never comes. A restart is the only way out; nothing of ours can
release it.)

The plugin's worker writes `/var/volatile/codex-config-ready.json` (RAM)
about every 2 s, replacing it with a rename: `ready` once the engine listens
for `config_new`, no stock sync owns the resources, its blank-hub check has
run (local mode) and no reload is pending; `localMode` says whether the
blocker is on. `reason` is one of:

| `reason` | Meaning |
|---|---|
| `ready` | Restores are accepted. |
| `starting` | No report yet in the first 10 minutes after boot (the plugin starts about a minute after the hub). |
| `engine-starting` | The Harmony engine is not listening yet. |
| `resource-sync` | A stock resource sync is running. |
| `blank-hub-check` | The plugin has not checked a possibly never-set-up hub yet. |
| `store-setup-failed` | The blank-hub check could not create the empty resources; it runs again at the next boot. |
| `reload-pending` | The engine is inside a reload: one the plugin is waiting for, one it asked for that has not run yet, or one it gave up on that may still come back. Try again in a minute. |
| `reload-stuck` | The plugin gave up on a reload and the engine did not come back within the limit (4.5 minutes from the start of the reload). The engine's main task stays parked until the hub restarts, so nothing can be saved or restored until then: restart the hub. This answer stays until the hub restarts; it never goes back to "try again". |
| `engine-not-running` | The engine process (`/usr/bin/lua main.lua`) is not running. Nothing can be saved or loaded until the hub is restarted. |
| `plugin-not-running` | No report 10 minutes after boot: the plugin is not running, so a restore would not be loaded. |
| `plugin-not-responding` | The report is over 150 s old (a large save holds the worker; or it stopped). |

## System status

Read the bounded, non-mutating data shown by the modern System view
(`render_system_status_json()`):

```text
GET /api/system-status
```

```json
{
  "ok": true,
  "firmware": "4.15.600",
  "uptime": "1d 2h 3m",
  "memTotal": "62524 kB",
  "memory": "MemTotal: 62524 kB\n...",
  "uname": "Linux ...",
  "mounts": "...",
  "processes": "...",
  "logs": "--- startup log (newest lines) ---\n...",
  "lastBoot": "=== 2026-12-09 08:14:02 boot melodious=2.5.0 kernel=2.6.31-g89d565c ===\n...",
  "authMode": "open on local network"
}
```

`firmware` comes from `/etc/version`; `uptime` uses the dashboard's
human-readable format. The remaining detail fields use the same local
read-only sources as the legacy System panel and are captured in fixed
buffers. The response contains no configuration files or credentials,
performs no WAN request, and remains below 64 KiB. When Basic
authentication is enabled, this route returns `401` without valid
credentials.

`logs` holds the RAM logs, each cut to its newest lines: the startup log,
the recovery log, the Bluetooth keyboard log, the IR event log, and the
filtered local syslog. They live in `/var/volatile` and are gone at the next
reboot — see [Where Melodious logs](#where-melodious-logs).

`lastBoot` is the flash breadcrumb, `/data/codex/last-boot.log`: one line per
boot (time, Melodious version, kernel) plus every error-level Melodious line,
appended in batches and trimmed to the newest 32 KiB. It is what survives a
reboot, so it is the place to look when a hub restarted and the RAM logs are
empty.

## Where Melodious logs

Every log Melodious writes lives in RAM (`/var/volatile`), capped, with one
rotation, so it costs no flash and cannot fill the partition the hub boots
from. On the 6.18 kernel every `/cache` write lands on `mtd4` (`/data`), which
is why the old flash logs mattered for space even though they were small.

| Log | Path | Cap |
| --- | --- | --- |
| Startup / service log | `/var/volatile/codex-init.log` | 32 KiB + `.1` |
| Recovery AP | `/var/volatile/codex-recovery.log` | 32 KiB + `.1` |
| Bluetooth keyboard | `/var/volatile/codex-bthid-keyboard.log` | 32 KiB + `.1` |
| IR events | `/var/volatile/codex-ir-events.log` | 64 KiB + `.1` |
| **Breadcrumb (flash)** | `/data/codex/last-boot.log` | 32 KiB |

The breadcrumb is the only one on flash. `codex_breadcrumb.sh` writes it:
one boot line per boot, then a batched flush every five minutes that appends
only the error-level Melodious lines the file does not already hold, and
trims to the newest 32 KiB. Nothing on the IR-send or state-poll path writes
it, so an idle hub writes nothing at all between boots. The cap holds
whatever the file's size is (#575): the trim streams the file through a
sliding window, so its memory is bounded by the 32 KiB cap and never by the
file, and it fails closed — when the size cannot be read, or a trim fails,
nothing is appended, and an oversized file that cannot be trimmed is cut
down in place instead of being left to grow. At boot, before anything else
Melodious writes to flash, `init.sh` enforces the cap; the installers run
the same trim as their first command on the hub.

On the first boot after an update, the old flash logs
(`/cache/codex-init.log`, `/cache/codex-bthid-keyboard.log`,
`/cache/codex-recovery.log`, `/data/codex/ir-events.log`, and their `.1`
rotations) have their newest 32 KiB folded into the breadcrumb and are then
deleted, which gives `mtd4` and `mtd5` the space back. A later boot finds
nothing to fold and writes no extra line.

## LED

Set the hub's front LED to one of the hardware daemon's named states. This
drives the hardware directly (the same `sys.led` control the firmware uses
internally), so it is useful for locating a hub, confirming control works,
or signalling from an automation (`render_led_json()`).

```powershell
Invoke-RestMethod "http://<hub-ip>:8080/api/led" -Method Post -Body @{
  action = "pairing_start"
}
```

```json
{ "ok": true, "action": "pairing_start", "code": 200, "reply": "{\"code\":200,...}" }
```

`action` must be one of the states the hardware daemon accepts:
`config_success`, `config_failure`, `pairing_start`, `pairing_stop`,
`sync_start`, `sync_stop`, `fire_command`, `fw_download_start`,
`fw_download_stop`, `extender_mode`, `non_extender_mode`. Any other value
returns `400`. `ok` is true only when the hardware daemon replies with
code `200`. The LED is a status indicator, so the firmware may overwrite
the state on its next event (for example when an activity starts). See
`PROTOCOLS.md` for the `sys.led` command.

### Find my hub, and night mode

`action=find` is Melodious's own name for "Find my hub". On a hub running the
Linux 6.18 kernel it writes the 6.18 light driver's `led_find` file, which
shows the red slow blink for ten seconds whatever night mode says and then
gives the light back; the answer carries `"bypass":true`. It does not open a
pairing window (`pairing_start` does). On the stock kernel there is no such
driver, so `find` is `pairing_start` as before and the answer says
`"bypass":false`. A hub older than this action answers `400`, so an app only
sends `find` to a hub whose `GET /api/version` `features` lists `night-mode`.

Night mode makes the 6.18 kernel's light driver show only red errors, the
pairing blink and factory mode; the green idle state and the IR-fire flash
stay dark. The driver header (`build/kernel6-sprint1/drivers/harmony_pimento_policy.h`)
has the table of what the firmware writes and what night mode does with each
value. The stock 2.6.31 kernel has no driver for it and cannot be given one:
Logitech's `hal` redraws the light on every event.

```text
GET /api/night-mode
```

```json
{ "ok": true, "supported": true, "enabled": false, "findSupported": true }
```

`supported` is false on a hub without the driver's `night_mode` file (and the
`night-mode` feature is then absent from `GET /api/version`); a hub older than
this route answers `404`.

```text
POST /api/night-mode
{ "enabled": true }
```

Same-origin JSON like the other settings. The answer is the new state, as
above. A hub without the driver answers `409`; a body without a boolean
`enabled` answers `400`. The setting is saved in `/data/codex/night_mode.conf`
(`1` or `0`, written only when it changes) and `/init` applies it at boot, so
the light stays dark from the first moment.

## RF remotes

List the Harmony remotes paired with the hub's radio, pair one more, and
unpair one, with no cloud (`render_remotes_json()`,
`render_remote_pair_json()`, `render_remote_unpair_json()`). hal pairs
remotes itself: `rf.info` lists the radio's 6 pairing slots, `rf.pairing`
opens its pairing window and `rf.unpair` frees a slot.

```powershell
Invoke-RestMethod "http://<hub-ip>:8080/api/remotes"
```

```json
{"ok":true,"pairing":false,"multiRemote":false,"slots":6,
 "reply":"{\"id\":1,\"data\":{\"EquadID\":\"34827\",\"RFID\":\"…\",\"Devices\":[{\"EquadID\":\"16414\",\"SkinId\":\"\",\"DeviceIndex\":\"1\",\"RFID\":\"…\"},{\"EquadID\":\"16417\",\"SkinId\":\"99\",\"DeviceIndex\":\"2\",\"RFID\":\"…\"}],\"DeviceCount\":2},\"code\":200}"}
```

- `reply` is hal's `rf.info` answer as text. `DeviceIndex` is the radio
  slot. `EquadID` is the kind of remote: 16414 Harmony Smart Control,
  16417 a remote with a screen (its `SkinId` says which, see the table
  below), 16420 a keyboard, 16422/16423 Companion. Remotes without a
  screen report an empty `SkinId`.

  | `SkinId` (EquadID 16417) | Remote |
  | --- | --- |
  | 99 | Harmony Touch |
  | 100 | Harmony Ultimate |
  | 102 | Harmony Ultimate One |
  | 105 | Harmony Ultimate Home |
  | 108 | Harmony Ultimate Home / Pro (with home control) |
  | 111 | Harmony Elite |
  | 112 | Harmony 950 |

  The same number appears in the remote's own requests
  (`sus://product/<skin>/...`) and in the hub log when it pairs
  (`SkinId Write Success - <skin>`). Hub skins (97, 106, 109, see
  [FRESH_HUB_ACTIVATION.md](FRESH_HUB_ACTIVATION.md)) are a separate
  numbering.
- `multiRemote` is true while the hub runs the multi-remote `hal`
  ([MULTI_REMOTE.md](MULTI_REMOTE.md)): `/usr/bin/hal` is bind-mounted.
  `slots` is the radio's slot count.
- While a pairing window is open the answer is `{"ok":true,"pairing":true}`
  with no `reply`: during the window hal reads the same slot registers to
  decide what to unpair, and a second reader can take its answers.
- `502` when the radio doesn't answer.

```powershell
Invoke-RestMethod "http://<hub-ip>:8080/api/remote-pair" -Method Post `
  -ContentType "application/json" -Body '{"seconds":60}'
```

```json
{"ok":true,"seconds":60,"elapsedMs":21480,"pairCode":200,"multiRemote":false,
 "pair":"{\"id\":1,\"data\":{\"DeviceIndex\":\"3\",\"EquadID\":\"16414\",\"RFID\":\"…\",\"SkinId\":\"\"},\"code\":200}",
 "before":"<rf.info text>","after":"<rf.info text>"}
```

- Opens the radio's pairing window for `seconds` (10–120, default 60) and
  answers when it closes: as soon as a remote pairs, or when the time runs
  out. On a Harmony Smart Control, hold **Menu** and **Mute** for about
  5 seconds while it's open.
- Only the RF window opens. The button on the hub also starts Bluetooth
  advertising; this route doesn't.
- After a pair, stock hal unpairs any older remote of the **same kind** (it
  keeps one per EquadID). Remotes of other kinds are never touched, so a
  Smart Control joins a Touch but replaces an older Smart Control. With
  `multiRemote` only a remote with a screen (16417) or a keyboard (16420)
  replaces an older one; a
  second Smart Control joins the first and shares its maps. `before` and
  `after` are the slot tables either side of the window; compare them to
  see what changed (`pairOutcome()` in `views/remotes-model.js`).
- `pairCode` is hal's code for `rf.pairing`: `200` when a remote paired,
  anything else (`500` when the window timed out, `-1` for no answer) when
  none did. A remote that was already this hub's pairs back into its own
  slot: hal answers `200` with no `data`, and `before` and `after` are the
  same (seen on hardware, 2026-10-31). A window nobody used also leaves
  them the same, with `500`.
- One window at a time: a second request gets `409`. `409` with
  `"restarting": true` while the hub is about to restart to turn multiple
  remotes of one model off (below). If the "before" read
  fails the window doesn't open (`502`).
- `multiRemote` is reported as in `/api/remotes`.
- After a pair the engine tries to report it to Logitech
  (`RemoteManager/SavePairings`); behind the cloud blocker that fails at
  once and changes nothing.

```powershell
Invoke-RestMethod "http://<hub-ip>:8080/api/remote-unpair" -Method Post `
  -ContentType "application/json" -Body '{"slot":3}'
```

```json
{"ok":true,"slot":3,"code":200,"reply":"<rf.unpair text>",
 "before":"<rf.info text>","after":"<rf.info text>"}
```

- Unpairs the remote in radio slot `slot` (a JSON integer, 1–6) with `rf.unpair`
  (`{"deviceIdx":<slot>}`). The remote stops controlling the hub until it is
  paired again.
- `400` for a slot outside 1–6, `404` when no remote is paired there,
  `409` while a pairing window is open, and `502` when the radio doesn't
  list its slots or doesn't unpair (`ok:false`, with hal's `code`).
- `403` unless the request is `Content-Type: application/json` and any
  `Origin` it carries is this hub (`request_same_origin_json()`), so another
  web page can't send it from a browser while sign-in is off. The same goes
  for `POST /api/multi-remote`.

### Remote setup diagnostics

Why a remote with a screen is stuck on its setup screen (#422, #380, #278),
answered by the hub in one request: the hub's saved setup, the paired remotes,
a 5 minute capture of what the remote asks the hub for, and a plain-English
verdict (`render_remote_diag_json()`, `render_remote_diag_set_json()`,
`/api/version` feature `remote-diagnostics`). Settings, then Remotes, in the web
app and the desktop app has the page for it.

```powershell
Invoke-RestMethod "http://<hub-ip>:8080/api/remotes/diagnostics"
Invoke-RestMethod "http://<hub-ip>:8080/api/remotes/diagnostics?lines=1"
Invoke-RestMethod "http://<hub-ip>:8080/api/remotes/diagnostics" -Method Post `
  -ContentType "application/json" -Body '{"action":"start"}'
```

```json
{"ok":true,"api":1,"melodious":"2.6.0-rc5","firmware":"4.15.600",
 "checks":{"remotes":{"read":true,"pairingOpen":false,"paired":[{"slot":2,"equadId":"16417","skinId":"112"}],"screenRemotes":1},
  "multiRemote":{"enabled":false,"active":false},"twoScreen":"off",
  "preferences":{"read":true,"mode":"number3","accountId":"present","discoveryServer":"stock"},
  "statedigest":{"read":true,"isSetupComplete":"true","mode":"number3","accountId":"present","discoveryServer":"stock"},
  "context":{"present":true,"indexed":true,"setupSessionType0":"yes"}},
 "capture":{"state":"idle","startedAt":0,"elapsedSeconds":0,"maxSeconds":300,"remainingSeconds":300,"bytes":0,"maxBytes":65536,"lines":0,"markerSeen":false},
 "events":{"asked":false,"answered":false,"syncStarted":false,"syncEnded":false,"failed":0,"linkLoss":0,"linkEstablished":0},
 "verdict":{"code":"ready","title":"The hub's setup looks right","detail":"…"}}
```

- `GET` reads files, so it is cheap: `checks` come from
  `/data/luaworks/provision/preferences`, the `statedigest` file,
  `/data/resources/Context.json` and `index.json`, and the radio's slot table.
  Only words come back (`present`, `missing`, `number3`, `number2`, `stock`, `custom`),
  never an account id, a token, an address or a radio id. While a pairing window
  is open the slot table is not read (`pairingOpen`), and while a capture runs
  it is skipped too (`"skipped":true`), because every `rf.info` writes lines
  into the log being followed.
- `POST` takes JSON only (`{"action":"start"}`, `{"action":"stop"}`,
  `{"action":"repair_hub_setup","confirm":true}` or
  `{"action":"send_hub_account","slot":N,"confirm":true}`) and the same Origin
  rule as the other writes. `start` with a capture running answers
  `"alreadyRunning":true` and changes nothing; `"restart":true` stops the
  running capture cleanly and starts over, replacing the file.
- `repair_hub_setup` (#278) is for a hub that Logitech's cloud activated in
  setup mode 2 (stock's "Extender" mode: an account id, but no resource or sync
  path) and that was rooted afterwards. Its offline setup is only seeded in
  mode 3, so a remote with a screen pairs and never syncs
  (`preferences.mode` reads `number2`, `isSetupComplete` stays `false`, and
  `Context` is missing). With the cloud blocker on and the number 2 in
  `/data/luaworks/provision/preferences`, it keeps a copy of that file as
  `preferences.mode2.bak` next to it (owner-only; an older copy moves to
  `preferences.mode2.bak.1`), changes that one JSON token from `2` to `3` (every
  other byte stays, the file keeps its permissions), reads the file back, answers
  `{"ok":true,"repaired":true,"backup":"preferences.mode2.bak","rebooting":true,
  "message":…}` and restarts the hub about three seconds later. `confirm` must be
  the JSON `true`: anything else is `400`. It answers `409` and changes nothing
  when the cloud blocker is off (mode 3 would make the hub try Logitech's
  servers), the file can't be read, is not a JSON object, or its mode is
  anything but the number 2 (the text `"2"`, 0, 1, 3 and 4 included); `500`
  when the copy or the change can't be saved (the file is put back). On the next
  start the setup is seeded, as on a blank hub. The hub also does this on its
  own at boot (`netservicestarter.lua`, `codex hub setup: mode 2 changed to 3`
  in the log) and restarts once; after it the mode is 3, so it can't repeat.
- `send_hub_account` is the explicit, no-cradle path for Account Conflict.
  `slot` must be a JSON integer from 1 to 6 naming a remote with a screen
  (`EquadID` 16417) in the current `rf.info` table, and `confirm` must be the
  JSON `true`. Missing confirmation, a bad or unpaired slot, a remote without a
  screen, an unreadable table, a pairing window or a running capture refuses
  the action without sending account data. The answer identifies the action
  and has `"sent":false`.
- The hub first asks its engine for `setup.account?getProvisionInfo` with `{}`.
  It refuses an unsuccessful answer, a mode other than the number 3, or a
  missing/ambiguous `accountId` or `activeRemoteId`. For an acceptable answer it
  makes one direct in-process hal LTCP call to the selected slot only:
  `hot.1N.setup.account?provision`, where `N` is the slot (slot 2 therefore uses
  `hot.12.setup.account?provision`). Its data is
  `{"provisionInfo":<the live data object>}`, with every live field preserved,
  `mode` changed to the number 4 and `errorCode` omitted, matching the remote's
  `autoProvisionFromHub`. Direct hal is used because the engine's stock
  forwarding whitelist does not include this `setup.account` command; no
  Logitech runtime file is patched.
- A success requires both the transport reply code and the remote handler's
  `data.errorCode` to be 200. A transport failure, timeout, refusal or malformed
  reply answers `ok:false`, `sent:false` and a plain error; it never claims the
  account was sent. Success answers `ok:true`, `sent:true`, the slot and a
  message. The stock handler saves mode 4 and broadcasts its provision event;
  if the conflict screen remains, the message tells the user to restart the
  remote with a 15-second Off hold. The hub never reboots the remote
  automatically. Account ids, email addresses, tokens, full provision data and
  raw engine/remote replies are never logged or returned by this route.
- The capture is one process that follows `logread -f` (it skips everything
  already in the log when it starts, found by a marker line it writes), keeps
  only lines about a remote's setup (`getProvisionInfo`, `statedigest`,
  `updateSetUpSession`, `setup.account`, `setup.firmware`, `setup.sync`,
  `harmony.resourcemanager`, the remote's own `transport: ltcp` setup
  requests) and the radio (`rf.`, pairing, link events), and drops the status
  poll (`connect.statedigest?get`) and `rf.info`. Every line is masked on the
  hub before it is written: email addresses, Wi-Fi names and passwords, MAC and
  IP addresses other than loopback, account, remote, hub and webhook ids,
  tokens and a remote's serial number. It writes into RAM
  (`/var/volatile/codex-remote-diag.log`), at most 64 KiB (`maxBytes`), holds
  `/var/run/codex-remote-diag.lock` while it runs (one at a time) and ends by
  itself after 5 minutes, about 3 seconds after the remote ends its sync, or when
  the file is full, taking its `logread` with it.
- `capture.state` is `idle`, `running`, `stopped`, `timeout`, `done` (the
  remote's sync ended), `capped` (the file filled) or `error`. `?lines=1` adds
  `lines`: the kept lines, masked a second time on the way out.
- `verdict.code` is one of `ready`, `no_screen_remote`, `hub_state_invalid`
  (setup mode not the number 3 (when it is the number 2 the verdict carries
  `repair`: `{"kind":"mode2","available":true,"backup":"preferences.mode2.bak",
  "steps":[…],"keeps":"…"}` with the three things the repair does, in the hub's
  own words, or `{"kind":"mode2","available":false,"reason":"cloud_blocker_off"}`
  while the cloud blocker is off, when there is nothing to press), setup complete flag not set, `Context` missing
  or not in the index, setup session not type 0, or the hub refused the
  remote's state request), `waiting`, `waiting_for_sync`,
  `syncing`, `never_asked`, `stopped_before_sync`, `account_conflict`
  (a `statedigest` the hub actually sent had another mode, no
  account id or a custom discovery server, which makes the remote show "An
  account conflict between your Harmony Remote and hub has been detected"),
  `unchanged_no_sync` (the hub's last state answer was 304, "not changed", and
  the remote fetched nothing after it), `fetch_failed`, `sync_unfinished` and
  `completed`. `title` and `detail` are the words to show. A 304 (or any state
  answer with no digest body) is never `account_conflict`.
- `hub` carries `uptimeSeconds`, `memTotalKb`, `memFreeKb`, `memAvailableKb`
  (-1 where a value could not be read) and `restartedRecently` (up under an
  hour), so a report shows a hub that restarted minutes ago plainly.

### Remote background

The paired remote with a screen keeps its own settings on the hub (the
`Settings` resource), its background among them. Pictures are saved on the hub
and the remote fetches them from it; nothing goes through Logitech. See
[REMOTE_BACKGROUNDS.md](REMOTE_BACKGROUNDS.md).

```powershell
Invoke-RestMethod "http://<hub-ip>:8080/api/remote-background"
```

```json
{"ok":true,"settings":{"RemoteName":"Harmony Elite","Settings":[
  {"Name":"UserImages","MaxCount":5,"Values":["<name>.png"]},
  {"Name":"BackgroundImage","DefaultValue":"<default>.png","Values":["<name>.png"]}]}}
```

- `settings` is the remote's `Settings` resource as the hub holds it, or
  `null` before a remote with a screen has synced with the hub.
  `BackgroundImage` is the picture on its screen, `UserImages` the pictures
  saved for it (newest first, at most `MaxCount`).
- `GET /api/remote-background/image?name=<name>` answers a saved picture
  (`image/png`); `<name>_small` is its thumbnail. `400` for a name outside
  letters, digits, `_` and `-`; `404` when the hub doesn't have it.

```powershell
Invoke-RestMethod "http://<hub-ip>:8080/api/remote-background" -Method Post `
  -ContentType "application/json" -Body '{"action":"select","image":"<name>.png"}'
```

```json
{"ok":true,"saved":true,"localOnly":true,"message":"Saved. Sync the remote to see it.",
 "reply":"<codexactivity's answer>"}
```

- `{"action":"upload","image":<PNG>,"thumbnail":<PNG>}`: base64 or `data:`
  URLs of a 240x320 PNG and its 60x80 thumbnail, at most 32 KB each (a
  screen remote fetches pictures at about 7 KB/s; see
  [REMOTE_BACKGROUNDS.md](REMOTE_BACKGROUNDS.md)). Each must be an 8-bit
  RGBA or palette PNG: those are the kinds a screen remote shows (an RGB PNG
  stays blank). The hub
  checks both, saves them as `<name>.png` and `<name>_small.png`, makes the
  picture the background and puts it first in `UserImages`; a picture that
  drops off the list (past `MaxCount`) is deleted. The change moves
  `contentVersion`, which is what makes the remote fetch the picture.
- `{"action":"select","image":"<name>.png"}` makes a picture already in
  `UserImages` the background; `{"action":"default"}` goes back to Logitech's
  default.
- The change is a `CommitRemoteBackground` transaction in codexactivity and
  publishes a new revision. Choose **Sync remote** in the remote's own
  settings to see it.
- `400` for a bad body (a picture of the wrong size or not a PNG, an unknown
  action), `422` when the writer refuses (no remote settings on the hub yet, a
  picture that isn't in the list, the cloud blocker off), `503` when the
  writer doesn't answer. `403` as for `/api/remote-unpair`.

### Remote images (activity icons and favorite logos)

A screen remote shows an icon per activity (the activity's `ImageKey`) and a
logo per favorite channel (`dialPositions` in the `CD_<ContentProfileKey>`
resource). It fetches both through the hub, which answers from its own store. See
[REMOTE_IMAGES.md](REMOTE_IMAGES.md).

```powershell
Invoke-RestMethod "http://<hub-ip>:8080/api/remote-images"
```

```json
{"ok":true,"localOnly":true,"total":4,"missing":3,"offset":0,"truncated":false,
 "contentImageHost":"https://<logo host>","images":[
  {"kind":"activity","name":"<name>_small","activityId":"<id>","activityName":"Watch TV",
   "uri":"<BaseImageUri>Activity/<name>_small.png","stored":false},
  {"kind":"logo","name":"ci_<uuid>","deviceId":"<id>","channel":"News","number":"3",
   "uri":"content-image://1.0/image/<uuid>.png","stored":false},
  {"kind":"activity","name":"<name>","activityId":"<id>","activityName":"Watch TV",
   "uri":"<BaseImageUri>Activity/<name>.png","stored":true}]}
```

- The list comes from the hub's own data (ActivityList and every `CD_*`
  resource), so no remote has to sync first. `uri` is the address the remote
  asks for; `stored` says whether the hub holds the image.
- `images` lists missing images first and stops at 100 entries or about
  24 KB (`truncated`); `total` and `missing` count all of them. Store some
  and ask again to reach the rest.
- `?offset=N` skips the first N missing images, to get past ones that
  could not be synced; the answer repeats it as `offset`.
- `contentImageHost` is the scheme and host of the logo address in the hub's
  discovery data (`ContentImageService/Image`), which stands in for
  `content-image://` when fetching a logo; absent when the hub has none.
- `GET /api/remote-images/image?name=<name>` answers a stored image
  (`image/png`), as `/api/remote-background/image` does, but lets the browser
  keep it for a day (`Cache-Control: private, max-age=86400`): a name never
  gets other content. A `404` is not cached.

```powershell
Invoke-RestMethod "http://<hub-ip>:8080/api/remote-images" -Method Post `
  -ContentType "application/json" -Body '{"images":[{"name":"ci_<uuid>","image":"<base64 PNG>"}]}'
```

```json
{"ok":true,"localOnly":true,"saved":["ci_<uuid>"],"failed":[],"configVersion":42}
```

- Stores images the desktop app downloaded from Logitech (the hub never
  fetches them itself). Only names from the `GET` list are accepted; each PNG
  may be up to 512x512 pixels and 512 KB, at most 64 per request and 1 MB in
  all. `failed` lists each refused image with its reason; `ok` is true when
  at least one was saved. One revision follows, so the remotes sync again.
  One bad image (not a PNG, over 512 pixels a side) refuses the whole
  request with `400`; send the others again without it.
- `400` for a bad body, `422` when nothing was saved, `503` when the writer
  doesn't answer. `403` as for `/api/remote-unpair`.

```powershell
Invoke-RestMethod "http://<hub-ip>:8080/api/activity-icon" -Method Post `
  -ContentType "application/json" -Body '{"image":"<base64 70x70 PNG>","thumbnail":"<base64 38x38 PNG>"}'
```

```json
{"ok":true,"localOnly":true,"name":"<name>","imageKey":"Activity/<name>.png"}
```

- Stores a new activity icon and its thumbnail under a fresh name. Put
  `imageKey` in the activity's `ImageKey` (and a `BaseImageUri` if it has
  none) with the next `/api/activity-save`; that save publishes the revision.

### Favorite channels

A screen remote lists favorite channels for an activity that has a channel
changing device, or an IP-device role (Roku, Sonos, HEOS). They belong to that
device (`dialPositions` in `CD_<ContentProfileKey>`), each with a channel number,
a name and a logo; pressing one sends the number as a channel change. See
[REMOTE_IMAGES.md](REMOTE_IMAGES.md).

```powershell
Invoke-RestMethod "http://<hub-ip>:8080/api/favorites?deviceId=<id>"
```

```json
{"ok":true,"localOnly":true,"deviceId":"<id>","exists":true,"canCreate":true,
 "actionTiles":true,"serviceId":"{<lineup id>}","etag":"\"<etag>\"","count":3,"max":64,"positions":[
  {"number":"2","name":"Kids","station":"<uuid>","image":"<uuid>.png","logo":"ci_<uuid>","stored":true},
  {"number":"3","name":"News","station":"<uuid>"},
  {"number":"900","name":"Garage","station":"<uuid>","action":{"deviceId":"<id>","command":"<name>"}}]}
```

- `positions` is in the remote's order and is left out when the device has
  no favorites (`count` is 0). `logo` is the name to ask
  `/api/remote-images/image` for; `stored` says whether the hub holds it. An
  entry without a logo has neither `image` nor `logo`.
- `actionTiles` is true on a hub that runs action tiles; an older hub leaves
  it out, and ignores an `action` it is sent. An entry with an `action` is
  a tile: choosing it on the remote runs that device command instead of
  tuning ([REMOTE_IMAGES.md](REMOTE_IMAGES.md#action-tiles)).
- `exists` is false for a device with no favorites resource yet. `canCreate`
  then says whether the first save can make one; `reason` says why not (an id
  the hub doesn't know, a channel list another device uses, favorites the hub
  has but can't read).
- `400` for a `deviceId` that isn't 1 to 12 digits.

```powershell
Invoke-RestMethod "http://<hub-ip>:8080/api/favorites" -Method Post -ContentType "application/json" `
  -Body '{"deviceId":"<id>","etag":"\"<etag>\"","logos":["<base64 PNG>"],"positions":[
    {"number":"3","name":"News","station":"<uuid>","logo":0},
    {"number":"2","name":"Kids","station":"<uuid>","image":"<uuid>.png"},
    {"number":"12-1","name":"Sport"}]}'
```

- Replaces the device's whole list, in the order sent; the answer is the new
  list, as from `GET`, plus `configVersion`.
- An entry with a `station` from the list keeps that favorite (and anything
  else the hub stores with it); one without is new. `image` keeps the logo
  the entry names, which must be one this device's favorites use; `logo` is a
  place (from 0) in `logos` and stores that PNG as a new logo under a fresh
  name; with neither, the favorite has no logo.
- `action` makes the entry an action tile: `{"deviceId":"<id>","command":
  "<name>"}`, a device on the hub and one of its commands (the name is 1 to
  64 bytes without control characters). `null` removes it; an entry that
  doesn't mention `action` keeps the one it had. A tile's `number` must be
  one no other entry in the list uses.
- `number` is 1 to 8 characters of digits, `.` and `-`; `name` is 1 to 64
  bytes without control characters. At most 64 favorites, and 64 new logos
  of up to 512x512 pixels and 512 KB each (1 MB for the whole request).
- `etag`, when sent, must be the one from `GET`: a list that changed since
  is refused. Logos no favorite uses any more are deleted. One revision
  follows, so the remotes sync again and fetch the new logos.
- `400` for a bad body or logo, `422` when the writer refuses (a stale
  `etag`, a bad entry, a device that can't have favorites, the cloud blocker
  off), `503` when the writer doesn't answer. `403` as for
  `/api/remote-unpair`.

### Multiple remotes of one model (experimental)

The Settings switch for [MULTI_REMOTE.md](MULTI_REMOTE.md)
(`render_multi_remote_json()`, `render_multi_remote_set_json()`).

```powershell
Invoke-RestMethod "http://<hub-ip>:8080/api/multi-remote"
```

```json
{"ok":true,"enabled":false,"active":false,"supported":true,
 "halMd5":"a3fdd823440c43f36e235fe51c45f008",
 "stockMd5":"a3fdd823440c43f36e235fe51c45f008",
 "patchedMd5":"cafdd7930309c7d74a6a41a87642f0c1","reason":""}
```

- `enabled`: `/data/codex/multi_remote.conf` says `1`.
- `active`: the multi-remote `hal` runs (bind-mounted over `/usr/bin/hal`).
- `supported`: `/usr/bin/hal` is exactly `stockMd5` (or already `patchedMd5`).
  Otherwise `reason` says why it can't be turned on.

```powershell
Invoke-RestMethod "http://<hub-ip>:8080/api/multi-remote" -Method Post `
  -ContentType "application/json" -Body '{"enabled":true}'
```

```json
{"ok":true,"enabled":true,"rebooting":true}
```

- **On:**
  1. Builds `/data/codex/bin/hal_multiremote` on the hub from its own
     `/usr/bin/hal`, with the edits in `payload/helpers/hal_multiremote_patch.json`.
  2. Keeps it only if its MD5 is exactly `patchedMd5`.
  3. Writes the setting.
  4. Answers, then reboots the hub about 3 seconds later (`rebooting`), since
     `hal` starts once at boot.
- **Off:** writes `0` and reboots if the copy was running. Under the pairing
  lock, after checking the slot table, it also writes the pending-restart
  guard `/var/run/codex-multi-remote-pending`. `/api/remote-pair` refuses
  while that's there, so no duplicate can join before the stock `hal` starts.
  It lives in RAM, so the reboot clears it, and it lapses after 10 minutes. `rcS.local`
  deletes the copy at that boot; a copy that isn't running is deleted at once.
  It's refused with `409` (and `duplicates`, e.g. `"16414 (slots 1, 2)"`)
  while two remotes of one model are paired: the stock `hal` hangs its radio
  on them, so unpair the extra ones first.
- **Errors:**
  - `409` when the hub's `hal` isn't the supported build (`error` explains,
    with `halMd5`), or another change is in progress.
  - `500` when the copy can't be built or doesn't match (`error` says why),
    or flash is short.
  - `502` when the radio doesn't list its remotes (off only).
  - `403` for a request that isn't same-origin JSON (as for
    `/api/remote-unpair`).
- **Forced off:** `{"enabled":false,"force":true}` skips the pairing lock and
  the slot table check, for a radio that has stopped answering (the plain
  "off" answers `502` then). It writes `0` and reboots; the answer adds
  `"forced":true`. If two remotes of one model are still paired the stock
  `hal` hangs too; turning it back on doesn't need the radio. `force` must be
  `true` or `false` (`400` otherwise) and means nothing when turning it on.
- `enabled` while `active` is false and `supported` is false means the hub's
  `hal` changed since it was switched on (a firmware update): `rcS.local`
  won't bind the copy, and turning it off clears the setting.

A remote without a screen (the Smart Control, 16414, or the Companion,
16422 or 16423) keeps no setup and never syncs. hal names its keys from one
shared table and sends each press tagged with the remote's own EquadID
(`control.button?press&buttonKey=<Name>&equadId=<id>`), and the engine
answers from that remote's maps (`buttonPress` in the engine's
`activity.lua`). `<EquadID>Activity<id>` answers keys while that activity
runs; without it the remote does nothing in that activity, and a key it
lacks falls back to the root map. `<EquadID>Root` holds the three activity
buttons (`WatchTVActivity`, `MovieActivity`, `MusicActivity`), each with a
`ButtonActivityAction` on press (`EventType` 1) and long press
(`EventType` 2), and answers keys while everything is off. So a Companion
never reads `16414Root`. The engine adds `PowerOffActivity` to the root
map itself. With no root map the engine drops every press from that remote
while nothing runs, so it can't start an activity. The web wizard makes a
missing one when it saves an activity that has that remote's
`<EquadID>Activity<id>` map, with that activity on the button for its kind
(TV, Movie or Music; a game takes TV), and never changes one that exists. A
remote with a screen (16417) has no activity buttons and gets no root map.
The web app's Remotes page edits each paired remote's activity
buttons (`#activitybuttons/<EquadID>`) and keys per activity
(`#touch/<id>/<EquadID>`), all through `/api/activity-save`. A key edit
writes every remote's map in one save unless the owner sets that key for
one remote only.

Pairing writes nothing to `MapList`, Logitech's setup made activity maps
only for the remotes the account had, and Melodious 2.1.0 and older
omitted `16417Activity<id>` on hubs that only ever had a remote with a
screen (issues #86, #250). When a paired remote lacks
`<EquadID>Activity<id>`, the engine silently drops presses while that
activity runs. `codexactivity.lua` repairs missing maps automatically
after every install/update and at hub boot (backing up resources first,
reloading the engine and publishing a new revision so screen remotes
resync on their own), without touching existing maps. As a manual
fallback, the Remotes page also repairs missing maps after a pairing
window or via its "Add its keys" button for both screen remotes and
remotes without a screen, copying command keys another remote already
has in that activity (or an empty map when none has any). Existing maps
are never changed.

### USB Ethernet (experimental)

The Settings switch and the Wired Ethernet page for
[USB_ETHERNET.md](USB_ETHERNET.md) (`render_usb_eth_json()`,
`render_usb_eth_set_json()`).

```powershell
Invoke-RestMethod "http://<hub-ip>:8080/api/usb-eth"
```

```json
{"ok":true,"enabled":false,"supported":true,"kernel":"2.6.31-g89d565c",
 "ehciBound":false,"driverLoaded":false,"gadgetLoaded":false,
 "usbDevice":"","usbProduct":"","ifname":"","carrier":false,"ipv4":"",
 "platformRegistered":false,"operational":false,"state":"platform_absent",
 "reason":"","routeMode":"","speedMbps":null,"fullDuplex":null,
 "netmask":null,"router":null,"dns":[],"ipMode":"dhcp",
 "staticConfig":{"address":"","netmask":"","gateway":"","dns":[]},
 "separateNetwork":false,"gatewayUnreachable":false,"wifiIp":"192.168.1.50",
 "wifiOff":false,"wifiSuspended":false,"wifiNeedsRestart":false,"wifiOffBlocked":null,
 "rxBytes":null,"txBytes":null,"lanInterface":"ath0"}
```

- `enabled`: `/data/codex/usb_eth.conf` has `ENABLED=1`.
- `supported`: the running kernel is `2.6.31-g89d565c`.
- `ehciBound`, `driverLoaded`, `gadgetLoaded`, `usbDevice` (`VID:PID`),
  `usbProduct`, `ifname`, `carrier` and `ipv4` come from
  `/data/codex/bin/codex_usbeth status`.
- `operational` is true only in state `operational` (interface up, link,
  DHCP lease, wired routing applied). **Enabled is not operational.**
  `state`/`reason` carry the service worker's progress or failure
  (`starting`, `failed` + e.g. `phy_not_ready`, `adapter_absent`,
  `awaiting_carrier_dhcp`, `degraded_routing`, …), and `routeMode` is
  `policy` or `metric` once wired-path routing is applied. Poll `GET`
  after toggling; `POST` returns as soon as the worker is queued.
  `gateway_unreachable` (reason `gateway_lost`): the gateway didn't answer
  through the cable, so local traffic stays on Wi-Fi for now.
  `degraded_routing` with reason `prefix_mismatch`: the cable is on Wi-Fi's
  network with another subnet mask, so local traffic (and Wi-Fi) stays on
  Wi-Fi. `failed` with reason `worker_stopped`: the worker died and the egress
  guard handed everything back to Wi-Fi.
- `speedMbps`/`fullDuplex`: the wired link, from the driver (`null` if it
  doesn't say). `netmask`, `router` and `dns`: the wired address's mask, the
  cable's default-route gateway (the static settings' in static mode) and the
  DNS servers in `/etc/resolv.conf`. `rxBytes`/`txBytes`: wired traffic.
- `ipMode`: `dhcp` or `static`. `staticConfig`: the saved static settings,
  kept while on DHCP so the form remembers them.
- `lanInterface`: where local traffic goes, the wired interface or `ath0`.
  `separateNetwork`: operational, but on another network than the gateway's,
  so the cable is only an extra address. `gatewayUnreachable`: as above.
- `wifiOff`: "Turn Wi-Fi off while the cable works" is on. `wifiSuspended`:
  Wi-Fi is off right now. `wifiNeedsRestart`: it's on, but the running egress
  guard predates its Wi-Fi watchdog (after an upgrade), so Wi-Fi stays on until
  the hub restarts. `wifiOffBlocked`: `"noRouter"` when it's on but can't
  happen (cloud blocker off and no default route through the cable), else
  `null`. `wifiIp`: Wi-Fi's address, if it has one.

```powershell
Invoke-RestMethod "http://<hub-ip>:8080/api/usb-eth" -Method Post `
  -ContentType "application/json" -Body '{"enabled":true}'
```

- Writes `/data/codex/usb_eth.conf` (`ENABLED=1` or `ENABLED=0`), runs
  `/data/codex/usb_eth_service.sh start --force` (or `stop`), and answers with
  the updated state object above.
- Also takes `{"wifiOff": true|false}` and `{"ipMode": "dhcp"}` or
  `{"ipMode": "static", "address": "192.168.1.20", "netmask":
  "255.255.255.0", "gateway": "192.168.1.1", "dns1": "1.1.1.1", "dns2": ""}`
  (gateway and DNS optional), alone or together with `enabled`. They are stored
  in `usb_eth.conf` (`WIFI_OFF`, `IP_MODE`, `IP_ADDRESS`, `IP_NETMASK`,
  `IP_GATEWAY`, `IP_DNS`), keeping the other settings, and the worker reads
  them on its next pass; only `enabled` starts or stops it. Switching to DHCP
  keeps the static values. Static settings that aren't valid get `400` with
  `error` and `field` (`address`, `netmask`, `gateway`, `dns1` or `dns2`).
- Turning it off answers first and stops the service 2 s later
  (`usb_eth_service.sh stop-if-disabled`, which keeps it running if it was
  switched back on meanwhile), so a browser connected over the cable (with
  Wi-Fi off) still gets the reply.
- Requires a same-origin `application/json` request (`403` otherwise), at
  least one of the members above with the right type (`400` otherwise), and
  kernel `2.6.31-g89d565c` when enabling (`409` otherwise).

### External USB Wi-Fi, 5 GHz (experimental, Linux 6.18 only)

The Settings switch for [USB_5GHZ_WIFI.md](USB_5GHZ_WIFI.md)
(`render_usb_wifi_json()`, `render_usb_wifi_set_json()`).

```powershell
Invoke-RestMethod "http://<hub-ip>:8080/api/usb-wifi"
```

```json
{"ok":true,"supported":true,"enabled":false,"radio":"builtin","driver":"ath9k","chip":"ath9k","country":""}
```

- `supported`: the running kernel is Linux 6.x (the dongle drivers and
  firmware live in its module set). On a stock 2.6.31 hub it is `false`, the
  Settings switch is shown disabled ("Needs the newer hub kernel", never
  hidden), and a POST answers `409` without ever writing the conf.
- `enabled`: `/data/codex/usb_wifi_dongle.conf` has `ENABLED=1`.
- `radio`: `"usb"` while a dongle holds `ath0` (the built-in radio is then
  `ath9`), else `"builtin"`. `driver`/`chip`: from
  `/sys/class/net/ath0/device/driver` when exposed (`mt76x0u` → `MT7610U`,
  `mt76x2u` → `MT7612U`, `rtw88_8822bu` → `RTL8822BU`). `country`: the
  conf's valid `COUNTRY=` code, or `""`.
- The same radio fields ride the network overview: `wifi.radio`,
  `wifi.driver`, `wifi.chip` and a top-level `usbWifi` object.

```powershell
Invoke-RestMethod "http://<hub-ip>:8080/api/usb-wifi" -Method Post `
  -ContentType "application/json" -Body '{"enabled":true}'
```

- Same-origin JSON. Writes `ENABLED=` (keeping a valid `COUNTRY=`) and,
  when switching on, kicks `usb_port_service.sh wifi` and its fallback
  watchdog. Switching off takes effect at the next restart; unplugging the
  dongle falls back to the built-in radio at once. A body without a boolean
  `enabled` answers `400`; a hub already changing the setting answers `409`.

```powershell
Invoke-RestMethod "http://<hub-ip>:8080/api/network-overview"
```

The Wired Ethernet page's network overview (`render_network_overview_json()`,
from `usb_eth_service.sh overview`; read-only): `wifi` (`interface`, `ip`,
`netmask`, `mac`, `up`, traffic and error counters, `ssid`, `state`, `bssid`,
`security`, `cipher`, `standard`, `frequencyGhz`, `bitRate`, `quality`,
`signalDbm`, `noiseDbm`, `txPowerDbm`, `suspended`), `wired` (the same
interface fields plus `carrier`, the link from
`/sys/class/net/<iface>/carrier`, false while the interface is down;
`speedMbps` and `fullDuplex`, `null` without a link; and `mode`) or `null`,
`routes` (each `destination`, `gateway`, `netmask`, `flags`, `metric`,
`interface`), `dns`, `lanInterface`, `gateway` and `cloudBlocker`. `available`
is false if the service isn't installed.

## State changes (cheap liveness)

Poll for state changes without a full engine round-trip
(`render_state_json()`). The hub keeps a `stateVersion` that increments on
every state change (an activity starting or stopping, from any source —
the app, a remote, or another client). Pass the last version you saw; the
hub answers "unchanged" until it moves.

```text
GET /api/state?version=<lastStateVersion>
```

```json
{ "ok": true, "code": 200, "changed": true,
  "reply": "{...digest including a new stateVersion...}" }
```

- `code` is `304` with `changed:false` when nothing has changed since
  `version` (a cheap response, safe to poll every few seconds).
- `code` is `200` with `changed:true` when state moved; `reply` carries
  the full state digest, including the new `stateVersion` to pass on the
  next poll.
- Omit `version` (or pass an impossible one) to force a full read.

The web UI uses this to stay live: it polls this endpoint on a short
interval and only re-reads the full activity state
(`/api/activity-state`) when `changed` is true. See `PROTOCOLS.md` for
the underlying `connect.statedigest?get`.

## Exports

Every export is a GET handled by `send_file_download()`,
`send_bundle_download()`, `send_cloud_download()`,
`send_timezone_download()`, `send_ntp_download()`, `send_bt_devices_download()` or
`send_restrictions_download()`:

```text
GET /export/bundle
GET /export/devices
GET /export/functions
GET /export/protocols
GET /export/activities
GET /export/maps
GET /export/automation
GET /export/mqtt
GET /export/wifi
GET /export/cloud
GET /export/timezone
GET /export/ntp
GET /export/bluetooth
GET /export/restrictions
```

Exports are for backups and debugging. Do not share files containing local
network or credential material.

While web UI sign-in is disabled, `/export/wifi`, `/export/mqtt`, and the
`mqtt-config.json` / `wpa_supplicant.conf` entries of `/export/bundle`
redact the Wi-Fi PSK and MQTT password to `__REDACTED__` (served by
`send_secret_download()` / `bundle_value_secret()`). With sign-in enabled
the authenticated caller receives the full unredacted files. Importing a
redacted Wi-Fi or MQTT payload (single-file or bundle) keeps the password
already stored on the hub.

### Backup bundle and restore

The full bundle format is `harmony-owner-bundle-v3`:

```json
{"format":"harmony-owner-bundle-v3","formatVersion":3,
 "source":{"hubId":"<this hub's /data/codex/hub_id>"},
 "files":{"DeviceList.json":"...", "...":"..."}}

With web sign-in off the bundle also carries
`"accountFiles":"omitted-signin-off"` at the top level and no `account/`
members (below); a restore then lists the account files as skipped.
```

Every member is a string. Version 3 carries what versions 1 and 2 did, plus
the source hub's ID and:

| Member | Holds |
| --- | --- |
| `timezone.conf`, `ntp_servers.conf` | The time zone and custom NTP servers. |
| `two_screen.conf`, `multi_remote.conf` | The two-screen and multi-remote settings (never the patched `hal_remotes` binary: the installer owns that). |
| `resources/<name>` | `Settings.json` (remote settings), `ContentUser.json`, `CD_*.json`, `CS_*.json` (favourites and content), `CapabilityList.json`, `index.json` (the resource index, without its `Context` entry) and the custom backgrounds `<accountId>_*.png` (base64). |
| `bthid_target`, `bthid_profile` | The Bluetooth keyboard target (device type and address) and profile. Same-hub only (below). |
| `usb_eth.conf` | The wired Ethernet settings (`ENABLED=`, `WIFI_OFF=`, `IP_*=`). Same-hub only. |
| `androidtv/<name>`, `webos/<name>` | The paired network TVs' folders (`tvs.tsv`, the Android TV client's `client.key.der`/`client.crt.der`, each TV's `tv-<id>.crt.der` and `inputs-<id>.tsv`): flat regular files only, no symlinks, each member at most 2 MiB; `.der` members are base64 (like the PNG backgrounds), `.tsv` members are text. They can hold pairing secrets, so treat the bundle as secret material. Same-hub only. |
| `account/Context.json`, `account/preferences`, `account/statedigest`, `account/policymgr.json` | The Logitech-era account files. They hold tokens: treat the bundle as secret material. A restore writes them `0600` and never logs them. Included only when web sign-in is on; with sign-in off they are omitted (like the PSK/MQTT redaction) and the bundle records `"accountFiles":"omitted-signin-off"`, so a restore lists `Logitech account files (not in this backup)` under skipped. |

The web sign-in file (`webui_auth.conf`) and the key-only SSH setting
(`ssh_key_only.conf`) are never in a bundle. A file that is empty or missing
is omitted, never written as an empty member. Extra files past the shared
128-extra-file cap (resource files and TV-folder files together), TV files
over 2 MiB, symlinks and unusable TV file names are left out of the export
and named in a top-level `"exportSkipped":[...]` list, so a restore lists
each as skipped (`<name> (left out of the backup when it was taken)`) instead
of dropping it silently.

Version 2 bundles (members under `files`, no `source`) and version 1 bundles
(members at the top level) restore as they always did. A bundle without a
`source.hubId` is reported as `source: "unknown"`.

**Same hub or another hub.** A restore compares `source.hubId` with this
hub's own ID:

- *Same hub* (for example after a reflash): everything is restored,
  including Wi-Fi, Bluetooth devices and the account files, and the four
  hub-bound settings — the Bluetooth keyboard target and profile, the wired
  Ethernet settings and the paired Android/webOS TVs — written in place
  `0600` (the TV folders kept `0700`), with a reboot recommended for the TV
  pairings. A member of these four whose shape is not valid (a bad Bluetooth
  keyboard target, a `usb_eth.conf` that is not `KEY=value` lines, a TV
  member with an unusable name, bad base64 or an oversized body) is refused
  for that member and named in the skipped list; the rest of the restore
  still goes ahead. The core members keep the older rule and refuse the
  whole bundle.
- *Another hub*: Bluetooth pairings (`bt-devices.json`: link keys do not
  transfer) and Wi-Fi are skipped, as are all four hub-bound settings above,
  each listed in the skipped list with why (`Bluetooth keyboard target
  belongs to the other hub`, `Wired Ethernet settings belong to the other
  hub`, `Android TV pairings belong to the other hub`, `webOS TV pairings
  belong to the other hub`), and the hub keeps its own `hub_id`,
  `remoteId` and identity. The account files are restored only with
  `accounts=1`. Then `account/preferences` and `account/statedigest` have the
  source's numeric ID replaced by this hub's (`remoteId` stays a number), the
  state digest's running activity is reset, and `account/policymgr.json` must
  come with `preferences`: without it the engine answers every request
  `401 Policy lookup failed on server` offline, so `preferences` is left
  alone when neither the bundle nor the hub has one.
- *Unknown* (an older bundle): restored as before, Wi-Fi and Bluetooth
  included, and the hub-bound settings above are skipped when a bundle
  carries them at all (they are only restored on the hub they were taken
  from). An older bundle without those members — every bundle made before
  they were added — restores exactly as it did.

The resource index is merged, never replaced: only entries for files the
restore wrote come from the bundle. Restored remote settings, backgrounds
and account files are read at the next boot.

**`POST /api/import?target=<target>`** takes the backup as the raw request
body (`Content-Type: application/json`), so it needs no URL-encoding (which
grew a 600 KB bundle to 98% of the 1 MiB form limit). Targets are those of
`/import` except `wifi` and `cloud`. Query options: `force=1` (restore on a
hub that is not ready), `accounts=1` (also bring the Logitech account
files from another hub), `only=devices` (a bundle: restore only the device,
function and protocol lists, then reload the engine). One restore runs at
a time: a second gets `503` (`"reason":"busy"`). Answer:

```json
{"ok":true,"message":"Backup bundle imported. ...","target":"bundle",
 "source":"other-hub","forced":false,"rebootRecommended":true,
 "restored":["Devices, functions and protocols","..."],
 "skipped":["Wi-Fi (this hub keeps its own network)","..."]}
```

Failures answer `{"ok":false,"error":"..."}` with `400` (the backup is
malformed; nothing was written), `503` (not ready, or busy) or `500`. A hub
that offers it lists `import-raw` in `GET /api/version` `features` and
reports its own `hubId` there. The form route `POST /import` keeps working
for old clients, with the same `accounts` and `only` fields.

**Devices-only restores.** The engine reads the device list before the
protocol table, so a restore of `devices`, `functions` or `protocols` asks it
for the whole, ordered load (`config_new "all"`). A `devices` restore also
names the protocol IDs its commands use that this hub's `ProtocolList.json`
lacks (their commands fail until the protocols are restored too). Restoring a
bundle with `only=devices` brings the matching functions and protocols along.

`/export/cloud` returns `1` when strict LAN-only mode is enabled and `0`
when WAN/cloud handlers are allowed. The route guard applies that value
immediately; background cloud workers are reevaluated after reboot or
network reconnect.

`/export/timezone` returns the stored time zone as plain text: the IANA
name on the first line and the POSIX TZ rule on the second. The body is
empty when no time zone is stored.

`/export/ntp` returns the custom NTP servers chosen in System, one per line
(`/data/codex/ntp_servers.conf`). The body is empty when none are chosen: the
hub then sets its clock from the default public servers (`pool.ntp.org`,
`time.google.com`, `time.cloudflare.com`). When any are chosen, only those
are asked.

`/export/bluetooth` returns the saved Bluetooth device store as
`bt-devices.json`; it returns an empty device list when no store exists.

`/export/restrictions` returns the activity time restrictions as
`activity-restrictions.json` (`{"version":1,"activities":{...}}`, see
[Activity time restrictions](#activity-time-restrictions)); `activities` is
empty when none are set. The bundle carries the same file under
`activity-restrictions.json`, always, so restoring a bundle restores the
restrictions exactly, lifting any set since. Bundles from before time
restrictions have no such entry and leave them unchanged. An import (the
`restrictions` target or a bundle) is checked like the POST above, all or
nothing, and rewritten in the same shape.

## Software version and updates

Read which Melodious release the hub runs (`render_version_json()`):

```powershell
Invoke-RestMethod "http://<hub-ip>:8080/api/version"
```

```json
{"ok":true,"product":"melodious","version":"1.3.0","api":1,"update":{"protocol":0},
 "features":["activity-save","activity-sync","androidtv-devices","androidtv-inputs","catalog-import","device-commands",
             "device-screen","device-settings","favorites","ha-devices","ha-devices-v2",
             "ha-state","home-control-devices","irdb-import","remote-background","remote-pair","remote-images"],
 "catalogProtocols":{"bundled":true,"builtin":["Toshiba 32 Bit","Sony 15 Bit","Sony 20 Bit",
             "Cambridge 32 Bit Dual","Saitek 11 Bit","MemorexO1 32 Bit","Samsung 16 and 20 Bit"]}}
```

- `version` is the release the hub software belongs to (`MELODIOUS_VERSION`).
- `api` rises when a route the apps rely on changes shape.
- `features` names routes an app may need, so it can say "update the hub"
  before trying one.
- `update.protocol` is `0`: the hub installs no software over HTTP.
- `catalogProtocols` lists the protocols `/api/catalog-import` writes to
  ProtocolList by itself (`builtin`) and says it accepts bundled records
  (`bundled`). A hub without it is 2.5.0 (six built-ins, bundling) or older
  (Toshiba 32 Bit and MemorexO1 32 Bit only, no bundling).
- Hubs older than 1.3.0 answer `404`; treat them as 1.2.x or older.

Read the installed control binaries and their checksums
(`render_update_status_json()`):

```powershell
Invoke-RestMethod "http://<hub-ip>:8080/api/update-status"
```

The response carries `version` and lists each binary with `present`, `size`
and `md5`: `codex_webui`, `codex_bthid_keyboard`, `codex_bt_pair_agent`,
`codex_usbeth`, `codex_hal_ltcp`, `codex_hbus`, `codex_portal` and `codex_dhcpd`.

The hub installs software only through the installer (`install_webui.py` or
`install_webui.ps1`, over SSH). Until 1.2.0 it also had
`POST /api/update-begin`, `/api/update-chunk` and `/api/update-apply`, plus
`GET/POST /api/update-check-state`. Those took the checksum list from the
same client that sent the file, so any client on the network could replace
a hub binary. 1.3.0 removed them; they answer `404`.

### Backup retention

Backups are pruned by count, in `backup_resources()`,
`prune_resource_backups()` and the installer (`install_webui.py`):

- Resource backups under `/data/codex/resource-backups` keep the newest 5
  (`prune_resource_backups(5)`).
- Installer handoffs (`webui-handoff-*` under the installer's backup root)
  keep the newest 3 (`HANDOFF_KEEP` in `install_webui.py`).
- `settings_*` backups under `/data/codex/resource-backups` are never
  pruned: the resource-prune name filter accepts only timestamped resource
  names (`is_resource_backup_name()`).

The `codex_webui` binary has no command-line modes; it takes an optional
port argument and serves.

## Form routes

The form routes accept `application/x-www-form-urlencoded` POSTs and
answer with an HTML page (`render_page()`, `page_head()`). They answer
HTTP 200 even when they refuse: the message in the page body states the
outcome, so a client confirms a change by reading the setup again rather
than by trusting the status. The one exception is `/ir/delete-device`,
which answers through `render_message()` with the status the outcome
carries.

| Method | Path | Handler | Form fields | Effect |
| --- | --- | --- | --- | --- |
| POST | `/mqtt` | `handle_mqtt()` | `enabled`, `haDiscovery`, `host`, `port`, `username`, `password`, `keep_password`, `baseTopic`, `discoveryPrefix`, `clientId`, `name`, `pollSeconds`, `keepAlive` | Saves the MQTT bridge configuration and requests discovery. |
| POST | `/wifi` | `handle_wifi()` | `ssid`, `password`, `keep_password`, `hidden`, `open`, `apply` | Saves the Wi-Fi configuration; `apply=reboot` reboots. An empty SSID, or a secured network with no password, is refused in the page message. |
| POST | `/system` | `handle_system()` | `action` plus the fields for that action | `reboot`; `cloud`/`cloud_reboot` with `cloudBlocker`; `auth` with `authEnabled`, `authUsername`, `authPassword`; `timezone` with `timezone`, `tzPosix`; `ntp` with `ntpServers` (custom NTP servers: up to 3 host names or IPv4 addresses, comma, space or newline separated; empty clears); `rediscover`. |
| POST | `/api/import` | `handle_api_import()` | raw JSON body; query `target`, `force`, `accounts`, `only` | Restores a backup sent as the raw request body, up to 2 MiB; answers JSON ([Backup bundle](#backup-bundle-and-restore)). |
| POST | `/import` | `handle_import()` | `target`, `payload` | Imports one target: `bundle`, `devices`, `functions`, `protocols`, `activities`, `maps`, `automation`, `mqtt`, `wifi`, `cloud`, `bluetooth`, `restrictions`. The payload is validated for its target before anything is written. `bundle` and the resource lists answer `503` until `GET /api/config-ready` is ready, unless `force=1` ([Restore readiness](#restore-readiness)). |
| POST | `/ir/send` | `handle_ir_send()` | `deviceId`, `command` | Sends one saved IR command. |
| POST | `/ir/device` | `handle_ir_device()` | `deviceId`, `name`, `manufacturer`, `model`, `type` | Updates a device's details. |
| POST | `/ir/new-device` | `handle_ir_new_device()` | `name`, `manufacturer`, `model`, `type` | Creates a device. |
| POST | `/ir/command` | `handle_ir_command()` | `deviceId`, `name`, `mode`, `protocol`, `nec`, `keycode`, `raw` | Adds a command to a device. |
| POST | `/ir/update-command` | `handle_ir_update_command()` | `deviceId`, `oldName`, `name`, `mode`, `protocol`, `nec`, `keycode`, `raw` | Renames and replaces a command. |
| POST | `/ir/irdb-import` | `handle_irdb_import()` | `deviceId`, `payload` | Imports database-converted lines, as `/api/irdb-import`. |
| POST | `/ir/capture` | `handle_ir_capture()` | — | Captures one IR frame and shows the result. |
| POST | `/ir/delete-device` | `handle_ir_delete_device()` | `deviceId` | Deletes a device. Answers `200` on success, `409` when an activity uses the device, `404` when the device does not exist, `500` on failure (`render_message()`). |
| POST | `/ir/delete-command` | `handle_ir_delete_command()` | `deviceId`, `command` | Deletes a command from a device. |
| POST | `/bt/device` | `handle_bt_device()` | `deviceId`, `name`, `type`, `bdaddr` | Creates or updates a saved Bluetooth device; `type` defaults to `btkeyboard`. |
| POST | `/bt/delete-device` | `handle_bt_delete_device()` | `deviceId` | Deletes a saved Bluetooth device. |
| POST | `/bt/command` | `handle_bt_command()` | `deviceId`, `oldName`, `name`, `script`, `delayMs` | Creates or replaces a Bluetooth keyboard-script command. |
| POST | `/bt/delete-command` | `handle_bt_delete_command()` | `deviceId`, `command` | Deletes a Bluetooth command. |
| POST | `/bt/send-command` | `handle_bt_send_command()` | `deviceId`, `command` | Sends a saved Bluetooth command. |

## Route index

| Method | Path | Handler |
| --- | --- | --- |
| GET | `/api/activity-config` | `render_activity_config_json()` |
| GET | `/api/activity-state` | `render_activity_state_json()` |
| POST | `/api/activity-run` | `render_activity_run_json()` |
| POST | `/api/activity-save` | `render_activity_save_json()` |
| GET, POST | `/api/activity-restrictions` | `render_activity_restrictions_json()`, `render_activity_restrictions_set_json()` |
| POST | `/api/device-settings` | `render_device_settings_json()` |
| GET, POST | `/api/device-state` | `render_device_state_get_json()`, `render_device_state_json()` |
| POST | `/api/ha-devices` | `render_ha_devices_json()` |
| GET, POST | `/api/ha-state` | `render_ha_state_get_json()`, `render_ha_state_post_json()` |
| GET | `/api/home-control/devices` | `render_home_control_devices_json()` |
| POST | `/api/home-control/remove` | `render_home_control_remove_json()` |
| POST | `/api/home-control/restore` | `render_home_control_restore_json()` |
| POST | `/api/androidtv/devices` | `render_androidtv_devices_json()` |
| GET | `/api/androidtv/status`, `/api/androidtv/discover`, `/api/androidtv/pair-status` | `render_androidtv_proxy()` |
| POST | `/api/androidtv/pair-start`, `/api/androidtv/pair-finish`, `/api/androidtv/pair-cancel`, `/api/androidtv/forget`, `/api/androidtv/rename`, `/api/androidtv/try` | `render_androidtv_proxy()` |
| GET, POST | `/api/androidtv/inputs` | `render_androidtv_inputs_get()`, `render_androidtv_inputs_set()` |
| GET | `/api/androidtv/input-presets` | `render_androidtv_presets()` |
| POST | `/api/device-screen` | `render_device_screen_json()` |
| POST | `/api/activity-sync` | `render_activity_sync_json()` |
| GET | `/api/inventory` | `render_inventory_json()` |
| GET | `/api/state` | `render_state_json()` |
| GET | `/api/config-ready` | `render_config_ready_json()` |
| GET | `/api/system-status` | `render_system_status_json()` |
| GET, POST | `/api/device-commands` | `render_device_commands_json()` |
| GET, POST | `/api/remotecentral-fetch` | `render_remotecentral_fetch_json()` |
| GET, POST | `/api/capture` | `render_capture_json()` |
| POST | `/api/ir-send` | `render_ir_send_json()` |
| GET | `/api/pairing` | `render_pairing_json()` |
| GET | `/api/pairing/find?deviceId=` | `render_pairing_find()` |
| POST | `/api/pairing/start` | `render_pairing_start()` |
| POST | `/api/pairing/finish` | `render_pairing_finish()` |
| POST | `/api/pairing/cancel` | `render_pairing_cancel()` |
| POST | `/api/led` | `render_led_json()` |
| GET, POST | `/api/night-mode` | `render_night_mode_json()`, `render_night_mode_set_json()` |
| GET | `/api/remotes` | `render_remotes_json()` |
| GET, POST | `/api/remotes/diagnostics` | `render_remote_diag_json()`, `render_remote_diag_set_json()` |
| POST | `/api/remote-pair` | `render_remote_pair_json()` |
| GET, POST | `/api/remote-background` | `render_remote_background_json()`, `render_remote_background_set_json()` |
| GET | `/api/remote-background/image` | `render_remote_background_image()` |
| GET, POST | `/api/remote-images` | `render_remote_images_json()`, `render_remote_images_set_json()` |
| GET | `/api/remote-images/image` | `render_remote_image()` |
| POST | `/api/activity-icon` | `render_activity_icon_set_json()` |
| GET, POST | `/api/favorites` | `render_favorites_json()`, `render_favorites_set_json()` |
| GET, POST | `/api/usb-eth` | `render_usb_eth_json()`, `render_usb_eth_set_json()` |
| GET, POST | `/api/usb-wifi` | `render_usb_wifi_json()`, `render_usb_wifi_set_json()` |
| GET | `/api/network-overview` | `render_network_overview_json()` |
| POST | `/api/ir-test-learned` | `render_ir_test_learned_json()` |
| POST | `/api/ir-batch-send` | `render_ir_batch_send_json()` |
| POST | `/api/ir-cancel` | `render_ir_cancel_json()` |
| POST | `/api/ir-lab-target` | `render_ir_lab_target_json()` |
| POST | `/api/ir-lab-clear` | `render_ir_lab_clear_json()` |
| POST | `/api/bt-call` | `render_bluetooth_call_json()` |
| GET | `/api/bt-text-status` | `render_bluetooth_text_status_json()` |
| POST | `/api/bt-text` | `render_bluetooth_text_json()` |
| POST | `/api/bt-saved-command` | `render_bt_saved_command_json()` |
| POST | `/api/bt-harmony-device` | `render_bt_harmony_device_json()` |
| POST | `/api/bt-webhook` | `render_bt_webhook_json()` |
| GET | `/api/version` | `render_version_json()` |
| GET | `/api/update-status` | `render_update_status_json()` |
| POST | `/api/irdb-import` | `render_irdb_import_json()` |
| POST | `/api/catalog-import` | `render_catalog_import_json()` |
