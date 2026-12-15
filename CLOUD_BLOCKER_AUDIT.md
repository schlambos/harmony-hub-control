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
| 7 | `ping.myharmony.com` (or `prefMgr.environment`) | `tasks/harmonywebservices/core/common.lua:373` `isInternetAvailable()` → `socket.dns.toip(host)` | `works/socket.lua` `DNS_POLL_TIMEOUT` = **60 s** (in practice the uClibc resolver's own ~15 s retry budget, then the caller's 60 s poll) | **was not**; now **yes** (`installCloudDnsGuard` + `installOfflineInternetCheck`) | before the fix: parks the calling task on a dead resolver; refusing DNS alone broke LAN callers that loop until `true` (see §4a) |
| 8 | — | `isInternetAvailable()` callers (17 sites across 12 stock files + `/pkg/caseta`; full table in §4a) | 60 s (row 7) | now **yes** (no DNS; Wi-Fi + gateway = `true`, cloud-only callers return `506`) | before the fix: parked up to 60 s on dead DNS; refusing DNS alone flipped `true` → `false` and wedged Hue/Roku/Hunter Douglas (see §4a) |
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
| `codex_portal`, `codex_dhcpd`, `codex_usbeth`, `codex_androidtv`, `codex_webos`, `codex_wii`, `codex_bt_pair_agent`, `codex_bthid_keyboard`, `codex_hal_ltcp`, `busybox-extra`, `dropbearmulti` | none | — |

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

Fix (two parts):

1. `installCloudDnsGuard()` in `payload/scripts/netservicestarter.lua`
   wraps `socket.dns.toip` and `socket.dns.resolveip` on the shared LuaSocket
   `dns` table — the one `works/socket.lua` writes its own versions onto, so
   every stock caller goes through it — and refuses a cloud name before the
   lookup is queued, with the same `nil, "host not found"` the HTTP guard
   returns. `isCloudHost` was split into `isCloudHostName` (bare host,
   lower-cased, trailing root dot dropped) plus the URL form, so both guards
   use one matcher.
2. Refusing `socket.dns.toip(prefMgr.environment)` alone makes stock
   `common.isInternetAvailable()` return `nil, "507"` permanently on every
   Melodious hub, which wedges LAN callers that wait for `true` or gate SSDP IP
   refresh on it (Hue `getInfo`/`eventListener`/`makeBridgeRequest`, Roku,
   Hunter Douglas, `ipmanager`). See §4a below for every caller and how
   `installOfflineInternetCheck()`, `installOfflineDiscoveryGuard()`, and
   `installOfflineSoftwareUpdateGuard()` resolve the semantics without DNS.

### §4a. Every `common.isInternetAvailable()` caller (stock 4.15.600 + `/pkg/caseta`)

All 17 call sites across 13 files (`re/luaworks` and `re/pkg`), read directly
from the decompiled stock source. On a mode-3 hub with working Wi-Fi and
gateway (blocker on, `donotresolve == 1`):

