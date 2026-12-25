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
  DNS_TIMEOUT_SECONDS = 1,
  NTP_TIMEOUT_SECONDS = 2,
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
  "logi%.com$",
  "loggly%.com$",
  "sightspeed%.com$",
  "d1tk8oqnnsddt5%.cloudfront%.net$",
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

-- Refuse cloud HTTPS before opening a socket: stock TLS can die with
-- "bad argument #1" and kill the task, whereas DNS failure returns cleanly.
-- Patch the shared socket.http table to cover discovery, TimeManager, crashlog
-- and every other stock caller.
local function isCloudHost(url)
  local host = type(url) == "string" and string.match(url, "^%a+://([^/:]+)")
  return isCloudHostName(host)
end

-- Answer TimeServer/zone and /current locally: engine schedules and remote
-- digests need the zone and clock-set with the cloud blocked. TIMEZONE_CONF
-- holds the web UI's IANA name then POSIX rule; hub libc stays UTC as stock
-- schedule code assumes.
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

function timeSync.updateDigestTimezone(conf)
  local digest = require("tasks.harmonywebservices.core.statedigest"):instance()
  local _, offset = tzStateAt(parsePosixTz(conf.posix), os.time())
  if type(digest) == "table" and
      (digest.tz ~= conf.posix or digest.tzOffset ~= offset) then
    digest.tz = conf.posix
    digest.tzOffset = offset
    digest.stateVersion = (tonumber(digest.stateVersion) or 0) + 1
    if type(digest.saveStateDigest) == "function" then
      pcall(function()
        digest:saveStateDigest()
      end)
    end
  end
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

-- The HTTP guard only sees URLs; a bare dns.toip/resolveip of a Logitech
-- host parks the caller up to 60 s. Patching the shared socket.dns table
-- refuses cloud-name lookups before they queue, with the HTTP guard's
-- failure. isInternetAvailable() is handled by installOfflineInternetCheck().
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

-- asyncRequest uses the raw socket.http it captured at load, bypassing the
-- guard above. Refuse cloud hosts here too, failing from a task so onFail
-- still runs asynchronously.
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

-- Stock broadcastEvent let a dying websocket freeze the engine for 60 s. Use
-- fire-and-forget broadcastMessageNoWarning (same message/payload; directResponse
-- unchanged); firmware 4.11.6 lacks it and keeps stock behaviour.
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

-- session.getIp supplies the SSDP LOCATION and other stock hub addresses.
-- Stock uses the last netlink "newaddr" and clears it on any "deladdr". While
-- USB Ethernet carries local traffic, use its address and join the SSDP group
-- from our socket too: stock joins only its boot interface, and common/config.lua
-- keeps ath0's address, so Wi-Fi off made the hub undiscoverable and moved
-- Home Assistant and other callbacks to a stale Wi-Fi address. Joining from
-- our socket also feeds the responder's socket (IP_MULTICAST_ALL is on).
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
  local cached = addrByLabel[dev]
  if cached ~= nil then
    return cached or nil
  end
  -- An address no netlink event has reported since this script started.
  local p = io.popen("ifconfig " .. dev .. " 2>/dev/null")
  if not p then
    addrByLabel[dev] = false
    return nil
  end
  local out = p:read("*a") or ""
  p:close()
  -- Kept until a netlink event for it says otherwise: no fork every pass.
  -- A failed lookup (for example ath0 absent on a hub with no Wi-Fi) is
  -- cached too; otherwise the 5 s advertise task forks ifconfig forever and
  -- each failed run writes a crash log to /cache.
  local addr = string.match(out, "inet addr:(%d+%.%d+%.%d+%.%d+)")
  addrByLabel[dev] = addr or false
  return addr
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
  udp:settimeout(timeSync.NTP_TIMEOUT_SECONDS)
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

-- When no default route covers this NTP server, open a host route through
-- the saved gateway for the length of one query.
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

