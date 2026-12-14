local hbus = require("tasks.hal.core.hbus"):instance()
local http = require("socket.http")
local connectUtils = require("tasks.connectserver.core.utils")
local engine = require("tasks.connectserver.core.engine")
local json = require("json")
local log = require("log").logger("cs.netservicestarter")
local mfgData = require("tasks.mfg.core.mfgdata")
local nativeResourceHandler =
  require("tasks.harmonywebservices.apihandler.resource")
local nativeSyncHandler = require("tasks.setup.apihandler.sync")
local prefMgr = require("tasks.harmonywebservices.core.preferencemanager")
local resMgr = require("tasks.harmonywebservices.core.resourcemanager")
local session = require("tasks.harmonywebservices.core.session")
-- 4.11.6 compat (#176): stock session has no getIp/setIp. Track the
-- address setIp is given so getIp callers (lanAdvertSync) still see the
-- LAN address instead of always nil.
local sessionIpFallback
if type(session.getIp) ~= "function" then
  session.getIp = function() return sessionIpFallback end
end
if type(session.setIp) ~= "function" then
  session.setIp = function(ip) sessionIpFallback = ip end
end
local string = require("string")
local system = require("system")
local table = require("table")
local math = require("math")
local os = require("os")
local socket = require("socket")

-- 4.11.6 compat (#176): no system.uniqueId there.
if type(system.uniqueId) ~= "function" then
  local uniqueCounter = 0
  system.uniqueId = function()
    uniqueCounter = uniqueCounter + 1
    return string.format("hub-%d-%d", os.time(), uniqueCounter)
  end
end

-- 4.11.6 compat (#176): no tasks.crashlog.apihandler.usagelog there.
local function codexUsageLog()
  local ok, mod = pcall(require, "tasks.crashlog.apihandler.usagelog")
  if ok and type(mod) == "table" then return mod end
  return {
    postAnalyticEvent = function() end,
    postDebugEvent = function() end,
    setUniqueId = function() end,
    getUniqueId = function() return nil end,
  }
end

-- luaworks tasks run sandboxed without the io global; stock code opens files
-- through system.io (the real io, reached via package.seeall).
local io = system.io

-- 4.11.6 compat (#176): the HAL HTTP task is httpserverconnector.lua there.
local HAL_HTTP_TASK = "tasks/connectserver/transport/halhttpserverconnector.lua"
do
  local f = io and io.open and io.open("/opt/luaworks/" .. HAL_HTTP_TASK, "r")
  if f then f:close() else HAL_HTTP_TASK = "tasks/connectserver/transport/httpserverconnector.lua" end
end

MSG_NETSERVICE_NEW_ADDRESS = "cs.netservicestarter_new_address"

local ipaddr
local discovery
local ssdpDiscovery
local halConnect
local hbusHttpServerConnect
local ltcpServerConnector
local cloudapi
local pubnubServerConnect
local packagemgr
-- Custom NTP servers set in System (codex_webui) or with --ntp-server: one host or
-- IPv4 address per line. When it names any, only those are asked.
-- DNS-route, NTP, and timezone-watch helpers live on this one table so the
-- main chunk stays well below Lua 5.1's 200-local limit.
local timeSync = {
  task = nil,
  timezoneTask = nil,
  NTP_SERVERS = {"pool.ntp.org", "time.google.com", "time.cloudflare.com"},
  NTP_SERVERS_CONF = "/data/codex/ntp_servers.conf",
  NTP_SERVERS_MAX = 3,
  NTP_WAIT_STEP_SECONDS = 30,
  NTP_EPOCH_OFFSET = 2208988800, -- seconds from 1900 (NTP) to 1970 (Unix)
  NTP_MIN_VALID = 1767225600, -- 2026-01-01; anything older is a bad reply
  NTP_RESYNC_SECONDS = 6 * 60 * 60,
  wording = {resolvConf = "/etc/resolv.conf"},
}
local GATEWAY_STATE = "/var/volatile/codex-default-gateway"
-- Written by usb_eth_service.sh while a USB Ethernet adapter carries LAN traffic.
local LAN_DEV_FILE = "/var/run/codex-lan-dev"
local CLOUD_HOST_PATTERNS = {
  "myharmony%.com$",
  "logitech%.com$",
  "logitechharmony%.com$",
  "pubnub%.com$",
  "pubnub%.net$"
}

local MELODIOUS_OFF_FILE = "/etc/melodious-off"
local LEGACY_MELODIOUS_OFF_FILE = "/data/codex/melodious-off"

local function fileExists(path)
  if not io or not io.open then
    return false
  end
  local f = io.open(path, "r")
  if not f then
    return false
  end
  f:close()
  return true
end

local function melodiousOff()
  return fileExists(MELODIOUS_OFF_FILE) or fileExists(LEGACY_MELODIOUS_OFF_FILE)
end

local function cloudBlockerEnabled()
  if melodiousOff() then
    return false
  end
  if not io or not io.open then
    return true
  end
  local f = io.open("/data/codex/cloud_blocker.conf", "r")
  if not f then
    return true
  end
  local value = string.lower(tostring(f:read("*l") or ""))
  f:close()
  return not (value == "0" or value == "off" or value == "false" or value == "disabled" or value == "allow" or value == "allowed")
end

-- A bare host name (no scheme), as socket.dns.toip is given it: lower-cased,
-- with the root label's trailing dot dropped, since "myharmony.com." and
-- "myharmony.com" are the same name to a resolver.
local function isCloudHostName(host)
  if type(host) ~= "string" or host == "" then
    return false
  end
  host = string.lower(host)
  if string.sub(host, -1) == "." then
    host = string.sub(host, 1, -2)
  end
  for _, pattern in ipairs(CLOUD_HOST_PATTERNS) do
    if string.find(host, pattern) then
      return true
    end
  end
  return false
end

-- Stock tasks (discovery, TimeManager, crashlog) keep calling Logitech over
-- HTTPS. Behind the blocker those calls can die inside the TLS client with
-- "bad argument #1 to '?' (table expected, got number)" and kill the task,
-- while a DNS failure returns cleanly. Answer cloud hosts with that clean
-- failure before any socket is opened. require("socket.http") is the shared
-- works.http table, so patching it covers every stock caller.
local function isCloudHost(url)
  local host = type(url) == "string" and string.match(url, "^%a+://([^/:]+)")
  return isCloudHostName(host)
end

-- Offline time zone. The activity engine takes its UTC offset (schedules,
-- sunrise/sunset, the digest tz the remotes display) from Logitech's
-- TimeServer/zone, and only counts the clock as set after TimeServer/current
-- answers. With the blocker on, answer both locally: the zone comes from the
-- web UI (TIMEZONE_CONF: IANA name, then its POSIX TZ rule). The hub's libc
-- stays on UTC, which the stock schedule code assumes.
local TIMEZONE_CONF = "/data/codex/timezone.conf"
local MONTH_DAYS = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31}

local function parseTzName(s, i)
  if string.sub(s, i, i) == "<" then
    local j = string.find(s, ">", i + 1, true)
    if not j or j == i + 1 then
      return nil
    end
    return string.sub(s, i + 1, j - 1), j + 1
  end
  local name = string.match(s, "^%a%a%a+", i)
  if not name then
    return nil
  end
  return name, i + #name
end

-- [+-]hh[:mm[:ss]] -> seconds
local function parseTzTime(s, i)
  local sign, hours, j = string.match(s, "^([+-]?)(%d+)()", i)
  if not hours then
    return nil
  end
  local seconds = tonumber(hours) * 3600
  local minutes, k = string.match(s, "^:(%d+)()", j)
  if minutes then
    seconds = seconds + tonumber(minutes) * 60
    j = k
    local secs, l = string.match(s, "^:(%d+)()", j)
    if secs then
      seconds = seconds + tonumber(secs)
      j = l
    end
  end
  if sign == "-" then
    seconds = -seconds
  end
  return seconds, j
end

-- Mm.w.d | Jn | n, then an optional /time (default 02:00)
local function parseTzRule(s, i)
  local rule = {time = 7200}
  local m, w, d, j = string.match(s, "^M(%d+)%.(%d)%.(%d)()", i)
  if m then
    rule.kind, rule.m, rule.w, rule.d = "M", tonumber(m), tonumber(w), tonumber(d)
    if rule.m < 1 or rule.m > 12 then
      return nil
    end
  else
    local n
    n, j = string.match(s, "^J(%d+)()", i)
    if n then
      rule.kind, rule.n = "J", tonumber(n)
    else
      n, j = string.match(s, "^(%d+)()", i)
      if not n then
        return nil
      end
      rule.kind, rule.n = "n", tonumber(n)
    end
  end
  if string.sub(s, j, j) == "/" then
    local t
    t, j = parseTzTime(s, j + 1)
    if not t then
      return nil
    end
    rule.time = t
  end
  return rule, j
end

-- Offsets are stored east-positive (POSIX writes them west-positive).
local function parsePosixTz(s)
  if type(s) ~= "string" or #s > 80 then
    return nil
  end
  local tz, i, offset = {}
  tz.std, i = parseTzName(s, 1)
  if not tz.std then
    return nil
  end
  offset, i = parseTzTime(s, i)
  if not offset then
    return nil
  end
  tz.stdOffset = -offset
  if i > #s then
    return tz
  end
  tz.dst, i = parseTzName(s, i)
  if not tz.dst then
    return nil
  end
  tz.dstOffset = tz.stdOffset + 3600
  if string.sub(s, i, i) ~= "," then
    offset, i = parseTzTime(s, i)
    if not offset then
      return nil
    end
    tz.dstOffset = -offset
  end
  -- tzdata always spells the rules out; no implied US defaults
  if string.sub(s, i, i) ~= "," then
    return nil
  end
  tz.start, i = parseTzRule(s, i + 1)
  if not tz.start or string.sub(s, i, i) ~= "," then
    return nil
  end
  tz.finish, i = parseTzRule(s, i + 1)
  if not tz.finish or i <= #s then
    return nil
  end
  return tz
end

local function daysFromCivil(y, m, d)
  if m <= 2 then
    y = y - 1
  end
  local era = math.floor(y / 400)
  local yoe = y - era * 400
  local doy = math.floor((153 * ((m + 9) % 12) + 2) / 5) + d - 1
  return era * 146097 + yoe * 365 + math.floor(yoe / 4) - math.floor(yoe / 100) + doy - 719468
end

local function isLeapYear(y)
  return (y % 4 == 0 and y % 100 ~= 0) or y % 400 == 0
end

-- day number (since 1970-01-01) the rule falls on in year y
local function ruleDay(rule, y)
  if rule.kind == "M" then
    local first = daysFromCivil(y, rule.m, 1)
    local day = 1 + (rule.d - (first + 4) % 7) % 7 + (rule.w - 1) * 7
    local monthDays = MONTH_DAYS[rule.m] + ((rule.m == 2 and isLeapYear(y)) and 1 or 0)
    while day > monthDays do
      day = day - 7
    end
    return first + day - 1
  elseif rule.kind == "J" then
    local n = rule.n
    if isLeapYear(y) and n >= 60 then
      n = n + 1
    end
    return daysFromCivil(y, 1, 1) + n - 1
  end
  return daysFromCivil(y, 1, 1) + rule.n
end

-- abbreviation and offset in force at UTC time t, and the next change
local function tzStateAt(tz, t)
  if not tz.dst then
    return tz.std, tz.stdOffset, nil
  end
  local year = tonumber(os.date("!%Y", t))
  local changes = {}
  for y = year - 1, year + 1 do
    changes[#changes + 1] = {
      at = ruleDay(tz.start, y) * 86400 + tz.start.time - tz.stdOffset,
      name = tz.dst,
      offset = tz.dstOffset
    }
    changes[#changes + 1] = {
      at = ruleDay(tz.finish, y) * 86400 + tz.finish.time - tz.dstOffset,
      name = tz.std,
      offset = tz.stdOffset
    }
  end
  table.sort(changes, function(a, b)
    return a.at < b.at
  end)
  local current, nextChange
  for _, change in ipairs(changes) do
    if change.at <= t then
      current = change
    elseif not nextChange then
      nextChange = change
    end
  end
  return current.name, current.offset, nextChange
end

local function readTimezoneConf()
  local f = io.open(TIMEZONE_CONF, "r")
  if not f then
    return nil
  end
  local zone = f:read("*l")
  local posix = f:read("*l")
  f:close()
  if not zone or zone == "" or not parsePosixTz(posix) then
    return nil
  end
  return {zone = zone, posix = posix}
end

-- TimeServer/zone reply shape, as stored in activityengine context.timezone
local function timezoneReply(conf)
  local name, offset, nextChange = tzStateAt(parsePosixTz(conf.posix), os.time())
  local zone = {
    tz = conf.posix,
    current = {[name] = {offset = offset}}
  }
  if nextChange then
    zone.next = {[nextChange.name] = {nextStart = nextChange.at, offset = nextChange.offset}}
  end
  return {timezone = zone}
end

local function localTimeServerReply(url)
  local path = string.match(url, "^%a+://[^/]+(/[^?#]*)")
  if path == "/time/current" then
    -- only once NTP has set the clock; before that, keep failing
    if os.time() < timeSync.NTP_MIN_VALID then
      return nil
    end
    return {utc = os.date("!%Y-%m-%d %H:%M:%S")}
  end
  if path and string.find(path, "^/time/zone/") then
    local conf = readTimezoneConf()
    if conf then
      return timezoneReply(conf)
    end
  end
  return nil
end

local function installCloudHttpGuard()
  if http.__codexCloudGuard then
    return
  end
  local request = http.request
  http.request = function(req, body)
    local url = type(req) == "table" and req.url or req
    if isCloudHost(url) and cloudBlockerEnabled() then
      local reply = localTimeServerReply(url)
      if reply then
        local encoded = json.encode(reply)
        if type(req) ~= "table" then
          return encoded, 200, {}
        end
        if req.sink then
          req.sink(encoded)
          req.sink(nil)
        end
        return 1, 200, {}
      end
      log.notice("codex cloud blocker refused", url)
      return nil, "host not found"
    end
    return request(req, body)
  end
  http.__codexCloudGuard = true
  log.notice("codex cloud HTTP guard installed")
end

-- The HTTP guard only sees a URL. Stock code can also ask for a Logitech host
-- by name, without any URL: works/socket.lua's dns.toip/resolveip parks the
-- calling task on system.dnsQueue + system.yieldSocketRecv for up to
-- DNS_POLL_TIMEOUT (60 s) waiting for a resolver that may never answer.
-- socket.dns is the shared LuaSocket dns table works/socket.lua writes its own
-- toip/resolveip onto, so patching it here refuses any cloud-name lookup
-- before it is queued, with the same clean failure the HTTP guard returns.
-- common.isInternetAvailable() is handled separately by
-- installOfflineInternetCheck() so LAN callers (Hue, Roku, Hunter Douglas,
-- ipmanager) still see working Wi-Fi as available without any DNS dependency.
local function installCloudDnsGuard()
  local dns = socket.dns
  if type(dns) ~= "table" or dns.__codexCloudDnsGuard then
    return
  end
  for _, name in ipairs({"toip", "resolveip"}) do
    local stock = dns[name]
    if type(stock) == "function" then
      dns[name] = function(hostname, ...)
        if isCloudHostName(hostname) and cloudBlockerEnabled() then
          log.notice("codex cloud blocker refused dns lookup", tostring(hostname))
          return nil, "host not found"
        end
        return stock(hostname, ...)
      end
    end
  end
  dns.__codexCloudDnsGuard = true
  log.notice("codex cloud DNS guard installed")
end

-- works/http.lua's asyncRequest calls the raw socket.http request it captured
-- when it loaded, not the works.http.request the guard above wraps, so an
-- async request to a cloud host went straight to the network. Nothing on an
-- installed hub calls it with the blocker on (only pubnub does, and the
-- blocker stops pubnub from starting), but the hole is real: refuse it here
-- too, answering the way works/http.lua's own failure path does, from a task,
-- so an onFail callback still runs asynchronously.
local function installCloudAsyncHttpGuard()
  if type(http.asyncRequest) ~= "function" or http.__codexCloudAsyncGuard then
    return
  end
  local asyncRequest = http.asyncRequest
  http.asyncRequest = function(request, body)
    local url = type(request) == "table" and request.url or request
    if isCloudHost(url) and cloudBlockerEnabled() then
      log.notice("codex cloud blocker refused", tostring(url))
      local onFail = type(request) == "table" and request.onFail
      if type(onFail) == "function" then
        system.addTask("asyncRequest-refused", function()
          onFail("host not found")
        end)
      end
      return true
    end
    return asyncRequest(request, body)
  end
  http.__codexCloudAsyncGuard = true
  log.notice("codex cloud async HTTP guard installed")
end

-- Stock tasks/connectserver/core/utils.lua:broadcastEvent uses
-- system.sendMessage("connectserver_broadcast_event", ...), which parks the
-- calling engine task in reply-wait until cs.main finishes writing to every
-- client. If a dying websocket client's fd closes after cs.main parks in
-- tcp_send/yieldSocketSend, cs.main waits the full 60 s CLIENT_TIMEOUT and
-- freezes the whole engine. Replace broadcastEvent on the shared connectUtils
-- module table with a fire-and-forget version using broadcastMessageNoWarning
-- (identical message name and payload, including targeted clientId from
-- directBroadcast/sendResponse; directResponse stays on sendMessage).
-- Firmware 4.11.6 lacks broadcastMessageNoWarning and keeps stock behaviour.
local function installBroadcastEventWrap()
  -- The engine's task sandbox (works/sandbox.lua) has no rawget or rawset:
  -- calling either kills this task before it starts the network services
  -- (#362). Plain indexing is enough here: nothing defines this key globally.
  if type(connectUtils) ~= "table" or
      connectUtils.__codexFireAndForgetBroadcast == true then
    return
  end
  if type(system.broadcastMessageNoWarning) ~= "function" then
    log.notice("codex broadcast wrap skipped: system.broadcastMessageNoWarning unavailable")
    return
  end
  if type(connectUtils.createResponse) ~= "function" or
      type(connectUtils.broadcastEvent) ~= "function" then
    log.notice("codex broadcast wrap skipped: connectUtils.broadcastEvent unavailable")
    return
  end
  connectUtils.broadcastEvent = function(cmd, body, id, request, clientId)
    request = request or {}
    local response = connectUtils.createResponse(cmd, nil, nil, body)
    system.broadcastMessageNoWarning("connectserver_broadcast_event", {
      clientId = clientId,
      id = id,
      request = request,
      response = response
    })
  end
  connectUtils.__codexFireAndForgetBroadcast = true
  log.notice("codex fire-and-forget broadcastEvent installed")
end

local function readFirstLine(path)
  local f = io.open(path, "r")
  if not f then
    return nil
  end
  local line = f:read("*l")
  f:close()
  return line
end

-- The interface LAN traffic goes through: Wi-Fi, or a USB Ethernet adapter.
-- usb_eth_service.sh names the adapter only while its address is on the saved
-- gateway's network; this also checks that it still has a route (an
-- address), with the same name rule as offline_egress_guard.sh.
local function lanDev()
  local dev = readFirstLine(LAN_DEV_FILE)
  if dev and (string.match(dev, "^eth%d%d?$") or string.match(dev, "^usb%d%d?$")) then
    local f = io.open("/proc/net/route", "r")
    if f then
      for line in f:lines() do
        if string.match(line, "^(%S+)") == dev then
          f:close()
          return dev
        end
      end
      f:close()
    end
  end
  return "ath0"
end

-- The hub's address for discovery and the rest of the engine (session.getIp:
-- the SSDP reply's LOCATION, among others). Stock sets it to the address of
-- the last netlink "newaddr", Wi-Fi's in practice, and clears it on any
-- "deladdr". While a USB Ethernet adapter carries local traffic, that's the
-- cable's address instead, and the cable joins the SSDP group too: the stock
-- responder (transport/ssdpdiscovery.lua) joins 239.255.255.250 once, on the
-- interface its route named at boot (Wi-Fi), so with Wi-Fi off the hub
-- wasn't discoverable, and Home Assistant, which takes a known hub's address
-- from SSDP, moved to the Wi-Fi address and lost the hub when Wi-Fi went off.
-- Joining from our own socket is enough for the responder's socket to get
-- the datagrams from the cable too (IP_MULTICAST_ALL, on by default). The
-- reply's LOCATION (and every other stock "the hub's address": discovery
-- info, Sonos and LIFX callbacks, the state digest) comes from
-- getNetworkAttribute("ipaddr"), which common/config.lua answers with ath0's
-- address, kept even while Wi-Fi is disconnected: while the cable carries
-- local traffic it answers with the cable's.
local SSDP_GROUP = "239.255.255.250"
local addrByLabel = {}
local lanAdvert = { ip = nil, sock = nil }
local advertisedIp
-- Set by startLanAdvertise, which doesn't run with Melodious off: the netlink
-- handlers then leave the session address and the SSDP group to stock.
local lanAdvertOn = false

-- Modules are shared by the engine's tasks (see installCloudHttpGuard), so
-- this covers the stock callers. Only "ipaddr", only while the cable carries
-- local traffic; the MAC address and the rest stay Wi-Fi's.
local function installNetworkAttributeOverride()
  for _, name in ipairs({ "common.config", "works.system" }) do
    local ok, mod = pcall(require, name)
    if ok and type(mod) == "table" and type(mod.getNetworkAttribute) == "function" and not mod.__codexLanAddr then
      local stock = mod.getNetworkAttribute
      mod.getNetworkAttribute = function(attribute, ...)
        if attribute == "ipaddr" and advertisedIp then
          return advertisedIp
        end
        return stock(attribute, ...)
      end
      mod.__codexLanAddr = true
    end
  end
end

local function ifaceAddr(dev)
  if addrByLabel[dev] then
    return addrByLabel[dev]
  end
  -- An address no netlink event has reported since this script started.
  local p = io.popen("ifconfig " .. dev .. " 2>/dev/null")
  if not p then
    return nil
  end
  local out = p:read("*a") or ""
  p:close()
  -- Kept until a netlink event for it says otherwise: no fork every pass.
  addrByLabel[dev] = string.match(out, "inet addr:(%d+%.%d+%.%d+%.%d+)")
  return addrByLabel[dev]
end

local function ssdpJoin(ip)
  if lanAdvert.ip == ip and lanAdvert.sock then
    return
  end
  if lanAdvert.sock then
    pcall(function() lanAdvert.sock:close() end)
    lanAdvert.sock, lanAdvert.ip = nil, nil
  end
  if not ip then
    return
  end
  local udp = socket.udp()
  if not udp then
    return
  end
  local ok = udp:setoption("ip-add-membership", { multiaddr = SSDP_GROUP, interface = ip })
  if ok then
    lanAdvert.sock, lanAdvert.ip = udp, ip
    log.notice("codex lan advertise: SSDP group joined on", ip)
  else
    udp:close()
  end
end

-- Puts the session address and the SSDP membership where local traffic goes.
-- With Wi-Fi carrying it, only a missing address (after a "deladdr") or one
-- on another interface (an adapter that isn't carrying local traffic) is
-- corrected, to Wi-Fi's.
local function lanAdvertSync()
  if not lanAdvertOn then
    return
  end
  local dev = lanDev()
  local want
  if dev ~= "ath0" then
    want = ifaceAddr(dev)
    ssdpJoin(want)
  else
    ssdpJoin(nil)
  end
  advertisedIp = want
  if not want then
    want = ifaceAddr("ath0")
  end
  if want and session.getIp() ~= want then
    log.notice("codex lan advertise: hub address", want, "on", want == lanAdvert.ip and dev or "ath0")
    session.setIp(want)
  end
end

local lanAdvertTask
local function startLanAdvertise()
  if lanAdvertTask and system.taskStatus(lanAdvertTask) ~= "dead" then
    return
  end
  lanAdvertOn = true
  lanAdvertTask = system.addTask("codex lan advertise", function()
    local failing = false
    local suppressed = 0
    while true do
      local ok, err = pcall(lanAdvertSync)
      if not ok then
        -- log.error/warning/information write a ~275 KB crash log to flash on
        -- this engine, so never emit them from a repeating task.
        if not failing then
          log.notice("codex lan advertise failed:", tostring(err))
          failing = true
          suppressed = 0
        else
          suppressed = suppressed + 1
        end
      elseif failing then
        log.notice("codex lan advertise recovered (suppressed", suppressed, "repeated failures)")
        failing = false
        suppressed = 0
      end
      system.sleep(5000)
    end
  end)
end

function timeSync.hasDefaultRoute()
  local f = io.open("/proc/net/route", "r")
  if not f then
    return false
  end
  local found = false
  for line in f:lines() do
    local dest, flags = string.match(line, "^%S+%s+(%x+)%s+%x+%s+(%x+)")
    -- RTF_GATEWAY is bit 1 of the flags column
    if dest == "00000000" and flags and math.floor(tonumber(flags, 16) / 2) % 2 == 1 then
      found = true
      break
    end
  end
  f:close()
  return found
end

function timeSync.isIpv4(value)
  return type(value) == "string" and string.match(value, "^%d+%.%d+%.%d+%.%d+$") ~= nil
end

function timeSync.bitAnd8(a, b)
  local r, bit = 0, 128
  while bit >= 1 do
    if a >= bit and b >= bit then
      r = r + bit
    end
    if a >= bit then a = a - bit end
    if b >= bit then b = b - bit end
    bit = bit / 2
  end
  return r
end

-- /proc/net/route prints addresses as the kernel's 32-bit words in host
-- order. The hub is big-endian MIPS, so "C0A80100" is 192.168.1.0.
function timeSync.routeBytes(hex)
  local a, b, c, d = string.match(hex or "", "^(%x%x)(%x%x)(%x%x)(%x%x)$")
  if not a then
    return nil
  end
  return {tonumber(a, 16), tonumber(b, 16), tonumber(c, 16), tonumber(d, 16)}
end

-- True when a route other than the default one covers ip: a LAN address, or
-- one of the private ranges the egress guard keeps. Such a server is asked
-- directly, with no temporary host route through the gateway.
function timeSync.hasRouteTo(ip)
  local a, b, c, d = string.match(tostring(ip), "^(%d+)%.(%d+)%.(%d+)%.(%d+)$")
  if not a then
    return false
  end
  local want = {tonumber(a), tonumber(b), tonumber(c), tonumber(d)}
  local f = io.open("/proc/net/route", "r")
  if not f then
    return false
  end
  local found = false
  for line in f:lines() do
    local dest, mask = string.match(line, "^%S+%s+(%x+)%s+%x+%s+%x+%s+%S+%s+%S+%s+%S+%s+(%x+)")
    local db, mb = timeSync.routeBytes(dest), timeSync.routeBytes(mask)
    if db and mb and (mb[1] + mb[2] + mb[3] + mb[4]) > 0 then
      local match = true
      for i = 1, 4 do
        if timeSync.bitAnd8(want[i], mb[i]) ~= db[i] then
          match = false
          break
        end
      end
      if match then
        found = true
        break
      end
    end
  end
  f:close()
  return found
end

-- Hosts from NTP_SERVERS_CONF, in order (at most NTP_SERVERS_MAX), and
-- whether the file named any. Lines may also be split by commas or spaces;
-- "#" starts a comment; anything that isn't a host name or address is skipped.
function timeSync.configuredNtpServers()
  local f = io.open(timeSync.NTP_SERVERS_CONF, "r")
  if not f then
    return {}, ""
  end
  local text = f:read("*a") or ""
  f:close()
  local list = {}
  for line in string.gmatch(text .. "\n", "([^\n]*)\n") do
    line = string.gsub(line, "#.*$", "")
    for host in string.gmatch(line, "[^%s,]+") do
      if #list < timeSync.NTP_SERVERS_MAX and #host <= 253 and string.match(host, "^[%w][%w%.%-]*$") then
        list[#list + 1] = host
      end
    end
  end
  return list, text
end

function timeSync.ntpServers()
  local list = timeSync.configuredNtpServers()
  if #list > 0 then
    return list
  end
  return timeSync.NTP_SERVERS
end

function timeSync.ntpConfKey()
  local _, text = timeSync.configuredNtpServers()
  return text
end

function timeSync.ntpQuery(ip)
  local udp = socket.udp()
  if not udp then
    return nil, "no udp socket"
  end
  udp:settimeout(3)
  local ok, err = udp:setpeername(ip, 123)
  if not ok then
    udp:close()
    return nil, err
  end
  -- LI 0, version 3, mode 3 (client); the rest of the 48 bytes are zero.
  udp:send(string.char(27) .. string.rep(string.char(0), 47))
  local reply
  reply, err = udp:receive()
  udp:close()
  if not reply then
    return nil, err or "no reply"
  end
  if #reply < 48 then
    return nil, "short reply"
  end
  local mode = string.byte(reply, 1) % 8
  local stratum = string.byte(reply, 2)
  if mode ~= 4 or stratum < 1 or stratum > 15 then
    return nil, "unsynchronised server"
  end
  local b1, b2, b3, b4 = string.byte(reply, 41, 44)
  local seconds = ((b1 * 256 + b2) * 256 + b3) * 256 + b4 - timeSync.NTP_EPOCH_OFFSET
  if seconds < timeSync.NTP_MIN_VALID then
    return nil, "implausible time"
  end
  return seconds
end

-- With the blocker on, the egress guard removes the default route. Open a
-- host route to just this NTP server through the saved gateway for the
-- length of one query.
function timeSync.ntpQueryRouted(ip)
  if timeSync.hasDefaultRoute() or timeSync.hasRouteTo(ip) then
    return timeSync.ntpQuery(ip)
  end
  local gateway = readFirstLine(GATEWAY_STATE)
  if not timeSync.isIpv4(gateway) then
    return nil, "no saved gateway"
  end
  local route = "-host " .. ip .. " gw " .. gateway .. " dev " .. lanDev()
  -- If the adapter can't reach the gateway after all (a stale codex-lan-dev),
  -- Wi-Fi still can.
  local added = os.execute("route add " .. route .. " >/dev/null 2>&1")
  if added ~= 0 and added ~= true and not string.match(route, " dev ath0$") then
    route = "-host " .. ip .. " gw " .. gateway .. " dev ath0"
    os.execute("route add " .. route .. " >/dev/null 2>&1")
  end
  local seconds, err = timeSync.ntpQuery(ip)
  os.execute("route del " .. route .. " >/dev/null 2>&1")
  return seconds, err
end

-- The nameservers in resolv.conf (the libc resolver reads the first three).
function timeSync.wording.resolvers()
  local f = io.open(timeSync.wording.resolvConf, "r")
  if not f then
    return {}
  end
  local text = f:read("*a") or ""
  f:close()
  local list = {}
  for line in string.gmatch(text .. "\n", "([^\n]*)\n") do
    local ip = string.match(line, "^%s*nameserver%s+(%d+%.%d+%.%d+%.%d+)")
    if ip and #list < 3 then
      list[#list + 1] = ip
    end
  end
  return list
end

-- Why a name didn't resolve, in words that say what to look at (#551): no
-- resolver at all, no route to it (the guard keeps a host route to each one
-- while the cloud blocker is on), it didn't answer, or it answered no.
function timeSync.wording.dns(err)
  local servers = timeSync.wording.resolvers()
  if #servers == 0 then
    return "no DNS server in " .. timeSync.wording.resolvConf
  end
  local who = (#servers == 1 and "the DNS server " or "the DNS servers ") .. table.concat(servers, ", ")
  if not timeSync.hasDefaultRoute() then
    local routed = false
    for _, server in ipairs(servers) do
      if timeSync.hasRouteTo(server) then
        routed = true
        break
      end
    end
    if not routed then
      return "no route to " .. who
    end
  end
  local text = tostring(err or "no answer")
  if text == "timeout" then
    return who .. " did not answer (timeout)"
  end
  if string.find(string.lower(text), "refus", 1, true) then
    return who .. " refused the lookup (" .. text .. ")"
  end
  return who .. " could not resolve it (" .. text .. ")"
end

-- Why an NTP query failed, once the server's name resolved.
function timeSync.wording.ntp(err)
  local text = tostring(err)
  if text == "timeout" then
    return "no answer within 3 s (timeout)"
  end
  if text == "no saved gateway" then
    return "no route to it (" .. text .. ")"
  end
  if string.find(string.lower(text), "refus", 1, true) then
    return "refused (" .. text .. ")"
  end
  return text
end

function timeSync.syncClockOnce()
  for _, server in ipairs(timeSync.ntpServers()) do
    local ip, dnsErr
    if timeSync.isIpv4(server) then
      ip = server
    else
      ip, dnsErr = socket.dns.toip(server, 10000)
    end
    if timeSync.isIpv4(ip) then
      local seconds, err = timeSync.ntpQueryRouted(ip)
      if seconds then
        local drift = seconds - os.time()
        if math.abs(drift) > 2 then
          -- The watchdog reboots the hub when a /var/watchdog file looks
          -- older than 15 s; touch them all in the same shell as the jump.
          os.execute("date -u -s \"" .. os.date("!%Y-%m-%d %H:%M:%S", seconds) ..
            "\" >/dev/null 2>&1; touch /var/watchdog/* 2>/dev/null")
          system.tiggleWatchDog("codex time sync: clock stepped by " ..
            tostring(drift) .. " s from " .. server)
        else
          log.notice("codex time sync: clock within 2 s of", server)
        end
        return true
      end
      log.notice("codex time sync: NTP server", server .. " (" .. ip .. "):", timeSync.wording.ntp(err))
    else
      log.notice("codex time sync: cannot resolve", server .. ":", timeSync.wording.dns(dnsErr))
    end
  end
  return false
end

-- Apply a time zone saved from the web UI without waiting for the activity
-- engine's own refresh (it only refetches when the previous zone's next
-- change has passed). All luaworks tasks share one Lua state, so the
-- activity engine's context and timemanager are the same module tables.
function timeSync.startTimezoneWatch()
  if timeSync.timezoneTask and system.taskStatus(timeSync.timezoneTask) ~= "dead" then
    return
  end
  timeSync.timezoneTask = system.addTask("codex timezone watch", function()
    local applied
    while true do
      system.sleep(30000)
      local conf = readTimezoneConf()
      local key = conf and (conf.zone .. "\n" .. conf.posix)
      if key and key ~= applied and system.isMessageRegistered("process_activity") then
        local context = require("tasks.activityengine.core.contextmanager").getContext()
        if context and context.clockinitialized then
          applied = key
          -- one-off task: an error here must not stop the watcher
          system.addTask("codex timezone apply", function()
            local timeMgr = require("tasks.activityengine.core.timemanager")
            -- The saved zone wins over one seeded into Context before any
            -- zone was chosen (ensureMinimalOfflineSetup's america/new_york).
            context.timezoneid = conf.zone
            timeMgr.updateTimezone(context, true)
            timeMgr.updateSunTimes(context)
            local digest = require("tasks.harmonywebservices.core.statedigest"):instance()
            if type(digest) == "table" and digest.tz ~= conf.posix then
              digest.tz = conf.posix
              digest.stateVersion = (tonumber(digest.stateVersion) or 0) + 1
              if type(digest.saveStateDigest) == "function" then
                pcall(function()
                  digest:saveStateDigest()
                end)
              end
            end
            log.notice("codex timezone applied:", conf.zone, conf.posix)
          end)
        end
      end
    end
  end)
end

function timeSync.start()
  if timeSync.task and system.taskStatus(timeSync.task) ~= "dead" then
    return
  end
  -- Waits in steps, so servers saved in System are asked within a step
  -- instead of after the next 6-hour resync or 15-minute retry.
  local function waitOrConfChange(seconds, key)
    local waited = 0
    while waited < seconds do
      local step = math.min(timeSync.NTP_WAIT_STEP_SECONDS, seconds - waited)
      system.sleep(step * 1000)
      waited = waited + step
      if timeSync.ntpConfKey() ~= key then
        log.notice("codex time sync: custom NTP servers changed")
        return true
      end
    end
    return false
  end
  timeSync.task = system.addTask("codex time sync", function()
    local retry = 30
    while true do
      local key = timeSync.ntpConfKey()
      if timeSync.syncClockOnce() then
        retry = 30
        waitOrConfChange(timeSync.NTP_RESYNC_SECONDS, key)
      else
        if waitOrConfChange(retry, key) then
          retry = 30
        else
          retry = math.min(retry * 2, 900)
        end
      end
    end
  end)
end

local function localResourceName(params)
  local uri = tostring(params and params.uri or "")
  local known = {
    "ActivityList",
    "DeviceList",
    "MapList",
    "FunctionList",
    "CapabilityList",
    "ProtocolList",
    "InstallerInfo",
    "Settings",
    "Context"
  }
  for _, name in ipairs(known) do
    if string.find(uri, "/" .. name, 1, true) then
      return name
    end
  end
  if string.find(uri, "HomeAutomationService/Config", 1, true) then
    return "AutomationConfig"
  end
  if string.find(uri, "content://1.0/user", 1, true) then
    return "ContentUser"
  end
  local deviceId = string.match(uri, "/device/(%d+)%-")
  if not deviceId and params and params.deviceId then
    deviceId = tostring(params.deviceId)
  end
  if deviceId and string.find(uri, "content://1.0/device", 1, true) then
    return "CD_" .. deviceId
  end
  -- content://1.0/service/<id> names the CS_<id> record the same way the
  -- stock engine does (proxy/sync.lua: "service/(.*)"), so a stored file is
  -- found under either form. Service ids are hex strings or UUIDs with
  -- dashes (#300).
  if string.find(uri, "content://1.0/service", 1, true) then
    local serviceId = string.match(uri, "service/(.*)")
    if serviceId and serviceId ~= "" then
      return "CS_" .. serviceId
    end
  end
  return nil
end

-- During every sync the Harmony Touch fetches CD_<device> for some of its
-- devices and aborts the whole sync (553) unless the answer is 200 or 304,
-- so it then retries on every button press and never takes a new setup.
-- Devices made on the hub have no such file, so answer with the record
-- Logitech kept for a device with no content services. The id and etag
-- depend only on the device, so repeated syncs see the same record.
local function emptyDeviceContent(cmd, uri, deviceId, encode)
  local resource = {
    id = string.format("00000000-0000-4000-8000-%012d", tonumber(deviceId)),
    device_profile_uri = "svcs.myharmony.com/res/device/" .. deviceId .. "-melodious",
    services = {}
  }
  if encode then
    resource = json.encode(resource)
  end
  log.notice("codex offline guard served empty device content", deviceId)
  return connectUtils.createResponse(cmd, "200", "OK", {
    code = "200",
    uri = uri,
    etag = "\"melodious-empty-content-" .. deviceId .. "\"",
    hetag = "1",
    resource = resource,
    localOnly = true
  })
end

-- A screen remote with favourites for a tuning device also asks for the
-- service record of that device's provider (content://1.0/service/<id>)
-- whenever the state digest's contentVersion rises. A 404 aborts the whole
-- sync (553), so the remote restarts it and loops 25% to 58% (#300), the
-- same way the missing ContentUser record stalled the Ultimate at 58%
-- (#180). Hubs that never had a cloud-backed service record have no
-- CS_<id> file, so answer with the record the stock content service keeps
-- for a provider with no channel lineup. The id and etag depend only on the
-- service, so repeated syncs see the same record; a stored CS_<id> file is
-- still served untouched above.
local function emptyServiceContent(cmd, uri, serviceId, encode)
  local resource = {
    id = serviceId,
    channels = {}
  }
  if encode then
    resource = json.encode(resource)
  end
  log.notice("codex offline guard served empty service content", serviceId)
  return connectUtils.createResponse(cmd, "200", "OK", {
    code = "200",
    uri = uri,
    etag = "\"melodious-empty-service-" .. serviceId .. "\"",
    hetag = "1",
    resource = resource,
    localOnly = true
  })
end

-- A screen remote also fetches the user content record during every sync,
-- and the Ultimate (skin 105) stalls at 58% on a 404 (#180). Hubs set up
-- entirely offline have no ContentUser file, so answer with the record
-- Logitech kept for a user with no content services. The id and profile
-- come from the household in Context, so repeated syncs see the same
-- record; a stored ContentUser file is still served untouched above.
local function emptyUserContent(cmd, uri, encode)
  local id = "00000000-0000-4000-8000-000000000000"
  local profileUri = "svcs.myharmony.com/res//household/0-melodious/user/default"
  local _, _, context = resMgr.getResource("Context")
  if type(context) == "table" then
    local householdId = tonumber(context["HouseholdId-"])
    if householdId and householdId > 0 then
      id = string.format("00000000-0000-4000-8000-%012d", householdId)
    end
    if type(context.HouseholdUserProfileUri) == "string" and
        context.HouseholdUserProfileUri ~= "" then
      profileUri = context.HouseholdUserProfileUri
    end
  end
  local resource = {
    id = id,
    user_profile_uri = profileUri,
    services = {}
  }
  if encode then
    resource = json.encode(resource)
  end
  log.notice("codex offline guard served empty user content", uri)
  return connectUtils.createResponse(cmd, "200", "OK", {
    code = "200",
    uri = uri,
    etag = "\"melodious-empty-user-content\"",
    hetag = "1",
    resource = resource,
    localOnly = true
  })
end

-- A remote with a screen fetches its background, and the thumbnail its
-- settings page shows, from Logitech's image bucket:
-- https://<bucket host>/UserImages/<skin>/<name>.png and <name>_small.png.
-- The stock handler always fetches images from that bucket, so with the cloud
-- blocked a background could never reach the remote. Images saved on the hub
-- (codexactivity's CommitRemoteBackground) live in the resource store as
-- <name>.png; answer the way the stock image handler does: the body carries
-- code, etag, hetag and maxAge but no resource, and the raw PNG bytes go in
-- createResponse's sixth argument (the reply's binary payload). Without the
-- bytes there, the remote takes the answer and never fetches the picture.
-- An image the store doesn't hold stays blocked.
--
-- The same path serves two more image kinds a screen remote asks for:
-- * activity icons: <BaseImageUri>Activity/<name>.png and <name>_small.png
--   (the activity's ImageKey), stored as <name>.png;
-- * favorite channel logos: content-image://1.0/image/<uuid>.png;maxX=..;maxY=..
--   (a dialPositions "image" in CD_<deviceId>.json), stored as ci_<uuid>.png.
--   One stored logo answers every requested size.
-- A screen remote pulls pictures at about 7 KB/s, one at a time, and
-- re-downloads every one on each sync (#463). Serving must not starve
-- /usr/bin/watchdog (15 s without a tickle reboots the hub): the picture is
-- read in chunks with a tickle and a yield between them, and anything over
-- 64 KiB is not sent at all — at 7 KB/s that is about 9 s of transfer, well
-- inside the watchdog even if the send itself then blocks. Pictures the
-- hub stores now (backgrounds, icons, logos) are far smaller.
local REMOTE_IMAGE_MAX_BYTES = 64 * 1024
local REMOTE_IMAGE_READ_CHUNK = 8 * 1024

local function remoteImageKeepAlive()
  if type(system) == "table" then
    if type(system.tiggleWatchDog) == "function" then
      pcall(system.tiggleWatchDog)
    end
    -- The task sandbox has no `coroutine` global: works/sandbox.lua gives
    -- tasks only a few names, and system.yield() is the API it provides for
    -- yielding. This handler runs in a luaworks task like stock socket and
    -- netlink code, so call it directly (as line 2844 already does) rather
    -- than testing coroutine.running(), which would raise a nil-global error
    -- the moment a picture is served and take the task down.
    if type(system.yield) == "function" then
      pcall(system.yield)
    end
  end
end

local function remoteImageName(uri)
  local name = string.match(uri, "^https?://[^/]+/UserImages/%d+/([%w_%-]+)%.png$") or
    string.match(uri, "^https?://[^/]+/Activity/([%w_%-]+)%.png$")
  if name then
    return name
  end
  local logo = string.match(uri, "^content%-image://[%d%.]+/image/([%w%-]+)%.png$") or
    string.match(uri, "^content%-image://[%d%.]+/image/([%w%-]+)%.png;[%w=;]*$")
  if logo then
    return "ci_" .. logo
  end
  return nil
end

local function localRemoteImage(cmd, uri, imageName)
  local status, etag, path = resMgr.getResource(imageName)
  if tostring(status or "") ~= "200" or type(path) ~= "string" or
      not string.match(path, "^resources/[%w_%-]+%.png$") then
    return nil
  end
  if not io or not io.open then
    return nil
  end
  local f = io.open("/data/" .. path, "rb")
  if not f then
    return nil
  end
  local size = f:seek("end")
  if not size or size <= 0 or size > REMOTE_IMAGE_MAX_BYTES then
    f:close()
    return nil
  end
  f:seek("set", 0)
  local chunks, readBytes = {}, 0
  while readBytes < size do
    local chunk = f:read(math.min(REMOTE_IMAGE_READ_CHUNK, size - readBytes))
    if not chunk or #chunk == 0 then
      f:close()
      return nil
    end
    chunks[#chunks + 1] = chunk
    readBytes = readBytes + #chunk
    remoteImageKeepAlive()
  end
  f:close()
  local bytes = table.concat(chunks)
  if #bytes ~= size then
    return nil
  end
  remoteImageKeepAlive()
  log.notice("codex offline guard served local remote image", imageName, size)
  return connectUtils.createResponse(cmd, "200", "OK", {
    code = "200",
    uri = uri,
    etag = etag,
    hetag = resMgr.getHubEtag(imageName),
    maxAge = 86400
  }, nil, bytes)
end

-- Harmony Ultimate family skins (100 = Ultimate, 102 = Ultimate One,
-- 105 = Ultimate Home, 108 = Ultimate Home/Pro w/ HC). A never-cloud-activated
-- Ultimate loops on setup.firmware?check -> 506 offline after checking its own
-- sus:// URI (#219). Touch (99) and Elite/950 (111, 112) stay on the existing
-- bare-304 + stock-fallback path.
local ULTIMATE_FW_SKINS = {
  ["100"] = true,
  ["102"] = true,
  ["105"] = true,
  ["108"] = true,
}
local ULTIMATE_FW_CHECK_WINDOW_SECONDS = 60
local fwCheckPeers = {}

local function fwCheckPeerKey(params)
  if type(params) == "table" and params.clientId ~= nil and params.clientId ~= "" then
    return tostring(params.clientId)
  end
  return "__default__"
end

local function prunePeerFwState(state, now)
  if not state then
    return
  end
  if state.ultimateAt and (now < state.ultimateAt or (now - state.ultimateAt) > ULTIMATE_FW_CHECK_WINDOW_SECONDS) then
    state.ultimateAt = nil
    state.ultimatePending = 0
  end
  if state.nonUltimateAt and (now < state.nonUltimateAt or (now - state.nonUltimateAt) > ULTIMATE_FW_CHECK_WINDOW_SECONDS) then
    state.nonUltimateAt = nil
    state.nonUltimatePending = 0
  end
  if (state.ultimatePending or 0) <= 0 and (state.nonUltimatePending or 0) <= 0 then
    state.ambiguous = false
  end
end

local function recordSusFwCheck(params, isUltimate)
  local peer = fwCheckPeerKey(params)
  local now = os.time()
  local state = fwCheckPeers[peer]
  if not state then
    state = { ultimatePending = 0, nonUltimatePending = 0, ambiguous = false }
    fwCheckPeers[peer] = state
  end
  prunePeerFwState(state, now)
  if isUltimate then
    state.ultimateAt = now
    state.ultimatePending = (state.ultimatePending or 0) + 1
    if (state.nonUltimatePending or 0) > 0 then
      state.ambiguous = true
    end
  else
    state.nonUltimateAt = now
    state.nonUltimatePending = (state.nonUltimatePending or 0) + 1
    if (state.ultimatePending or 0) > 0 then
      state.ambiguous = true
    end
    state.ultimateAt = nil
    state.ultimatePending = 0
  end
end

local function offlineResourceGet(cmd, verb, params)
  if not cloudBlockerEnabled() then
    return nativeResourceHandler.processGetResource(cmd, verb, params)
  end
  params = params or {}
  connectUtils.fixHbusData(cmd, verb, params)
  local uri = tostring(params.uri or "")
  local resourceName = localResourceName(params)
  if not resourceName then
    local imageName = remoteImageName(uri)
    if imageName then
      local image = localRemoteImage(cmd, uri, imageName)
      if image then
        return image
      end
    end
    if string.find(uri, "sus://", 1, true) then
      local skinId = string.match(uri, "^sus://product/(%w+)/")
      if skinId and ULTIMATE_FW_SKINS[skinId] then
        local currentVersion = string.match(uri, "SysBuild=([^&%s]+)") or ""
        recordSusFwCheck(params, true)
        log.notice("codex offline guard answered remote firmware check: no update", uri)
        return connectUtils.createResponse(cmd, "200", json.encode({"OK"}), {
          status = 0,
          name = "base",
          currentVersion = currentVersion,
          productId = skinId,
          totalBytes = 0,
          bytesDownloaded = 0
        })
      end
      -- Any non-Ultimate sus:// check (Touch skin 99, Elite/950 111/112)
      -- marks this peer non-Ultimate/ambiguous and keeps the bare-304 reply.
      recordSusFwCheck(params, false)
      log.notice("codex offline guard blocked resource get", uri)
      return connectUtils.createResponse(cmd, "200", "OK", {
        code = "304",
        uri = uri,
        localOnly = true
      })
    end
    log.notice("codex offline guard blocked resource get", uri)
    return connectUtils.createResponse(cmd, "200", "OK", {
      code = "404",
      uri = uri,
      localOnly = true
    })
  end
  local status, etag, resource = resMgr.getResource(resourceName)
  if tostring(status or "") ~= "200" then
    local deviceId = string.match(resourceName, "^CD_(%d+)$")
    if deviceId then
      return emptyDeviceContent(cmd, uri, deviceId, params.encode)
    end
    local serviceId = string.match(resourceName, "^CS_(.+)$")
    if serviceId then
      return emptyServiceContent(cmd, uri, serviceId, params.encode)
    end
    if resourceName == "ContentUser" then
      return emptyUserContent(cmd, uri, params.encode)
    end
    -- The remote's engine tolerates any answer for InstallerInfo but pulls
    -- it on every sync (proxy/sync.lua treats a non-200 as "nothing here"
    -- instead of an error). Answer the way the stock service does when it
    -- has nothing: not modified, nothing to give, so the sync continues
    -- instead of retrying on a 404 (#300).
    if resourceName == "InstallerInfo" then
      log.notice("codex offline guard answered empty installer info", uri)
      return connectUtils.createResponse(cmd, "200", "OK", {
        code = "304",
        uri = uri,
        localOnly = true
      })
    end
    log.notice(
      "codex offline guard could not serve local resource",
      resourceName
    )
    return connectUtils.createResponse(cmd, "200", "OK", {
      code = "404",
      uri = uri,
      localOnly = true
    })
  end
  if params.encode then
    resource = json.encode(resource)
  end
  -- A remote paired with the physical hub button did not pass through the
  -- web pairing endpoint. Its first pull still asks for the screen MapList.
  -- The activity worker checks HAL and publishes a new revision if needed.
  if resourceName == "MapList" and (not params.etag or params.etag == "" or params.etag == json.null) and
      string.find(uri, "excludeFunctionMaps", 1, true) and io and io.open then
    local flag = io.open("/var/volatile/codex-repair-paired-device-maps", "a")
    if flag then flag:close() end
  end
  log.notice("codex offline guard served local resource", resourceName)
  return connectUtils.createResponse(cmd, "200", "OK", {
    code = "200",
    uri = uri,
    etag = etag,
    hetag = resMgr.getHubEtag(resourceName),
    resource = resource,
    localOnly = true
  })
end

-- The remote records "Did the activity start correctly? -> Yes" by dropping
-- that activity's Alternatives key and PUTting the whole ActivityList. Keep
-- just that change locally, or the remote asks again on every start; the
-- rest of the PUT is still discarded. Returns the names of changed activities.
local function dropConfirmedAlternatives(putList, localList)
  local confirmed, changed = {}, {}
  if type(putList) ~= "table" or type(putList.Activities) ~= "table" or
      type(localList) ~= "table" or type(localList.Activities) ~= "table" then
    return changed
  end
  for _, activity in ipairs(putList.Activities) do
    if type(activity) == "table" and activity["Id-"] ~= nil and
        (activity.Alternatives == nil or activity.Alternatives == json.null) then
      confirmed[tostring(activity["Id-"])] = true
    end
  end
  for _, activity in ipairs(localList.Activities) do
    if type(activity) == "table" and confirmed[tostring(activity["Id-"])] and
        activity.Alternatives ~= nil then
      activity.Alternatives = nil
      changed[#changed + 1] = tostring(activity.Name or activity["Id-"])
    end
  end
  return changed
end

local function newResourceEtag()
  local ok, uuid = pcall(system.uuid)
  if ok and type(uuid) == "string" and string.match(uuid, "^[%x%-]+$") then
    return '"' .. uuid .. '"'
  end
  return string.format('"%08x-%04x-4%03x-a%03x-%06x%06x"',
    math.random(0, 0x7fffffff), math.random(0, 0xffff), math.random(0, 0xfff),
    math.random(0, 0xfff), math.random(0, 0xffffff), math.random(0, 0xffffff))
end

-- Returns the new etag and hetag when the local ActivityList changed.
local function keepActivityConfirmations(params)
  if resMgr.isAnySyncInProgress() then
    return nil
  end
  local body = params.resource
  if type(body) == "string" then
    local ok, decoded = pcall(json.decode, body)
    body = ok and decoded or nil
  end
  local status, _, current = resMgr.getResource("ActivityList")
  if tostring(status or "") ~= "200" then
    return nil
  end
  local changed = dropConfirmedAlternatives(body, current)
  if #changed == 0 then
    return nil
  end
  local etag = newResourceEtag()
  local hetag = tostring((tonumber(resMgr.getHubEtag("ActivityList")) or 0) + 1)
  local ok, detail = resMgr.saveResource("application/json", etag, current, "ActivityList", nil, hetag)
  if not ok then
    log.notice("codex could not keep activity confirmation:", tostring(detail))
    return nil
  end
  log.notice("codex kept activity confirmation for", table.concat(changed, ", "))
  return etag, hetag
end

-- The remote records its own choices (12/24-hour clock, brightness, screen
-- timeout and the like) by PUTting the whole Settings resource with one of
-- them changed. Keep those
-- entries locally, or every wake-and-sync re-serves the hub's old values
-- and the choices never stick: TwelveHourClock (3) since #446, and
-- ScreenBrightness (4), ScreenTimeout (5), ScreenLockFlag (11), EditLock
-- (12), KeyBrightness (13), AccelFlag (16) and TimeZoneFlag (17) since
-- #473. The rest of the put is still discarded, so a stale remote snapshot
-- cannot clobber hub-side writers (the web background commit):
-- UserImages (1) and BackgroundImage (2) are the hub's, and IsWiFiEnabled
-- (6) stays out too. Settings is the hub's one shared copy for every
-- screen remote, so the last put wins for all of them. Like
-- keepActivityConfirmations: no offline queue and no hub-sync-conflict
-- broadcast (stock's mode-3 put queues a backend PUT whose drain would
-- abort the next offline sync), and nothing is saved while a sync runs
-- (saveResource would land in the sync's tmp folder). The reply carries
-- the new etag and hetag, so the remote records the stored version and
-- the next sync serves it back without another put. Returns the new etag
-- and hetag when a stored choice changed.
local function keepRemoteOwnSettings(params)
  local ownSettings = {
    TwelveHourClock = 3,
    ScreenBrightness = 4,
    ScreenTimeout = 5,
    ScreenLockFlag = 11,
    EditLock = 12,
    KeyBrightness = 13,
    AccelFlag = 16,
    TimeZoneFlag = 17,
  }
  local function ownEntry(settings, name)
    if type(settings) ~= "table" or type(settings.Settings) ~= "table" then
      return nil
    end
    for _, entry in ipairs(settings.Settings) do
      if type(entry) == "table" and entry.Name == name and
          (entry.SettingId == nil or tonumber(entry.SettingId) == ownSettings[name]) then
        return entry
      end
    end
    return nil
  end
  -- The one value a put may set this entry to, or nil when the put holds
  -- nothing usable for it. The clock stays strict ("true"/"false" only,
  -- as since #412); the other choices are short plain tokens the remote
  -- itself wrote, so any printable string of at most 64 bytes is kept.
  local function usableValue(name, entry)
    if not entry or type(entry.Values) ~= "table" or #entry.Values ~= 1 then
      return nil
    end
    local value = entry.Values[1]
    if type(value) ~= "string" or value == "" or #value > 64 or
        string.find(value, "%c") then
      return nil
    end
    if name == "TwelveHourClock" and value ~= "true" and value ~= "false" then
      return nil
    end
    return value
  end
  if resMgr.isAnySyncInProgress() then
    return nil
  end
  local body = params.resource
  if type(body) == "string" then
    local ok, decoded = pcall(json.decode, body)
    body = ok and decoded or nil
  end
  local status, _, current = resMgr.getResource("Settings")
  if tostring(status or "") ~= "200" then
    return nil
  end
  local changed = {}
  for name in pairs(ownSettings) do
    local value = usableValue(name, ownEntry(body, name))
    if value ~= nil then
      local localEntry = ownEntry(current, name)
      if localEntry then
        if not (type(localEntry.Values) == "table" and #localEntry.Values == 1 and
            localEntry.Values[1] == value) then
          localEntry.Values = { value }
          changed[#changed + 1] = name
        end
      else
        localEntry = {}
        for key, field in pairs(ownEntry(body, name)) do
          localEntry[key] = field
        end
        localEntry.Values = { value }
        current.Settings[#current.Settings + 1] = localEntry
        changed[#changed + 1] = name
      end
    end
  end
  if #changed == 0 then
    return nil
  end
  local etag = newResourceEtag()
  local hetag = tostring((tonumber(resMgr.getHubEtag("Settings")) or 0) + 1)
  local ok, detail = resMgr.saveResource("application/json", etag, current, "Settings", nil, hetag)
  if not ok then
    log.notice("codex could not keep remote settings:", tostring(detail))
    return nil
  end
  table.sort(changed)
  log.notice("codex kept remote settings", table.concat(changed, ", "))
  return etag, hetag
end

-- A hub that never finished cloud provisioning can store remoteId as a JSON
-- string ("remoteId":"20264150" in /data/luaworks/provision/preferences).
-- Stock hbushttpserverconnector compares tonumber(hubId) ~= prefMgr.remoteId,
-- so a string id never equals the number and every WebSocket is rejected
-- with 401 "Wrong hubId" (#172). This runs before that task loads, so
-- rewriting the preference as a number fixes the compare in RAM and on disk.
-- An already-numeric or missing/non-numeric remoteId is left alone.
-- Offline setup and mode-2 repair helpers live on one table to keep main-chunk
-- locals well below Lua 5.1's 200-local limit.
local offlineSetup = {
  PROVISION_FOLDER = "luaworks/provision",
  PROVISION_FILE = "preferences",
  MODE2_BACKUP = "preferences.mode2.bak",
}

function offlineSetup.normalizeRemoteId()
  if type(prefMgr.remoteId) ~= "string" then
    return
  end
  local value = tonumber(prefMgr.remoteId)
  if not value or value <= 0 or value ~= math.floor(value) then
    return
  end
  local ok, err = pcall(function()
    prefMgr.save("remoteId", value)
    prefMgr.remoteId = value
  end)
  if ok then
    log.notice("codex normalized string remoteId to number", value)
  else
    log.notice("codex could not normalize string remoteId:", tostring(err))
  end
end

function offlineSetup.jsonEscape(s)
  return (string.gsub(tostring(s or ""), '[%c"\\]', function(c)
    if c == '"' then
      return '\\"'
    end
    if c == "\\" then
      return "\\\\"
    end
    return string.format("\\u%04x", string.byte(c))
  end))
end

-- Stock automation/main.lua waits forever for sync.getAutomationConfig()
-- when AutomationConfig is absent from /data/resources/, and codexactivity
-- is an automation plugin, so on a blank hub that never had a cloud config
-- the plugin (and its blank-hub seed) never starts (#172). Seed the minimal
-- record here, at connectserver boot before automation discover runs, and
-- let codexactivity's seedBlankHub() create the base resources. The record
-- is built as exact JSON text so the empty collections stay objects ({})
-- and are never serialized as arrays ([]) by json.encode. An existing
-- record -- in the resource index, on disk, or with a hub etag -- is never
-- touched. Local mode only (cloudBlockerEnabled, which also honors
-- /etc/melodious-off), and never during a stock sync.
function offlineSetup.ensureMinimalAutomationConfig()
  if not cloudBlockerEnabled() then
    return
  end
  local syncOk, syncing = pcall(function()
    return resMgr.isAnySyncInProgress()
  end)
  if syncOk and syncing then
    return
  end
  local statusOk, status = pcall(function()
    return (resMgr.getResource("AutomationConfig"))
  end)
  if statusOk and tostring(status or "") == "200" then
    return
  end
  if fileExists("/data/resources/AutomationConfig.json") then
    return
  end
  local etagOk, hubEtag = pcall(function()
    return resMgr.getHubEtag("AutomationConfig")
  end)
  if etagOk and hubEtag ~= nil then
    return
  end
  local remoteId = tostring(prefMgr.remoteId or "")
  local accountId = prefMgr.accountId
  if accountId == nil or accountId == "" then
    accountId = "hub-local-" .. remoteId
  end
  local jsonText = '{"id":"' .. offlineSetup.jsonEscape(remoteId) ..
    '","enableXMPP":1,"account_uri":"harmony://Account/' ..
    offlineSetup.jsonEscape(tostring(accountId)) ..
    '","devices":{},"programs":{},"maps":{},"scenes":{},"scenes2":{},' ..
    '"groups":{},"gateways":{},"unknownDevices":{}}'
  local ok, saved, detail = pcall(function()
    return resMgr.saveResource(
      "application/json", newResourceEtag(), jsonText, "AutomationConfig",
      nil, "1"
    )
  end)
  if ok and saved then
    log.notice("codex blank hub; seeded minimal AutomationConfig")
  else
    log.notice(
      "codex could not seed minimal AutomationConfig:",
      tostring(detail or saved)
    )
  end
end

function offlineSetup.resourcePresent(name)
  local statusOk, status = pcall(function()
    return (resMgr.getResource(name))
  end)
  if statusOk and tostring(status or "") == "200" then
    return true
  end
  if fileExists("/data/resources/" .. name .. ".json") then
    return true
  end
  local etagOk, hubEtag = pcall(function()
    return resMgr.getHubEtag(name)
  end)
  if etagOk and hubEtag ~= nil then
    return true
  end
  return false
end

function offlineSetup.resourceUsable(name)
  local statusOk, status, _, resource = pcall(function()
    return resMgr.getResource(name)
  end)
  if not statusOk or tostring(status or "") ~= "200" or resource == nil then
    return false
  end
  return fileExists("/data/resources/" .. name .. ".json")
end

function offlineSetup.seedMinimalResource(name, jsonText)
  if offlineSetup.resourcePresent(name) then
    return offlineSetup.resourceUsable(name)
  end
  local ok, saved, detail = pcall(function()
    return resMgr.saveResource(
      "application/json", newResourceEtag(), jsonText, name, nil, "1"
    )
  end)
  if ok and saved then
    log.notice("codex blank hub; seeded minimal", name)
    return offlineSetup.resourceUsable(name)
  end
  log.notice("codex could not seed minimal " .. name .. ":", tostring(detail or saved))
  return false
end

-- #278: a hub that Logitech's cloud activated in mode 2 (the stock "Extender"
-- mode: it has an account id but no resource or sync path, so processGetResource
-- answers 504 and syncAll answers InvalidMode) and was rooted afterwards keeps
-- mode 2 in provision/preferences. ensureMinimalOfflineSetup below only runs on
-- mode 3, so such a hub never got Context/Settings/CapabilityList, isSetupComplete
-- stayed false, and a screen remote paired (200) but never synced. Stock's own
-- autoProvisionFromHub answers 502 "not in hub mode" for any hub mode but 3.
--
-- With the cloud blocker on (Melodious is the hub's brain, Logitech is not
-- consulted), move the hub to mode 3: keep a copy of the file as
-- preferences.mode2.bak (an older copy moves to preferences.mode2.bak.1), save
-- mode 3 through stock's own load/merge/encode/save, read the file back, and put
-- the copy back if anything but mode changed. Only the number 2 is touched: the
-- text "2", mode 0/1/4, a missing mode or an unreadable file are left alone.
-- Other tasks read the mode once at start, so a hub that was changed restarts
-- once (the mode no longer matches, so it can't repeat). The seeding below then
-- runs on mode 3 exactly as on a blank hub.
function offlineSetup.sameValue(a, b)
  if type(a) ~= "table" or type(b) ~= "table" then
    return a == b
  end
  for key, value in pairs(a) do
    if not offlineSetup.sameValue(value, b[key]) then
      return false
    end
  end
  for key in pairs(b) do
    if a[key] == nil then
      return false
    end
  end
  return true
end

-- The hub doctor (Sprint 3): one normaliser for the hub's provisioning state,
-- run at boot. remote_diag.c reads the same rules (rdiag_doctor_rule) so the
-- check and the boot can never disagree about what is wrong or what a repair
-- does. Each rule backs up the file it changes, logs "codex hub doctor:" with
-- the rule, and never removes an account, a remote or a config. Rules:
--   mode       provision mode is not the number 3 but the hub holds an
--              account (cloud-activated or local): 0, 1, 2, 4, the text "3",
--              or no mode. Back up as preferences.mode<N>.bak (2 keeps its
--              #278 name preferences.mode2.bak), set the number 3, restart.
--   session    Context.SetupSession.Type is not 0 (a setup left open), so
--              stock updateSetUpSession keeps isSetupComplete false: back up
--              Context as Context.json.doctor.bak, set Type 0, keep the rest.
--   account    no account id: add hub-local-<remoteId> (the Setup Wizard's
--              id for a fresh hub), copy as preferences.account.bak, restart.
--              Runs first, so the mode rule sees the account.
-- Seeding absent Context/Settings/CapabilityList and the setup flag stays in
-- ensureMinimalOfflineSetup (it only adds, never replaces). Every rule needs
-- the cloud blocker on; with it off the diagnostic says to turn it on.
offlineSetup.DOCTOR_LOG = "/data/codex/hub-doctor.log"
offlineSetup.DOCTOR_REBOOT_FILE = "/data/codex/hub-doctor-reboot"
offlineSetup.DOCTOR_REBOOT_CAP_SECONDS = 3600
offlineSetup.DOCTOR_VALID_EPOCH_MIN = 1700000000
offlineSetup.DEFAULT_DISCOVERY_URI = "https://svcs.myharmony.com/Discovery/Discovery.svc"
offlineSetup.DEFAULT_ENVIRONMENT = "svcs.myharmony.com"

function offlineSetup.nowEpoch()
  return os.time()
end

function offlineSetup.readBootUptime()
  if not io or type(io.open) ~= "function" then
    return nil
  end
  local f = io.open("/proc/uptime", "r")
  if not f then
    return nil
  end
  local text = f:read("*a")
  f:close()
  local secs = type(text) == "string" and text:match("^(%d+)")
  return secs and tonumber(secs) or nil
end

function offlineSetup.readDoctorReboot()
  local text
  if offlineSetup.DOCTOR_REBOOT_FILE == "/data/codex/hub-doctor-reboot" and
      type(system.loadDataFile) == "function" then
    local okLoad, loaded = pcall(system.loadDataFile, "hub-doctor-reboot", "codex")
    if okLoad and type(loaded) == "string" and loaded ~= "" then
      text = loaded
    end
  end
  if not text and io and type(io.open) == "function" then
    local f = io.open(offlineSetup.DOCTOR_REBOOT_FILE, "r")
    if f then
      text = f:read("*a")
      f:close()
    end
  end
  if type(text) ~= "string" or text == "" then
    return nil
  end
  local ok, data = pcall(json.decode, text)
  if not ok or type(data) ~= "table" then
    return nil
  end
  return tonumber(data.time), tonumber(data.uptime)
end

function offlineSetup.writeDoctorReboot(now, uptime)
  local ok, encoded = pcall(json.encode, {
    time = tonumber(now) or 0,
    uptime = tonumber(uptime) or 0,
  })
  if not ok or type(encoded) ~= "string" then
    return false
  end
  if offlineSetup.DOCTOR_REBOOT_FILE == "/data/codex/hub-doctor-reboot" and
      type(system.saveDataFile) == "function" then
    local okSave = pcall(system.saveDataFile, "hub-doctor-reboot", encoded .. "\n", "codex")
    if okSave then
      return true
    end
  end
  if not io or type(io.open) ~= "function" then
    return false
  end
  local tmp = offlineSetup.DOCTOR_REBOOT_FILE .. ".new"
  local f = io.open(tmp, "wb")
  if not f then
    f = io.open(offlineSetup.DOCTOR_REBOOT_FILE, "wb")
    if not f then
      return false
    end
    local w = f:write(encoded, "\n")
    f:close()
    return w ~= nil
  end
  local w = f:write(encoded, "\n")
  local c = f:close()
  if w and c and os.rename(tmp, offlineSetup.DOCTOR_REBOOT_FILE) then
    return true
  end
  os.remove(tmp)
  return false
end

function offlineSetup.doctorRebootCapped()
  if offlineSetup.restartQueued then
    return false
  end
  local lastTime = offlineSetup.readDoctorReboot()
  if not lastTime then
    return false
  end
  local now = offlineSetup.nowEpoch()
  local minEpoch = offlineSetup.DOCTOR_VALID_EPOCH_MIN
  local cap = offlineSetup.DOCTOR_REBOOT_CAP_SECONDS
  if (now >= minEpoch and lastTime >= minEpoch) or (now < minEpoch and lastTime < minEpoch) then
    return (now - lastTime) < cap
  end
  local uptime = offlineSetup.readBootUptime()
  if lastTime < minEpoch and now >= minEpoch and uptime and uptime < cap then
    return true
  end
  return false
end

function offlineSetup.logDoctorRebootCap(rule)
  if offlineSetup.capLogged then
    return
  end
  offlineSetup.capLogged = true
  offlineSetup.doctorNote("reboot-cap", "the hub tried to repair this (" .. tostring(rule) ..
    ") and it didn't stick; skipping repairs that need a restart for up to an hour")
end

function offlineSetup.syncHbusPrefProxy()
  local proxy = offlineSetup.hbusPrefProxy
  if type(proxy) ~= "table" then
    proxy = {}
    offlineSetup.hbusPrefProxy = proxy
  end
  for k, v in pairs(prefMgr) do
    proxy[k] = v
  end
  if not proxy.discoveryServerUri or proxy.discoveryServerUri == "" then
    proxy.discoveryServerUri = offlineSetup.DEFAULT_DISCOVERY_URI
  end
  if not proxy.environment or proxy.environment == "" then
    proxy.environment = offlineSetup.DEFAULT_ENVIRONMENT
  end
  return proxy
end

function offlineSetup.installHbusDomainBridge()
  if offlineSetup.hbusBridgeInstalled then
    return
  end
  offlineSetup.hbusBridgeInstalled = true
  offlineSetup.syncHbusPrefProxy()
  if type(prefMgr.setValues) == "function" and not prefMgr.__codexHbusProxyWrapped then
    local stockSetValues = prefMgr.setValues
    prefMgr.setValues = function(...)
      local res = {stockSetValues(...)}
      offlineSetup.syncHbusPrefProxy()
      return unpack(res)
    end
    prefMgr.__codexHbusProxyWrapped = true
  end
  if type(socket) == "table" and type(socket.bind) == "function" and not socket.__codexHbusBindWrapped then
    local stockBind = socket.bind
    socket.bind = function(host, port, backlog)
      local server, err = stockBind(host, port, backlog)
      if server and tonumber(port) == 8088 and type(server.accept) == "function" then
        local stockAccept = server.accept
        server.accept = function(self, ...)
          local client, aErr = stockAccept(self, ...)
          if client and type(client.receive) == "function" then
            local peer = type(client.getpeername) == "function" and client:getpeername() or nil
            if peer == "127.0.0.1" then
              local stockRecv = client.receive
              local firstLineDone = false
              client.receive = function(c, pattern, prefix)
                local line, rErr, partial = stockRecv(c, pattern, prefix)
                if not firstLineDone then
                  if line then
                    firstLineDone = true
                    c.receive = stockRecv
                    local env = (offlineSetup.hbusPrefProxy and offlineSetup.hbusPrefProxy.environment)
                      or prefMgr.environment or offlineSetup.DEFAULT_ENVIRONMENT
                    line = string.gsub(line, "^(GET /%?.*domain=)svcs%.myharmony%.com",
                      "%1" .. string.gsub(tostring(env), "%%", "%%%%"), 1)
                  elseif rErr ~= "timeout" then
                    firstLineDone = true
                    c.receive = stockRecv
                  end
                end
                return line, rErr, partial
              end
            end
          end
          return client, aErr
        end
      end
      return server, err
    end
    socket.__codexHbusBindWrapped = true
  end
end

function offlineSetup.loadHbusServer()
  if melodiousOff() then
    return system.loadTask("tasks/connectserver/transport/hbushttpserverconnector.lua")
  end
  offlineSetup.installHbusDomainBridge()
  offlineSetup.syncHbusPrefProxy()
  if type(loadfile) == "function" and type(system.addTask) == "function" then
    local okLoad, chunk = pcall(loadfile, "tasks/connectserver/transport/hbushttpserverconnector.lua")
    if okLoad and type(chunk) == "function" then
      return system.addTask("tasks/connectserver/transport/hbushttpserverconnector.lua", function(...)
        local realReq = _G.require
        _G.require = function(modName, ...)
          if modName == "tasks.harmonywebservices.core.preferencemanager" then
            return offlineSetup.hbusPrefProxy
          end
          local mod = realReq(modName, ...)
          if modName == "tasks.connectserver.core.utils" then
            _G.require = realReq
          end
          return mod
        end
        local okRun, errRun = pcall(chunk, ...)
        _G.require = realReq
        if not okRun then
          error(errRun, 0)
        end
      end)
    end
  end
  return system.loadTask("tasks/connectserver/transport/hbushttpserverconnector.lua")
end

-- tasks/hal/main.lua connects to /usr/bin/hal on 127.0.0.1:16716 without a
-- receive timeout (works/socket.lua leaves _timeout = nil) and recvLtcp
-- loops forever on "timeout". It also shadows module-local `client` in its
-- recvLtcp parameter, so `client = nil` after a closed socket never triggers a
-- reconnect. Bound HAL receives by command type and reconnect on the next send
-- so a wedged or missing HAL cannot freeze harmonyengine's config_new reload.
function offlineSetup.wrapHalSocket(c, stockTcp, addr, port, startDisconnected, stockConnect)
  if type(c) ~= "table" or c.__codexHalWrapped then
    return
  end
  c.__codexHalWrapped = true
  local rawConnect = stockConnect or c.connect
  local stockSetTimeout = c.settimeout
  local stockSend = c.send
  local stockRecv = c.receive
  local explicitTimeout = nil
  local cmdTimeoutMs = 5000
  local lastCmd = ""
  local needsReconnect = startDisconnected and true or false
  local lastReconnectTry = 0
  local probeFails = 0

  local function tryReconnect(timeoutMs, host, targetPort)
    local fresh = type(stockTcp) == "function" and stockTcp() or nil
    if not fresh then
      return false
    end
    fresh._timeout = timeoutMs
    local okC = fresh:connect(host or addr or "127.0.0.1", targetPort or port or 16716)
    if okC == nil then
      pcall(fresh.close, fresh)
      return false
    end
    fresh._timeout = nil
    local hsOk = fresh:send(string.char(1))
    if hsOk == nil then
      pcall(fresh.close, fresh)
      return false
    end
    c._peer = fresh._peer
    c._ssl = nil
    needsReconnect = false
    probeFails = 0
    return true
  end

  if type(rawConnect) == "function" then
    c.connect = function(self, a, p, ...)
      local ret, cErr = rawConnect(self, a, p, ...)
      if ret ~= nil then
        needsReconnect = false
        probeFails = 0
        return ret, cErr
      end
      if tryReconnect(1000, a, p) then
        return 1, nil
      end
      needsReconnect = true
      return nil, "closed"
    end
  end

  c.settimeout = function(self, t, ...)
    explicitTimeout = t
    return stockSetTimeout(self, t, ...)
  end

  c.send = function(self, data, i, j)
    if needsReconnect then
      local now = offlineSetup.nowEpoch()
      if lastReconnectTry ~= 0 and now >= lastReconnectTry and (now - lastReconnectTry) < 5 then
        return nil, "closed"
      end
      lastReconnectTry = now
      if not tryReconnect(2000) then
        return nil, "closed"
      end
    end
    if type(data) == "string" then
      local cmd = string.match(data, '"cmd"%s*:%s*"([^"]+)"')
      if cmd then
        lastCmd = cmd
        local reqMs = tonumber(string.match(data, '"timeout"%s*:%s*(%d+)'))
        if cmd == "ir.cap" or cmd == "rf.pairing" then
          cmdTimeoutMs = nil
        elseif reqMs and reqMs > 0 then
          cmdTimeoutMs = math.max(reqMs + 10000, 15000)
        elseif string.sub(cmd, 1, 6) == "hot.1." then
          cmdTimeoutMs = 30000
        else
          cmdTimeoutMs = 5000
        end
      end
    end
    return stockSend(self, data, i, j)
  end

  c.receive = function(self, pattern, prefix)
    if explicitTimeout ~= nil then
      if needsReconnect then
        probeFails = probeFails + 1
        if probeFails >= 5 then
          return nil, "timeout", prefix
        end
        return nil, "closed", prefix
      end
      local data, rErr, partial = stockRecv(self, pattern, prefix)
      if rErr == "timeout" then
        return data, rErr, partial
      end
      if rErr ~= nil then
        probeFails = probeFails + 1
        if probeFails >= 5 then
          return nil, "timeout", partial
        end
      end
      return data, rErr, partial
    end
    if needsReconnect then
      return nil, "closed", prefix
    end
    if cmdTimeoutMs == nil then
      local data, rErr, partial = stockRecv(self, pattern, prefix)
      if rErr == "closed" then
        needsReconnect = true
      end
      return data, rErr, partial
    end
    local prevTimeout = self._timeout
    self._timeout = cmdTimeoutMs
    local data, rErr, partial = stockRecv(self, pattern, prefix)
    self._timeout = prevTimeout
    if rErr == "timeout" then
      needsReconnect = true
      log.notice("codex hal guard: HAL command timed out after " ..
        tostring(cmdTimeoutMs) .. " ms (" .. tostring(lastCmd) .. "); resetting HAL connection")
      return nil, "closed", partial
    elseif rErr == "closed" then
      needsReconnect = true
    end
    return data, rErr, partial
  end
end

function offlineSetup.installHalTimeoutGuard()
  if offlineSetup.halTimeoutGuardInstalled then
    return
  end
  offlineSetup.halTimeoutGuardInstalled = true
  if type(socket) == "table" and type(socket.tcp) == "function" and not socket.__codexHalTcpWrapped then
    local stockTcp = socket.tcp
    socket.tcp = function(...)
      local c, err = stockTcp(...)
      if type(c) == "table" and type(c.connect) == "function" and not c.__codexHalConnectWrapped then
        c.__codexHalConnectWrapped = true
        local stockConnect = c.connect
        c.connect = function(self, address, port, ...)
          local ret, cErr = stockConnect(self, address, port, ...)
          if tonumber(port) == 16716 and
              (address == nil or address == "127.0.0.1" or address == "localhost") then
            offlineSetup.wrapHalSocket(self, stockTcp, address or "127.0.0.1", tonumber(port),
              ret == nil, stockConnect)
            if ret == nil then
              return 1, nil
            end
          end
          return ret, cErr
        end
      end
      return c, err
    end
    socket.__codexHalTcpWrapped = true
  end

  local okHbus, hbusMod = pcall(require, "tasks.hal.core.hbus")
  if okHbus and type(hbusMod) == "table" and not hbusMod.__codexHalMutexWrapped then
    hbusMod.__codexHalMutexWrapped = true
    local halTxnBusy = false
    local function runSerialized(allowBypass, fn, self, ...)
      local acquired = false
      if not allowBypass then
        while halTxnBusy do
          if type(system.blockingSleep) == "function" then
            system.blockingSleep(20)
          else
            break
          end
        end
        halTxnBusy = true
        acquired = true
      end
      local ok, r1, r2 = pcall(fn, self, ...)
      if acquired then
        halTxnBusy = false
      end
      if not ok then
        error(r1, 0)
      end
      return r1, r2
    end
    if type(hbusMod.command) == "function" then
      local stockCommand = hbusMod.command
      hbusMod.command = function(self, ...)
        local bypass = type(self) == "table" and self.prevCmd and true or false
        return runSerialized(bypass, stockCommand, self, ...)
      end
    end
    if type(hbusMod.notify) == "function" then
      local stockNotify = hbusMod.notify
      hbusMod.notify = function(self, ...)
        return runSerialized(false, stockNotify, self, ...)
      end
    end
  end
end

-- Capped like every other Melodious file on flash (#575): a hub whose repair
-- keeps failing restarts on every boot, and each boot would add a note. The
-- remote diagnostic shows the first 8 KB of this file, so past 16 KB the old
-- notes are dropped and the new note starts a fresh file; the notes that
-- remain are always the newest ones.
offlineSetup.DOCTOR_LOG_MAX_BYTES = 16384

function offlineSetup.doctorNote(rule, text)
  log.notice("codex hub doctor: " .. rule .. ": " .. text)
  pcall(function()
    local f = io.open(offlineSetup.DOCTOR_LOG, "a")
    if not f then return end
    local size = f:seek("end")
    if type(size) == "number" and size > offlineSetup.DOCTOR_LOG_MAX_BYTES then
      f:close()
      os.remove(offlineSetup.DOCTOR_LOG)
      f = io.open(offlineSetup.DOCTOR_LOG, "a")
      if not f then return end
    end
    f:write(os.date("!%Y-%m-%dT%H:%M:%SZ"), " ", rule, " ", text, "\n")
    f:close()
  end)
end

-- The mode as the doctor sees it: a label for the backup name, or nil when
-- the mode is already the number 3 or the hub has no account to put in it.
function offlineSetup.doctorModeLabel(values)
  if type(values) ~= "table" then
    return nil
  end
  local mode = values.mode
  if mode == 3 and type(mode) == "number" then
    return nil
  end
  local account = values.accountId
  if not (type(account) == "number" or (type(account) == "string" and account ~= "")) then
    return nil
  end
  if type(mode) == "number" and (mode == 0 or mode == 1 or mode == 2 or mode == 4) then
    return tostring(mode)
  end
  if mode == "3" then
    return "text3"
  end
  if mode == nil or mode == json.null then
    return "unset"
  end
  return nil
end

-- Every rule that changes provision/preferences restarts the hub once: other
-- tasks read it at start (setup account.lua keeps its own copy).
function offlineSetup.doctorRestart()
  if offlineSetup.restartQueued then
    return
  end
  offlineSetup.restartQueued = true
  offlineSetup.writeDoctorReboot(offlineSetup.nowEpoch(), offlineSetup.readBootUptime())
  os.execute("(sleep 15; /sbin/reboot) >/dev/null 2>&1 &")
end

-- Rule "account": no account id at all. A remote builds every sync URI from
-- it ("harmony://Account/" .. accountId, syncJuniperWithHub), so it can never
-- sync. Add the id the Setup Wizard gives a fresh hub (hub-local-<remoteId>,
-- wizard_bridge.py); an existing id is never replaced.
function offlineSetup.repairAccountId()
  if not cloudBlockerEnabled() then
    return false
  end
  local account = prefMgr.accountId
  if type(account) == "number" or (type(account) == "string" and account ~= "") then
    return false
  end
  local remoteId = tonumber(prefMgr.remoteId)
  if not remoteId or remoteId <= 0 or remoteId ~= math.floor(remoteId) then
    return false
  end
  local syncOk, syncing = pcall(function()
    return resMgr.isAnySyncInProgress()
  end)
  if not syncOk or syncing then
    return false
  end
  local raw = system.loadDataFile(offlineSetup.PROVISION_FILE, offlineSetup.PROVISION_FOLDER)
  if type(raw) ~= "string" or raw == "" then
    return false
  end
  if offlineSetup.doctorRebootCapped() then
    offlineSetup.logDoctorRebootCap("account")
    return false
  end
  system.saveDataFile("preferences.account.bak", raw, offlineSetup.PROVISION_FOLDER)
  if system.loadDataFile("preferences.account.bak", offlineSetup.PROVISION_FOLDER) ~= raw then
    log.notice("codex hub doctor: account: could not keep a copy of preferences, left as is")
    return false
  end
  local id = string.format("hub-local-%d", remoteId)
  local ok = pcall(function()
    prefMgr.saveAll({accountId = id})
  end)
  if not ok or prefMgr.accountId ~= id then
    system.saveDataFile(offlineSetup.PROVISION_FILE, raw, offlineSetup.PROVISION_FOLDER)
    pcall(function()
      prefMgr.setValues()
    end)
    log.notice("codex hub doctor: account: the id did not save, preferences put back")
    return false
  end
  offlineSetup.doctorNote("account", "no account id; added the local one; copy kept as preferences.account.bak")
  offlineSetup.doctorRestart()
  return true
end

function offlineSetup.repairMode2Preferences()
  if not cloudBlockerEnabled() then
    return false
  end
  local label = offlineSetup.doctorModeLabel({mode = prefMgr.mode, accountId = prefMgr.accountId})
  if label == nil then
    return false
  end
  local syncOk, syncing = pcall(function()
    return resMgr.isAnySyncInProgress()
  end)
  if not syncOk or syncing then
    return false
  end
  local raw = system.loadDataFile(offlineSetup.PROVISION_FILE, offlineSetup.PROVISION_FOLDER)
  if type(raw) ~= "string" or raw == "" then
    log.notice("codex hub setup: mode 2 but preferences unreadable, left as is")
    return false
  end
  local decodeOk, before = pcall(json.decode, raw)
  if not decodeOk or type(before) ~= "table" or offlineSetup.doctorModeLabel(before) ~= label then
    log.notice("codex hub setup: mode " .. label .. " but preferences not a JSON object with that mode, left as is")
    return false
  end
  if offlineSetup.doctorRebootCapped() then
    offlineSetup.logDoctorRebootCap("mode")
    return false
  end
  local backup = "preferences.mode" .. label .. ".bak"

  if system.fileExists(backup, offlineSetup.PROVISION_FOLDER) then
    local older = system.loadDataFile(backup, offlineSetup.PROVISION_FOLDER)
    if type(older) == "string" and older ~= "" then
      system.saveDataFile(backup .. ".1", older, offlineSetup.PROVISION_FOLDER)
    end
  end
  system.saveDataFile(backup, raw, offlineSetup.PROVISION_FOLDER)
  if system.loadDataFile(backup, offlineSetup.PROVISION_FOLDER) ~= raw then
    log.notice("codex hub setup: could not keep a copy of preferences, left as is")
    return false
  end

  local saveOk, saveErr = pcall(function()
    prefMgr.saveAll({mode = 3})
  end)
  local afterRaw = system.loadDataFile(offlineSetup.PROVISION_FILE, offlineSetup.PROVISION_FOLDER)
  local checkOk, after = pcall(json.decode, type(afterRaw) == "string" and afterRaw or "")
  local intact = saveOk and checkOk and type(after) == "table" and after.mode == 3
  if intact then
    for key, value in pairs(before) do
      if key ~= "mode" and not offlineSetup.sameValue(value, after[key]) then
        intact = false
      end
    end
    for key in pairs(after) do
      if key ~= "mode" and before[key] == nil then
        intact = false
      end
    end
  end
  if not intact then
    system.saveDataFile(offlineSetup.PROVISION_FILE, raw, offlineSetup.PROVISION_FOLDER)
    pcall(function()
      prefMgr.setValues()
    end)
    log.notice("codex hub setup: mode 3 did not save cleanly, preferences put back:", tostring(saveErr))
    return false
  end

  log.notice("codex hub setup: mode " .. (label == "text3" and "\"3\"" or label) ..
    " changed to 3; copy kept as " .. backup .. ", restarting once")
  offlineSetup.doctorNote("mode", "mode " .. label .. " changed to 3; copy kept as " .. backup)
  offlineSetup.doctorRestart()
  return true
end

-- Rule "session": Context.SetupSession.Type ~= 0 (a setup session left open
-- by the Logitech app) keeps isSetupComplete false at every boot (stock
-- resourcemanager.updateSetUpSession), so a remote never syncs. Change only
-- that number, after a copy, through the stock resource writer.
function offlineSetup.repairSetupSession()
  if not cloudBlockerEnabled() or tonumber(prefMgr.mode) ~= 3 then
    return false
  end
  local syncOk, syncing = pcall(function()
    return resMgr.isAnySyncInProgress()
  end)
  if not syncOk or syncing then
    return false
  end
  local okGet, status, etag, context = pcall(function()
    return resMgr.getResource("Context")
  end)
  if not okGet or tostring(status or "") ~= "200" or type(context) ~= "table" then
    return false
  end
  local session = context.SetupSession
  if type(session) ~= "table" or session.Type == 0 or type(session.Type) ~= "number" then
    return false
  end
  local raw = system.loadDataFile("Context.json", "resources")
  if type(raw) ~= "string" or raw == "" then
    return false
  end
  system.saveDataFile("Context.json.doctor.bak", raw, "resources")
  if system.loadDataFile("Context.json.doctor.bak", "resources") ~= raw then
    log.notice("codex hub doctor: session: could not keep a copy of Context, left as is")
    return false
  end
  local was = session.Type
  session.Type = 0
  local encodedOk, text = pcall(json.encode, context)
  local saved, wrote = encodedOk and pcall(function()
    return resMgr.saveResource("application/json", etag or newResourceEtag(), text, "Context", nil,
      resMgr.getHubEtag("Context"))
  end)
  if not saved or not wrote then
    session.Type = was
    log.notice("codex hub doctor: session: Context did not save, left as is")
    return false
  end
  pcall(function()
    resMgr.updateSetUpSession()
  end)
  offlineSetup.doctorNote("session", "SetupSession.Type " .. tostring(was) ..
    " changed to 0; copy kept as resources/Context.json.doctor.bak")
  return true
end

-- A hub provisioned locally via FRESH_HUB_ACTIVATION (mode 3, no cloud sync)
-- lacks Context, Settings, and CapabilityList, and statedigest keeps
-- isSetupComplete=false. A never-activated screen remote (Harmony Ultimate,
-- #219) refuses to start setup.sync?begin while isSetupComplete is false, and
-- syncJuniperWithHub aborts the pull if Context, Settings, or CapabilityList
-- (read via hot.1.data.resource from /data/resources/CapabilityList.json) are
-- missing. Seed genuinely absent records (never touching existing ones),
-- verify every required indexed resource and disk copy, fail closed on unknown
-- sync state, and only then mark isSetupComplete=true in local mode on mode 3.
function offlineSetup.ensureMinimalOfflineSetup()
  if not cloudBlockerEnabled() then
    return
  end
  if tonumber(prefMgr.mode) ~= 3 then
    return
  end
  local syncOk, syncing = pcall(function()
    return resMgr.isAnySyncInProgress()
  end)
  if not syncOk or syncing then
    return
  end

  local remoteIdNum = tonumber(prefMgr.remoteId)
  if not remoteIdNum or remoteIdNum <= 0 or remoteIdNum ~= math.floor(remoteIdNum) then
    remoteIdNum = 1
  end
  local accountIdNum = tonumber(prefMgr.accountId)
  if not accountIdNum or accountIdNum <= 0 or accountIdNum ~= math.floor(accountIdNum) then
    accountIdNum = remoteIdNum
  end
  local accountIdStr = prefMgr.accountId
  if accountIdStr == nil or accountIdStr == "" then
    accountIdStr = "hub-local-" .. tostring(remoteIdNum)
  else
    accountIdStr = tostring(accountIdStr)
  end
  local lang = tostring(prefMgr.language or "en-US")
  if lang == "" then
    lang = "en-US"
  elseif not string.find(lang, "-", 1, true) then
    lang = lang .. "-US"
  end
  local tzConf = readTimezoneConf()
  local tzZone = (tzConf and tzConf.zone and tzConf.zone ~= "")
    and string.lower(tzConf.zone) or "america/new_york"
  local hubName = (type(prefMgr.name) == "string" and prefMgr.name ~= "")
    and prefMgr.name or "Harmony Hub"
  local hubEmail = (type(prefMgr.email) == "string" and prefMgr.email ~= "")
    and prefMgr.email or "hub@local"

  local contextJson = '{"LatestSLAAccepted":true,"HouseholdUserProfileUri":' ..
    '"svcs.myharmony.com/res//household/' .. tostring(remoteIdNum) .. '-melodious/user/default",' ..
    '"AccountId-":' .. tostring(accountIdNum) .. ',' ..
    '"Locale":{"TimeZone":"' .. offlineSetup.jsonEscape(tzZone) .. '","UserTimeZone":null},' ..
    '"InstallerId":null,"CountryCode":"US","Language":"' .. offlineSetup.jsonEscape(lang) .. '",' ..
    '"HouseholdId-":' .. tostring(remoteIdNum) .. ',"Mode":3,"DataConsent":false,' ..
    '"Name":"' .. offlineSetup.jsonEscape(hubName) .. '",' ..
    '"AccountUri":"harmony://Account/' .. offlineSetup.jsonEscape(accountIdStr) .. '",' ..
    '"SetupSession":{"Type":0,"Client":"melodious-local","SetupType":null,"IsStale":false},' ..
    '"Email":"' .. offlineSetup.jsonEscape(hubEmail) .. '"}'
  local contextReady = offlineSetup.seedMinimalResource("Context", contextJson)

  local settingsJson = '{"RemoteName":"Harmony Remote",' ..
    '"UserImageBucketUri":"https://images.melodious.invalid/UserImages/100/",' ..
    '"DefaultImageBucketUri":"https://images.melodious.invalid/DefaultImages/100/",' ..
    '"Settings":[' ..
    '{"SettingId":1,"MaxCount":5,"MinCount":0,"Values":[],"Name":"UserImages","DefaultValue":null},' ..
    '{"SettingId":2,"MaxCount":1,"MinCount":0,"Values":[],"Name":"BackgroundImage","DefaultValue":null},' ..
    '{"SettingId":3,"MaxCount":1,"MinCount":0,"Values":["true"],"Name":"TwelveHourClock","DefaultValue":"true"},' ..
    '{"SettingId":4,"MaxCount":1,"MinCount":0,"Values":[],"Name":"ScreenBrightness","DefaultValue":null},' ..
    '{"SettingId":5,"MaxCount":1,"MinCount":0,"Values":["29"],"Name":"ScreenTimeout","DefaultValue":null},' ..
    '{"SettingId":6,"MaxCount":1,"MinCount":0,"Values":["true"],"Name":"IsWiFiEnabled","DefaultValue":"true"},' ..
    '{"SettingId":11,"MaxCount":1,"MinCount":0,"Values":["false"],"Name":"ScreenLockFlag","DefaultValue":"true"},' ..
    '{"SettingId":12,"MaxCount":1,"MinCount":0,"Values":["false"],"Name":"EditLock","DefaultValue":"false"},' ..
    '{"SettingId":13,"MaxCount":1,"MinCount":0,"Values":["35"],"Name":"KeyBrightness","DefaultValue":"35"},' ..
    '{"SettingId":16,"MaxCount":1,"MinCount":0,"Values":["true"],"Name":"AccelFlag","DefaultValue":"true"},' ..
    '{"SettingId":17,"MaxCount":1,"MinCount":0,"Values":["true"],"Name":"TimeZoneFlag","DefaultValue":"true"}' ..
    ']}'
  local settingsReady = offlineSetup.seedMinimalResource("Settings", settingsJson)

  local capReady = offlineSetup.seedMinimalResource("CapabilityList", '{"MaxActivities":null,"Capabilities":[]}')

  if not (contextReady and settingsReady and capReady) then
    log.notice("codex blank hub; minimal offline setup incomplete, keeping isSetupComplete unchanged")
    return
  end

  local digestOk, localDigest = pcall(function()
    return require("tasks.harmonywebservices.core.statedigest"):instance()
  end)
  if digestOk and type(localDigest) == "table" and localDigest.isSetupComplete ~= true then
    localDigest.isSetupComplete = true
    localDigest.stateVersion = (tonumber(localDigest.stateVersion) or 0) + 1
    if type(localDigest.saveStateDigest) == "function" then
      pcall(function()
        localDigest:saveStateDigest()
      end)
    end
    log.notice("codex blank hub; marked statedigest isSetupComplete=true")
  end
end

local function setupCompleteLabel()
  local value = require("tasks.harmonywebservices.core.statedigest"):instance().isSetupComplete
  return type(value) == "boolean" and tostring(value) or "unset"
end

local function provisionModeLabel(mode)
  if mode == nil or mode == json.null then
    return "unset"
  end
  -- A string "3" isn't the numeric 3 that a remote expects. Keep the
  -- distinction, but never print arbitrary values from provision preferences.
  if type(mode) == "number" or type(mode) == "string" then
    local text = tostring(mode)
    if text:match("^[0-4]$") then
      return type(mode) == "string" and string.format("%q", text) or text
    end
  end
  return "invalid"
end

local function replyCodeText(reply)
  local data = type(reply) == "table" and reply.data or nil
  local code = type(data) == "table" and data.errorCode or nil
  local codeText = (type(code) == "number" or type(code) == "string") and tostring(code) or ""
  if not codeText:match("^%d%d%d$") and not codeText:match("^%d%d%d%.%d$") then
    return "none"
  end
  return codeText
end

local function logProvisionReply(reply)
  local data = type(reply) == "table" and reply.data or nil
  local body = type(data) == "table" and data.body or nil
  local mode = type(body) == "table" and body.mode or nil
  -- getProvisionInfo sends mode; the remote checks isSetupComplete in the
  -- statedigest before syncing. Log the current flag without adding it to the reply.
  log.notice("codexactivity: getProvisionInfo ltcp mode=" .. provisionModeLabel(mode) ..
    " isSetupComplete=" .. setupCompleteLabel() .. " replyCode=" .. replyCodeText(reply))
end

-- A screen remote compares the hub's statedigest against its own stored
-- provisioning (accountId, discoveryServer, and a numeric mode 3) and shows
-- "An account conflict between your Harmony Remote and hub has been detected"
-- when they differ (#380). Log the three things it compares, never their
-- values: an account id and a discovery URI are the hub's own credentials.
local function logStateDigestReply(reply)
  local data = type(reply) == "table" and reply.data or nil
  local digest = type(data) == "table" and data.body or nil
  if type(digest) == "string" then
    local ok, decoded = pcall(json.decode, digest)
    digest = ok and decoded or nil
  end
  if type(digest) ~= "table" then
    log.notice("codexactivity: statedigest ltcp digest=absent replyCode=" .. replyCodeText(reply))
    return
  end
  local accountId = digest.accountId
  local accountLabel = "missing"
  if type(accountId) == "number" or (type(accountId) == "string" and accountId ~= "") then
    accountLabel = "present"
  end
  local discovery = tostring(digest.discoveryServer or "")
  local discoveryLabel = "missing"
  if discovery ~= "" then
    discoveryLabel = discovery:match("/Discovery/Discovery%.svc$") and "stock" or "custom"
  end
  local complete = digest.isSetupComplete
  local completeLabel = type(complete) == "boolean" and tostring(complete) or setupCompleteLabel()
  log.notice("codexactivity: statedigest ltcp mode=" .. provisionModeLabel(digest.mode) ..
    " accountId=" .. accountLabel .. " discoveryServer=" .. discoveryLabel ..
    " isSetupComplete=" .. completeLabel .. " replyCode=" .. replyCodeText(reply))
end

local function setupSessionReason()
  -- The HAL form checks the index without loading the JSON. Read Context
  -- separately for diagnostics, without the stock reader's crash-log state.
  local indexed = resMgr.getResource("Context", true)
  if tonumber(indexed) ~= 200 then
    return "Context not listed in the index"
  end
  local folder = (resMgr.syncInProgress or resMgr.syncConflictInProgress) and "tmp" or "resources"
  if not system.fileExists("Context.json", folder) then
    return "Context missing on disk while listed in the index"
  end
  local text = system.loadDataFile("Context.json", folder)
  if not text then return "Context unreadable" end
  local ok, context = pcall(json.decode, text)
  if not ok or type(context) ~= "table" or context == json.null then
    return "Context unreadable"
  end
  local setup = context.SetupSession
  if type(setup) ~= "table" or setup == json.null then
    return "no SetupSession"
  end
  if setup.Type ~= 0 then
    return "SetupSession.Type is not 0"
  end
end

local function logSetupSession()
  local complete = setupCompleteLabel()
  local line = "codexactivity: updateSetUpSession isSetupComplete=" .. complete
  if complete ~= "true" then
    local ok, reason = pcall(setupSessionReason)
    if not ok then reason = "Context status unavailable" end
    if reason then line = line .. "; " .. reason end
  end
  log.notice(line)
end

-- #525: stock connect.statedigest?get answers 304 ("nothing changed") when
-- the version a screen remote presents equals the hub's stateVersion, and a
-- remote stores the hub's versions when it is handed a digest. A remote
-- whose fetch then fails (a 32 MB hub restarting mid-sync, a lost link)
-- therefore presents the hub's own version at every later check and is
-- told 304 forever: it never fetches the background it was offered.
--
-- Re-offer such a change at most once per real change. Remember the
-- stateVersion handed out in a genuine 200; re-offer only when a remote
-- presents that version again, and never let our own retry's 200 arm
-- another retry (the previous boolean flag did, looping forever, since
-- stock hops resync sends setup.sync?end only for a "setup" sync -- never
-- for manual/auto/wake syncs, which adopt the digest without ending).
-- Key offers by params.clientId, which stock's ltcp connector stamps on
-- every ltcp message; statedigest?get carries no durable remote id (only
-- current_version), and clientId is per-connection, so a reconnect gets a
-- fresh id. A global record of the last handed version, with its one
-- re-offer spent, covers reconnects and is still capped once per version.
-- A retry bumps contentVersion only when the handed change moved it
-- (compared with the last handout or sync end), so an activity-only
-- change does not force image downloads.
--
-- Success evidence for a manual/auto/wake sync is the pull itself: after
-- a 200 digest, stock syncConfig sends setup.sync?begin to the remote's
-- own luaworks (hops/resync.lua:634-658; juniper/resync.lua:641-665),
-- whose mode-4 syncJuniperWithHub fetches every config resource from the
-- hub with hot.1.proxy.resource?get (proxy/sync.lua:1436-1452, 1185-1204),
-- and content/image fetches ride the same command (apihandler/resource.lua
-- getResourceFromHub:222-242). So a proxy.resource?get after the handout
-- consumes the offer, exactly like setup.sync?end. All HOT traffic reaches
-- this luaworks over hal's single hlapi socket (hal.c hlapi_client_connect
-- reuses one fd), so fetches normally share the statedigest check's
-- clientId; a hal reconnect mints a new one, which the global record's
-- consumed version covers. A handout where neither config nor content
-- moved since the last one fetches nothing at all (hops syncConfig adopts
-- the stateVersion alone, :636-650), so it is consumed at handout.
local statedigestOffers = {}
local statedigestGlobalOfferVersion = nil
local statedigestGlobalOfferContent = false
local statedigestGlobalReofferedVersion = nil
local statedigestGlobalConsumedVersion = nil
local statedigestBaselineContentVersion = nil
local statedigestBaselineConfigVersion = nil
local statedigestLastHandedVersion = nil

local function codexStatedigest()
  local ok, digest = pcall(function()
    return require("tasks.harmonywebservices.core.statedigest"):instance()
  end)
  if ok and type(digest) == "table" then
    return digest
  end
end

-- #163/#306: the baselines live in RAM, so after a restart the first 200
-- found them empty, counted config and content as moved, armed a re-offer,
-- and the remote's next check bumped both versions: one full resync after
-- every hub restart with nothing changed (measured on the 2.6.31 hub VM).
-- Empty baselines are still right when the hub restarted while a remote owed
-- a fetch (#525: a 32 MB hub restarting mid-sync), so keep, on flash, the
-- config and content versions last handed out and whether that offer was
-- consumed. A consumed one seeds the baselines at the first check after a
-- restart; an outstanding one, or no record, leaves them empty as before.
-- Written only when the record changes, at most once per handout or sync.
local statedigestRecord = { FILE = "statedigest-offer", FOLDER = "codex" }

function statedigestRecord.write(config, content, consumed)
  local text = string.format('{"config":%d,"content":%d,"consumed":%s}',
    tonumber(config) or 0, tonumber(content) or 0, consumed and "true" or "false")
  if statedigestRecord.last == text then
    return
  end
  statedigestRecord.last = text
  pcall(system.saveDataFile, statedigestRecord.FILE, text, statedigestRecord.FOLDER)
end

function statedigestRecord.consume()
  if statedigestBaselineConfigVersion ~= nil then
    statedigestRecord.write(statedigestBaselineConfigVersion, statedigestBaselineContentVersion or 0, true)
  end
end

function statedigestRecord.seed()
  if statedigestRecord.seeded then
    return
  end
  statedigestRecord.seeded = true
  local ok, text = pcall(system.loadDataFile, statedigestRecord.FILE, statedigestRecord.FOLDER)
  if not ok or type(text) ~= "string" then
    return
  end
  statedigestRecord.last = text
  local config = tonumber(text:match('"config":(%-?%d+)'))
  local content = tonumber(text:match('"content":(%-?%d+)'))
  local digest = codexStatedigest()
  if not text:find('"consumed":true', 1, true) or config == nil or content == nil or digest == nil then
    return
  end
  if statedigestBaselineConfigVersion == nil then
    statedigestBaselineConfigVersion = config
    statedigestBaselineContentVersion = content
    log.notice("codexactivity: last offer was consumed before the restart; remotes are current at config " ..
      tostring(config) .. ", content " .. tostring(content))
  end
end

local function statedigestRemoteKey(message)
  local params = type(message) == "table" and type(message.params) == "table" and message.params or nil
  local clientId = params and params.clientId or nil
  if type(clientId) == "string" and clientId ~= "" then
    return clientId
  end
  if type(clientId) == "number" then
    return tostring(clientId)
  end
  return "__none__"
end

local function statedigestOfferFor(key)
  local offer = statedigestOffers[key]
  if offer == nil then
    offer = {}
    statedigestOffers[key] = offer
  end
  return offer
end

-- clientId is minted per ltcp connection; drop offers hub versions have
-- moved past so the map stays tiny on a long-uptime hub.
local function pruneStatedigestOffers(currentKey, hubStateVersion)
  local count = 0
  for _ in pairs(statedigestOffers) do
    count = count + 1
  end
  if count <= 16 then
    return
  end
  for key, offer in pairs(statedigestOffers) do
    if key ~= currentKey and offer.version ~= hubStateVersion and
        offer.consumed ~= hubStateVersion and offer.reoffered ~= hubStateVersion then
      statedigestOffers[key] = nil
    end
  end
end

-- A resource fetch after a handout proves the remote pulled (or is
-- pulling) the change, so its offer is consumed. Fetches normally share
-- the check's clientId (hal's one hlapi socket), but consume the global
-- record too so a fetch landing on a reconnected connection counts.
local function consumeStatedigestOfferForFetch(key)
  local digest = codexStatedigest()
  local hubStateVersion = digest and tonumber(digest.stateVersion)
  if hubStateVersion == nil then
    return
  end
  local offer = statedigestOffers[key]
  if offer ~= nil and offer.version == hubStateVersion then
    offer.consumed = hubStateVersion
    offer.version = nil
  end
  if statedigestGlobalOfferVersion == hubStateVersion then
    statedigestGlobalConsumedVersion = hubStateVersion
    if cloudBlockerEnabled() then
      statedigestRecord.consume()
    end
  end
end

local function advanceDigestForRetry(contentChanged)
  local digest = codexStatedigest()
  if not digest then
    return false
  end
  digest.configVersion = (tonumber(digest.configVersion) or 0) + 1
  if contentChanged then
    digest.contentVersion = (tonumber(digest.contentVersion) or 0) + 1
  end
  digest.stateVersion = (tonumber(digest.stateVersion) or 0) + 1
  if type(digest.saveStateDigest) == "function" then
    local saved, saveError = pcall(function()
      digest:saveStateDigest()
    end)
    if not saved then
      log.notice("codexactivity: could not save the advanced digest:", tostring(saveError))
      return false
    end
  end
  return true
end

-- Like the codexactivity hooks, call stock first and preserve its full return.
-- Install here: harmonyengine's boot setup check can run before the activity
-- plugin is discovered. Use notice only; warning/error write crash logs.
local function installProvisionLogging()
  if type(engine.processMessage) == "function" and not engine.__codexProvisionLog then
    local original = engine.processMessage
    local function observeReply(logger, ...)
      local _, reply = ...
      pcall(logger, reply)
      return ...
    end
    engine.processMessage = function(message, ...)
      if type(message) == "table" and message.transport == "ltcp" and type(message.cmd) == "string" then
        local cmd = message.cmd:lower()
        if cmd == "setup.account?getprovisioninfo" then
          return observeReply(logProvisionReply, original(message, ...))
        elseif cmd == "connect.statedigest?get" then
          local params = type(message.params) == "table" and message.params or nil
          local current = params and tonumber(params.current_version)
          local key = statedigestRemoteKey(message)
          local offer = statedigestOffers[key]
          local isRetry = false
          pcall(statedigestRecord.seed)
          if cloudBlockerEnabled() and current ~= nil then
            local digest = codexStatedigest()
            local hubStateVersion = digest and tonumber(digest.stateVersion)
            if hubStateVersion ~= nil and current == hubStateVersion then
              local contentChanged = nil
              if offer ~= nil and offer.version == current and offer.consumed ~= current and
                  offer.reoffered ~= current then
                contentChanged = offer.content == true
              elseif statedigestGlobalOfferVersion == current and
                  statedigestGlobalReofferedVersion ~= current and
                  statedigestGlobalConsumedVersion ~= current and
                  (offer == nil or offer.consumed ~= current) then
                contentChanged = statedigestGlobalOfferContent == true
              end
              if contentChanged ~= nil and advanceDigestForRetry(contentChanged) then
                isRetry = true
                statedigestGlobalReofferedVersion = current
                offer = statedigestOfferFor(key)
                offer.reoffered = current
                offer.version = nil
                pruneStatedigestOffers(key, current)
                log.notice("codexactivity: remote has this version but never ended its sync" ..
                  " and made no fetch since; advancing the digest so the change is offered again")
              end
            end
          end
          return observeReply(function(reply)
            if replyCodeText(reply) == "200" then
              local digest = codexStatedigest()
              if digest ~= nil then
                local contentVersion = tonumber(digest.contentVersion) or 0
                local previousBaseline = statedigestBaselineContentVersion
                local previousConfigBaseline = statedigestBaselineConfigVersion
                local previousHandedVersion = statedigestLastHandedVersion
                statedigestBaselineContentVersion = contentVersion
                local configVersion = tonumber(digest.configVersion) or 0
                statedigestBaselineConfigVersion = configVersion
                local handedVersion = tonumber(digest.stateVersion)
                if handedVersion ~= nil then
                  statedigestLastHandedVersion = handedVersion
                end
                local contentMoved = previousBaseline == nil or contentVersion ~= previousBaseline
                local configMoved = previousConfigBaseline == nil or configVersion ~= previousConfigBaseline
                -- #525: hal relays every screen remote over its one hlapi
                -- socket, so two remotes share one clientId. Handing the
                -- same version out again with nothing moved (a second
                -- remote, or a remote that missed one state-only bump)
                -- must leave the offer as it was: re-arming it made the
                -- next remote presenting that version resync for nothing
                -- (measured on the 2.6.31 hub VM with two remotes).
                local sameHandout = handedVersion ~= nil and handedVersion == previousHandedVersion and
                  not configMoved and not contentMoved
                if not isRetry and handedVersion ~= nil and not sameHandout then
                  -- A new version whose config and content did not move
                  -- fetches nothing (stock auto syncConfig adopts the
                  -- stateVersion alone), so presenting it is success.
                  local nothingToFetch = handedVersion ~= previousHandedVersion and
                    not configMoved and not contentMoved
                  local armOffer = statedigestOfferFor(key)
                  armOffer.version = handedVersion
                  armOffer.content = contentMoved
                  if nothingToFetch then
                    armOffer.consumed = handedVersion
                    armOffer.version = nil
                  else
                    armOffer.consumed = nil
                  end
                  if armOffer.reoffered ~= handedVersion then
                    armOffer.reoffered = nil
                  end
                  statedigestGlobalOfferVersion = handedVersion
                  statedigestGlobalOfferContent = contentMoved
                  if nothingToFetch then
                    statedigestGlobalConsumedVersion = handedVersion
                  else
                    statedigestGlobalConsumedVersion = nil
                  end
                  pruneStatedigestOffers(key, handedVersion)
                end
                if cloudBlockerEnabled() then
                  statedigestRecord.write(configVersion, contentVersion,
                    statedigestGlobalConsumedVersion ~= nil and statedigestGlobalConsumedVersion == handedVersion)
                end
              end
            end
            logStateDigestReply(reply)
          end, original(message, ...))
        elseif cmd == "proxy.resource?get" then
          -- The sync pull itself (config resources, content, images; the
          -- sus:// firmware probe is not sync evidence). Consume before
          -- dispatch: the pull is underway either way.
          local params = type(message.params) == "table" and message.params or nil
          local uri = params and params.uri
          if type(uri) ~= "string" and params ~= nil and type(params.requests) == "table" and
              type(params.requests[1]) == "table" then
            uri = params.requests[1].uri
          end
          if type(uri) == "string" and uri ~= "" and uri:sub(1, 6) ~= "sus://" then
            consumeStatedigestOfferForFetch(statedigestRemoteKey(message))
          end
          return original(message, ...)
        elseif cmd == "setup.sync?end" then
          local key = statedigestRemoteKey(message)
          local offer = statedigestOfferFor(key)
          local digest = codexStatedigest()
          if digest ~= nil then
            local contentVersion = tonumber(digest.contentVersion)
            if contentVersion ~= nil then
              statedigestBaselineContentVersion = contentVersion
            end
            local configVersion = tonumber(digest.configVersion)
            if configVersion ~= nil then
              statedigestBaselineConfigVersion = configVersion
            end
            offer.consumed = offer.version or tonumber(digest.stateVersion)
            if cloudBlockerEnabled() then
              statedigestRecord.consume()
            end
          else
            offer.consumed = offer.version
          end
          offer.version = nil
          return original(message, ...)
        end
      end
      return original(message, ...)
    end
    engine.__codexProvisionLog = true
  end
  if type(resMgr.updateSetUpSession) == "function" and not resMgr.__codexSetupSessionLog then
    local original = resMgr.updateSetUpSession
    local function observeSetup(...)
      pcall(logSetupSession)
      return ...
    end
    resMgr.updateSetUpSession = function(...)
      return observeSetup(original(...))
    end
    resMgr.__codexSetupSessionLog = true
  end
end

local function offlineResourcePut(cmd, verb, params)
  if not cloudBlockerEnabled() then
    return nativeResourceHandler.processPutResource(cmd, verb, params)
  end
  params = params or {}
  connectUtils.fixHbusData(cmd, verb, params)
  local uri = tostring(params.uri or "")
  local resourceName = localResourceName(params)
  local etag
  local hetag
  if resourceName then
    etag = resMgr.getEtag(resourceName)
    hetag = resMgr.getHubEtag(resourceName)
  end
  -- CODEX DIAG (removable, behaviour-neutral): capture the paired remote's put payload
  local diagOk, diagError = pcall(function()
    local body = params.resource
    local encoded
    if type(body) == "string" then
      encoded = body
    elseif body ~= nil then
      local ok, enc = pcall(json.encode, body)
      encoded = ok and enc or nil
    end
    log.notice(
      "codex put payload",
      uri,
      "type", type(body),
      "len", encoded and #encoded or 0
    )
    if encoded and #encoded < 262144 then
      local path = "/var/volatile/codex-put-" .. tostring(resourceName or "unknown") .. ".json"
      local f = io.open(path, "w")
      if f then
        f:write(encoded)
        f:close()
      end
    end
    if type(params) == "table" then
      local names = {}
      for k in pairs(params) do
        names[#names + 1] = tostring(k)
      end
      log.notice("codex put param keys", uri, table.concat(names, ","))
    end
  end)
  if not diagOk then
    log.notice("codex put diagnostics failed:", tostring(diagError))
  end
  if resourceName == "ActivityList" then
    local keptEtag, keptHetag = keepActivityConfirmations(params)
    if keptEtag then
      etag, hetag = keptEtag, keptHetag
    end
  end
  if resourceName == "Settings" then
    local keptEtag, keptHetag = keepRemoteOwnSettings(params)
    if keptEtag then
      etag, hetag = keptEtag, keptHetag
    end
  end
  log.notice(
    "codex offline guard acknowledged resource put without cloud",
    uri
  )
  return connectUtils.createResponse(cmd, "200", "OK", {
    code = "204",
    uri = uri,
    etag = etag,
    hetag = hetag,
    localOnly = true
  })
end

local function offlineSyncDefault(cmd, verb, params)
  if not cloudBlockerEnabled() then
    return nativeSyncHandler.processCmdDefault(cmd, verb, params)
  end
  log.notice("codex offline guard acknowledged local-only sync", cmd)
  return connectUtils.createResponse(cmd, "200", "OK", {
    localOnly = true
  })
end

local function offlineSyncRemoteChanges(cmd, verb, params)
  if not cloudBlockerEnabled() then
    return nativeSyncHandler.processSyncRemoteChangesCommand(cmd, verb, params)
  end
  log.notice(
    "codex offline guard discarded cloud-bound remote change queue request",
    cmd
  )
  return connectUtils.createResponse(cmd, "200", "OK", {
    localOnly = true
  })
end

local function offlineConfigChanged(cmd, verb, params)
  if not cloudBlockerEnabled() then
    return nativeSyncHandler.processConfigChangedCommand(cmd, verb, params)
  end
  log.notice("codex offline guard ignored cloud-stale marker", cmd)
  return connectUtils.createResponse(cmd, "200", "OK", {
    localOnly = true
  })
end

local function offlineSyncBegin(cmd, verb, params)
  if not cloudBlockerEnabled() then
    return nativeSyncHandler.processCmdBegin(cmd, verb, params)
  end
  return offlineSyncDefault(cmd, verb, params)
end

local function offlineSyncEnd(cmd, verb, params)
  if not cloudBlockerEnabled() then
    return nativeSyncHandler.processCmdEnd(cmd, verb, params)
  end
  return offlineSyncDefault(cmd, verb, params)
end

local function offlineSyncContentChanged(cmd, verb, params)
  if not cloudBlockerEnabled() then
    return nativeSyncHandler.processCmdContentChanged(cmd, verb, params)
  end
  return offlineSyncDefault(cmd, verb, params)
end

local function offlineDeleteResources(cmd, verb, params)
  if not cloudBlockerEnabled() then
    return nativeSyncHandler.processCmdDeleteResources(cmd, verb, params)
  end
  log.notice("codex offline guard refused resource deletion", cmd)
  return connectUtils.createResponse(cmd, "200", "OK", {
    localOnly = true
  })
end

-- The Harmony Touch's own Sync asks the hub for the time. Stock code answers
-- only with internet, so offline the Touch gets 506 "Wi-Fi is not available"
-- and its clock is never set. The hub keeps NTP time itself.
--
-- For Touch (skin 99) and Elite/950 (111/112), setup.firmware?check stays on
-- the stock handler (which fails 506 offline and ends manual Sync harmlessly,
-- avoiding the bare-304 myharmony.com trap). For Ultimate-family remotes
-- (skins 100/102/105/108, #219), checkForRemoteUpdate calls sus://product/<skin>
-- immediately before setup.firmware?check; when both answer with stock no-update
-- status=0, firmwareCheckCallback (appscommon/harmony.lua:5380) advances into
-- resync("auto") instead of looping forever on 506.
local function offlineGetTime(cmd, verb, params)
  if not cloudBlockerEnabled() or os.time() < timeSync.NTP_MIN_VALID then
    local native = require("tasks.harmonyengine.apihandler.harmonyengine")
    return native.processCmdGetTime(cmd, verb, params)
  end
  local localDigest = require("tasks.harmonywebservices.core.statedigest"):instance()
  -- The remote renders utcTime in this zone. Offline nothing ever updates
  -- statedigest.tz from its stock default (EST5EDT), so a saved zone wins.
  local conf = readTimezoneConf()
  log.notice("codex offline guard answered the time from the hub clock", cmd)
  return connectUtils.createResponse(cmd, "200", "OK", {
    utcTime = os.date("!*t"),
    tz = conf and conf.posix or localDigest.tz
  })
end

local function consumeUltimateFwCheck(params)
  local peer = fwCheckPeerKey(params)
  local state = fwCheckPeers[peer]
  if not state then
    return false
  end
  local now = os.time()
  prunePeerFwState(state, now)
  if state.ambiguous or (state.nonUltimatePending or 0) > 0 then
    if (state.nonUltimatePending or 0) > 0 then
      state.nonUltimatePending = state.nonUltimatePending - 1
      if state.nonUltimatePending <= 0 then
        state.nonUltimateAt = nil
      end
    end
    state.ultimateAt = nil
    state.ultimatePending = 0
    if (state.nonUltimatePending or 0) <= 0 then
      state.ambiguous = false
    end
    return false
  end
  if not state.ultimateAt or (state.ultimatePending or 0) <= 0 then
    return false
  end
  state.ultimatePending = state.ultimatePending - 1
  if state.ultimatePending <= 0 then
    state.ultimateAt = nil
  end
  return true
end

-- Stock tasks/harmonywebservices/core/common.lua's isInternetAvailable() checks
-- Wi-Fi status via hal and then resolves a Logitech hostname
-- (prefMgr.environment or "ping.myharmony.com") via socket.dns.toip(). With the
-- DNS guard refusing cloud names (or on a dead resolver), stock
-- isInternetAvailable() turns permanently false, which traps LAN plugins that
-- loop until it is true (hue.lua:826 eventListener, hue.lua:1411 getInfo —
-- undoing #415) and skips SSDP IP refresh in Hue, Roku and Hunter Douglas.
-- When the cloud blocker is on, answer mode-3/default (donotresolve == 1)
-- checks from Wi-Fi + gateway status alone, with no DNS lookup, so the answer
-- is identical whether DNS works or is dead and never parks for 60 s.
-- offline_egress_guard.sh removes the default route and records the gateway in
-- GATEWAY_STATE, so fall back to that saved gateway when hal reports 0.0.0.0
-- while Wi-Fi SSID and IP are up.
local function installOfflineInternetCheck()
  local ok, hwsCommon = pcall(require, "tasks.harmonywebservices.core.common")
  if not ok or type(hwsCommon) ~= "table" or
      type(hwsCommon.isInternetAvailable) ~= "function" or
      hwsCommon.__codexOfflineInternetCheck then
    return
  end
  local stockCheck = hwsCommon.isInternetAvailable
  hwsCommon.isInternetAvailable = function(mode, dnresolve)
    if not cloudBlockerEnabled() then
      return stockCheck(mode, dnresolve)
    end
    local donotresolve = dnresolve or 1
    mode = mode or 0
    if mode == 4 or donotresolve ~= 1 then
      return stockCheck(mode, dnresolve)
    end
    if not session.getIp() then
      return nil, "506", "Wi-Fi is not available"
    end
    local response = hbus:command("wifi.status", {donotresolve = 1})
    if not response then
      return nil, "500", "HBus communication error. Try again!"
    end
    if response.code == 200 and response.data then
      local wlan = response.data.wlan
      local wifiSsid = (wlan and wlan.ssid) or ""
      if #wifiSsid == 0 then
        return nil, "506", "Wi-Fi is not available"
      end
      local gateway = wlan and wlan.gateway
      local ip = wlan and wlan.address
      if not gateway or gateway == "" or gateway == "0.0.0.0" then
        local saved = readFirstLine(GATEWAY_STATE)
        if timeSync.isIpv4(saved) and saved ~= "0.0.0.0" then
          gateway = saved
        end
      end
      if not (gateway and ip) or gateway == "0.0.0.0" or ip == "0.0.0.0" or ip == gateway then
        return nil, "506", "Wi-Fi is not available"
      end
      if not session.getIp() then
        return nil, "506", "Wi-Fi is not available"
      end
      if type(hwsCommon.connectInternet) == "function" then
        pcall(hwsCommon.connectInternet)
      end
      return true, "200", "Internet is available"
    end
    if type(hwsCommon.disconnectInternet) == "function" then
      pcall(hwsCommon.disconnectInternet)
    end
    return nil, "507", "Internet is not available"
  end
  hwsCommon.__codexOfflineInternetCheck = true
  log.notice("codex offline internet check installed")
end

-- Stock discovery.populateServiceUrl() only ever fetches GetRunTimeConfig from
-- svcs.myharmony.com. With the blocker on and isInternetAvailable() answering
-- true for working Wi-Fi, callers passing retryCount=nil (crashlog, timemanager,
-- account) would otherwise sleep 1+4+6=11 s retrying "host not found" from the
-- HTTP guard and return 1001. Failing immediately with stock 506 avoids those
-- retry sleeps and preserves the 506 Touch/Elite/950 expect on
-- setup.firmware?check (#219). Cached lookups (useCacheOnly or unexpired
-- RuntimeConfig) do not go through populateServiceUrl().
local function installOfflineDiscoveryGuard()
  local ok, disc = pcall(require, "tasks.harmonywebservices.proxy.discovery")
  if not ok or type(disc) ~= "table" or
      type(disc.populateServiceUrl) ~= "function" or
      disc.__codexOfflineDiscoveryGuard then
    return
  end
  local stockPopulate = disc.populateServiceUrl
  disc.populateServiceUrl = function(serverUri, retryCount)
    if cloudBlockerEnabled() then
      log.notice("codex cloud blocker refused discovery populateServiceUrl")
      return {
        status = nil,
        errorCode = "506",
        messages = { "Wi-Fi is not available" }
      }
    end
    return stockPopulate(serverUri, retryCount)
  end
  disc.__codexOfflineDiscoveryGuard = true
  log.notice("codex offline discovery guard installed")
end

-- Stock softwareupdate.checkForPackage() only ever queries Logitech's SUS. Even
-- when an unexpired RuntimeConfig.json is cached on disk (so discovery returns
-- a cached URL without calling populateServiceUrl), checkForPackage would call
-- common.makeJsonRequest with retryCount=nil (4 tries, 11 s of sleeps per call;
-- 22 s across checkForFirmware + checkForAllPackageUpdates) against the HTTP
-- guard. Failing immediately with stock 506 keeps Touch/Elite/950
-- setup.firmware?check fast and consistent across cache states while Ultimate
-- still gets 200 status=0 from offlineFirmwareCheck (#219).
local function installOfflineSoftwareUpdateGuard()
  local ok, swUpdate = pcall(require, "tasks.harmonywebservices.proxy.softwareupdate")
  if not ok or type(swUpdate) ~= "table" or
      type(swUpdate.checkForPackage) ~= "function" or
      swUpdate.__codexOfflineSwUpdateGuard then
    return
  end
  local stockCheck = swUpdate.checkForPackage
  swUpdate.checkForPackage = function(params, retryCount)
    if cloudBlockerEnabled() then
      log.notice("codex cloud blocker refused softwareupdate checkForPackage")
      return {
        status = nil,
        errorCode = "506",
        messages = { "Wi-Fi is not available" }
      }
    end
    return stockCheck(params, retryCount)
  end
  swUpdate.__codexOfflineSwUpdateGuard = true
  log.notice("codex offline software-update guard installed")
end

local function offlineFirmwareCheck(cmd, verb, params)
  if not cloudBlockerEnabled() or not consumeUltimateFwCheck(params) then
    if cloudBlockerEnabled() then
      pcall(installOfflineSoftwareUpdateGuard)
    end
    local native = require("tasks.setup.apihandler.firmware")
    return native.processCmdDefault(cmd, verb, params)
  end
  local fwVersion = (system.getFirmwareVersion and system.getFirmwareVersion()) or ""
  local fwJson = '{"bytesDownloaded":0,"totalBytes":0,"currentVersion":"' ..
    offlineSetup.jsonEscape(fwVersion) ..
    '","status":0,"packages":{},"stage":0,"expectedStages":0,' ..
    '"maxStageTimeRemaining":0,"packageId":"","expectedTimeRemaining":0}'
  log.notice("codex offline guard answered hub firmware check for Ultimate: no update", cmd)
  return connectUtils.createResponse(cmd, "200", json.encode({"OK"}), fwJson)
end

local function installOfflineApiGuards()
  engine.registerMessage(
    "proxy.resource?get", nil, offlineResourceGet
  )
  engine.registerMessage(
    "proxy.resource?put", nil, offlineResourcePut
  )
  engine.registerMessage(
    "setup.configchanged", nil, offlineConfigChanged
  )
  engine.registerMessage(
    "setup.sync?begin", nil, offlineSyncBegin
  )
  engine.registerMessage(
    "setup.sync?end", nil, offlineSyncEnd
  )
  engine.registerMessage(
    "setup.sync?contentchanged", nil, offlineSyncContentChanged
  )
  engine.registerMessage(
    "setup.sync?deleteresources", nil, offlineDeleteResources
  )
  engine.registerMessage(
    "setup.sync", nil, offlineSyncDefault
  )
  engine.registerMessage(
    "setup.syncremotechanges", nil, offlineSyncRemoteChanges
  )
  engine.registerMessage(
    "harmony.engine?gettime", nil, offlineGetTime
  )
  engine.registerMessage(
    "setup.firmware?check", nil, offlineFirmwareCheck
  )
  log.notice("codex offline HBus guards registered")
end

-- Activity time restrictions. Every activity start (Companion and Touch
-- activity buttons through the activity engine, hbus startactivity from the
-- web UI, apps and MQTT, the help press) ends in startActivity(params,
-- clientId, callback) of tasks.harmonyengine.apihandler.activity, and every
-- caller takes it from that module table when it calls or queues it. One
-- wrapper there refuses a restricted start before the engine changes any
-- state. hbus startactivity is also refused at its handler, so its callers
-- get the refusal as the answer (guardedStartActivity). Only starts are
-- refused: the running activity, the help press,
-- PowerOff and the boot relaunch of the activity that ran before a reboot
-- always pass, and so does everything while the clock or zone is unknown.
--
-- RESTRICTIONS_CONF is read on every start, so edits apply without a reboot:
--   {"activities": {"<activityId>": [
--     {"days": ["sat", "sun"], "start": "06:00", "end": "09:00"}]}}
-- Times are hub-local, end is exclusive and may be "24:00". A window whose
-- end is before its start runs past midnight and belongs to its start day.
local RESTRICTIONS_CONF = "/data/codex/activity-restrictions.json"
-- the engine's own refusals stop at 567 (activity not found)
local RESTRICTED_CODE = "568"
local DAY_NAMES = {"sun", "mon", "tue", "wed", "thu", "fri", "sat"}

local activityRestrictionTask

-- "HH:MM" -> minutes since midnight
local function parseClock(value, isEnd)
  local h, m = string.match(tostring(value), "^(%d%d?):(%d%d)$")
  h, m = tonumber(h), tonumber(m)
  if not h or m > 59 then
    return nil
  end
  local minutes = h * 60 + m
  if minutes < 1440 or (isEnd and minutes == 1440) then
    return minutes
  end
  return nil
end

local function parseWindow(window)
  if type(window) ~= "table" or type(window.days) ~= "table" then
    return nil
  end
  local days, names = {}, {}
  for _, name in ipairs(window.days) do
    for wday, dayName in ipairs(DAY_NAMES) do
      if string.lower(tostring(name)) == dayName and not days[wday] then
        days[wday] = true
        names[#names + 1] = dayName
      end
    end
  end
  local start, finish = parseClock(window.start, false), parseClock(window["end"], true)
  if #names == 0 or not start or not finish or start == finish then
    return nil
  end
  return {
    days = days,
    start = start,
    finish = finish,
    text = table.concat(names, ",") .. " " .. tostring(window.start) .. "-" .. tostring(window["end"])
  }
end

-- activityId -> list of windows; a missing file means no restrictions
local function readActivityRestrictions()
  local f = io.open(RESTRICTIONS_CONF, "r")
  if not f then
    return {}
  end
  local body = f:read("*a")
  f:close()
  local ok, decoded = pcall(json.decode, body)
  if not ok or type(decoded) ~= "table" or type(decoded.activities) ~= "table" then
    return nil, "unreadable " .. RESTRICTIONS_CONF
  end
  local rules = {}
  for activityId, windows in pairs(decoded.activities) do
    if type(windows) == "table" then
      for _, raw in ipairs(windows) do
        local window = parseWindow(raw)
        if window then
          local key = tostring(activityId)
          rules[key] = rules[key] or {}
          table.insert(rules[key], window)
        else
          log.notice("codex activity restrictions: ignored a bad window for", tostring(activityId))
        end
      end
    end
  end
  return rules
end

-- weekday (1 = Sunday) and minutes since midnight in hub-local time
local function localClock(now)
  local conf = readTimezoneConf()
  local tz = conf and parsePosixTz(conf.posix)
  if not tz then
    local ok, digest = pcall(function()
      return require("tasks.harmonywebservices.core.statedigest"):instance()
    end)
    tz = ok and type(digest) == "table" and parsePosixTz(digest.tz)
  end
  if not tz then
    return nil
  end
  local _, offset = tzStateAt(tz, now)
  local t = os.date("!*t", now + offset)
  return t.wday, t.hour * 60 + t.min
end

local function windowCovers(window, wday, minutes)
  if window.start < window.finish then
    return window.days[wday] == true and minutes >= window.start and minutes < window.finish
  end
  local previous = (wday + 5) % 7 + 1
  return (window.days[wday] == true and minutes >= window.start) or
    (window.days[previous] == true and minutes < window.finish)
end

-- The window that refuses this start, and the account, or nil to let it run.
local function restrictedStart(params, callback)
  if type(params) ~= "table" or params.verb == "helpdiscretes" or params.activityId == nil then
    return nil
  end
  local activityId = tostring(params.activityId)
  if activityId == "-1" then
    return nil
  end
  local account = session.getAccount()
  if not account or activityId == tostring(account.currentActivityId) then
    return nil
  end
  -- The rules runner passes a callback only for the boot relaunch, which
  -- restores the activity that was running before the reboot.
  if callback then
    local digest = require("tasks.harmonywebservices.core.statedigest"):instance()
    if digest.isDummyActivitySet() then
      return nil
    end
  end
  local rules, err = readActivityRestrictions()
  if not rules then
    log.notice("codex activity restrictions not applied:", err)
    return nil
  end
  local windows = rules[activityId]
  if not windows then
    return nil
  end
  local now = os.time()
  local wday, minutes
  if now >= timeSync.NTP_MIN_VALID then
    wday, minutes = localClock(now)
  end
  if not wday then
    log.notice("codex activity restrictions not applied: clock or time zone unknown")
    return nil
  end
  for _, window in ipairs(windows) do
    if windowCovers(window, wday, minutes) then
      return window, account
    end
  end
  return nil
end

-- Answer like the engine's own "activity not found" refusal.
-- Logs the refusal; returns the message to answer with.
local function refusalMessage(params, window, account)
  local activity = type(account.activities) == "table" and account.activities[params.activityId]
  local label = tostring(type(activity) == "table" and activity.label or params.activityId)
  log.notice("codex activity restriction refused start of", label, tostring(params.activityId), window.text)
  return "Activity is restricted at this time: " .. label
end

local function refuseStart(params, clientId, callback, window, account)
  local message = refusalMessage(params, window, account)
  if callback and params.noResponse ~= true then
    return callback(clientId, params.cmd, RESTRICTED_CODE, message,
      "activityId=" .. tostring(account.currentActivityId), params.id,
      {noHttpResponse = true, headers = params.headers}, params.callbackUrl)
  end
end

-- hbus harmony.engine?startactivity (the web UI, MQTT, the apps): the stock
-- handler only broadcasts run_activity and answers 200 at once, so a refusal
-- from the startActivity wrapper comes second, after callers such as
-- codex_hbus have taken the 200 and gone. Refuse here first, as the answer
-- itself; everything else goes to the stock handler.
local function guardedStartActivity(cmd, verb, params)
  local ok, window, account = pcall(restrictedStart, params, nil)
  if not ok then
    log.notice("codex activity restrictions check failed:", tostring(window))
  elseif window then
    return connectUtils.createResponse(cmd, RESTRICTED_CODE, refusalMessage(params, window, account),
      {activityId = tostring(account.currentActivityId)})
  end
  local native = require("tasks.harmonyengine.apihandler.harmonyengine")
  return native.processStartActivity(cmd, verb, params)
end

-- The stock Bluetooth command path suppresses reports during a dummy
-- activity, but Device:sendKbdHidReport bypasses that guard.
local function installDummyBluetoothGuard()
  local device = require("tasks.harmonyengine.model.device")
  if device.__codexDummyBluetoothGuard or type(device.sendKbdHidReport) ~= "function" then
    return
  end
  local digest = require("tasks.harmonywebservices.core.statedigest"):instance()
  if type(digest.isDummyActivitySet) ~= "function" then
    return
  end
  local send = device.sendKbdHidReport
  device.sendKbdHidReport = function(self, command, ...)
    if type(command) == "table" and command.transport == 32 and digest.isDummyActivitySet() then
      log.notice("Dummy activity: skipping Bluetooth HID report")
      return true, 200, "OK", self.id
    end
    return send(self, command, ...)
  end
  device.__codexDummyBluetoothGuard = true
end

local function installActivityRestrictions()
  if activityRestrictionTask and system.taskStatus(activityRestrictionTask) ~= "dead" then
    return
  end
  engine.registerMessage("harmony.engine?startactivity", nil, guardedStartActivity)
  activityRestrictionTask = system.addTask("codex activity restrictions", function()
    -- the activity engine loads the module before it registers this
    while not system.isMessageRegistered("process_activity") do
      system.sleep(1000)
    end
    local guardOk, guardErr = pcall(installDummyBluetoothGuard)
    if not guardOk then
      log.notice("codex dummy Bluetooth guard failed:", tostring(guardErr))
    end
    local heactivity = require("tasks.harmonyengine.apihandler.activity")
    if heactivity.__codexTimeRestrictions then
      return
    end
    local startActivity = heactivity.startActivity
    heactivity.startActivity = function(params, clientId, callback)
      local ok, window, account = pcall(restrictedStart, params, callback)
      if not ok then
        log.notice("codex activity restrictions check failed:", tostring(window))
      elseif window then
        return refuseStart(params, clientId, callback, window, account)
      end
      return startActivity(params, clientId, callback)
    end
    heactivity.__codexTimeRestrictions = true
    log.notice("codex activity restrictions installed")
  end)
end

local function startCloudModule(label, moduleName)
  log.notice("starting " .. label .. " task")
  local ok, task = pcall(require, moduleName)
  if not ok then
    log.notice("codex cloud task load failed", label, tostring(task))
    return nil
  end
  if task and task.start then
    local started, err = pcall(function()
      task.start()
    end)
    if not started then
      log.notice("codex cloud task start failed", label, tostring(err))
    end
  end
  return task
end

-- The stock boot package check (packagemgr) is the only thing that moves the
-- software-update status off the 4 it is created with, and harmony.log?put
-- answers 203 "Firmware download in progress" while it is 2, 4 or 5. With the
-- cloud blocker on we never start packagemgr, so on a hub that was already
-- provisioned the status stays 4 for the whole boot and the hub cannot be
-- rooted over LAN (#377). The stock check needs no cloud to finish: it resets
-- the status whether or not the internet answers. Do that offline half here,
-- once, with no network call of our own.
local softwareUpdateSettled = false

local function settleSoftwareUpdateStatus()
  if softwareUpdateSettled then
    return
  end
  softwareUpdateSettled = true
  local ok, swUpdate = pcall(require, "tasks.harmonywebservices.proxy.softwareupdate")
  if not ok or type(swUpdate) ~= "table" or type(swUpdate.resetStatus) ~= "function" then
    log.notice("codex software-update settle skipped:", tostring(swUpdate))
    return
  end
  local settled, err = pcall(swUpdate.resetStatus)
  if not settled then
    log.notice("codex software-update settle failed:", tostring(err))
    return
  end
  pcall(installOfflineSoftwareUpdateGuard)
  log.notice("codex software-update status settled for the offline boot")
end

-- The stock packagemgr ends its boot check by broadcasting init_ssdp, which
-- makes connectserver run ssdp onBootup: it restores the saved SSDP/mDNS
-- scan (or schedules a scan when there is no file). The harmony engine's
-- ipmanager routes Roku, Sonos and HEOS commands only to devices in those
-- scan results; with none, every such command fails with 592 "UID is
-- missing plugin prefix". With the cloud blocker on packagemgr never runs,
-- so send the message here, once. onBootup makes no cloud call.
local ssdpBootSent = false

local function sendSsdpBoot()
  if ssdpBootSent then
    return
  end
  ssdpBootSent = true
  local ok, err = pcall(system.broadcastMessageExceptMeNoWarning, "init_ssdp", {})
  if ok then
    log.notice("codex offline boot: init_ssdp sent")
  else
    log.notice("codex offline boot: init_ssdp failed:", tostring(err))
  end
end

local function maybeStartCloudTasks()
  if cloudBlockerEnabled() then
    log.notice("codex cloud blocker active: cloudapi, pubnub, and packagemgr background tasks not started")
    settleSoftwareUpdateStatus()
    sendSsdpBoot()
    return
  end
  if not cloudapi then
    cloudapi = startCloudModule("cloudapi", "tasks.connectserver.transport.cloudapi")
  end
  if not pubnubServerConnect then
    pubnubServerConnect = startCloudModule("PubNub Connection", "tasks.connectserver.transport.pubnubwrapper")
  end
  if not packagemgr or (packagemgr.taskStatus and packagemgr.taskStatus() == "dead") then
    packagemgr = startCloudModule("packagemgr", "tasks.connectserver.transport.packagemgr")
  end
end

local function logWifiEvent(name, id)
  local usageLog = codexUsageLog()
  local t = {
    category = "hub connectivity",
    name = name
  }
  if id then
    t.id = id
  end
  usageLog.postAnalyticEvent(t)
end

local function handleEvent(event)
  if event.family ~= "inet" or event.label == "br-lan" then
    return
  end

  if event.msgtype == "newaddr" then
    log.notice(event.label .. ":newaddr", event.address)
    if event.label ~= "lo" then
      addrByLabel[event.label] = event.address
      session.setIp(event.address)
      pcall(lanAdvertSync)
    end

    local uuid = system.uniqueId()
    local usageLog = codexUsageLog()
    usageLog.setUniqueId("wifi", uuid)
    logWifiEvent("connect wifi", uuid)

    if ipaddr ~= event.address and event.label ~= "lo" then
      ipaddr = event.address
    end

    if not discovery then
      log.notice("discovery: starting task")
      discovery = system.loadTask("tasks/connectserver/transport/discovery.lua")
    end
    if not ssdpDiscovery and event.label ~= "lo" then
      log.notice("ssdpDiscovery: starting task")
      ssdpDiscovery = system.loadTask("tasks/connectserver/transport/ssdpdiscovery.lua")
    end
    if not halConnect then
      log.notice("starting HAL task")
      halConnect = system.loadTask(HAL_HTTP_TASK)
    end
    if not hbusHttpServerConnect then
      log.notice("starting HBUS over HTTP server task")
      hbusHttpServerConnect = offlineSetup.loadHbusServer()
    end
    if not ltcpServerConnector then
      log.notice("starting LTCP Server task")
      ltcpServerConnector = system.loadTask("tasks/connectserver/transport/ltcpserverconnector.lua")
    end

    if event.label ~= "lo" then
      if not melodiousOff() then
        timeSync.start()
        timeSync.startTimezoneWatch()
      end
      maybeStartCloudTasks()
      system.broadcastMessageExceptMeNoWarning(MSG_NETSERVICE_NEW_ADDRESS, {
        label = event.label,
        ipaddr = event.address
      })
    end
  elseif event.msgtype == "deladdr" then
    log.notice(event.label .. ":deladdr", event.address)
    if event.label ~= "lo" then
      if addrByLabel[event.label] == event.address then
        addrByLabel[event.label] = nil
      end
      session.setIp(nil)
      pcall(lanAdvertSync)
      local usageLog = codexUsageLog()
      logWifiEvent("disconnect wifi", usageLog.getUniqueId("wifi"))
    end
  end
end

-- The stock loop below hands handleEvent one IPv4 event per batch. The
-- address cache takes every one, so a batch with Wi-Fi's event first and the
-- cable's after can't leave the cable's old address advertised.
local function noteAddrEvents(events)
  local changed = false
  for _, e in ipairs(events) do
    if e.family == "inet" and e.label and e.label ~= "lo" and e.label ~= "br-lan" and e.address then
      if e.msgtype == "newaddr" and addrByLabel[e.label] ~= e.address then
        addrByLabel[e.label] = e.address
        changed = true
      elseif e.msgtype == "deladdr" and addrByLabel[e.label] == e.address then
        addrByLabel[e.label] = nil
        changed = true
      end
    end
  end
  if changed then
    pcall(lanAdvertSync)
  end
end

if not melodiousOff() then
  local function runStartupStep(label, fn)
    local ok, err = pcall(fn)
    if not ok then
      log.notice(label, tostring(err))
    end
  end
  -- pcall'd: the wrap is an optimisation, and an error here kills this task
  -- before it starts the network services (#362).
  runStartupStep("codex broadcast wrap failed:", installBroadcastEventWrap)
  installProvisionLogging()
  -- Blank-hub boot fixes (#172): normalize a string remoteId before
  -- hbushttpserverconnector loads below (either branch), and seed a
  -- minimal AutomationConfig before automation discover can block on it.
  -- pcall'd: a failure here must never stop connectserver from booting.
  runStartupStep("codex remoteId normalization failed:", offlineSetup.normalizeRemoteId)
  runStartupStep("codex AutomationConfig seed failed:", offlineSetup.ensureMinimalAutomationConfig)
  runStartupStep("codex hub doctor account repair failed:", offlineSetup.repairAccountId)
  runStartupStep("codex hub setup mode repair failed:", offlineSetup.repairMode2Preferences)
  runStartupStep("codex hub doctor session repair failed:", offlineSetup.repairSetupSession)
  runStartupStep("codex offline setup seed failed:", offlineSetup.ensureMinimalOfflineSetup)
  installCloudHttpGuard()
  -- pcall'd like the wraps above: a failure here must never stop
  -- connectserver from booting (#362).
  runStartupStep("codex cloud DNS guard failed:", installCloudDnsGuard)
  runStartupStep("codex cloud async HTTP guard failed:", installCloudAsyncHttpGuard)
  runStartupStep("codex offline internet check failed:", installOfflineInternetCheck)
  runStartupStep("codex offline discovery guard failed:", installOfflineDiscoveryGuard)
  runStartupStep("codex HAL timeout guard failed:", offlineSetup.installHalTimeoutGuard)
  installOfflineApiGuards()
  installActivityRestrictions()
  installNetworkAttributeOverride()
  startLanAdvertise()
else
  log.notice("codex melodious off: skipping offline guards, activity restrictions and LAN advertise")
end

if mfgData.hasNetwork == true then
  while not system.isMessageRegistered("config_unload") or not system.isMessageRegistered("get_setup_account") do
    system.yield()
  end
  local netlink = system.netlinkOpen()
  while true do
    system.yieldSocketRecv(netlink)
    local events = netlink:receive()
    if events then
      local processEvent = false
      local newEvent
      for i, event in ipairs(events) do
        log.notice("netlink event", i, event)
        if event.msgtype == "newaddr" then
          newEvent = event
        end
        if event.family == "inet" and event.label ~= "lo" then
          handleEvent(event)
          processEvent = true
          break
        end
      end
      if newEvent and not processEvent then
        handleEvent(newEvent)
      end
      pcall(noteAddrEvents, events)
    end
  end
  netlink:close()
else
  log.notice("starting HAL task")
  halConnect = system.loadTask(HAL_HTTP_TASK)
  log.notice("starting HBUS over HTTP server task")
  hbusHttpServerConnect = offlineSetup.loadHbusServer()
  log.notice("starting LTCP Server task")
  ltcpServerConnector = system.loadTask("tasks/connectserver/transport/ltcpserverconnector.lua")
end
