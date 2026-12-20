-- Lua 5.1 / LuaJIT tests for the "codex lan advertise" part of
-- payload/scripts/netservicestarter.lua: while a USB Ethernet adapter carries
-- the hub's local traffic (usb_eth_service.sh's /var/run/codex-lan-dev), the
-- hub's session address (the SSDP reply's LOCATION, among others) is the
-- cable's and the cable joins the SSDP group; otherwise the stock behaviour
-- stays, except that a missing address or one on an adapter not carrying local
-- traffic goes back to Wi-Fi's.
--
-- Runs the real script in a coroutine with stubbed hub modules: the netlink
-- loop gets scripted events, and the advertise task is stepped one pass at a
-- time. ifconfig, the lan-dev file, /proc/net/route, the session and the UDP
-- socket are fakes. No hub is contacted and nothing is written.
--
-- Run from the repo root:
--   luajit tools/touch-validator/netservicestarter-lan-advertise-test.lua

local scriptDir = debug.getinfo(1, "S").source:match("^@(.*/)") or "./"
local repoRoot = scriptDir .. "../.."

local function noop() return nil end
local function anything()
  return setmetatable({}, { __index = function() return noop end })
end

-- The fake hub.
local lanDevFile = nil                    -- contents of /var/run/codex-lan-dev
local routes = { "ath0" }                 -- interfaces with a route in /proc/net/route
local ifconfigAddr = {}                   -- what `ifconfig <dev>` shows
local sessionIp, setIpCalls = nil, 0
local syncThrowMsg = nil
local joins, closes, joinFails = {}, 0, false
local tasks = {}
local melodiousOffFile = false            -- /etc/melodious-off present
local logEntries = {}
local function recordLog(level, ...)
  local parts = {}
  for i = 1, select("#", ...) do
    parts[i] = tostring(select(i, ...))
  end
  logEntries[#logEntries + 1] = { level = level, text = table.concat(parts, " ") }
end

local realOpen = io.open
local fakeIo = {
  open = function(path, mode)
    if path == "/var/run/codex-lan-dev" then
      if not lanDevFile then return nil end
      return { read = function() return lanDevFile end, close = noop }
    end
    if path == "/proc/net/route" then
      local lines = { "Iface\tDestination\tGateway" }
      for _, dev in ipairs(routes) do lines[#lines + 1] = dev .. "\t0058A8C0\t00000000\t0001" end
      local i = 0
      return {
        lines = function() return function() i = i + 1 return lines[i] end end,
        read = function() return lines[1] end,
        close = noop,
      }
    end
    if path == "/etc/melodious-off" and melodiousOffFile then
      return { read = function() return "" end, close = noop }
    end
    if path == "/data/codex/cloud_blocker.conf" then
      return { read = function() return "1" end, close = noop }
    end
    return nil
  end,
}
io.open = fakeIo.open
local popens = 0
io.popen = function(cmd)
  local dev = cmd:match("^ifconfig (%S+)")
  popens = popens + 1
  local out = dev and ifconfigAddr[dev] and
    (dev .. "      Link encap:Ethernet\n          inet addr:" .. ifconfigAddr[dev] .. "  Bcast:x  Mask:255.255.255.0\n") or ""
  return { read = function() return out end, close = noop }
end
fakeIo.popen = io.popen  -- the script reaches io as system.io

local netlink = {
  receive = function() return coroutine.yield("need-events") end,
  close = noop,
}
local loadedTasks = {}
package.preload["system"] = function()
  local s = anything()
  rawset(s, "io", fakeIo)
  rawset(s, "getFirmwareVersion", function() return "4.15.600" end)
  rawset(s, "isMessageRegistered", function() return true end)
  rawset(s, "netlinkOpen", function() return netlink end)
  rawset(s, "addTask", function(name, fn) tasks[name] = fn return name end)
  rawset(s, "taskStatus", function() return "running" end)
  rawset(s, "sleep", function() coroutine.yield("slept") end)
  rawset(s, "uniqueId", function() return "uuid" end)
  rawset(s, "loadTask", function(path) loadedTasks[#loadedTasks + 1] = path return path end)
  return s
end
package.preload["json"] = function() return { encode = function() return "{}" end, decode = noop, null = {} } end
package.preload["log"] = function()
  local logger = {
    notice = function(...) recordLog("notice", ...) end,
    error = function(...) recordLog("error", ...) print("script error:", ...) end,
    warning = function(...) recordLog("warning", ...) end,
    information = function(...) recordLog("information", ...) end,
    debug = noop,
    info = noop,
  }
  return { logger = function() return logger end }
end
package.preload["tasks.hal.core.hbus"] = function() return { instance = function() return anything() end } end
package.preload["socket.http"] = function() return { request = noop } end
package.preload["socket"] = function()
  local s = anything()
  rawset(s, "udp", function()
    local u = {}
    function u:setoption(name, opt)
      if name ~= "ip-add-membership" or joinFails then return nil, "fail" end
      joins[#joins + 1] = opt.multiaddr .. "@" .. opt.interface
      return 1
    end
    function u:close() closes = closes + 1 end
    return u
  end)
  return s
end
package.preload["tasks.connectserver.core.utils"] = function() return anything() end
package.preload["tasks.connectserver.core.engine"] = function() return { registerMessage = noop } end
package.preload["tasks.mfg.core.mfgdata"] = function() return { hasNetwork = true } end
package.preload["tasks.harmonywebservices.core.session"] = function()
  return {
    setIp = function(ip) sessionIp = ip setIpCalls = setIpCalls + 1 end,
    getIp = function()
      if syncThrowMsg then error(syncThrowMsg) end
      return sessionIp
    end,
    getAccount = noop,
  }
end
for _, name in ipairs({
  "tasks.harmonywebservices.apihandler.resource",
  "tasks.setup.apihandler.sync",
  "tasks.harmonywebservices.core.preferencemanager",
  "tasks.harmonywebservices.core.resourcemanager",
  "tasks.crashlog.apihandler.usagelog",
}) do
  package.preload[name] = function() return anything() end
end

-- common/config.lua's getNetworkAttribute: always ath0's (stock), and
-- works.system's copy of it.
local stockAttr = function(attribute)
  if attribute == "ipaddr" then return ifconfigAddr.ath0 end
  if attribute == "macaddr" then return "00:04:20:00:00:01" end
end
local config = { getNetworkAttribute = stockAttr }
local workssystem = { getNetworkAttribute = stockAttr }
package.preload["common.config"] = function() return config end
package.preload["works.system"] = function() return workssystem end

local chunk = assert(loadfile(repoRoot .. "/payload/scripts/netservicestarter.lua"))
local main = coroutine.create(chunk)
local ok, why = coroutine.resume(main)
assert(ok and why == "need-events", "the script didn't reach its netlink loop: " .. tostring(why))

local function event(msgtype, label, address)
  local ok2, why2 = coroutine.resume(main, { { family = "inet", msgtype = msgtype, label = label, address = address } })
  assert(ok2, why2)
end
local advertise = tasks["codex lan advertise"]
assert(type(advertise) == "function", "no codex lan advertise task")
local advertiseCo = coroutine.create(advertise)
local function pass()
  local ok2, why2 = coroutine.resume(advertiseCo)
  assert(ok2 and why2 == "slept", tostring(why2))
end

local failures, count = 0, 0
local function check(name, cond, detail)
  count = count + 1
  if cond then
    print("PASS " .. name)
  else
    failures = failures + 1
    print("FAIL " .. name .. (detail ~= nil and (" (" .. tostring(detail) .. ")") or ""))
  end
end

local WIFI, CABLE = "192.168.1.65", "192.168.1.50"

-- Boot: Wi-Fi first, as stock.
ifconfigAddr.ath0 = WIFI
event("newaddr", "ath0", WIFI)
pass()
check("Wi-Fi only: the hub's address is Wi-Fi's, as stock", sessionIp == WIFI, sessionIp)
check("Wi-Fi only: no SSDP membership of its own", #joins == 0, #joins)
check("Wi-Fi only: getNetworkAttribute(ipaddr) is stock (Wi-Fi's)",
  config.getNetworkAttribute("ipaddr") == WIFI and workssystem.getNetworkAttribute("ipaddr") == WIFI)
local before = setIpCalls
pass(); pass()
check("Wi-Fi only: nothing changes pass after pass", setIpCalls == before, setIpCalls - before)

-- The adapter gets an address but doesn't carry local traffic yet (gateway
-- check pending, or another network): stock would advertise it.
ifconfigAddr.eth2 = CABLE
routes = { "ath0", "eth2" }
event("newaddr", "eth2", CABLE)
check("an adapter not carrying local traffic isn't advertised", sessionIp == WIFI, sessionIp)

-- The worker hands it the LAN.
lanDevFile = "eth2"
pass()
check("cable carrying local traffic: the hub's address is the cable's", sessionIp == CABLE, sessionIp)
check("cable carrying local traffic: getNetworkAttribute(ipaddr) is the cable's, in both modules",
  config.getNetworkAttribute("ipaddr") == CABLE and workssystem.getNetworkAttribute("ipaddr") == CABLE,
  config.getNetworkAttribute("ipaddr"))
check("cable carrying local traffic: the MAC address stays Wi-Fi's",
  config.getNetworkAttribute("macaddr") == "00:04:20:00:00:01")
check("cable carrying local traffic: SSDP group joined on the cable's address",
  joins[#joins] == "239.255.255.250@" .. CABLE, joins[#joins])
local joined = #joins
pass(); pass()
check("the membership is kept, not joined again each pass", #joins == joined and closes == 0, #joins .. "/" .. closes)

-- Wi-Fi reconnects (the stock handler sets its address): the cable's stays.
event("newaddr", "ath0", WIFI)
check("a Wi-Fi reconnect doesn't take the address back", sessionIp == CABLE, sessionIp)

-- Wi-Fi drops its address: stock clears the session address.
event("deladdr", "ath0", WIFI)
check("a Wi-Fi deladdr doesn't clear the cable's address", sessionIp == CABLE, sessionIp)
ifconfigAddr.ath0 = nil

-- Local traffic back on Wi-Fi.
ifconfigAddr.ath0 = WIFI
event("newaddr", "ath0", WIFI)
lanDevFile = nil
pass()
check("hand-back: the hub's address is Wi-Fi's again", sessionIp == WIFI, sessionIp)
check("hand-back: the cable's SSDP membership is dropped", closes == 1, closes)
check("hand-back: getNetworkAttribute(ipaddr) is Wi-Fi's again", config.getNetworkAttribute("ipaddr") == WIFI)

-- The adapter loses its address: stock clears the session address.
ifconfigAddr.eth2 = nil
routes = { "ath0" }
event("deladdr", "eth2", CABLE)
check("an adapter's deladdr doesn't leave the hub without an address", sessionIp == WIFI, sessionIp)

-- An address no netlink event reported: found with ifconfig, once.
ifconfigAddr.eth2 = CABLE
routes = { "ath0", "eth2" }
lanDevFile = "eth2"
popens = 0
pass()
check("a missed newaddr: the cable's address comes from ifconfig", sessionIp == CABLE, sessionIp)
pass(); pass()
check("ifconfig is read once, not every pass", popens == 1, popens)

-- A refused join is tried again on the next pass.
lanDevFile = nil
pass()
joinFails = true
lanDevFile = "eth2"
local n = #joins
pass()
check("a refused join keeps nothing", #joins == n, #joins)
joinFails = false
pass()
check("a refused join is tried again", #joins == n + 1, #joins)

-- A batch whose first IPv4 event is Wi-Fi's: the stock loop hands only that
-- one to handleEvent, but the cable renumbering later in the batch counts.
local CABLE2 = "192.168.1.51"
ifconfigAddr.eth2 = CABLE2
local okb, whyb = coroutine.resume(main, {
  { family = "inet", msgtype = "newaddr", label = "ath0", address = WIFI },
  { family = "inet", msgtype = "deladdr", label = "eth2", address = CABLE },
  { family = "inet", msgtype = "newaddr", label = "eth2", address = CABLE2 },
})
assert(okb, whyb)
pass()
check("a mixed batch: the cable's new address is advertised", sessionIp == CABLE2, sessionIp)
check("a mixed batch: the SSDP group follows it", joins[#joins] == "239.255.255.250@" .. CABLE2, joins[#joins])
check("a mixed batch: getNetworkAttribute(ipaddr) follows it", config.getNetworkAttribute("ipaddr") == CABLE2)

-- A bogus lan-dev name is ignored (same rule as the egress guard).
lanDevFile = "br0; reboot"
pass()
check("a bogus lan-dev name falls back to Wi-Fi", sessionIp == WIFI, sessionIp)

-- Wi-Fi absent (the VM has only eth0): a failed ifconfig lookup is cached,
-- not forked by the 5 s advertise task on every pass. Each failed run writes
-- a crash log to /cache, feeding the stock crashlog cleanup stall.
lanDevFile = nil
routes = { "eth0" }
ifconfigAddr.ath0 = nil
event("deladdr", "ath0", WIFI)
popens = 0
pass(); pass()
check("an absent Wi-Fi interface: ifconfig is not run every pass", popens == 0, popens)
ifconfigAddr.ath0 = WIFI
event("newaddr", "ath0", WIFI)
check("an absent Wi-Fi interface: a later newaddr is advertised again", sessionIp == WIFI, sessionIp)

-- A5: repeating failure suppression in codex lan advertise (never log.error/
-- warning/information; log first failure at notice, suppress repeats with a
-- counter, log one notice with the suppressed count on recovery).
local function clearLogs()
  for i = #logEntries, 1, -1 do logEntries[i] = nil end
end
local function countCrashLevelLogs()
  local n = 0
  for _, e in ipairs(logEntries) do
    if e.level == "error" or e.level == "warning" or e.level == "information" then
      n = n + 1
    end
  end
  return n
end

clearLogs()
syncThrowMsg = "simulated sync boom"
pass()
check("A5 first failure: zero crash-level logs", countCrashLevelLogs() == 0, countCrashLevelLogs())
check("A5 first failure: exactly one notice logged",
  #logEntries == 1 and logEntries[1].level == "notice" and
  logEntries[1].text:find("codex lan advertise failed:", 1, true) ~= nil and
  logEntries[1].text:find("simulated sync boom", 1, true) ~= nil,
  logEntries[1] and (logEntries[1].level .. ": " .. logEntries[1].text) or "none")

-- Three repeated failures stay completely silent.
pass(); pass(); pass()
check("A5 repeated failures: still zero crash-level logs", countCrashLevelLogs() == 0, countCrashLevelLogs())
check("A5 repeated failures: repeats suppressed (still 1 notice total)", #logEntries == 1, #logEntries)

-- Recovery logs one notice line carrying the suppressed repeat count (3).
syncThrowMsg = nil
pass()
check("A5 recovery: zero crash-level logs", countCrashLevelLogs() == 0, countCrashLevelLogs())
check("A5 recovery: one notice logged with suppressed count 3",
  #logEntries == 2 and logEntries[2].level == "notice" and
  logEntries[2].text:find("codex lan advertise recovered", 1, true) ~= nil and
  logEntries[2].text:find("3", 1, true) ~= nil,
  logEntries[2] and (logEntries[2].level .. ": " .. logEntries[2].text) or "none")

-- Steady healthy passes after recovery stay silent.
pass(); pass()
check("A5 post-recovery healthy passes: no extra log lines", #logEntries == 2, #logEntries)

-- A new failure after recovery logs once again, and immediate recovery reports 0 repeats.
syncThrowMsg = "second boom"
pass()
check("A5 second outage: logs first failure notice again",
  #logEntries == 3 and logEntries[3].level == "notice" and
  logEntries[3].text:find("second boom", 1, true) ~= nil,
  logEntries[3] and logEntries[3].text or "none")
syncThrowMsg = nil
pass()
check("A5 second recovery: logs recovery notice with 0 suppressed",
  #logEntries == 4 and logEntries[4].level == "notice" and
  logEntries[4].text:find("codex lan advertise recovered", 1, true) ~= nil and
  logEntries[4].text:find("0", 1, true) ~= nil,
  logEntries[4] and logEntries[4].text or "none")
check("A5 overall: zero crash-level logs across all failure/recovery cycles",
  countCrashLevelLogs() == 0, countCrashLevelLogs())

-- Melodious off (/etc/melodious-off): a fresh run of the script installs
-- neither part, and the netlink handlers keep the stock session address and
-- join nothing, even with a stale lan-dev file naming the cable.
melodiousOffFile = true
tasks = {}
local offConfig = { getNetworkAttribute = stockAttr }
local offWorks = { getNetworkAttribute = stockAttr }
package.loaded["common.config"], package.loaded["works.system"] = nil, nil
package.preload["common.config"] = function() return offConfig end
package.preload["works.system"] = function() return offWorks end
sessionIp = nil
ifconfigAddr.ath0, ifconfigAddr.eth2 = WIFI, CABLE
routes = { "ath0", "eth2" }
lanDevFile = "eth2"
local offMain = coroutine.create(assert(loadfile(repoRoot .. "/payload/scripts/netservicestarter.lua")))
local okOff, whyOff = coroutine.resume(offMain)
assert(okOff and whyOff == "need-events", "the script didn't reach its netlink loop: " .. tostring(whyOff))
local offJoins = #joins
local function offEvent(msgtype, label, address)
  local ok2, why2 = coroutine.resume(offMain, { { family = "inet", msgtype = msgtype, label = label, address = address } })
  assert(ok2, why2)
end
check("Melodious off: no codex lan advertise task", tasks["codex lan advertise"] == nil)
check("Melodious off: getNetworkAttribute is left stock, in both modules",
  offConfig.getNetworkAttribute == stockAttr and offWorks.getNetworkAttribute == stockAttr)
offEvent("newaddr", "ath0", WIFI)
offEvent("newaddr", "eth2", CABLE)
check("Melodious off: the hub's address is the last newaddr's, as stock", sessionIp == CABLE, sessionIp)
offEvent("deladdr", "ath0", WIFI)
check("Melodious off: a deladdr clears it, as stock", sessionIp == nil, sessionIp)
check("Melodious off: no SSDP group joined", #joins == offJoins, #joins - offJoins)

-- SSDP multicast responder: start it only on the LAN interface. On a
-- non-LAN interface (the VM's eth0 with no ath0) Logitech's responder logs
-- a CRASHLOG error every 10 s, filling /cache until the stock crashlog task
-- deletes them in one 12 s non-yielding loop.
do
  melodiousOffFile = false
  tasks = {}
  loadedTasks = {}
  lanDevFile = nil
  routes = { "ath0" }
  ifconfigAddr.ath0 = WIFI
  sessionIp = nil
  local ethMain = coroutine.create(assert(loadfile(repoRoot .. "/payload/scripts/netservicestarter.lua")))
  local okE, whyE = coroutine.resume(ethMain)
  assert(okE and whyE == "need-events", "the script didn't reach its netlink loop: " .. tostring(whyE))
  local okN, whyN = coroutine.resume(ethMain,
    { { family = "inet", msgtype = "newaddr", label = "eth0", address = "10.0.2.15" } })
  assert(okN, whyN)
  local startedOnEth0 = false
  for _, path in ipairs(loadedTasks) do
    if string.find(path, "ssdpdiscovery", 1, true) then startedOnEth0 = true end
  end
  check("SSDP responder is not started on a non-LAN interface", not startedOnEth0,
    table.concat(loadedTasks, ","))
  local okA, whyA = coroutine.resume(ethMain,
    { { family = "inet", msgtype = "newaddr", label = "ath0", address = WIFI } })
  assert(okA, whyA)
  local startedOnLan = false
  for _, path in ipairs(loadedTasks) do
    if string.find(path, "ssdpdiscovery", 1, true) then startedOnLan = true end
  end
  check("SSDP responder is started on the LAN interface", startedOnLan,
    table.concat(loadedTasks, ","))
end

print(string.format("%d/%d checks passed", count - failures, count))
io.open = realOpen
os.exit(failures == 0 and 0 or 1)