-- Resolve IPv4 names with short-timeout UDP. Stock socket.dns.toip vforks and
-- waits for luaworksdns, holding the engine and watchdog for seconds under load.
-- socket.udp yields to the scheduler and bounds each attempt to DNS_TIMEOUT_SECONDS.
function timeSync.dnsBuildQuery(host, id)
  local labels = {}
  local start = 1
  while true do
    local dot = string.find(host, ".", start, true)
    local label
    if dot then
      label = string.sub(host, start, dot - 1)
      start = dot + 1
    else
      label = string.sub(host, start)
    end
    if label == "" or #label > 63 then
      return nil
    end
    labels[#labels + 1] = string.char(#label) .. label
    if not dot then
      break
    end
  end
  if #labels == 0 or #host > 253 then
    return nil
  end
  return string.char(math.floor(id / 256), id % 256, 1, 0, 0, 1, 0, 0, 0, 0, 0, 0) ..
    table.concat(labels) .. string.char(0, 0, 1, 0, 1)
end

function timeSync.dnsSkipName(msg, pos)
  local n = #msg
  local steps = 0
  while pos <= n do
    local b = string.byte(msg, pos)
    if b == 0 then
      return pos + 1
    end
    if b >= 192 then
      if pos + 1 > n then
        return nil
      end
      return pos + 2
    end
    if b >= 64 then
      return nil
    end
    pos = pos + b + 1
    steps = steps + 1
    if steps > 128 then
      return nil
    end
  end
  return nil
end

function timeSync.dnsQuery(server, host, id)
  local packet = timeSync.dnsBuildQuery(host, id)
  if not packet then
    return nil, "invalid name"
  end
  local udp = socket.udp()
  if not udp then
    return nil, "no udp socket"
  end
  udp:settimeout(timeSync.DNS_TIMEOUT_SECONDS)
  local ok, err = udp:setpeername(server, 53)
  if not ok then
    udp:close()
    return nil, err
  end
  udp:send(packet)
  local reply, replyErr = udp:receive()
  udp:close()
  if not reply then
    return nil, replyErr or "no reply"
  end
  if #reply < 12 then
    return nil, "short reply"
  end
  local rid = string.byte(reply, 1) * 256 + string.byte(reply, 2)
  if rid ~= id then
    return nil, "bad reply"
  end
  local rcode = string.byte(reply, 4) % 16
  if rcode == 3 then
    return nil, "host not found"
  elseif rcode == 5 then
    return nil, "connection refused"
  elseif rcode == 2 then
    return nil, "server failure"
  elseif rcode ~= 0 then
    return nil, "dns error " .. tostring(rcode)
  end
  local qd = string.byte(reply, 5) * 256 + string.byte(reply, 6)
  local an = string.byte(reply, 7) * 256 + string.byte(reply, 8)
  local pos = 13
  for _ = 1, qd do
    pos = timeSync.dnsSkipName(reply, pos)
    if not pos then
      return nil, "bad reply"
    end
    pos = pos + 4
  end
  for _ = 1, an do
    pos = timeSync.dnsSkipName(reply, pos)
    if not pos or pos + 9 > #reply then
      return nil, "bad reply"
    end
    local rtype = string.byte(reply, pos) * 256 + string.byte(reply, pos + 1)
    local rclass = string.byte(reply, pos + 2) * 256 + string.byte(reply, pos + 3)
    local rdlen = string.byte(reply, pos + 8) * 256 + string.byte(reply, pos + 9)
    pos = pos + 10
    if pos + rdlen - 1 > #reply then
      return nil, "bad reply"
    end
    if rtype == 1 and rclass == 1 and rdlen == 4 then
      return string.format("%d.%d.%d.%d", string.byte(reply, pos),
        string.byte(reply, pos + 1), string.byte(reply, pos + 2), string.byte(reply, pos + 3))
    end
    pos = pos + rdlen
  end
  return nil, "host not found"
end

function timeSync.resolveIpv4(host)
  if timeSync.isIpv4(host) then
    return host
  end
  local servers = timeSync.wording.resolvers()
  if #servers == 0 then
    return nil, "no dns server"
  end
  local haveDefault = timeSync.hasDefaultRoute()
  local reachable = false
  local lastErr
  local id = math.random(0, 65535)
  for _, server in ipairs(servers) do
    if haveDefault or timeSync.hasRouteTo(server) then
      reachable = true
      id = (id % 65535) + 1
      local ip, err = timeSync.dnsQuery(server, host, id)
      if ip then
        return ip
      end
      lastErr = err
    end
  end
  if not reachable then
    return nil, "no route"
  end
  return nil, lastErr or "timeout"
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
    return "no answer within " .. tostring(timeSync.NTP_TIMEOUT_SECONDS) .. " s (timeout)"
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
      ip, dnsErr = timeSync.resolveIpv4(server)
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
            timeSync.updateDigestTimezone(conf)
            log.notice("codex timezone applied:", conf.zone, conf.posix)
          end)
        end
      end
    end
  end)
end

