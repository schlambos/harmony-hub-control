# Cloud blocker completeness audit

Prompt: `AUDIT_CLOUD_BLOCKER_COMPLETENESS_PROMPT.md`. Branch
`audit/cloud-blocker-completeness` from `origin/main` (`f9dace8f`).

The owner's requirement: Logitech's servers being slow, hanging or gone must
never affect a hub running Melodious. This is the audit of every outbound path
on an **installed** hub with Melodious on and the blocker on
(`/data/codex/cloud_blocker.conf` = 1, no `/etc/melodious-off`).

The #402/#377 discovery wedge only happens before Melodious is installed; that
work is `FIX_RC2_DISCOVERY_WEDGE_FOLLOWUP_PROMPT.md` and was not touched.

## 1. Outbound-path table

`Guarded` means the path is refused before a socket or a resolver is touched.

### Lua, stock (`re/luaworks`)

| # | Host | Caller | Timeout | Guarded | Impact if it hangs |
|---|------|--------|---------|---------|--------------------|
| 1 | any cloud URL (`svcs.myharmony.com`, `lb-svcs…`, `sus.dhg…`, whatever a cached discovery record names) | `tasks/harmonywebservices/core/common.lua` `makeRequest` → `require("socket.http").request` (the shared `works.http` table) | `request.timeout`, else `http.TIMEOUT` (LuaSocket 60 s) | **yes** — `installCloudHttpGuard` refuses before the socket | none: returns `nil, "host not found"` at once |
| 2 | `tobasco.dynamite.myharmony.com` | `tasks/activityengine/templates/action/alert.lua:29` (an activity's alert action) | as #1 | **yes** | none |
| 3 | `https://svcs.myharmony.com/HarmonyPlatform/AuthenticationService.svc` | `tasks/harmonywebservices/proxy/accountmanager.lua:436` | as #1 | **yes** | none |
| 4 | `pubsub.pubnub.com` | `tasks/connectserver/transport/pubnub.lua:595` → `works.http.asyncRequest` | as #1 | **was not**; now **yes** (`installCloudAsyncHttpGuard`) | task not started at all with the blocker on, so nothing in practice |
| 5 | Loggly (`discovery.getServiceUrl("Loggly/EmbeddedClient")`) | `tasks/crashlog/apihandler/log.lua` | as #1 | **yes** | none; the crashlog loop also returns early unless the host is `pimentoblue` |
| 6 | `TimeServer/zone`, `TimeServer/current` | `tasks/activityengine/core/timemanager.lua:68,105`, `tasks/harmonywebservices/proxy/discovery.lua:42` | as #1 | **yes** (and answered locally by `localTimeServerReply`) | none |
| 7 | `ping.myharmony.com` (or `prefMgr.environment`) | `tasks/harmonywebservices/core/common.lua:373` `isInternetAvailable()` → `socket.dns.toip(host)` | `works/socket.lua` `DNS_POLL_TIMEOUT` = **60 s** (in practice the uClibc resolver's own ~15 s retry budget, then the caller's 60 s poll) | **was not**; now **yes** (`installCloudDnsGuard`) | before the fix: parks the calling task on a dead resolver; see §4 |
| 8 | — | `isInternetAvailable()` callers: `harmonyengine.lua:83` (`harmony.engine?gettime`, only before NTP has set the clock — we answer it ourselves afterwards), `ipmanager.lua:235` (an IP device command that failed), `resourcemanager.lua:336` (a mode-3 `syncAbort` record), `proxy/discovery.lua:198`, `plugins/roku.lua:349`, `plugins/hue.lua:826,1411`, `plugins/hunterdouglas.lua:177`, `crashlog/apihandler/log.lua:416,468` | 60 s (row 7) | now **yes** | before the fix: each of those parked 60 s |
| 9 | — | `tasks/connectserver/transport/xmppserverconnector.lua:97` `socket.tcp()` | n/a | n/a | **not outbound**: `bind("*", PORT)` + `listen()`, a local server |
| 10 | — | `tasks/connectserver/transport/discovery.lua:34` `socket.tcp()` | 3 s | n/a | **not cloud**: connects back to `client_ip:client_port` taken from a LAN datagram it just received |
| 11 | — | `discovery.lua:68`, `ssdpdiscovery.lua:27,52` `socket.udp()` | n/a | n/a | **not outbound**: bound to `0.0.0.0:5224` and the SSDP group |
| 12 | LAN devices (Hue, Sonos, Roku, ecobee, Insteon, August, Hunter Douglas, LIFX, UPnP) | `tasks/automation/plugins/*`, `tasks/automation/core/upnpserver.lua`, `tasks/harmonyengine/plugins/*` | per plugin | deliberately **not** guarded | correct: these are the hub's job |
| 13 | `pool.ntp.org`, `time.google.com`, `time.cloudflare.com`, or `/data/codex/ntp_servers.conf` | our `codex time sync` task (`syncClockOnce`) | `socket.dns.toip(server, 10000)` then `udp:settimeout(3)` | deliberately **not** guarded | a dead resolver parks only that task (10 s), with 30 s→900 s backoff; the clock is the one thing the hub cannot do offline |

### Native, stock (`re/rootfs-pristine`)

| Binary | Outbound | Timeout | Guarded | Impact if it hangs |
|--------|----------|---------|---------|--------------------|
| `usr/bin/hal` | `wifi_tcp_connect` (0x43ce74): `socket(AF_INET, SOCK_DGRAM, IPPROTO_TCP)` + `inet_pton` + `connect` + `close` on ports **80** and **443** to the address `wifi_dns_thread` (0x43cadc) resolved for `ping.myharmony.com` | DNS wait: `pthread_cond_timedwait` with a **20 s** deadline; the connect itself has no timeout and needs none | no (stock binary) | see §3 — cannot hang, and is not reached from an installed Melodious hub |
| `opt/libexec/luaworksdns` | `gethostbyname_r`, one process **per lookup** (forked by `system.dnsQueue`) | uClibc resolver (~5 s × retries per nameserver), then the caller's own 60 s poll | now, for cloud names | a hanging lookup never blocks another lookup |
| `usr/bin/netmonitor` | pings the gateway from the **default route** | 5 s | n/a | with the blocker on the default route is removed, so it never pings; `offline_egress_guard.sh` does that job against the saved gateway |
| `usr/bin/watchdog` | none | — | — | local only |
| `usr/sbin/bluetoothd` | none to the internet | — | — | HCI only |
| `usr/sbin/wpa_supplicant`, `wpa_cli` | none | — | — | local control socket |
| `opt/luaworks/luaworks` | none — a shell script; `--discoveryServer` only overrides the URL handed to `main.lua`, and the hub is started without it | — | — | — |

### Ours (`payload/bin/`)

| Binary | Cloud strings | Note |
|--------|---------------|------|
| `codex_hbus`, `codex_webui` | `GET /?domain=svcs.myharmony.com&hubId=%s` | the WebSocket upgrade to **127.0.0.1:8088**, the local engine; not a cloud call |
| `codex_webui` | `ping.myharmony.com` | the `/etc/hosts` line it writes (`sysconfig.c` `TOUCH_PROBE_LINE`) so the Harmony Touch's own probe hits the hub |
| `codex_portal`, `codex_dhcpd`, `codex_usbeth`, `codex_androidtv`, `codex_webos`, `codex_bt_pair_agent`, `codex_bthid_keyboard`, `codex_hal_ltcp`, `busybox-extra`, `dropbearmulti` | none | — |

## 2. Harness results

`tools/engine-boot-test/run.sh --cloud hang` and `--cloud refuse`, Melodious
installed, blocker on, 10 minutes each.

`boot.sh` puts **no cloud name in `/etc/hosts`** and points `/etc/resolv.conf`
at the fake resolver, so every cloud name has to go to it. That is
deliberate: with the blocker on the HTTP guard refuses a cloud URL before any
socket is opened, so a cloud name can never reach TCP by name anyway, and a
hosts entry would let `gethostbyname_r` answer from the files database
(`nsswitch.conf` has `hosts: files dns`) and hide the very DNS lookup the run
exists to exercise. The gateway still listens on the cloud ports for anything
that connects by address.

`fake_cloud.py`:

* `hang` — TCP on 80/443/5222/8080/18080 **accepts and never writes a byte**;
  the resolver on 53 **never answers**.
* `refuse` — nothing listens (instant RST); the resolver answers **NXDOMAIN**
  instantly.

`fw203/fake_hal.py` is started too, with no Wi-Fi delay. Without it the
engine's `wifi.status` hbus call never answers, `isInternetAvailable()`
returns 500 at its first check, and the DNS lookup this run exists to
exercise is never reached. With it, `wifi.status` answers with an ssid, a
gateway and an address — exactly what `isInternetAvailable()` checks before
it asks `socket.dns.toip(prefMgr.environment or "ping.myharmony.com")`. On
the 4.15.600 firmware the harness runs, `prefMgr.environment` is
**`svcs.myharmony.com`**, not the `ping.myharmony.com` default the 4.11.6
source in `re/luaworks` shows; the guard refuses whichever it is.

`cloud_checks.py` calls the engine through the shipped `codex_hbus` every 20 s
for the whole window, starts an activity at 60 s, runs `setup.firmware?check`
at 120 s (the one call on an installed hub that reaches
`isInternetAvailable()`: `softwareupdate.checkForPackage` →
`discovery.getServiceUrl` → `populateServiceUrl` → `isInternetAvailable()`),
stops the activity at 180 s, and sends a mapped IR button command (a tap:
`harmony.engine?holdaction` with `status: pressrelease, count: 1`) at 300 s.
It fails on a missed answer, on an answer slower than `CLOUD_CALL_TIMEOUT`
(30 s; 5 s for the firmware check, which must not wait on a resolver at all),
or on a stall line in the engine log. It also reads the **fake cloud's own
log** and fails if the engine asked the resolver for any Logitech or PubNub
name, or opened any connection to the cloud ports.

What the harness cannot cover: `hal` itself is not in the runnable firmware
image, so hal's own `ping.myharmony.com` path is settled from the
disassembly (§3) instead.

## 3. What `hal`'s `ping.myharmony.com` does

From Ghidra 12.2 headless on `re/rootfs-pristine/usr/bin/hal`
(MIPS32 BE, stripped), `strings -a` line 3132 → `.rodata` `0x450ec0`.

* `wifi_tcp_connect` at **0x43ce74** (log tag `wifi_tcp_connect`,
  `0x4519c4`) is the whole of it:

  ```
  fd = socket(AF_INET /*2*/, SOCK_DGRAM /*2*/, IPPROTO_TCP /*6*/)
  inet_pton(AF_INET, ip_string, &sa.sin_addr)
  sa.sin_port = port
  connect(fd, &sa, 16)
  close(fd)
  ```

  It takes an **already-resolved numeric address** (`inet_pton` rejects a
  name), sends nothing, has no timeout and needs none: a `SOCK_DGRAM`
  `connect()` only binds the peer address and returns at once, and with the
  blocker on the default route is gone so it fails immediately anyway. It
  cannot hang and never opens a TCP connection.

* The name is resolved by a **dedicated thread**, `wifi_dns_thread` at
  **0x43cadc** (`__res_init()` + `gethostbyname_r`, result in a shared struct
  guarded by a mutex and a condvar at `DAT+0x7548`/`+0x7560`, created by
  `libhal_wlan_init`).

* The caller at **0x43f2ec** (inside `FUN_0043e084`, the `/sys/wifi/status`
  handler) does `pthread_create(wifi_dns_thread)`, then
  `clock_gettime` + 20 s and `pthread_cond_timedwait`, then
  `wifi_tcp_connect(80, ip)` and `wifi_tcp_connect(443, ip)`
  (`0x50` = 80, `0x1bb` = 443). The log strings
  `%s: timeout resolving host: %s`, `%s: pthread_cond_timedwait: %s`,
  `%s: Failed to resolve %s` and the request parameter `donotresolve`
  (`0x450c76`-area `.rodata`) are the same path.

**Can it block anything?** Only the thread serving that one `wifi.status`
request, and only for at most **20 seconds** — never RF, IR or the LED, which
are separate pthreads (`pimento_rfthread`, `ir_read`, `hot_*`). And an
installed Melodious hub never asks: `isInternetAvailable()` sends
`{donotresolve = 1}` for every mode except 4, and a Melodious hub is mode 3,
so hal skips the resolve and the ping entirely. It is the Harmony Touch's own
Sync menu that asks with `donotresolve = 0`, which is exactly what
`codex_webui`'s `/etc/hosts` line (`sysconfig.c`) exists to answer.

The harness cannot run `hal`, so this is settled from the disassembly, as the
prompt allows.

## 4. Holes found, and what was done

### Hole 1 (fixed): `isInternetAvailable()` resolves a Logitech host, outside the guard

`tasks/harmonywebservices/core/common.lua:373`:

```lua
ip, _ = socket.dns.toip(prefMgr.environment or "ping.myharmony.com")
```

`works/socket.lua`'s `dns.toip` calls `system.dnsQueue(hostname)` and then
`system.yieldSocketRecv(dns, timeout or DNS_POLL_TIMEOUT)`, and
`DNS_POLL_TIMEOUT = 60000`. The lookup has no URL, so
`installCloudHttpGuard` never sees it, and every caller of
`isInternetAvailable()` — `harmony.engine?gettime` before NTP has set the
clock, `ipmanager`'s IP-device fallback, `resourcemanager`'s mode-3
`syncAbort` record, the stock discovery proxy, the crashlog uploader, the
Roku/Hue/Hunter-Douglas plugins — parked on a resolver that may be dead. The
engine itself keeps running (the task yields), but the request behind that
call does not.

Fix: `installCloudDnsGuard()` in `payload/scripts/netservicestarter.lua`
wraps `socket.dns.toip` and `socket.dns.resolveip` on the shared LuaSocket
`dns` table — the one `works/socket.lua` writes its own versions onto, so
every stock caller goes through it — and refuses a cloud name before the
lookup is queued, with the same `nil, "host not found"` the HTTP guard
returns. `isCloudHost` was split into `isCloudHostName` (bare host, lower-cased,
trailing root dot dropped) plus the URL form, so both guards use one matcher.

### Hole 2 (fixed): `works.http.asyncRequest` bypasses the guard

`works/http.lua:100` calls `http.request(request)` on the **raw** `socket.http`
it captured at load, not the `works.http.request` the guard wraps, so an
async request to a cloud host went straight to the network. Nothing reaches
it on an installed hub with the blocker on (only `pubnub.lua` calls it, and
`maybeStartCloudTasks` does not start pubnub), but the gap is real.

Fix: `installCloudAsyncHttpGuard()` refuses a cloud URL before the request is
queued and answers `onFail` from a task, the way `works/http.lua`'s own
failure path does.

### Not a hole, but checked

* **Boot ordering.** `main.lua` loads `tasks/*` in sorted order:
  `activityengine`, `apilistener.lua`, `automation`, `connectserver`, …, so
  the guard is installed before `harmonyengine`, `harmonywebservices`, `setup`
  and `watchdog` load. `activityengine` and `automation` load earlier, but
  both only `require` modules at load time and wait on
  `system.isMessageRegistered("config_unload")` / `getAutomationConfig()`
  before doing anything, so no cloud call can precede the guard.
* **`luaworksdns` is forked per lookup** (`pipe` + `vfork` + `execlp` in
  `luaworks.so`), so one hanging lookup never blocks another.
* **`socket.tcp()`/`socket.udp()` users** are local listeners or LAN replies
  (rows 9–11 above), confirmed by reading them.
* **`io.popen`/`os.execute`** in our own script are `ifconfig`, `route
  add/del`, `date -u -s` and `touch /var/watchdog/*`: all local.

## 5. What `melodious-off` exposes

Reported only; nothing was changed.

With `/etc/melodious-off` (or the legacy `/data/codex/melodious-off`) present,
`melodiousOff()` is true and the whole offline layer is skipped:

* `installCloudHttpGuard`, `installCloudDnsGuard`,
  `installCloudAsyncHttpGuard`, `installOfflineApiGuards`,
  `installActivityRestrictions`, `installNetworkAttributeOverride`,
  `installBroadcastEventWrap`, `installProvisionLogging`,
  `normalizeRemoteId`, `ensureMinimalAutomationConfig` and
  `ensureMinimalOfflineSetup` do not run;
* `startLanAdvertise`, `startTimeSync` and `startTimezoneWatch` do not start;
* `maybeStartCloudTasks()` starts the stock `cloudapi`, `pubnubwrapper` and
  `packagemgr` background tasks, and `settleSoftwareUpdateStatus()` does not
  run;
* `offline_egress_guard.sh`'s `blocker_enabled()` is false, so the default
  route comes back and the hub can reach the internet.

So a hub with Melodious off is a **stock hub**: it talks to Logitech's
discovery, authentication, PubNub and software-update services, and it parks
on Logitech's resolvers, exactly as stock firmware does. It is not "the
blocker off with everything else intact" — there is no partial mode. It also
loses the blank-hub seeds, the activity time restrictions, the local time
zone/clock handling and the `harmony.log?put` settle that makes LAN rooting
possible (#377).

## 6. Harness output

### `sh tools/engine-boot-test/run.sh --cloud hang` (600 s, blocker on)

```
PASS the engine answered on 8088 for the whole window: 30 ticks over 603s, slowest answer 0.20s, misses: none
PASS an activity start completed: 0.07s, code 200
PASS an activity stop completed: 0.12s, code 200
PASS the stock firmware check, which asks the cloud DNS, answered without waiting: 0.07s (limit 5.0s), code 200
PASS a button-map command completed: 0.07s, code 500
PASS the engine log shows no stall: 0 matching lines
PASS the engine asked the resolver for no cloud name: cloud names asked: none; other names asked: ['pool.ntp.org', 'time.cloudflare.com', 'time.google.com']
PASS the engine opened no connection to the cloud ports: 0 accepted connections
INFO cloud refusals: 1 in total, 1 of them DNS lookups
INFO first DNS refusal: cs.netservicestarter [52]: codex cloud blocker refused dns lookup svcs.myharmony.com
cloud-check: 8/8 passed
```

Zero ERROR-level lines in the engine log. The fake resolver saw 15 queries each
for `pool.ntp.org`, `time.google.com` and `time.cloudflare.com` — the hub's own
NTP sync, which is deliberately not blocked — and **no** Logitech or PubNub
name. Nothing connected to the cloud ports.

The button-map command's `code 500` is the press frame; `codex_hbus` returns
the first of the two frames a `pressrelease` sends. The engine log shows the
command completing:

```
he.m.device [9]: device: [ id: 74521691 ] [ name: LG TV ] [ command: volumeup ] [ modifier: press ] [ transport: 1 ]
cs.c.websocketconnection [4]: sendResponse: ... [ code: 500 ] [ cmd: harmony.engine?holdaction ]
cs.c.engine [66]: processMessage(res): ... [ errorCode: 200 ] [ errorString: OK ]
cs.c.websocketconnection [66]: sendResponse: ... [ code: 200 ] [ cmd: harmony.engine?holdaction ]
he.m.device [9]: device: [ id: 74521691 ] [ name: LG TV ] [ command: volumeup ] [ modifier: release ] [ transport: 1 ]
he.c.irsender [9]: Cancel IrSend
```

### The same network with `origin/main`'s `netservicestarter.lua`

`sh tools/engine-boot-test/run.sh --cloud hang --netservicestarter <main's file>`:

```
FAIL the stock firmware check, which asks the cloud DNS, answered without waiting: 30.04s (limit 5.0s), code None
FAIL the engine asked the resolver for no cloud name: cloud names asked: ['svcs.myharmony.com']
INFO cloud refusals: 0 in total, 0 of them DNS lookups
```

The fake resolver received 3 queries for `svcs.myharmony.com` and
`setup.firmware?check` hung for the full 30 s without answering. That is the
hole, in the real engine, against a dead resolver — the same call the fix
answers in 0.07 s.

### `sh tools/engine-boot-test/run.sh --cloud refuse` (600 s, blocker on)

```
PASS the engine answered on 8088 for the whole window: 30 ticks over 603s, slowest answer 0.11s, misses: none
PASS an activity start completed: 0.07s, code 200
PASS an activity stop completed: 0.07s, code 200
PASS the stock firmware check, which asks the cloud DNS, answered without waiting: 0.07s (limit 5.0s), code 200
PASS a button-map command completed: 0.07s, code 500
PASS the engine log shows no stall: 0 matching lines
PASS the engine asked the resolver for no cloud name: cloud names asked: none; other names asked: ['pool.ntp.org', 'time.cloudflare.com', 'time.google.com']
PASS the engine opened no connection to the cloud ports: 0 accepted connections
INFO cloud refusals: 1 in total, 1 of them DNS lookups
INFO first DNS refusal: cs.netservicestarter [52]: codex cloud blocker refused dns lookup svcs.myharmony.com
cloud-check: 8/8 passed
```

Both runs exit 0, and both pass the engine-boot suite's own checks on top
(the stock engine booted, both plugins loaded, the startup markers are in,
and the offline software-update settle ran).

### Full suites

`sh tools/ci/run_suites.sh` → **90 passed, 0 failed, 0 known failures,
0 quarantined but passing**, including `lua-cloud-dns`, `engine-boot` and
`engine-boot-webui`. `boot.sh` now also requires `codex cloud DNS guard
installed` and `codex cloud async HTTP guard installed` in the engine log, so
the existing suite fails if either guard stops installing.
