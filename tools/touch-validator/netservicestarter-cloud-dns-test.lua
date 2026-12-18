-- LuaJIT tests for the cloud blocker's DNS, async-HTTP, offline internet check,
-- and offline discovery/software-update guards in
-- payload/scripts/netservicestarter.lua.
--
-- Covers:
--   1. Portable unit tests (always run, including CI where re/ is absent):
--      - installCloudDnsGuard (socket.dns.toip / resolveip)
--      - installCloudAsyncHttpGuard (http.asyncRequest)
--      - installCloudHttpGuard (http.request)
--      - installOfflineInternetCheck (common.isInternetAvailable) under working
--        DNS, dead DNS (simulated 60 s resolver park), Wi-Fi down, gateway down,
--        GATEWAY_STATE fallback, mode-4/dnresolve=0 passthrough, and blocker off
--      - installOfflineDiscoveryGuard (discovery.populateServiceUrl) and
--        installOfflineSoftwareUpdateGuard (softwareupdate.checkForPackage)
--      - Hue getInfo / eventListener wait-loop exit, Roku/Hue/HunterDouglas IP
--        refresh gating, and Touch/Elite/950 (506) vs Ultimate (200)
--        setup.firmware?check semantics (#219).
--   2. Real stock-file integration tests (run whenever re/luaworks/ is present):
--      - Loads the real stock tasks/harmonywebservices/core/common.lua,
--        tasks/automation/plugins/hue.lua,
--        tasks/harmonywebservices/proxy/discovery.lua,
--        tasks/harmonywebservices/proxy/softwareupdate.lua, and
--        tasks/setup/apihandler/firmware.lua.
--      - Drives the real common.lua isInternetAvailable() and the real hue.lua
--        monitor() -> getInfo() -> eventListener() loops with the blocker on
--        under working DNS and under dead DNS.
--      - Drives the real Touch/Elite/950 and Ultimate setup.firmware?check paths
--        with both an empty and a populated discovery cache.
--
-- Run from the repo root:
--   luajit tools/touch-validator/netservicestarter-cloud-dns-test.lua

local scriptDir = debug.getinfo(1, "S").source:match("^@(.*/)") or "./"
local repoRoot = scriptDir .. "../.."

local failures, count = 0, 0
local function check(name, ok, detail)
  count = count + 1
  if ok then
    print("PASS " .. name)
  else
    failures = failures + 1
    print("FAIL " .. name .. (detail and (" (" .. tostring(detail) .. ")") or ""))
  end
end

local function noop() return nil end
local function anything()
  return setmetatable({}, { __index = function() return noop end })
end

-- Minimal JSON encoder/decoder for driving real stock modules in LuaJIT.
local function encodeJson(v)
  local t = type(v)
  if t == "string" then
    return '"' .. v:gsub('[%c"\\]', function(c) return string.format("\\u%04x", c:byte()) end) .. '"'
  end
  if t == "number" or t == "boolean" then return tostring(v) end
  if t ~= "table" then return "null" end
  if #v > 0 then
    local parts = {}
    for i = 1, #v do parts[i] = encodeJson(v[i]) end
    return "[" .. table.concat(parts, ",") .. "]"
  end
  local keys = {}
  for k in pairs(v) do keys[#keys + 1] = k end
  table.sort(keys, function(a, b) return tostring(a) < tostring(b) end)
  local parts = {}
  for _, k in ipairs(keys) do
    parts[#parts + 1] = encodeJson(tostring(k)) .. ":" .. encodeJson(v[k])
  end
  return "{" .. table.concat(parts, ",") .. "}"
end

local function decodeJson(str)
  if type(str) ~= "string" then return nil end
  local pos = 1
  local function skip()
    local _, e = str:find("^[ \t\r\n]*", pos)
    pos = (e or pos - 1) + 1
  end
  local parseVal
  local function parseStr()
    pos = pos + 1
    local out = {}
    while pos <= #str do
      local c = str:sub(pos, pos)
      if c == '"' then pos = pos + 1; return table.concat(out) end
      if c == "\\" then
        pos = pos + 1
        local esc = str:sub(pos, pos)
        if esc == "u" then
          local hex = str:sub(pos + 1, pos + 4)
          out[#out + 1] = string.char(tonumber(hex, 16) % 256)
          pos = pos + 5
        else
          local map = { ['"'] = '"', ['\\'] = '\\', ['/'] = '/', n = '\n', r = '\r', t = '\t' }
          out[#out + 1] = map[esc] or esc
          pos = pos + 1
        end
      else
        out[#out + 1] = c
        pos = pos + 1
      end
    end
    error("unterminated string")
  end
  local function parseArr()
    pos = pos + 1
    local arr = {}
    skip()
    if str:sub(pos, pos) == "]" then pos = pos + 1; return arr end
    while true do
      skip()
      arr[#arr + 1] = parseVal()
      skip()
      local c = str:sub(pos, pos)
      if c == "]" then pos = pos + 1; return arr end
      assert(c == ",", "expected , in array at " .. pos)
      pos = pos + 1
    end
  end
  local function parseObj()
    pos = pos + 1
    local obj = {}
    skip()
    if str:sub(pos, pos) == "}" then pos = pos + 1; return obj end
    while true do
      skip()
      local k = parseStr()
      skip()
      assert(str:sub(pos, pos) == ":", "expected : at " .. pos)
      pos = pos + 1
      skip()
      obj[k] = parseVal()
      skip()
      local c = str:sub(pos, pos)
      if c == "}" then pos = pos + 1; return obj end
      assert(c == ",", "expected , in object at " .. pos)
      pos = pos + 1
    end
  end
  parseVal = function()
    skip()
    local c = str:sub(pos, pos)
    if c == '"' then return parseStr() end
    if c == "[" then return parseArr() end
    if c == "{" then return parseObj() end
    if str:sub(pos, pos + 3) == "true" then pos = pos + 4; return true end
    if str:sub(pos, pos + 4) == "false" then pos = pos + 5; return false end
    if str:sub(pos, pos + 3) == "null" then pos = pos + 4; return nil end
    local num, nextPos = str:match("^(-?%d+%.?%d*)()", pos)
    assert(num, "bad json at " .. pos .. ": " .. str:sub(pos, pos + 20))
    pos = nextPos
    return tonumber(num)
  end
  return parseVal()
end

-- ============================================================================
-- PART 1: Portable suite (runs everywhere, including CI without re/luaworks)
-- ============================================================================
do
  local blocker = "1"
  local melodiousOff = false
  local dnsDead = false
  local sessionIp = "192.168.1.50"
  local wifiReply = {
    code = 200,
    data = {
      wlan = { ssid = "HomeWiFi", gateway = "192.168.1.1", address = "192.168.1.50" },
      servers = {},
    },
  }
  local files = {}
  local dnsLookups, httpRequests, asyncRequests, tasks = {}, {}, {}, {}
  local handlers = {}
  local notices = {}
  local simMs = 0
  local stockInternetCalls = 0
  local stockPopulateCalls = 0
  local stockCheckForPkgCalls = 0
  local connectInternetCalls, disconnectInternetCalls = 0, 0

  local fakeIo = {
    open = function(path)
      if path == "/etc/melodious-off" or path == "/data/codex/melodious-off" then
        return melodiousOff and { close = noop } or nil
      end
      if files[path] ~= nil then
        local body = files[path]
        return { read = function() return body end, close = noop }
      end
      if path ~= "/data/codex/cloud_blocker.conf" or blocker == nil then return nil end
      return { read = function() return blocker end, close = noop }
    end,
    popen = function() return nil end,
  }

  local function resetModules(list)
    for _, name in ipairs(list) do
      package.loaded[name] = nil
      package.preload[name] = nil
    end
  end

  local managed = {
    "system", "json", "log", "tasks.hal.core.hbus", "socket.http", "socket",
    "tasks.connectserver.core.utils", "tasks.connectserver.core.engine",
    "tasks.mfg.core.mfgdata", "tasks.harmonywebservices.apihandler.resource",
    "tasks.setup.apihandler.sync", "tasks.harmonywebservices.core.preferencemanager",
    "tasks.harmonywebservices.core.session", "tasks.harmonywebservices.core.resourcemanager",
    "tasks.harmonywebservices.core.statedigest", "tasks.harmonyengine.apihandler.harmonyengine",
    "tasks.setup.apihandler.firmware", "tasks.harmonyengine.model.device",
    "tasks.harmonyengine.apihandler.activity", "tasks.activityengine.core.contextmanager",
    "tasks.activityengine.core.timemanager", "common.config", "works.system",
    "tasks.connectserver.core.rcmgr", "tasks.harmonywebservices.core.common",
    "tasks.harmonywebservices.proxy.discovery", "tasks.harmonywebservices.proxy.softwareupdate",
  }
  resetModules(managed)

  package.preload["system"] = function()
    local s = anything()
    rawset(s, "io", fakeIo)
    rawset(s, "getFirmwareVersion", function() return "4.15.600" end)
    rawset(s, "addTask", function(name, fn)
      tasks[#tasks + 1] = { name = name, fn = fn }
      return { name = name }
    end)
    rawset(s, "blockingSleep", function(ms) simMs = simMs + (tonumber(ms) or 0) end)
    return s
  end
  package.preload["json"] = function()
    return { encode = encodeJson, decode = decodeJson, null = {} }
  end
  package.preload["log"] = function()
    local logger = {
      notice = function(...) notices[#notices + 1] = table.concat({...}, " ") end,
      error = noop, warning = noop, debug = noop, info = noop,
    }
    return { logger = function() return logger end }
  end
  package.preload["tasks.hal.core.hbus"] = function()
    local inst = {
      command = function(_, cmd)
        if cmd == "wifi.status" or cmd == "hot.1.wifi.status" then
          return wifiReply
        end
        return { code = 200, data = {} }
      end,
    }
    return { instance = function() return inst end }
  end
  package.preload["socket.http"] = function()
    return {
      request = function(req) httpRequests[#httpRequests + 1] = req return 1, 200, {} end,
      asyncRequest = function(req) asyncRequests[#asyncRequests + 1] = req return true end,
    }
  end
  package.preload["socket"] = function()
    local dns = {
      toip = function(hostname, timeout)
        dnsLookups[#dnsLookups + 1] = { hostname = hostname, timeout = timeout }
        if dnsDead then
          simMs = simMs + (timeout or 60000)
          return nil, "timeout"
        end
        return "203.0.113.7", { ip = { "203.0.113.7" } }
      end,
      resolveip = function(hostname, timeout)
        dnsLookups[#dnsLookups + 1] = { hostname = hostname, timeout = timeout, resolveip = true }
        if dnsDead then
          simMs = simMs + (timeout or 60000)
          return nil, "timeout"
        end
        return "203.0.113.7"
      end,
    }
    return { dns = dns, udp = function() return nil end, tcp = function() return nil end }
  end
  package.preload["tasks.connectserver.core.utils"] = function()
    return {
      createResponse = function(cmd, code, msg, data) return { cmd = cmd, code = code, msg = msg, data = data } end,
      fixHbusData = noop,
    }
  end
  package.preload["tasks.connectserver.core.engine"] = function()
    return {
      registerMessage = function(mime, _, fn) handlers[mime] = fn end,
      processMessage = noop,
    }
  end
  package.preload["tasks.mfg.core.mfgdata"] = function() return { hasNetwork = false } end
  package.preload["tasks.harmonywebservices.core.session"] = function()
    return {
      getIp = function() return sessionIp end,
      setIp = function(ip) sessionIp = ip end,
    }
  end
  -- Clean-room model of stock common.lua:341-388 (mode-3/default calls
  -- socket.dns.toip("svcs.myharmony.com")).
  package.preload["tasks.harmonywebservices.core.common"] = function()
    local sock = require("socket")
    local hbus = require("tasks.hal.core.hbus"):instance()
    local sess = require("tasks.harmonywebservices.core.session")
    local mod = {}
    function mod.connectInternet() connectInternetCalls = connectInternetCalls + 1 end
    function mod.disconnectInternet() disconnectInternetCalls = disconnectInternetCalls + 1 end
    function mod.isInternetAvailable(mode, dnresolve)
      stockInternetCalls = stockInternetCalls + 1
      local wifiCheck = "wifi.status"
      local donotresolve = dnresolve or 1
      mode = mode or 0
      if mode == 4 then
        wifiCheck = "hot.1.wifi.status"
        donotresolve = 0
      elseif not sess.getIp() then
        return nil, "506", "Wi-Fi is not available"
      end
      local response = hbus:command(wifiCheck, { donotresolve = donotresolve })
      if not response then return nil, "500", "HBus communication error. Try again!" end
      if response.code == 200 and response.data then
        local wlan = response.data.wlan
        local wifiSsid = (wlan and wlan.ssid) or ""
        if #wifiSsid == 0 then return nil, "506", "Wi-Fi is not available" end
        local gateway = wlan and wlan.gateway
        local ip = wlan and wlan.address
        if not (gateway and ip) or gateway == "0.0.0.0" or ip == "0.0.0.0" or ip == gateway then
          return nil, "506", "Wi-Fi is not available"
        end
        if donotresolve == 1 then
          if not sess.getIp() then return nil, "506", "Wi-Fi is not available" end
          local resolved = sock.dns.toip("svcs.myharmony.com")
          if resolved and resolved ~= "0.0.0.0" then
            mod.connectInternet()
            return true, "200", "Internet is available"
          end
        else
          local _, v = next(response.data.servers or {})
          if v and v.address ~= gateway and v.https and v.http then
            mod.connectInternet()
            return true, "200", "Internet is available"
          end
        end
      end
      mod.disconnectInternet()
      return nil, "507", "Internet is not available"
    end
    return mod
  end
  package.preload["tasks.harmonywebservices.proxy.discovery"] = function()
    local hwsCommon = require("tasks.harmonywebservices.core.common")
    local disc = {}
    function disc.populateServiceUrl()
      stockPopulateCalls = stockPopulateCalls + 1
      local ok, code, msg = hwsCommon.isInternetAvailable()
      if not ok then return { status = nil, errorCode = code, messages = { msg } } end
      return { status = true }
    end
    return disc
  end
  package.preload["tasks.harmonywebservices.proxy.softwareupdate"] = function()
    local sw = {}
    function sw.checkForPackage()
      stockCheckForPkgCalls = stockCheckForPkgCalls + 1
      return { status = true }
    end
    function sw.resetStatus() end
    return sw
  end
  package.preload["tasks.setup.apihandler.firmware"] = function()
    return {
      processCmdDefault = function(cmd)
        local sw = require("tasks.harmonywebservices.proxy.softwareupdate")
        local r = sw.checkForPackage({}, nil)
        return { cmd = cmd, code = r.errorCode or "200", msg = encodeJson(r.messages or { "OK" }), data = "{}" }
      end,
    }
  end
  for _, name in ipairs({
    "tasks.harmonywebservices.apihandler.resource",
    "tasks.setup.apihandler.sync",
    "tasks.harmonywebservices.core.preferencemanager",
    "tasks.harmonywebservices.core.resourcemanager",
    "tasks.harmonywebservices.core.statedigest",
    "tasks.harmonyengine.apihandler.harmonyengine",
    "tasks.harmonyengine.model.device",
    "tasks.harmonyengine.apihandler.activity",
    "tasks.activityengine.core.contextmanager",
    "tasks.activityengine.core.timemanager",
    "common.config",
    "works.system",
    "tasks.connectserver.core.rcmgr",
  }) do
    package.preload[name] = function() return anything() end
  end

  local chunk = assert(loadfile(repoRoot .. "/payload/scripts/netservicestarter.lua"))
  chunk()

  local socket = require("socket")
  local http = require("socket.http")
  local hwsCommon = require("tasks.harmonywebservices.core.common")
  local disc = require("tasks.harmonywebservices.proxy.discovery")
  local swUpdate = require("tasks.harmonywebservices.proxy.softwareupdate")
  local connectUtils = require("tasks.connectserver.core.utils")

  local function reset()
    dnsLookups, httpRequests, asyncRequests, tasks = {}, {}, {}, {}
    simMs = 0
    stockInternetCalls, stockPopulateCalls, stockCheckForPkgCalls = 0, 0, 0
    connectInternetCalls, disconnectInternetCalls = 0, 0
  end

  -- ---------------------------------------------------------- guards installed
  reset()
  check("the DNS guard is installed on the shared dns table",
    type(socket.dns) == "table" and socket.dns.__codexCloudDnsGuard == true)
  check("the async HTTP guard is installed on the shared http table",
    type(http.asyncRequest) == "function" and http.__codexCloudAsyncGuard == true)
  check("the offline internet check is installed on the shared common table",
    type(hwsCommon) == "table" and hwsCommon.__codexOfflineInternetCheck == true)
  check("the offline discovery guard is installed on the shared discovery table",
    type(disc) == "table" and disc.__codexOfflineDiscoveryGuard == true)

  -- ---------------------------------------------------------------- DNS guard
  blocker, melodiousOff, dnsDead = "1", false, false
  reset()
  local ip, err = socket.dns.toip("ping.myharmony.com")
  check("blocker on: ping.myharmony.com is refused without a lookup",
    ip == nil and err == "host not found" and #dnsLookups == 0, tostring(err))
  reset()
  ip, err = socket.dns.resolveip("ping.myharmony.com")
  check("blocker on: resolveip of a cloud host is refused without a lookup",
    ip == nil and err == "host not found" and #dnsLookups == 0, tostring(err))

  local auditHosts = {
    "ping.myharmony.com",
    "svcs.myharmony.com",
    "lb-svcs.myharmony.com",
    "sus.dhg.myharmony.com",
    "tobasco.dynamite.myharmony.com",
    "MYHARMONY.COM",
    "myharmony.com.",
    "accounts.logi.com",
    "app.sightspeed.com",
    "appcompatibility.myharmony.com",
    "cdn-cx-images.dynamite.myharmony.com",
    "cf-svcs.myharmony.com",
    "content.dhg.myharmony.com",
    "d1tk8oqnnsddt5.cloudfront.net",
    "ems.myharmony.com",
    "files.myharmony.com",
    "geo.myharmony.com",
    "hercules.myharmony.com",
    "home.myharmony.com",
    "id.logi.com",
    "logging.dhg.myharmony.com",
    "logs-01.loggly.com",
    "memlip.myharmony.com",
    "perrier-svcs.myharmony.com",
    "pro.myharmony.com",
    "rcbu-prod-ssl-amr.myharmony.com",
    "revue.logitech.com",
    "web-hush-int.dynamite.myharmony.com",
    "www.logitech.com",
    "xmpp-hush-int.dynamite.myharmony.com",
    "logitechharmony.com",
    "pubsub.pubnub.com",
    "ps.pndsn.com.pubnub.net",
  }
  for _, host in ipairs(auditHosts) do
    reset()
    ip = socket.dns.toip(host)
    check("blocker on: " .. host .. " is refused", ip == nil and #dnsLookups == 0)
  end

  for _, host in ipairs({ "pool.ntp.org", "time.google.com", "time.cloudflare.com", "192.168.1.10", "github.com" }) do
    reset()
    ip = socket.dns.toip(host, 10000)
    check("blocker on: " .. host .. " still resolves",
      ip == "203.0.113.7" and #dnsLookups == 1 and dnsLookups[1].hostname == host and
      dnsLookups[1].timeout == 10000)
  end

  reset()
  ip, err = socket.dns.toip(nil)
  check("blocker on: a nil hostname goes to the stock lookup",
    ip == "203.0.113.7" and #dnsLookups == 1)

  blocker = "0"
  reset()
  ip = socket.dns.toip("ping.myharmony.com")
  check("blocker off: the cloud lookup reaches the resolver",
    ip == "203.0.113.7" and #dnsLookups == 1 and dnsLookups[1].hostname == "ping.myharmony.com")

  -- ---------------------------------------------------------------- async HTTP
  blocker = "1"
  reset()
  local refused = http.asyncRequest({ url = "https://svcs.myharmony.com/Discovery/Discovery.svc", onFail = noop })
  check("blocker on: an async cloud request never reaches the raw socket",
    refused == true and #asyncRequests == 0)
  check("blocker on: the refused async request's onFail runs from a task",
    #tasks == 1 and tasks[1].name == "asyncRequest-refused")
  if #tasks == 1 then tasks[1].fn() end

  reset()
  local okAsync = http.asyncRequest({ url = "http://192.168.1.10/sonos", onFail = noop })
  check("blocker on: an async LAN request still goes out",
    okAsync == true and #asyncRequests == 1 and #tasks == 0)

  blocker = "0"
  reset()
  http.asyncRequest({ url = "https://svcs.myharmony.com/Discovery/Discovery.svc", onFail = noop })
  check("blocker off: the async cloud request reaches the raw socket",
    #asyncRequests == 1 and #tasks == 0)

  -- ------------------------------------------------------- the HTTP guard stays
  blocker = "1"
  reset()
  local body, code = http.request("https://svcs.myharmony.com/Discovery/Discovery.svc")
  check("blocker on: the synchronous cloud request is still refused",
    body == nil and code == "host not found" and #httpRequests == 0, tostring(code))
  for _, host in ipairs(auditHosts) do
    reset()
    body, code = http.request("https://" .. host .. "/")
    check("blocker on: HTTP " .. host .. " is refused before a socket",
      body == nil and code == "host not found" and #httpRequests == 0, tostring(code))
  end
  reset()
  body, code = http.request("https://github.com/schlambos/harmony-hub-control")
  check("blocker on: the Melodious repository request still goes out",
    body == 1 and code == 200 and #httpRequests == 1)
  reset()
  body, code = http.request("http://192.168.1.10/sonos")
  check("blocker on: a synchronous LAN request still goes out",
    body == 1 and code == 200 and #httpRequests == 1)

  -- ------------------------------------- offline isInternetAvailable semantics
  blocker = "1"
  sessionIp = "192.168.1.50"
  wifiReply = {
    code = 200,
    data = { wlan = { ssid = "HomeWiFi", gateway = "192.168.1.1", address = "192.168.1.50" }, servers = {} },
  }
  files["/var/volatile/codex-default-gateway"] = nil

  dnsDead = false
  reset()
  local okW, codeW, msgW = hwsCommon.isInternetAvailable()
  check("portable: blocker on + working DNS + Wi-Fi/gw up -> true/200 without DNS",
    okW == true and codeW == "200" and msgW == "Internet is available" and
    #dnsLookups == 0 and simMs == 0 and connectInternetCalls == 1,
    tostring(okW) .. "/" .. tostring(codeW) .. " dns=" .. #dnsLookups)

  dnsDead = true
  reset()
  local okD, codeD, msgD = hwsCommon.isInternetAvailable()
  check("portable: blocker on + dead DNS + Wi-Fi/gw up -> identical true/200 within 5s (0ms)",
    okD == okW and codeD == codeW and msgD == msgW and
    #dnsLookups == 0 and simMs < 5000,
    tostring(okD) .. "/" .. tostring(codeD) .. " simMs=" .. simMs)

  -- Portable Hue getInfo / eventListener wait loops exit immediately on both
  -- working DNS and dead DNS.
  for _, label in ipairs({ "working DNS", "dead DNS" }) do
    dnsDead = (label == "dead DNS")
    reset()
    local loops = 0
    while not hwsCommon.isInternetAvailable() do
      loops = loops + 1
      simMs = simMs + 30000
      if loops >= 3 then break end
    end
    check("portable: Hue getInfo wait loop exits immediately under " .. label,
      loops == 0 and #dnsLookups == 0 and simMs < 5000,
      "loops=" .. loops .. " simMs=" .. simMs)
  end

  -- Gateway fallback when offline_egress_guard.sh stripped default route.
  dnsDead = true
  wifiReply = {
    code = 200,
    data = { wlan = { ssid = "HomeWiFi", gateway = "0.0.0.0", address = "192.168.1.50" }, servers = {} },
  }
  files["/var/volatile/codex-default-gateway"] = nil
  reset()
  local okNoGw, codeNoGw = hwsCommon.isInternetAvailable()
  check("portable: wlan.gateway 0.0.0.0 with no saved gateway -> 506",
    okNoGw == nil and codeNoGw == "506", tostring(okNoGw) .. "/" .. tostring(codeNoGw))

  files["/var/volatile/codex-default-gateway"] = "192.168.1.1"
  reset()
  local okSavedGw, codeSavedGw = hwsCommon.isInternetAvailable()
  check("portable: wlan.gateway 0.0.0.0 with GATEWAY_STATE fallback -> true/200",
    okSavedGw == true and codeSavedGw == "200" and #dnsLookups == 0,
    tostring(okSavedGw) .. "/" .. tostring(codeSavedGw))
  files["/var/volatile/codex-default-gateway"] = nil

  -- Genuinely down Wi-Fi / no IP / hal absent still return stock errors.
  wifiReply = {
    code = 200,
    data = { wlan = { ssid = "", gateway = "192.168.1.1", address = "192.168.1.50" }, servers = {} },
  }
  reset()
  local okNoSsid, codeNoSsid = hwsCommon.isInternetAvailable()
  check("portable: empty Wi-Fi SSID -> 506",
    okNoSsid == nil and codeNoSsid == "506")

  wifiReply = {
    code = 200,
    data = { wlan = { ssid = "HomeWiFi", gateway = "192.168.1.1", address = "192.168.1.50" }, servers = {} },
  }
  sessionIp = nil
  reset()
  local okNoIp, codeNoIp = hwsCommon.isInternetAvailable()
  check("portable: session.getIp() nil -> 506",
    okNoIp == nil and codeNoIp == "506")
  sessionIp = "192.168.1.50"

  wifiReply = nil
  reset()
  local okNoHal, codeNoHal = hwsCommon.isInternetAvailable()
  check("portable: hal wifi.status nil -> 500",
    okNoHal == nil and codeNoHal == "500")

  -- Mode 4 / dnresolve == 0 delegates to stock (servers check, not DNS).
  wifiReply = {
    code = 200,
    data = {
      wlan = { ssid = "HomeWiFi", gateway = "192.168.1.1", address = "192.168.1.50" },
      servers = { ["ping.myharmony.com"] = { address = "127.0.0.1", http = true, https = true } },
    },
  }
  reset()
  local okM4, codeM4 = hwsCommon.isInternetAvailable(4)
  check("portable: mode 4 delegates to stock servers check",
    okM4 == true and codeM4 == "200" and stockInternetCalls == 1 and #dnsLookups == 0)

  -- Blocker off delegates to stock (uses DNS).
  blocker = "0"
  dnsDead = false
  reset()
  local okOffW, codeOffW = hwsCommon.isInternetAvailable()
  check("portable: blocker off + working DNS delegates to stock (resolves cloud DNS)",
    okOffW == true and codeOffW == "200" and stockInternetCalls == 1 and #dnsLookups == 1)

  dnsDead = true
  reset()
  local okOffD, codeOffD = hwsCommon.isInternetAvailable()
  check("portable: blocker off + dead DNS delegates to stock (507 after 60 s)",
    okOffD == nil and codeOffD == "507" and stockInternetCalls == 1 and #dnsLookups == 1 and simMs == 60000)

  -- Discovery and software-update offline guards + Touch vs Ultimate fw check.
  blocker = "1"
  dnsDead = true
  reset()
  local discRes = disc.populateServiceUrl()
  check("portable: blocker on -> discovery.populateServiceUrl fails fast with 506",
    discRes.status == nil and discRes.errorCode == "506" and stockPopulateCalls == 0 and #dnsLookups == 0)

  local fwCheck = handlers["setup.firmware?check"]
  local getResource = handlers["proxy.resource?get"]
  reset()
  local touchFw = fwCheck("setup.firmware?check", "check", { package = { "base" } })
  check("portable: Touch setup.firmware?check installs swUpdate guard and returns 506",
    touchFw.code == "506" and swUpdate.__codexOfflineSwUpdateGuard == true and
    stockCheckForPkgCalls == 0 and #dnsLookups == 0,
    tostring(touchFw.code))

  reset()
  local ultSus = getResource("proxy.resource?get", nil, {
    uri = "sus://product/100/unit/UNIT100/image/latest/SysBuild=4.15.330",
  })
  local ultFw = fwCheck("setup.firmware?check", "check", { package = { "base" } })
  check("portable: Ultimate sus:// + setup.firmware?check still returns 200 status=0",
    ultSus.code == "200" and ultFw.code == "200" and
    tostring(ultFw.data):find('"status":0', 1, true) ~= nil)

  blocker = "0"
  reset()
  discRes = disc.populateServiceUrl()
  local pkgRes = swUpdate.checkForPackage({}, 1)
  check("portable: blocker off -> discovery.populateServiceUrl and softwareupdate.checkForPackage run stock",
    stockPopulateCalls == 1 and stockCheckForPkgCalls == 1 and pkgRes.status == true)

  -- Clean up portable module state before Part 2.
  resetModules(managed)
end

-- ============================================================================
-- PART 2: Real stock-file integration (runs when re/luaworks/ is present)
-- ============================================================================
local function findLuaworks()
  for _, base in ipairs({ repoRoot .. "/re/luaworks", repoRoot .. "/../re/luaworks" }) do
    local f = io.open(base .. "/tasks/harmonywebservices/core/common.lua", "r")
    if f then f:close(); return base end
  end
  return nil
end

local luaworksRoot = findLuaworks()
if not luaworksRoot then
  print("NOTE: re/luaworks not present; ran portable suite only")
else
  local blocker = "1"
  local melodiousOff = false
  local dnsDead = false
  local sessionIp = "192.168.1.50"
  local wifiReply = {
    code = 200,
    data = {
      wlan = { ssid = "HomeWiFi", gateway = "192.168.1.1", address = "192.168.1.50" },
      servers = {},
    },
  }
  local files = {}
  local dnsLookups, httpRequests, tasks = {}, {}, {}
  local handlers = {}
  local simMs = 0
  local sleepCalls = {}
  local stopAfterBridgePoll = false
  local hueInitialized = false
  local hueBridgeAttempts = 0
  local hueFailFirstBridgeAttempt = true
  local hueTimeoutBridgeOnce = false
  local ssdpRefreshCalls = 0
  local discoveryCacheFile = nil

  local fakeIo = {
    open = function(path)
      if path == "/etc/melodious-off" or path == "/data/codex/melodious-off" then
        return melodiousOff and { close = noop } or nil
      end
      if files[path] ~= nil then
        local body = files[path]
        return { read = function() return body end, close = noop }
      end
      if path ~= "/data/codex/cloud_blocker.conf" or blocker == nil then return nil end
      return { read = function() return blocker end, close = noop }
    end,
    popen = function() return nil end,
  }

  local realTable = table
  local worksTable = setmetatable({
    contains = function(t, val)
      if type(t) ~= "table" then return false end
      for _, v in pairs(t) do if v == val then return true end end
      return false
    end,
    log = noop,
  }, { __index = realTable })

  local ltn12Mod = {
    sink = {
      table = function(t)
        return function(chunk)
          if chunk then t[#t + 1] = chunk end
          return 1
        end
      end,
    },
    source = {
      string = function(s)
        local sent = false
        return function()
          if sent then return nil end
          sent = true
          return s
        end
      end,
    },
  }

  -- Clear any cached stock/stub modules so we load the real files cleanly.
  for _, name in ipairs({
    "system", "works.system", "table", "json", "log", "ltn12", "lxp.lom",
    "base64", "lfs", "luaworks", "works.capmgr", "common.utils", "common.config",
    "socket", "socket.http", "works.http", "tasks.hal.core.hbus", "tasks.hal.core.utils",
    "tasks.connectserver.core.utils", "tasks.connectserver.core.common",
    "tasks.connectserver.core.engine", "tasks.connectserver.core.rcmgr",
    "tasks.connectserver.transport.packagemgr",
    "tasks.mfg.core.mfgdata", "tasks.harmonywebservices.apihandler.resource",
    "tasks.setup.apihandler.sync", "tasks.setup.apihandler.account",
    "tasks.setup.apihandler.firmware", "tasks.harmonywebservices.core.preferencemanager",
    "tasks.harmonywebservices.core.session", "tasks.harmonywebservices.core.resourcemanager",
    "tasks.harmonywebservices.core.statedigest", "tasks.harmonywebservices.core.common",
    "tasks.harmonywebservices.proxy.discovery", "tasks.harmonywebservices.proxy.softwareupdate",
    "tasks.harmonyengine.apihandler.harmonyengine", "tasks.harmonyengine.model.device",
    "tasks.harmonyengine.apihandler.activity", "tasks.activityengine.core.contextmanager",
    "tasks.activityengine.core.timemanager", "tasks.crashlog.apihandler.usagelog",
    "tasks.automation.core.common", "tasks.automation.apihandler.automation",
    "tasks.automation.plugins.hue", "tasks.connectserver.apihandler.ssdp",
  }) do
    package.loaded[name] = nil
    package.preload[name] = nil
  end

  local sysObj = setmetatable({
    io = fakeIo,
    getFirmwareVersion = function() return "4.15.600" end,
    getHostName = function() return "pimentoblue" end,
    getDataPath = function() return "/data" end,
    uniqueId = function() return "uid-1" end,
    uuid = function() return "uuid-1" end,
    jiffies = function() return simMs end,
    gc = noop,
    tiggleWatchDog = noop,
    clearCache = noop,
    openEtcFile = function() return nil end,
    openCacheFile = function() return nil end,
    safeCall = function(fn, ...) return pcall(fn, ...) end,
    taskStatus = function() return "dead" end,
    killTask = noop,
    broadcastMessage = noop,
    addTask = function(name, fn)
      local t = { name = name, fn = fn }
      tasks[#tasks + 1] = t
      return t
    end,
    addTaskWithDelay = function(delay, name, fn)
      local t = { delay = delay, name = name, fn = fn }
      tasks[#tasks + 1] = t
      return t
    end,
    blockingSleep = function(ms)
      local n = tonumber(ms) or 0
      simMs = simMs + n
      sleepCalls[#sleepCalls + 1] = n
      if stopAfterBridgePoll and (hueBridgeAttempts > 0 or #sleepCalls >= 1) then
        if hueBridgeAttempts > 0 then
          error("CODEX_TEST_STOP_POLL")
        end
      end
      if #sleepCalls > 8 then
        error("CODEX_TEST_INFINITE_SLEEP")
      end
    end,
    log = { loggly = {} },
  }, { __index = function() return noop end })

  package.preload["system"] = function() return sysObj end
  package.preload["works.system"] = function() return sysObj end
  package.preload["table"] = function() return worksTable end
  package.preload["json"] = function()
    return { encode = encodeJson, decode = decodeJson, null = {} }
  end
  package.preload["ltn12"] = function() return ltn12Mod end
  package.preload["lxp.lom"] = function() return { parse = noop } end
  package.preload["base64"] = function() return { encode = function(s) return s end, decode = function(s) return s end } end
  package.preload["lfs"] = function()
    return {
      attributes = function() return nil end,
      dir = function() return function() return nil end end,
    }
  end
  package.preload["luaworks"] = function() return {} end
  package.preload["works.capmgr"] = function()
    return { getFilteredCapabilityList = function() return {} end }
  end
  package.preload["common.config"] = function()
    return setmetatable({ packageList = {} }, { __index = function() return noop end })
  end
  package.preload["common.utils"] = function()
    return {
      read = function(folder, file)
        if folder == "discovery" and file == "RuntimeConfig.json" and discoveryCacheFile then
          return true, discoveryCacheFile
        end
        return false, nil
      end,
      write = function() return true end,
    }
  end
  package.preload["log"] = function()
    local logger = {
      notice = noop, error = noop, warning = noop, debug = noop, info = noop,
      loggly = {},
      bt = function() return "" end,
    }
    return { logger = function() return logger end }
  end
  package.preload["tasks.hal.core.hbus"] = function()
    local inst = {
      command = function(_, cmd)
        if cmd == "wifi.status" or cmd == "hot.1.wifi.status" then
          return wifiReply
        end
        if cmd == "rf.info" then
          return { code = 200, data = { Devices = {} } }
        end
        return { code = 200, data = {} }
      end,
    }
    return { instance = function() return inst end }
  end
  package.preload["tasks.hal.core.utils"] = function() return anything() end
  package.preload["socket"] = function()
    local dns = {
      toip = function(hostname, timeout)
        dnsLookups[#dnsLookups + 1] = { hostname = hostname, timeout = timeout }
        if dnsDead then
          simMs = simMs + (timeout or 60000)
          return nil, "timeout"
        end
        return "203.0.113.7", { ip = { "203.0.113.7" } }
      end,
      resolveip = function(hostname, timeout)
        dnsLookups[#dnsLookups + 1] = { hostname = hostname, timeout = timeout, resolveip = true }
        if dnsDead then
          simMs = simMs + (timeout or 60000)
          return nil, "timeout"
        end
        return "203.0.113.7"
      end,
    }
    return {
      _VERSION = "LuaSocket 2.0.2",
      dns = dns,
      udp = function() return nil end,
      tcp = function() return nil end,
    }
  end
  package.preload["socket.http"] = function()
    local httpTbl = {
      request = function(req)
        local url = type(req) == "table" and req.url or req
        httpRequests[#httpRequests + 1] = url
        -- Fake local Philips Hue bridge at 192.168.1.50:80.
        if type(url) == "string" and url:find("http://192.168.1.50:80/api/", 1, true) then
          if url:find("/lights", 1, true) then
            hueBridgeAttempts = hueBridgeAttempts + 1
            if hueTimeoutBridgeOnce then
              hueTimeoutBridgeOnce = false
              return nil, "timeout"
            end
            if hueFailFirstBridgeAttempt and hueBridgeAttempts <= 3 then
              return nil, "connection refused"
            end
            local payload = '{"1":{"state":{"on":true,"bri":200,"reachable":true},"type":"Dimmable light","name":"Living Room","modelid":"LWB010","uniqueid":"00:17:88:01:02:03:04:05-0b"}}'
            if type(req) == "table" and req.sink then req.sink(payload); req.sink(nil) end
            return 1, 200, {}
          elseif url:find("/groups", 1, true) then
            if type(req) == "table" and req.sink then req.sink("{}"); req.sink(nil) end
            return 1, 200, {}
          end
        end
        return nil, "timeout"
      end,
      asyncRequest = function() return true end,
    }
    return httpTbl
  end
  package.preload["works.http"] = function() return require("socket.http") end
  package.preload["tasks.connectserver.core.utils"] = function()
    return {
      createResponse = function(cmd, code, msg, data)
        return { cmd = cmd, code = code, msg = msg, data = data }
      end,
      broadcastEvent = noop,
      fixHbusData = noop,
    }
  end
  package.preload["tasks.connectserver.core.common"] = function()
    return {
      dataFromClient = function(_, _, _, args)
        return args.sourceCallback(args.source)
      end,
    }
  end
  package.preload["tasks.connectserver.core.engine"] = function()
    return {
      registerMessage = function(mime, _, fn) handlers[mime] = fn end,
      processMessage = noop,
    }
  end
  package.preload["tasks.connectserver.core.rcmgr"] = function() return anything() end
  package.preload["tasks.connectserver.transport.packagemgr"] = function()
    return { getPackageManifest = function() return nil end }
  end
  package.preload["tasks.connectserver.apihandler.ssdp"] = function()
    return {
      instance = function()
        return {
          refreshIpAddress = function(_, udn)
            ssdpRefreshCalls = ssdpRefreshCalls + 1
            return "http://192.168.1.50:80/"
          end,
        }
      end,
    }
  end
  package.preload["tasks.mfg.core.mfgdata"] = function()
    return { hasNetwork = false, skinId = "97", unitId = "UNIT-HUB-1" }
  end
  package.preload["tasks.harmonywebservices.core.preferencemanager"] = function()
    return { mode = 3, environment = "svcs.myharmony.com", susChannel = "release" }
  end
  package.preload["tasks.harmonywebservices.core.session"] = function()
    return {
      getIp = function() return sessionIp end,
      setIp = function(ip) sessionIp = ip end,
      getRFInfo = function() return { code = 200, data = { Devices = {} } } end,
    }
  end
  local automationConfig = {
    gateways = {
      ["hue-bridge-1"] = {
        type = "hue",
        status = "ok",
        udn = "hue-bridge-1",
        name = "Philips hue",
        urlBase = "http://192.168.1.50:80/",
      },
    },
    devices = {},
    groups = {},
    scenes = {},
    scenes2 = {},
  }
  package.preload["tasks.harmonywebservices.core.resourcemanager"] = function()
    return {
      syncInProgress = false,
      getResource = function(name)
        if name == "AutomationConfig" then return "200", '"ac1"', automationConfig end
        return nil, "missing"
      end,
      getHubEtag = function() return nil end,
    }
  end
  package.preload["tasks.harmonywebservices.core.statedigest"] = function()
    return { instance = function() return { tz = "EST5EDT,M3.2.0,M11.1.0", isSetupComplete = true } end }
  end
  package.preload["tasks.setup.apihandler.account"] = function()
    return { discoveryServerUri = "https://svcs.myharmony.com/Discovery/Discovery.svc" }
  end
  package.preload["tasks.crashlog.apihandler.usagelog"] = function()
    return {
      setUniqueId = noop,
      getUniqueId = function() return "uid-1" end,
      postAnalyticEvent = noop,
      postDebugEvent = noop,
      updateConfig = noop,
    }
  end
  package.preload["tasks.automation.core.common"] = function()
    return {
      loadToken = function(name)
        if name == "hue" then return '{"bridgeToken":"test-hue-token","apiToken":"","refreshUri":""}' end
        return nil
      end,
      saveToken = noop,
      addDevice = noop,
      removeDevice = noop,
      sendPutRequest = noop,
    }
  end
  package.preload["tasks.automation.apihandler.automation"] = function()
    return {
      markPluginInitialized = function(name)
        if name == "hue" then hueInitialized = true end
      end,
      isPluginInitialized = function(name) return name == "hue" and hueInitialized end,
    }
  end
  for _, name in ipairs({
    "tasks.harmonywebservices.apihandler.resource",
    "tasks.setup.apihandler.sync",
    "tasks.harmonyengine.apihandler.harmonyengine",
    "tasks.harmonyengine.model.device",
    "tasks.harmonyengine.apihandler.activity",
    "tasks.activityengine.core.contextmanager",
    "tasks.activityengine.core.timemanager",
  }) do
    package.preload[name] = function() return anything() end
  end

  -- Preload the REAL stock Lua modules from re/luaworks/.
  -- Note: stock modules use `module((...), package.seeall)` and expect
  -- `ltn12` / `table.contains` / `table.log` in globals.
  local savedGlobalLtn12 = _G.ltn12
  local savedTableContains = realTable.contains
  local savedTableLog = realTable.log
  _G.ltn12 = ltn12Mod
  realTable.contains = worksTable.contains
  realTable.log = worksTable.log

  local function preloadStock(modName, relPath)
    package.preload[modName] = function(...)
      local fn = assert(loadfile(luaworksRoot .. "/" .. relPath))
      return fn(modName)
    end
  end
  preloadStock("tasks.harmonywebservices.core.common", "tasks/harmonywebservices/core/common.lua")
  preloadStock("tasks.harmonywebservices.proxy.discovery", "tasks/harmonywebservices/proxy/discovery.lua")
  preloadStock("tasks.harmonywebservices.proxy.softwareupdate", "tasks/harmonywebservices/proxy/softwareupdate.lua")
  preloadStock("tasks.setup.apihandler.firmware", "tasks/setup/apihandler/firmware.lua")
  preloadStock("tasks.automation.plugins.hue", "tasks/automation/plugins/hue.lua")

  -- Load real stock common, discovery, softwareupdate, and hue BEFORE
  -- netservicestarter.lua (verifying none fail to load with our stubs).
  local realCommon = require("tasks.harmonywebservices.core.common")
  local realDiscovery = require("tasks.harmonywebservices.proxy.discovery")
  local discoveryTimerTask
  for _, t in ipairs(tasks) do
    if t.name == "discoveryTimer" then discoveryTimerTask = t end
  end
  local realSwUpdate = require("tasks.harmonywebservices.proxy.softwareupdate")
  local realHue = require("tasks.automation.plugins.hue")

  -- Load our netservicestarter.lua to install all guards on the shared tables.
  assert(loadfile(repoRoot .. "/payload/scripts/netservicestarter.lua"))()

  local function resetReal()
    dnsLookups, httpRequests, tasks, sleepCalls = {}, {}, {}, {}
    simMs = 0
    stopAfterBridgePoll = false
    hueInitialized = false
    hueBridgeAttempts = 0
    hueFailFirstBridgeAttempt = true
    hueTimeoutBridgeOnce = false
    ssdpRefreshCalls = 0
  end

  -- 1. Real common.lua isInternetAvailable() under working DNS and dead DNS.
  blocker = "1"
  sessionIp = "192.168.1.50"
  wifiReply = {
    code = 200,
    data = { wlan = { ssid = "HomeWiFi", gateway = "192.168.1.1", address = "192.168.1.50" }, servers = {} },
  }
  files["/var/volatile/codex-default-gateway"] = nil

  dnsDead = false
  resetReal()
  local t0 = os.clock()
  local rOkW, rCodeW, rMsgW = realCommon.isInternetAvailable()
  local wallW = os.clock() - t0
  check("real common.lua: blocker on + working DNS -> true/200 in <5s with 0 DNS queries",
    rOkW == true and rCodeW == "200" and rMsgW == "Internet is available" and
    #dnsLookups == 0 and simMs == 0 and wallW < 5.0,
    string.format("%s/%s dns=%d simMs=%d wall=%.3fs", tostring(rOkW), tostring(rCodeW), #dnsLookups, simMs, wallW))

  dnsDead = true
  resetReal()
  local t1 = os.clock()
  local rOkD, rCodeD, rMsgD = realCommon.isInternetAvailable()
  local wallD = os.clock() - t1
  check("real common.lua: blocker on + dead DNS -> identical true/200 in <5s with 0 DNS queries",
    rOkD == rOkW and rCodeD == rCodeW and rMsgD == rMsgW and
    #dnsLookups == 0 and simMs == 0 and wallD < 5.0,
    string.format("%s/%s dns=%d simMs=%d wall=%.3fs", tostring(rOkD), tostring(rCodeD), #dnsLookups, simMs, wallD))

  -- Verify we really drove stock common.lua when blocker is off.
  blocker = "0"
  dnsDead = true
  resetReal()
  local offOk, offCode = realCommon.isInternetAvailable()
  check("real common.lua: blocker off + dead DNS reaches stock socket.dns.toip (507 after 60 s)",
    offOk == nil and offCode == "507" and #dnsLookups == 1 and
    dnsLookups[1].hostname == "svcs.myharmony.com" and simMs == 60000,
    string.format("%s/%s dns=%d simMs=%d", tostring(offOk), tostring(offCode), #dnsLookups, simMs))

  -- 2. Real hue.lua monitor() -> getInfo() -> eventListener() under working
  --    DNS and under dead DNS (blocker on).
  blocker = "1"
  for _, modeLabel in ipairs({ "working DNS", "dead DNS" }) do
    dnsDead = (modeLabel == "dead DNS")
    resetReal()
    -- Reset automationConfig devices for a clean initialization pass.
    automationConfig.devices = {}

    -- monitor() calls getAllDevicesAndStates(); the first bridge attempt fails
    -- with connection refused (code 408 in hue.lua, skipping SSDP refresh), so
    -- monitor() spawns the real hueGetInfo task (hue.lua:1502).
    realHue.monitor()
    local getInfoTask
    for _, t in ipairs(tasks) do
      if t.name == "hueGetInfo" then getInfoTask = t end
    end
    check("real hue.lua (" .. modeLabel .. "): monitor() spawned hueGetInfo after initial bridge miss",
      getInfoTask ~= nil, "tasks=" .. #tasks)

    if getInfoTask then
      -- Clear monitor()'s startup sleep and retry sleeps; now measure ONLY getInfo()!
      sleepCalls, dnsLookups, tasks = {}, {}, {}
      simMs = 0
      local gt0 = os.clock()
      local ranOk, ranErr = pcall(getInfoTask.fn)
      local gWall = os.clock() - gt0
      local saw30sWait = false
      for _, ms in ipairs(sleepCalls) do
        if ms == 30000 then saw30sWait = true end
      end
      check("real hue.lua (" .. modeLabel .. "): getInfo() loop exited without waiting on DNS (<5s, 0 DNS)",
        ranOk and not saw30sWait and #dnsLookups == 0 and simMs == 0 and gWall < 5.0,
        string.format("ok=%s err=%s saw30s=%s dns=%d simMs=%d wall=%.3fs",
          tostring(ranOk), tostring(ranErr), tostring(saw30sWait), #dnsLookups, simMs, gWall))
      check("real hue.lua (" .. modeLabel .. "): Hue finished initializing (markPluginInitialized called)",
        hueInitialized == true)

      -- Now drive one poll pass of the real hueEventListener task (hue.lua:826).
      local eventTask
      for _, t in ipairs(tasks) do
        if t.name == "hueEventListener" then eventTask = t end
      end
      check("real hue.lua (" .. modeLabel .. "): getInfo() started hueEventListener",
        eventTask ~= nil)
      if eventTask then
        sleepCalls, dnsLookups, httpRequests = {}, {}, {}
        simMs = 0
        hueBridgeAttempts = 0
        hueFailFirstBridgeAttempt = false
        stopAfterBridgePoll = true
        local et0 = os.clock()
        local evOk, evErr = pcall(eventTask.fn)
        local eWall = os.clock() - et0
        local stoppedCleanly = (not evOk) and tostring(evErr):find("CODEX_TEST_STOP_POLL", 1, true) ~= nil
        check("real hue.lua (" .. modeLabel .. "): eventListener() exited isInternetAvailable wait and polled bridge (<5s, 0 DNS)",
          stoppedCleanly and hueBridgeAttempts == 1 and #dnsLookups == 0 and eWall < 5.0,
          string.format("stopped=%s attempts=%d dns=%d err=%s",
            tostring(stoppedCleanly), hueBridgeAttempts, #dnsLookups, tostring(evErr)))
      end
    end
  end

  -- 2b. Real hue.lua makeBridgeRequest() (line 361): on bridge timeout under
  --     dead DNS, isInternetAvailable() returns true so SSDP IP refresh runs
  --     and the retry succeeds.
  dnsDead = true
  resetReal()
  hueFailFirstBridgeAttempt = false
  hueTimeoutBridgeOnce = true
  local refreshOk = realHue.getAllDevicesAndStates(automationConfig, false)
  check("real hue.lua (dead DNS): makeBridgeRequest runs SSDP IP refresh and recovers",
    refreshOk == true and ssdpRefreshCalls == 1 and #dnsLookups == 0,
    string.format("ok=%s ssdp=%d dns=%d", tostring(refreshOk), ssdpRefreshCalls, #dnsLookups))

  -- 3. Real setup.firmware?check for Touch/Elite/950 (506) vs Ultimate (200)
  --    through real firmware.lua + softwareupdate.lua + discovery.lua, with
  --    both an empty discovery cache AND an unexpired cached RuntimeConfig.
  local fwCheck = handlers["setup.firmware?check"]
  local getResource = handlers["proxy.resource?get"]

  for _, cacheState in ipairs({ "empty discovery cache", "live cached RuntimeConfig" }) do
    dnsDead = true
    resetReal()
    if cacheState == "live cached RuntimeConfig" then
      discoveryCacheFile = {
        maxAge = 86400,
        etag = '"cached"',
        runtimeConfig = {},
        discoveryUrls = {
          { Identifier = "SoftwareUpdateService/GetUpdates", Address = "https://sus.dhg.myharmony.com/Updates" },
        },
      }
      -- Run discoveryTimer's init() once (stops at its blockingSleep) so
      -- discovery.getServiceUrl("SoftwareUpdateService/GetUpdates", 1) hits
      -- the live cache and reaches softwareupdate.checkForPackage directly.
      if discoveryTimerTask then
        local origSleep = sysObj.blockingSleep
        sysObj.blockingSleep = function() error("CODEX_TEST_STOP_DISCOVERY_TIMER") end
        pcall(discoveryTimerTask.fn)
        sysObj.blockingSleep = origSleep
      end
      local cachedUrl = realDiscovery.getServiceUrl("SoftwareUpdateService/GetUpdates", 1)
      check("real discovery.lua: live cached RuntimeConfig resolves SoftwareUpdateService URL from cache",
        cachedUrl.status == true and cachedUrl.url == "https://sus.dhg.myharmony.com/Updates")
      sleepCalls, dnsLookups, httpRequests = {}, {}, {}
    else
      discoveryCacheFile = nil
      realDiscovery.reset()
    end

    local ft0 = os.clock()
    local touchFw = fwCheck("setup.firmware?check", "check", { package = { "base" } })
    local fWall = os.clock() - ft0
    check("real firmware.lua (" .. cacheState .. "): Touch setup.firmware?check returns stock 506 in <5s (0 sleeps, 0 DNS, 0 HTTP)",
      touchFw.code == "506" and #sleepCalls == 0 and #dnsLookups == 0 and #httpRequests == 0 and fWall < 5.0,
      string.format("code=%s sleeps=%d dns=%d http=%d wall=%.3fs",
        tostring(touchFw.code), #sleepCalls, #dnsLookups, #httpRequests, fWall))
  end

  dnsDead = true
  resetReal()
  local ultSus = getResource("proxy.resource?get", nil, {
    uri = "sus://product/100/unit/UNIT100/image/latest/SysBuild=4.15.330",
  })
  local ultFw = fwCheck("setup.firmware?check", "check", { package = { "base" } })
  check("real firmware.lua: Ultimate (skin 100) sus:// + setup.firmware?check still returns 200 status=0",
    ultSus.code == "200" and ultFw.code == "200" and
    tostring(ultFw.data):find('"status":0', 1, true) ~= nil and
    #dnsLookups == 0 and #httpRequests == 0)

  _G.ltn12 = savedGlobalLtn12
  realTable.contains = savedTableContains
  realTable.log = savedTableLog
end

print(string.format("%d/%d checks passed", count - failures, count))
os.exit(failures == 0 and 0 or 1)