-- Stock crashlog deletes files over its 20-file cap in one non-yielding pass
-- (139 files held the watchdog for 12 s). Keep /cache within that cap ourselves,
-- one delete per tick, oldest stock crashlog-*.json only, so its pass is empty;
-- everything else in /cache is left alone.
function timeSync.trimCrashlogs()
  local okLfs, lfs = pcall(require, "lfs")
  if not okLfs or type(lfs) ~= "table" or type(lfs.dir) ~= "function" then
    return
  end
  local dir = "/cache"
  local okDir, iter, state, first = pcall(lfs.dir, dir)
  if not okDir or type(iter) ~= "function" then
    return
  end
  local files = {}
  for name in iter, state, first do
    if type(name) == "string" and string.find(name, "crashlog%-") then
      local okAttr, attr = pcall(lfs.attributes, dir .. "/" .. name)
      if okAttr and type(attr) == "table" and attr.mode == "file" then
        files[#files + 1] = {name = name, mod = tonumber(attr.modification) or 0}
      end
    end
  end
  if #files <= 20 then
    return
  end
  table.sort(files, function(a, b)
    if a.mod == b.mod then
      return a.name < b.name
    end
    return a.mod < b.mod
  end)
  local removed = 0
  for i = 1, #files - 20 do
    if os.remove(dir .. "/" .. files[i].name) then
      removed = removed + 1
    end
    if type(system.tiggleWatchDog) == "function" then
      pcall(system.tiggleWatchDog)
    end
    if type(system.sleep) == "function" then
      system.sleep(100)
    end
  end
  if removed > 0 then
    log.notice("codex trimmed", removed, "old crash logs")
  end
end

function timeSync.startCrashlogTrim()
  if timeSync.trimTask and system.taskStatus(timeSync.trimTask) ~= "dead" then
    return
  end
  timeSync.trimTask = system.addTask("codex crashlog trim", function()
    local ok, err = pcall(timeSync.trimCrashlogs)
    if not ok then
      log.notice("codex crashlog trim failed:", tostring(err))
    end
  end)
end

function timeSync.start()
  if timeSync.task and system.taskStatus(timeSync.task) ~= "dead" then
    return
  end
  timeSync.startCrashlogTrim()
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

-- Touch aborts sync (553) unless CD_<device> answers 200/304, then retries
-- forever. Hub-made devices have no file, so serve stock's empty-services
-- record with an id and etag determined only by the device.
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

-- A screen remote with favourites asks for content://1.0/service/<id>, and a
-- 404 aborts its sync into a 25%-58% loop (#300). Without a CS_<id> file,
-- answer with stock's record for a provider with no lineup; id and etag
-- depend only on the service, so repeated syncs see the same record.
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

-- Ultimate stalls at 58% when ContentUser answers 404 (#180). Offline hubs
-- lack the file, so serve stock's empty record with id/profile from Context's
-- household; a stored ContentUser file remains untouched above.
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

-- Serve remote backgrounds, icons and logos from the hub's resource store
-- (docs/REMOTE_IMAGES.md). Like stock, the body has no resource and the raw
-- PNG bytes are createResponse's sixth argument; without them the remote
-- never fetches the picture. Missing images stay blocked.
-- Remotes pull at about 7 KB/s and re-download on each sync (#463). Read in
-- chunks with a watchdog tickle and yield so serving cannot starve the 15 s
-- watchdog; refuse pictures over 64 KiB (about 9 s at that speed).
local REMOTE_IMAGE_MAX_BYTES = 64 * 1024
local REMOTE_IMAGE_READ_CHUNK = 8 * 1024

local function remoteImageKeepAlive()
  if type(system) == "table" then
    if type(system.tiggleWatchDog) == "function" then
      pcall(system.tiggleWatchDog)
    end
    -- The task sandbox has no coroutine global; testing coroutine.running()
    -- would raise and kill the picture task. Use system.yield() directly.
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

-- Ultimate skins 100/102/105/108 need offline SUS and firmware no-update answers;
-- otherwise a never-activated Ultimate loops on 506 (#219). Touch 99 and
-- Elite/950 111/112 keep the bare-304 + stock-fallback path.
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

-- Per-remote Settings (v1): keyed by codexRfid with codexSlot as the second
-- part of the identity stamped by hal_remotes (libhal_hbus_hlapi). Stored
-- under /data/codex/per-remote/<rfid>/settings.json (~1.5 KB raw worst case,
-- no persistent RAM). Falls back to shared Settings when identity is absent
-- or the record is missing/corrupt. Later phases (ContentUser/CD_ favourites,
-- AutomationConfig HA screens) can branch on identity(params) the same way.
local perRemoteSettings = {
  OWN_SETTINGS = {
    TwelveHourClock = 3,
    ScreenBrightness = 4,
    ScreenTimeout = 5,
    ScreenLockFlag = 11,
    EditLock = 12,
    KeyBrightness = 13,
    AccelFlag = 16,
    TimeZoneFlag = 17,
  },
  OWN_NAMES = {
    "AccelFlag", "EditLock", "KeyBrightness", "ScreenBrightness",
    "ScreenLockFlag", "ScreenTimeout", "TimeZoneFlag", "TwelveHourClock",
  },
  FILE = "settings.json",
  MAX_BYTES = 4096,
}

function perRemoteSettings.identity(params)
  if type(params) ~= "table" then return nil end
  local rfid, slot = params.codexRfid, params.codexSlot
  if type(rfid) ~= "number" or rfid < 1 or rfid > 4294967295 or rfid ~= math.floor(rfid) then
    return nil
  end
  if type(slot) ~= "number" or slot < 1 or slot > 6 or slot ~= math.floor(slot) then
    return nil
  end
  return { rfid = string.format("%.0f", rfid), rfidNum = rfid, slot = slot }
end

function perRemoteSettings.folder(rfid)
  return "codex/per-remote/" .. rfid
end

function perRemoteSettings.usableValue(name, value)
  if type(value) ~= "string" or value == "" or #value > 64 or string.find(value, "%c") then
    return nil
  end
  if name == "TwelveHourClock" and value ~= "true" and value ~= "false" then
    return nil
  end
  return value
end

function perRemoteSettings.usableImageList(list)
  if type(list) ~= "table" then return nil end
  local n = #list
  for k, v in pairs(list) do
    if type(k) ~= "number" or k < 1 or k > n or k ~= math.floor(k) then return nil end
    if type(v) ~= "string" or v == "" or #v > 128 or string.find(v, "%c") then return nil end
  end
  return list
end

function perRemoteSettings.entryIn(settings, name)
  if type(settings) ~= "table" or type(settings.Settings) ~= "table" then
    return nil
  end
  local wantId = perRemoteSettings.OWN_SETTINGS[name]
  for _, entry in ipairs(settings.Settings) do
    if type(entry) == "table" and entry.Name == name and
        (wantId == nil or entry.SettingId == nil or tonumber(entry.SettingId) == wantId) then
      return entry
    end
  end
  return nil
end

function perRemoteSettings.load(rfid)
  if type(system.loadDataFile) ~= "function" then return nil end
  local ok, text = pcall(system.loadDataFile, perRemoteSettings.FILE, perRemoteSettings.folder(rfid))
  if not ok or type(text) ~= "string" or text == "" or #text > perRemoteSettings.MAX_BYTES then
    return nil
  end
  local dok, doc = pcall(json.decode, text)
  if not dok or type(doc) ~= "table" or doc == json.null or doc.version ~= 1 then
    return nil
  end
  local values = {}
  if type(doc.values) == "table" then
    for name in pairs(perRemoteSettings.OWN_SETTINGS) do
      local v = perRemoteSettings.usableValue(name, doc.values[name])
      if v ~= nil then values[name] = v end
    end
  end
  local rev = doc.rev
  if type(rev) ~= "number" or rev < 0 or rev ~= math.floor(rev) then rev = 0 end
  local slot = doc.slot
  if type(slot) ~= "number" or slot < 1 or slot > 6 or slot ~= math.floor(slot) then slot = nil end
  return {
    rfid = tonumber(rfid),
    slot = slot,
    version = 1,
    rev = rev,
    values = values,
    backgroundImage = perRemoteSettings.usableImageList(doc.backgroundImage),
    userImages = perRemoteSettings.usableImageList(doc.userImages),
  }
end

function perRemoteSettings.save(rfid, doc)
  if type(system.saveDataFile) ~= "function" then return nil, "saveDataFile unavailable" end
  local out = {
    rfid = doc.rfid,
    slot = doc.slot,
    version = 1,
    rev = doc.rev or 0,
    backgroundImage = doc.backgroundImage,
    userImages = doc.userImages,
  }
  if type(doc.values) == "table" and next(doc.values) ~= nil then
    out.values = doc.values
  end
  local okEnc, encoded = pcall(json.encode, out)
  if not okEnc or type(encoded) ~= "string" then
    return nil, "encode failed"
  end
  if #encoded > perRemoteSettings.MAX_BYTES then
    return nil, "per-remote settings exceed size cap"
  end
  local ok, saved, err = pcall(system.saveDataFile, perRemoteSettings.FILE, encoded, perRemoteSettings.folder(rfid))
  if not ok then return nil, tostring(saved) end
  if not saved then return nil, tostring(err) end
  return true
end

function perRemoteSettings.hash(doc)
  local parts = { "v1" }
  local values = type(doc.values) == "table" and doc.values or {}
  for _, name in ipairs(perRemoteSettings.OWN_NAMES) do
    if values[name] ~= nil then
      parts[#parts + 1] = name .. "=" .. values[name]
    end
  end
  if type(doc.backgroundImage) == "table" then
    parts[#parts + 1] = "bg=" .. table.concat(doc.backgroundImage, ",")
  end
  if type(doc.userImages) == "table" then
    parts[#parts + 1] = "ui=" .. table.concat(doc.userImages, ",")
  end
  local s = table.concat(parts, "\n")
  local h = 2166136261
  for i = 1, #s do
    h = (h * 131 + string.byte(s, i)) % 4294967296
  end
  return h
end

function perRemoteSettings.tags(baseEtag, baseHetag, id, doc)
  if not doc then return baseEtag, baseHetag end
  local hasOverride = doc.backgroundImage ~= nil or doc.userImages ~= nil or
    (type(doc.values) == "table" and next(doc.values) ~= nil)
  if not hasOverride then return baseEtag, baseHetag end
  local suffix = "r" .. id.rfid .. "-" .. string.format("%08x", perRemoteSettings.hash(doc))
  local inner = tostring(baseEtag or ""):gsub('^"', ""):gsub('"$', "")
  if inner == "" then inner = "local" end
  return '"' .. inner .. "-" .. suffix .. '"', tostring(baseHetag or "0") .. "-" .. suffix
end

function perRemoteSettings.tagsFor(baseEtag, baseHetag, id)
  return perRemoteSettings.tags(baseEtag, baseHetag, id, perRemoteSettings.load(id.rfid))
end

function perRemoteSettings.merge(base, doc)
  if not doc or type(base) ~= "table" or type(base.Settings) ~= "table" then
    return base
  end
  local out = {}
  for k, v in pairs(base) do out[k] = v end
  local list, byName = {}, {}
  for i, entry in ipairs(base.Settings) do
    list[i] = entry
    if type(entry) == "table" and type(entry.Name) == "string" then
      byName[entry.Name] = i
    end
  end
  out.Settings = list
  local function setEntry(name, newValues, settingId)
    local idx = byName[name]
    if idx then
      local copy = {}
      for k, v in pairs(list[idx]) do copy[k] = v end
      copy.Values = newValues
      list[idx] = copy
    elseif settingId then
      list[#list + 1] = {
        SettingId = settingId,
        MaxCount = 1,
        MinCount = 0,
        Values = newValues,
        Name = name,
        DefaultValue = json.null,
      }
      byName[name] = #list
    end
  end
  for _, name in ipairs(perRemoteSettings.OWN_NAMES) do
    local v = doc.values and perRemoteSettings.usableValue(name, doc.values[name])
    if v ~= nil then
      setEntry(name, { v }, perRemoteSettings.OWN_SETTINGS[name])
    end
  end
  if doc.backgroundImage ~= nil and byName.BackgroundImage then
    setEntry("BackgroundImage", doc.backgroundImage)
  end
  if doc.userImages ~= nil and byName.UserImages then
    setEntry("UserImages", doc.userImages)
  end
  return out
end

function perRemoteSettings.serve(resource, etag, hetag, params)
  local id = perRemoteSettings.identity(params)
  if not id then return resource, etag, hetag end
  local doc = perRemoteSettings.load(id.rfid)
  if not doc then return resource, etag, hetag end
  local mEtag, mHetag = perRemoteSettings.tags(etag, hetag, id, doc)
  return perRemoteSettings.merge(resource, doc), mEtag, mHetag
end

-- A sus check carries the remote's own skin while it is awake. The stored
-- skin is written once at pairing (hal rf.skinid) and only re-read from the
-- radio (rf.info), so a missed write misnames the remote forever. Only when
-- exactly one paired screen remote exists in total and its stored skin is
-- empty or disagrees with the fresh one, write it back once per connection
-- and log the correction. Matching records are never rewritten; with two or
-- more screen remotes the sender cannot be told apart, so nothing is written.
-- Only the hub radio is touched; the remote is never woken or asked anything.
local skinRefreshPeers = {}
local function refreshPairedSkin(freshSkin, params)
  local known = {
    ["99"] = true, ["100"] = true, ["102"] = true, ["105"] = true,
    ["108"] = true, ["111"] = true, ["112"] = true,
  }
  if not known[freshSkin] then return end
  local peer = fwCheckPeerKey(params)
  if skinRefreshPeers[peer] then return end
  skinRefreshPeers[peer] = true
  local okInfo, info = pcall(function() return hbus:command("rf.info") end)
  if not okInfo or type(info) ~= "table" or tonumber(info.code) ~= 200 or
      type(info.data) ~= "table" or type(info.data.Devices) ~= "table" then
    return
  end
  local target, screenCount = nil, 0
  for _, dev in ipairs(info.data.Devices) do
    if type(dev) == "table" and tostring(dev.EquadID) == "16417" and
        (tonumber(dev.DeviceIndex) or 0) > 0 then
      screenCount = screenCount + 1
      target = dev
    end
  end
  if screenCount ~= 1 then return end
  local stored = (type(target.SkinId) == "string" or type(target.SkinId) == "number") and tostring(target.SkinId) or ""
  if stored == freshSkin then return end
  local slot, rfid = tonumber(target.DeviceIndex), tonumber(target.RFID)
  if not slot or not rfid or rfid == 0 then return end
  local okWrite, reply = pcall(function()
    return hbus:command("rf.skinid", { RFID = rfid, skinid = freshSkin })
  end)
  if okWrite and type(reply) == "table" and tonumber(reply.code) == 200 then
    log.notice(string.format("codex skin refresh: slot %d skin corrected %q -> %q",
      slot, stored, freshSkin))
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
    -- InstallerInfo is pulled every sync; non-200 means "nothing here". Answer
    -- 304 with nothing to give so sync continues instead of retrying 404 (#300).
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
  local hetag = resMgr.getHubEtag(resourceName)
  if resourceName == "Settings" then
    resource, etag, hetag = perRemoteSettings.serve(resource, etag, hetag, params)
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
    hetag = hetag,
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

-- The remote PUTs whole Settings to save its choices (#446/#473). Keep those
-- or sync re-serves old values; discard the rest so stale snapshots cannot
-- clobber hub-owned UserImages/BackgroundImage/IsWiFiEnabled. Settings is
-- shared by all screen remotes. No offline queue (its drain would abort the
-- next sync) or save during one (saveResource uses its tmp folder). Return
-- the new etag and hetag when a stored choice changed.
local function keepRemoteOwnSettings(params)
  local ownSettings = perRemoteSettings.OWN_SETTINGS
  local function ownEntry(settings, name)
    return perRemoteSettings.entryIn(settings, name)
  end
  -- The one value a put may set this entry to, or nil when the put holds
  -- nothing usable for it.
  local function usableValue(name, entry)
    if not entry or type(entry.Values) ~= "table" or #entry.Values ~= 1 then
      return nil
    end
    return perRemoteSettings.usableValue(name, entry.Values[1])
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
  local id = perRemoteSettings.identity(params)
  if id then
    local doc = perRemoteSettings.load(id.rfid)
    local effective = doc and perRemoteSettings.merge(current, doc) or current
    local nextValues = {}
    if doc and type(doc.values) == "table" then
      for k, v in pairs(doc.values) do nextValues[k] = v end
    end
    local changed = {}
    for name in pairs(ownSettings) do
      local value = usableValue(name, ownEntry(body, name))
      local curVal = usableValue(name, ownEntry(effective, name))
      if value ~= nil then
        if curVal ~= value then
          nextValues[name] = value
          changed[#changed + 1] = name
        elseif doc == nil and nextValues[name] == nil then
          nextValues[name] = value
        end
      elseif doc == nil and curVal ~= nil and nextValues[name] == nil then
        -- Migrate inherited shared values into this remote's first record.
        nextValues[name] = curVal
      end
    end
    if #changed == 0 then
      return nil
    end
    local nextDoc = {
      rfid = id.rfidNum,
      slot = id.slot,
      version = 1,
      rev = (doc and doc.rev or 0) + 1,
      values = nextValues,
      backgroundImage = doc and doc.backgroundImage,
      userImages = doc and doc.userImages,
    }
    local ok, detail = perRemoteSettings.save(id.rfid, nextDoc)
    if not ok then
      log.notice("codex could not keep per-remote settings:", id.rfid, tostring(detail))
      return nil
    end
    table.sort(changed)
    log.notice("codex kept per-remote settings", id.rfid, table.concat(changed, ", "))
    return perRemoteSettings.tags(resMgr.getEtag("Settings"), resMgr.getHubEtag("Settings"), id, nextDoc)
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

-- A string remoteId fails stock's numeric compare, causing WebSocket 401 (#172).
-- Rewrite it as a number before that task loads; leave other values alone.
-- Keep offline setup helpers on one table to stay below Lua 5.1's local limit.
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

-- Missing AutomationConfig wedges stock automation and blank-hub startup (#172).
-- Seed exact JSON before discover (empty collections {}, not json.encode's []);
-- never replace existing records; local mode only and never during a sync.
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

-- #278: rooted mode-2 "Extender" hubs missed mode-3 offline seeding, so remotes
-- paired but never synced. With the blocker, back up preferences, set numeric
-- mode 3 through stock's load/merge/save, and restore the copy if anything else
-- changed. Restart once because other tasks read the mode only at start.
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

-- Hub doctor: boot-time provisioning repairs shared with remote_diag.c, so
-- the check and boot cannot disagree (rules: docs/REMOTE_SETUP_STATES.md).
-- Each rule backs up and logs what it changes, never removes an account,
-- remote or config, and runs only with the cloud blocker on. Seeding stays in
-- ensureMinimalOfflineSetup, which only adds missing records.
offlineSetup.DOCTOR_LOG = "/data/codex/hub-doctor.log"

-- Cap doctor restarts at one repair an hour; an undone repair otherwise
-- reboots every 15 s forever. Persist one JSON line (rule/time/uptime/skips)
-- and read it back; if that fails (for example full flash), fail closed and
-- do not reboot. See docs/REMOTE_SETUP_STATES.md.
offlineSetup.DOCTOR_REBOOT_FILE = "/data/codex/hub-doctor-reboot"
offlineSetup.DOCTOR_REBOOT_FILE_NAME = "hub-doctor-reboot"
offlineSetup.DOCTOR_REBOOT_FOLDER = "codex"
offlineSetup.DOCTOR_REBOOT_CAP_SECONDS = 3600
offlineSetup.DOCTOR_REBOOT_VALID_EPOCH_MIN = 1700000000
offlineSetup.DOCTOR_REBOOT_UNSET_UPTIME_MAX = 600
offlineSetup.DOCTOR_REBOOT_MAX_SKIPS = 5

function offlineSetup.doctorNowEpoch()
  local ok, now = pcall(os.time)
  if ok and type(now) == "number" then
    return now
  end
  return 0
end

function offlineSetup.readBootUptime()
  if not io or type(io.open) ~= "function" then
    return nil
  end
  local f = io.open("/proc/uptime", "r")
  if not f then
    return nil
  end
  local okRead, text = pcall(f.read, f, "*a")
  pcall(f.close, f)
  if not okRead or type(text) ~= "string" then
    return nil
  end
  local secs = text:match("^(%d+)")
  return secs and tonumber(secs) or nil
end

function offlineSetup.readDoctorReboot()
  if type(system.fileExists) ~= "function" then
    return nil, "unreadable"
  end
  local okExists, exists = pcall(system.fileExists,
    offlineSetup.DOCTOR_REBOOT_FILE_NAME, offlineSetup.DOCTOR_REBOOT_FOLDER)
  if not okExists then
    return nil, "unreadable"
  end
  if not exists then
    return nil, "absent"
  end
  local okLoad, raw = pcall(system.loadDataFile,
    offlineSetup.DOCTOR_REBOOT_FILE_NAME, offlineSetup.DOCTOR_REBOOT_FOLDER)
  if not okLoad or type(raw) ~= "string" or raw == "" then
    return nil, "unreadable"
  end
  local okDecode, data = pcall(json.decode, raw)
  if not okDecode or type(data) ~= "table" then
    return nil, "unreadable"
  end
  local rule = data.rule
  local lastTime = tonumber(data.time)
  local lastUptime = tonumber(data.uptime)
  if type(rule) ~= "string" or not rule:match("^[%w_%-]+$") or #rule > 15
      or lastTime == nil or lastUptime == nil then
    return nil, "unreadable"
  end
  local skips = tonumber(data.skips) or 0
  if skips < 0 or skips ~= math.floor(skips) then
    skips = 0
  end
  return {rule = rule, time = lastTime, uptime = lastUptime, skips = skips}, "ok"
end

function offlineSetup.writeDoctorReboot(rule, now, uptime, skips)
  local okEncode, text = pcall(json.encode, {
    rule = tostring(rule or "setup"),
    time = math.floor(tonumber(now) or 0),
    uptime = math.floor(tonumber(uptime) or -1),
    skips = math.floor(tonumber(skips) or 0),
  })
  if not okEncode or type(text) ~= "string" then
    return false
  end
  text = text .. "\n"
  local okSave, saved = pcall(system.saveDataFile,
    offlineSetup.DOCTOR_REBOOT_FILE_NAME, text, offlineSetup.DOCTOR_REBOOT_FOLDER)
  if not okSave or saved == false then
    return false
  end
  local okLoad, raw = pcall(system.loadDataFile,
    offlineSetup.DOCTOR_REBOOT_FILE_NAME, offlineSetup.DOCTOR_REBOOT_FOLDER)
  return okLoad and raw == text
end

-- True while the doctor restart cap holds. Before NTP, uptime under ten minutes
-- with an unset clock counts as just now; count skipped boots so an unset clock
-- neither loops nor blocks forever. Anchor the record when the clock becomes
-- valid so the hour still expires.
function offlineSetup.doctorRebootCapped()
  if offlineSetup.restartQueued then
    return false
  end
  local record, status = offlineSetup.readDoctorReboot()
  if status == "absent" then
    return false
  end
  if status ~= "ok" then
    return true
  end
  local now = offlineSetup.doctorNowEpoch()
  local nowValid = now >= offlineSetup.DOCTOR_REBOOT_VALID_EPOCH_MIN
  local lastValid = record.time >= offlineSetup.DOCTOR_REBOOT_VALID_EPOCH_MIN
  if nowValid and lastValid then
    local age = now - record.time
    if age >= 0 then
      return age < offlineSetup.DOCTOR_REBOOT_CAP_SECONDS
    end
  end
  if record.uptime < offlineSetup.DOCTOR_REBOOT_UNSET_UPTIME_MAX then
    if not lastValid and nowValid then
      offlineSetup.writeDoctorReboot(record.rule, now, record.uptime, record.skips)
      return true
    end
    if record.skips >= offlineSetup.DOCTOR_REBOOT_MAX_SKIPS then
      return false
    end
    offlineSetup.writeDoctorReboot(record.rule, record.time, record.uptime, record.skips + 1)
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
    ") and it didn't stick; repairs that need a restart are skipped for up to an hour")
end

-- Cap the flash log at 16 KB (#575): failed repairs must not add a note every
-- boot. Past the cap, drop old notes so the diagnostic's first 8 KB has the newest.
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
function offlineSetup.doctorRestart(rule)
  if offlineSetup.restartQueued then
    return
  end
  local uptime = offlineSetup.readBootUptime()
  if not offlineSetup.writeDoctorReboot(rule, offlineSetup.doctorNowEpoch(), uptime, 0) then
    offlineSetup.doctorNote("reboot-cap", "could not save the restart record, so the hub did not restart")
    return
  end
  offlineSetup.restartQueued = true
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
  offlineSetup.doctorRestart("account")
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
  offlineSetup.doctorRestart("mode")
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

-- A locally provisioned hub (mode 3) lacks Context, Settings and
-- CapabilityList, so a new screen remote won't sync (#219). Seed absent
-- records only, verify every indexed resource and disk copy, fail closed on
-- unknown sync state, and only then mark isSetupComplete in local mode.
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

-- The remote compares accountId, discoveryServer and numeric mode 3, and shows
-- an account conflict on mismatch (#380). Log only those states, never values:
-- an account id and discovery URI are the hub's credentials.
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

-- #525: a remote stores the hub's versions when handed a digest, so a failed
-- fetch otherwise presents that version and gets 304 forever. Re-offer at most
-- once per real change, and never let our retry's 200 arm another. The global
-- last-handed version covers hal's shared clientId and reconnects; contentVersion
-- moves only for content changes. A resource pull or setup.sync?end consumes
-- the offer; a handout with no config/content movement is consumed at once.
-- See docs/REMOTE_SETUP_STATES.md.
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

-- #163/#306: RAM-only baselines caused a full resync after every restart.
-- Keep on flash the versions last handed out and whether the offer was
-- consumed: a consumed one seeds the baselines after a restart; an
-- outstanding one (#525) or none leaves them empty. Written only on change.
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
          local conf = cloudBlockerEnabled() and readTimezoneConf()
          if conf then
            timeSync.updateDigestTimezone(conf)
          end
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
                -- #525: hal gives every screen remote one clientId. Re-handing
                -- the same version with no config/content movement must not
                -- re-arm the offer; that made the next remote resync for nothing
                -- (measured with two remotes on the hub VM).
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
          elseif cloudBlockerEnabled() and message.source == 3 and type(uri) == "string" then
            local freshSkin = string.match(uri, "^sus://product/(%w+)/")
            if freshSkin then refreshPairedSkin(freshSkin, params) end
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
    else
      local id = perRemoteSettings.identity(params)
      if id then
        etag, hetag = perRemoteSettings.tagsFor(etag, hetag, id)
      end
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

-- Touch Sync asks for time; stock requires internet and otherwise returns 506,
-- leaving its clock unset. Answer from the hub's NTP clock.
-- Touch/Elite/950 keep the stock firmware check (506 offline). Ultimate-family
-- remotes need stock no-update status=0 from both SUS and firmware checks so
-- their callback advances to resync("auto") instead of looping on 506 (#219).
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

-- Stock isInternetAvailable() resolves a Logitech host, so the DNS guard makes
-- it false, trapping LAN plugins (Hue, #415) and skipping SSDP refresh. With
-- the blocker, answer mode-3/default checks from Wi-Fi + gateway, without DNS;
-- use offline_egress_guard.sh's GATEWAY_STATE when hal reports 0.0.0.0.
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

-- Stock populateServiceUrl() would retry svcs.myharmony.com for 11 s against
-- the HTTP guard. Failing at once with stock 506 avoids that and keeps the
-- 506 Touch/Elite/950 expect on setup.firmware?check (#219).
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

-- Stock checkForPackage() retries Logitech's SUS for 22 s against the HTTP
-- guard. Failing at once with stock 506 keeps setup.firmware?check fast on
-- Touch/Elite/950; Ultimate still gets 200 from offlineFirmwareCheck (#219).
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

-- Activity time restrictions (docs/API.md): every caller reaches the shared
-- startActivity module table, so one wrapper refuses a restricted start before
-- state changes; the hbus handler also answers its callers with the refusal.
-- Running activities, help, PowerOff, boot relaunch, and unknown clock/zone
-- always pass. RESTRICTIONS_CONF is read on every start, so edits need no reboot.
-- Times are hub-local, end is exclusive and may be "24:00"; an end before its
-- start runs past midnight and belongs to the start day.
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

-- Stock hbus startactivity answers 200 before the wrapper's refusal, so callers
-- such as codex_hbus have already left. Refuse here first as the answer; pass
-- everything else to the stock handler.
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

-- With the cloud blocker packagemgr never runs, leaving update status at 4
-- and blocking LAN rooting (#377); harmony.log?put answers 203 for 2/4/5.
-- Stock's boot reset needs no cloud, so run that offline half once, with no
-- network call of our own.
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

-- packagemgr's boot check broadcasts init_ssdp, which restores or schedules
-- the SSDP scan. ipmanager routes Roku/Sonos/HEOS only to scanned devices
-- (otherwise 592 "UID is missing plugin prefix"), so with packagemgr blocked
-- send init_ssdp once here; onBootup makes no cloud call.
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
    -- Stock ssdpdiscovery binds every non-lo interface; non-LAN ones log CRASHLOG
    -- every 10 s and cause long watchdog-stalling cleanup. Start only on the LAN.
    if not ssdpDiscovery and event.label ~= "lo" and event.label == lanDev() then
      log.notice("ssdpDiscovery: starting task")
      ssdpDiscovery = system.loadTask("tasks/connectserver/transport/ssdpdiscovery.lua")
    end
    if not halConnect then
      log.notice("starting HAL task")
      halConnect = system.loadTask(HAL_HTTP_TASK)
    end
    if not hbusHttpServerConnect then
      log.notice("starting HBUS over HTTP server task")
      hbusHttpServerConnect = system.loadTask("tasks/connectserver/transport/hbushttpserverconnector.lua")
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
  hbusHttpServerConnect = system.loadTask("tasks/connectserver/transport/hbushttpserverconnector.lua")
  log.notice("starting LTCP Server task")
  ltcpServerConnector = system.loadTask("tasks/connectserver/transport/ltcpserverconnector.lua")
end
