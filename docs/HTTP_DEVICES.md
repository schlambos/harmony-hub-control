# HTTP devices

Use a generic HTTP device for a plug, light or other appliance with a local,
unauthenticated HTTP API. The hub sends the requests itself; no Home Assistant,
broker or cloud connection is required.

This plugin is adapted from **drpauldixon's generic HTTP work in
[PR #558](https://github.com/schlambos/harmony-hub-control/pull/558)**. The 3.0
plugin, row-command manifest and worker are new C. The original PR tested its
native 2.6 implementation against the mock plug on a real hub; neither that PR
nor this plugin has been tested with a physical smart plug.

## Add and edit a device

1. Give the appliance a stable private IPv4 address, for example with a DHCP
   reservation.
2. Open **Plugins → Generic HTTP → Devices → HTTP device → Add device**.
3. Enter its private IPv4 address and, if needed, a port other than the default
   80. Configure **Power On** and **Power Off** with a method and a URL path and
   query. The address is separate; do not paste a complete URL into a path.
4. Optionally enter **Content-Type** and **Accept** values. For POST, add the
   literal request body. Only those two extra headers are supported.
5. Save the device. Use **Plugins → Generic HTTP → Devices → Settings** to edit
   it later. The same generic form is used on the web and Android.

| Device | Address | Power On path | Power Off path |
| --- | --- | --- | --- |
| Shelly Gen2 or later, switch 0 | `192.168.1.100` | `/rpc/Switch.Set?id=0&on=true` | `/rpc/Switch.Set?id=0&on=false` |
| Tasmota, first relay | `192.168.1.102` | `/cm?cmnd=Power%20On` | `/cm?cmnd=Power%20Off` |

These examples assume local control without authentication. Use the correct
relay for the hardware. Avoid a toggle for either power command: repeating it
would reverse the intended state. Encode spaces as `%20`.

For a JSON POST, choose **POST**, enter `application/json` as **Content-Type**,
and put text such as `{"power":true}` in **POST body**. GET commands may also
carry Content-Type and Accept, but not a body.

## Test from the device page

After saving, open the device's **Commands** tab and tap **Power On** or **Power
Off**. This sends that one command directly, outside an activity and without
activity power tracking. The plugin line refreshes with the final result, for
example `poweron: HTTP 204; success` or `poweroff: HTTP 500; failed`.

Check the appliance as well as the HTTP result, and leave it in its original
state. A timeout is ambiguous: the appliance may have switched before the
response was lost. There is no separate HTTP test route and no pre-save test in
this plugin version.

## Custom commands

Add up to 30 rows under **Custom commands**. Each used row needs a label, a
stable slot (`cmd1` through `cmd30`), a method and a path; headers and a POST
body are optional. Empty-label rows are omitted.

After saving, the labels appear in the engine's normal device command list and
can be assigned to buttons and sequences. The slot, not the row position, is
the command identity. Reordering rows does not renumber a command, and editing
a label renames it in place while preserving references. Clearing a label or
removing its row removes that command unless an activity, button or sequence
still references it.

Power On and Power Off are fixed commands, so a device has at most 32 commands
in total and no input map. All commands are one-shot; HTTP has no press/release
hold protocol here.

## Include the plug in activities

Edit each activity that needs the appliance. Under **Devices → Add another job
→ Also turn on with this activity**, select the HTTP device. Keep the receiver
assigned to **Sound / volume**, review the power order and save.

The normal discrete power settings apply. Switching between activities that
share the plug normally leaves it on; turning everything off, or switching to
an activity that does not share it, normally turns it off. No input or extra
start/end steps are needed.

The generic plugin framework does not yet have a plugin-aware delete/unpair
route. The device menu therefore links to **Plugins** for editing and does not
offer Delete for these devices. This differs from PR #558's native deletion
flow and remains a framework gap.

## Limits and ordering

- The worker supports 16 devices and 32 commands per device: two fixed power
  commands and 30 custom slots.
- A path and query can be 1,024 bytes. Content-Type and Accept together,
  including their header lines, can be 1,024 bytes. A POST body can be 2,048
  bytes.
- The hub accepts at most 8,192 bytes of normalized settings per device. Thirty
  rows filled with independently maximum-size values do not fit; the hub
  rejects the over-size generation.
- The worker budgets 64 KiB across the stored device configurations, including
  each device ID and 64 bytes of overhead per configuration. Engine device-name
  records are separate and are not visible to that budget.
- Each device has one active request and room for four waiting commands. Commands
  for one device run in FIFO order. Excess commands are rejected and logged.
  Different devices make progress concurrently, so a slow plug does not block
  another plug.
- The engine and app receive `queued` before the HTTP result. Acknowledgement
  does not prove physical operation. Final success or failure appears in state.

The generic save route currently writes settings without calling the worker.
Consequently, the 16-device and 64-KiB set-wide limits are enforced by
`settings.apply` or the first command that learns a configuration, not by the
add-device save itself. Command-specific checks, including combined header
size and method/path/body consistency, are likewise guaranteed when settings
are validated or a command is sent. An invalid or over-limit configuration can
be saved by that route but is refused when used. This is a framework gap, not
a bespoke HTTP route.

## Destination guards and timing

- Destinations must be canonical dotted IPv4 addresses in `10.0.0.0/8`,
  `172.16.0.0/12` or `192.168.0.0/16`. Hostnames, HTTPS and link-local or public
  addresses are refused.
- The hub refuses its own address on every interface, including USB Ethernet,
  and `127.0.0.1`. It enumerates the interfaces when accepting a command and
  again immediately before every connection. An enumeration failure refuses
  the request.
- Redirects are not followed, including when their Location leaves the private
  ranges. There is no DNS, authentication header, retry or state polling.
- TCP connection setup has one second within a two-second total deadline for
  each request. Only HTTP 2xx counts as success. Response bodies and Location
  headers are ignored.

## State, failures and privacy

`reachable` describes the latest request outcome: any HTTP response, including
a non-2xx response, means the device answered; a transport failure marks it
unreachable. `keys_sent` counts successful 2xx commands and `connects` counts
successful TCP connections. `error` carries the last command ID, HTTP status
(or zero when no status arrived), and whether it counted as success. The hub
marks old snapshots stale; the worker does not guess power or input state.

The log contains device and command IDs and outcomes, never URLs, bodies or
header values. Settings are visible to web app users and must be treated as
private in backups. Version 1 has no secret storage or authentication headers.
Use only on a trusted LAN and enable **Settings → System → Sign in**.

A device may report an application error inside an HTTP 2xx response; the hub
cannot detect that because it ignores response bodies. If the hub and appliance
disagree, check the address and relay, then send the appropriate discrete
command to restore the expected state.

## Offline fake plug

`tools/http-devices-test/mock_plug.py` is the PR's in-memory Shelly-style mock,
adapted for offline use. It never controls a real relay. The host suite uses
socket pairs instead, so even a broken destination check cannot reach a LAN:

```sh
python3 tools/http-devices-test/test_requests.py
```

The suite covers GET and POST with headers and bodies, literal UTF-8, slow
connect and response deadlines, non-2xx replies, refused connections, public
and own-address refusal, per-device ordering, cross-device progress, queue
limits, all 30 slots, and the device/set limits.