| # | File & line (`function`) | On `true` | On `false` | `main` (working DNS) | `main` (dead DNS) | With fix (blocker on, Wi-Fi+gw up) |
|---|--------------------------|-----------|------------|----------------------|-------------------|------------------------------------|
| 1 | `tasks/automation/plugins/hue.lua:1411` (`getInfo`) | Exits `while not isInternetAvailable()` immediately, fetches bridge lights over LAN, starts background tasks, calls `markPluginInitialized("hue")` | Loops forever (`blockingSleep(30000)`); Hue **never finishes initializing** (undoes #415) | `true` → exits loop, Hue initializes | Parks up to 60 s + 30 s forever; Hue never initializes | **`true`** (0 s, no DNS) under both working and dead DNS → Hue initializes |
| 2 | `tasks/automation/plugins/hue.lua:826` (`eventListener`) | Exits `while not isInternetAvailable()` immediately, polls `GET <bridge>/lights` on LAN | Loops forever (`blockingSleep(10000)`); Hue light states **stop updating** | `true` → polls Hue bridge | Parks up to 60 s + 10 s forever; Hue stops updating | **`true`** (0 s, no DNS) under both working and dead DNS → Hue keeps updating |
| 3 | `tasks/automation/plugins/hue.lua:361` (`makeBridgeRequest`) | Runs `ssdp:refreshIpAddress(udn)` to rediscover bridge LAN IP after DHCP change, saves new `urlBase`, retries | Returns `false, 999` immediately; skips SSDP IP refresh and retries | `true` → refreshes bridge IP and retries | Parks up to 60 s, returns `false, 999` without IP refresh | **`true`** (0 s, no DNS) → SSDP IP refresh works regardless of DNS |
| 4 | `tasks/harmonyengine/plugins/roku.lua:349` (`toRoku`) | Runs `ssdp:refreshIpAddress(uid)` to rediscover Roku LAN IP and retries HTTP command | Returns `nil, code, msg` immediately; skips SSDP IP refresh | `true` → refreshes Roku IP and retries | Parks up to 60 s, returns `nil, "507"` without IP refresh | **`true`** (0 s, no DNS) → SSDP IP refresh works regardless of DNS |
| 5 | `tasks/automation/plugins/hunterdouglas.lua:177` (`makeHubRequest`) | Runs `ssdp:refreshIpAddress(udn)`, updates `AutomationConfig`, retries | Returns `false` immediately; skips SSDP IP refresh | `true` → refreshes PowerView IP and retries | Parks up to 60 s, returns `false` without IP refresh | **`true`** (0 s, no DNS) → SSDP IP refresh works regardless of DNS |
| 6 | `tasks/harmonyengine/core/ipmanager.lua:235` (`fireIpCommand`) | Keeps `errCode = 593` ("Failed to send Command / Code for IP device"), runs callback + IR fallback | Overwrites `errCode = tonumber(code)` (`506`/`507`), runs callback + IR fallback | `true` → `593` + immediate IR fallback | Parks up to 60 s (stalling callback & IR fallback), returns `507` | **`true`** (0 s, no DNS) → `593` + immediate IR fallback |
| 7 | `tasks/harmonyengine/apihandler/harmonyengine.lua:83` (`processCmdGetTime`, `harmony.engine?gettime`) | Returns `200 OK` with hub `os.date("!*t")` and `localDigest.tz` | Returns `code, msg` (`506`/`507`) | Post-NTP: `offlineGetTime` answers `200` from hub clock. Pre-NTP: `true` → `200` (1970 clock) if gw up, else `506` | Post-NTP: `200`. Pre-NTP: parks up to 60 s, returns `507` | Post-NTP: unchanged (`offlineGetTime` `200`). Pre-NTP: `true` → `200` in 0 s (matches `main` working DNS, no 60 s park) |
| 8 | `tasks/harmonywebservices/proxy/discovery.lua:198` (`populateServiceUrl`) | Calls `getRunTimeConfig` → HTTP guard refuses `svcs.myharmony.com` (`1001`); sleeps **11 s** (1+4+6 s) when `retryCount == nil` | Returns `{status=nil, errorCode=code, messages={msg}}` in 0 s | `true` → HTTP guard refuses → `1001` (0 s if `retryCount=1`, **11 s** if `retryCount=nil`) | Parks up to 60 s, returns `507` | **Explicitly handled** (`installOfflineDiscoveryGuard`): returns `506` in 0 s (no DNS, no HTTP, no 11 s sleep); cached/cache-only lookups still work |
| 9 | `tasks/harmonywebservices/proxy/softwareupdate.lua:258` (`checkForPackage`) | Only reached if discovery cache valid: calls `makeJsonRequest(sus_url)` → HTTP guard refuses; sleeps **11 s** per call (**22 s** across `checkForFirmware` + `checkForAllPackageUpdates` when `retryCount == nil`), returns `1006` | Returns `{status=nil, errorCode="1006", messages={msg, code}}` in 0 s | Cache expired: `1001` via row 8. Cache valid: sleeps **11–22 s**, returns `1006` | Parks up to 60 s, returns `507` or `1006` | **Explicitly handled** (`installOfflineSoftwareUpdateGuard`): returns `506` in 0 s in all cache states; Touch/Elite/950 `setup.firmware?check` always gets stock `506` (#219), Ultimate still gets `200 status=0` |
| 10 | `tasks/harmonywebservices/proxy/softwareupdate.lua:742` (`updateTrigger`) | Calls `checkForFirmware(params, true)` → fails at `checkForPackage`, logs `log.error` | Logs warning `"updateTrigger: WiFi not available to update SUS"` and returns | Unreachable offline (needs `/cache/tempOta*.zip` + `setup.firmware?update`); if called, fails at HTTP guard | Parks up to 60 s, logs warning | Unreachable offline; if called, fails at guarded `checkForPackage` in 0 s (no HTTP, no 11 s sleep) |
| 11 | `tasks/setup/apihandler/sync.lua:157` (`processCmdDefault`, `setup.sync`) | Proceeds to `startSync()` (cloud sync) | Returns `code, msg` without syncing | Unreachable with blocker on (`offlineSyncDefault` returns `200 {localOnly=true}`) | Unreachable with blocker on (`offlineSyncDefault` returns `200`) | Unchanged (`offlineSyncDefault` intercepts `setup.sync`) |
| 12 | `tasks/harmonywebservices/core/resourcemanager.lua:336` (`syncAbort`) | Records `wifiInfo.status = true`; `handleSyncAbort` classifies as `"sync abort backend"` | Records `wifiInfo.status = nil`; classifies as `"sync abort wifi"` | Rarely/never reached (`offlineSync*` intercepts sync); if called, `true` → backend | Parks up to 60 s, classifies as wifi | `true` in 0 s (matches `main` working DNS, no 60 s park) |
| 13 | `tasks/connectserver/transport/cloudapi.lua:81` (`cloudLoginTask`) | Proceeds to `getCloudAuth()` / `CloudApi/login` | Sleeps `CLOUD_LOGIN_SLEEP_S` | Task not started (`maybeStartCloudTasks()` skips it when blocker on) | Task not started | Unchanged (task not started when blocker on) |
| 14 | `tasks/connectserver/transport/packagemgr.lua:342` (`checkForUpdates`) | Runs `swUpdate.check` + `swUpdate.download`, then `resetStatus()` | Skips check/download, calls `resetStatus()` | Task not started (`maybeStartCloudTasks()` skips it and calls `settleSoftwareUpdateStatus()`) | Task not started | Unchanged (task not started when blocker on) |
| 15 | `tasks/crashlog/apihandler/log.lua:416` (`uploadLog`) | Calls `discovery.getServiceUrl("Loggly/EmbeddedClient")` then `upload()` | Returns `code, msg` (`506`/`507`) in 0 s | Rooted hub (`tdeenable` set): hourly task skips (`201`). Direct `harmony.log?run`: `true` → `discovery` (11 s sleep on expired cache) or `upload()` (HTTP guard refuses) → `500` | Parks up to 60 s, returns `507` | Direct `harmony.log?run`: `isInternetAvailable()` is `true` (0 s), `discovery` returns `506` (0 s) → returns `500` immediately with no 11 s sleep and no upload |
| 16 | `tasks/crashlog/apihandler/log.lua:468` (`uploadFWUpdateLog`) | Calls `discovery.getServiceUrl("Loggly/EmbeddedClient")` then `upload()` | Returns `code, msg` | Dead code (local function never called anywhere in 4.15.600) | Dead code | Unreachable dead code |
| 17 | `re/pkg/caseta/.../caseta.lua:176` (`waitForInternet`, called at `:665`, `:739`) | Exits wait loop, calls `getAllDevices()` → `refreshToken()` against Tabasco (refused by HTTP guard) | Loops 10 × 30 s = 5 min per call | `true` → exits wait, fails at Tabasco HTTP guard | Parks up to 60 s + 30 s per iteration | `true` in 0 s (matches `main` working DNS, no 60 s park) |

#### Design decision: Option 1 vs Option 2

* **Option 2 (bound cloud DNS timeout instead of refusing):** Rejected. It fails
  two hard requirements:
  1. The answer still depends on whether the user's LAN DNS works and whether
     Logitech's authoritative DNS still resolves `svcs.myharmony.com` /
     `ping.myharmony.com`.
  2. When DNS is dead or Logitech shuts down `myharmony.com`, `isInternetAvailable()`
     still returns `nil, "507"`, so `hue.lua:826` (`eventListener`) and
     `hue.lua:1411` (`getInfo`) still loop forever and Roku/Hue/Hunter Douglas
     still skip SSDP IP refresh. It also continues sending Logitech DNS queries
     out onto the network.
* **Option 1 (chosen): answer `common.isInternetAvailable()` from Wi-Fi +
  gateway with no DNS, keep `installCloudDnsGuard()`, and fail cloud-only
  callers offline immediately:**
  1. `installOfflineInternetCheck()` wraps `common.isInternetAvailable()` on
     the shared `tasks.harmonywebservices.core.common` table when the blocker is
     on (for `mode ~= 4` and `donotresolve == 1`). It runs the exact same
     `session.getIp()` + `hbus:command("wifi.status", {donotresolve = 1})`
     checks for non-empty SSID, non-zero IP, and non-zero gateway (falling back
     to `/var/volatile/codex-default-gateway` if `offline_egress_guard.sh`
     removed the default route and caused `hal`'s `wifi_gw_status` netlink dump
     to report `0.0.0.0`), then returns `true, "200", "Internet is available"`
     with **no DNS lookup**.
  2. `installCloudDnsGuard()` remains active as defense-in-depth so nothing can
     queue a Logitech/PubNub DNS lookup.
  3. Cloud-only callers that need "offline" are handled explicitly:
     - `installOfflineDiscoveryGuard()` wraps `discovery.populateServiceUrl()`
       to return `{status = nil, errorCode = "506", messages = {"Wi-Fi is not available"}}`
       immediately when the blocker is on.
     - `installOfflineSoftwareUpdateGuard()` wraps
       `softwareupdate.checkForPackage()` the same way (installed when
       `settleSoftwareUpdateStatus()` runs and lazily in `offlineFirmwareCheck()`
       so blocker-off boots like `--fw203`/`--discovery-wedge` are untouched).
     - `offlineFirmwareCheck()` still answers `200 status=0` for Ultimate
       remotes (skins 100/102/105/108) and defers Touch (99) and Elite/950
       (111/112) to the stock handler, which now always fails fast in 0 s with
       exact stock `506` regardless of DNS or discovery cache state (#219).

#### Behavior changes from `main` (and justification)

* **All LAN callers under dead DNS (rows 1–6):** Previously parked up to 60 s
  and returned `false` (wedging Hue `getInfo`/`eventListener`, skipping SSDP IP
  refresh in Hue/Roku/Hunter Douglas, stalling `ipmanager` IR fallback). Now
  return `true` in 0 s, matching `main` with working DNS.
* **`discovery.populateServiceUrl` and `softwareupdate.checkForPackage` under
  working DNS (rows 8, 9, 15):** On `main` with working DNS, these passed
  `isInternetAvailable()`, hit `installCloudHttpGuard()`, and returned `1001` or
  `1006` — often after **11–22 s** of `blockingSleep` retries in
  `common.makeRequest` when `retryCount` was `nil`. Now they return stock `506`
  in 0 s with no HTTP attempt and no retry sleep, which keeps Touch/Elite/950
  `setup.firmware?check` on exact stock `506` (#219) across every cache and DNS
  state and eliminates the 11 s sleep on `crashlog` / `timemanager` / `account`.
* **When `wlan.gateway == "0.0.0.0"` with Wi-Fi SSID/IP up and a saved gateway
  in `/var/volatile/codex-default-gateway`:** Previously `hal`'s netlink
  gateway probe could report `0.0.0.0` after `offline_egress_guard.sh` deleted
  the default route (e.g. if `224.0.0.0/4` was last in `RTM_GETROUTE`), turning
  `isInternetAvailable()` false (`506`) even on healthy Wi-Fi. Falling back to
  the egress guard's saved gateway makes Hue/Roku/Hunter Douglas work reliably
  while Wi-Fi is up, while genuinely disconnected Wi-Fi (empty SSID, `0.0.0.0`
  IP, or no `session.getIp()`) still returns `506`.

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

### Follow-up `CLOUD_SECONDS=120 sh tools/engine-boot-test/run.sh --cloud hang` (after §4a `isInternetAvailable` semantics fix)

```
PASS the engine answered on 8088 for the whole window: 6 ticks over 121s, slowest answer 0.08s, misses: none
PASS an activity start completed: 0.07s, code 200
PASS an activity stop completed: 0.06s, code 200
PASS the stock firmware check, which asks the cloud DNS, answered without waiting: 0.07s (limit 5.0s), code 200
PASS Touch/Elite/950 setup.firmware?check fails fast with stock 506: 0.07s (limit 5.0s), code 506
PASS harmony.log?run (calls common.isInternetAvailable) answered without waiting: 0.08s (limit 5.0s), code 500
PASS a button-map command completed: 0.06s, code 500
PASS the engine log shows no stall: 0 matching lines
PASS the engine asked the resolver for no cloud name: cloud names asked: none; other names asked: ['pool.ntp.org', 'time.cloudflare.com', 'time.google.com']
PASS the engine opened no connection to the cloud ports: 0 accepted connections
INFO cloud refusals: 4 in total, 0 of them DNS lookups
cloud-check: 10/10 passed
```

### Full suites

`sh tools/ci/run_suites.sh` → **91 passed, 0 failed, 0 known failures,
0 quarantined but passing**, including `lua-cloud-dns` (63/63 checks covering
the portable suite and the real stock `common.lua`, `hue.lua`, `discovery.lua`,
`softwareupdate.lua`, and `firmware.lua`), `lua-worker-loop` (#415 Hue),
`lua-sandbox-globals`, `engine-boot` and `engine-boot-webui`. `boot.sh` now
also requires `codex cloud DNS guard installed`, `codex cloud async HTTP guard
installed`, `codex offline internet check installed`, and `codex offline
discovery guard installed` in the engine log, so the existing suite fails if
any guard stops installing.
