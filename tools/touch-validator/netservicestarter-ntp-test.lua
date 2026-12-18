-- Lua 5.1 / LuaJIT tests for the hub's clock sync ("codex time sync") in
-- payload/scripts/netservicestarter.lua: the custom NTP servers set in System
-- (/data/codex/ntp_servers.conf) replace the public ones, a server on a route
-- the hub already has is asked without a temporary host route, and a changed
-- setting is picked up within one wait step. A failed sync says plainly what
-- failed (#551): no DNS server, no route to it, a timeout, a refusal.
--
-- Runs the real script in a coroutine with stubbed hub modules. A netlink
-- address event starts the sync task, which is then stepped one sleep at a
-- time. DNS, the UDP socket, /proc/net/route, the saved gateway and
-- os.execute are fakes. No hub is contacted and nothing is written.
--
-- Run from the repo root:
--   luajit tools/touch-validator/netservicestarter-ntp-test.lua

local scriptDir = debug.getinfo(1, "S").source:match("^@(.*/)") or "./"
local repoRoot = scriptDir .. "../.."

local function noop() return nil end
local function anything()
  return setmetatable({}, { __index = function() return noop end })
end

local NTP_EPOCH_OFFSET = 2208988800
local SERVER_TIME = 1790000000            -- 2026-09-21, what every server answers
local HUB_TIME = 0                        -- the hub's clock: unset (1970)

-- The fake hub.
local ntpConf = nil                       -- contents of /data/codex/ntp_servers.conf
-- /proc/net/route as the hub prints it (big-endian MIPS): the Wi-Fi subnet
-- and the private ranges the egress guard keeps; no default route.
local routeLines = {
  "Iface\tDestination\tGateway \tFlags\tRefCnt\tUse\tMetric\tMask\t\tMTU\tWindow\tIRTT",
  "ath0\tC0A80100\t00000000\t0001\t0\t0\t0\tFFFFFF00\t0\t0\t0",
  "ath0\tC0A80000\tC0A80101\t0003\t0\t0\t0\tFFFF0000\t0\t0\t0",
  "ath0\tAC100000\tC0A80101\t0003\t0\t0\t0\tFFF00000\t0\t0\t0",
  "ath0\t0A000000\tC0A80101\t0003\t0\t0\t0\tFF000000\t0\t0\t0",
  "ath0\tE0000000\t00000000\t0001\t0\t0\t0\tF0000000\t0\t0\t0",
}
local dns = {
  ["ntp.example.com"] = "192.168.1.5",
  ["pool.ntp.org"] = "85.209.96.20",
  ["time.google.com"] = "216.239.35.8",
  ["time.cloudflare.com"] = "162.159.200.1",
  ["clock.example"] = "203.0.113.7",
  ["ntp2.example.com"] = "192.168.1.6",
}
local answering = {}                      -- ip -> true when its NTP server answers
local lookups, dnsQueries, queries, executes = {}, {}, {}, {}
local tasks = {}
local resolvConf = "nameserver 192.168.1.1\n" -- contents of /etc/resolv.conf
local dnsError = nil                      -- what the resolver says for a name it can't answer
local logged = {}                         -- every log.notice line, its arguments joined by spaces

local function lineReader(lines)
  local i = 0
  return function() i = i + 1 return lines[i] end
end

local realOpen = io.open
local fakeIo = {
  open = function(path)
    if path == "/data/codex/ntp_servers.conf" then
      if not ntpConf then return nil end
      local body = ntpConf
      return { read = function() return body end, close = noop }
    end
    if path == "/proc/net/route" then
      return { lines = function() return lineReader(routeLines) end, read = function() return routeLines[1] end, close = noop }
    end
    if path == "/var/volatile/codex-default-gateway" then
      return { read = function() return "192.168.1.1" end, close = noop }
    end
    if path == "/etc/resolv.conf" then
      if not resolvConf then return nil end
      local body = resolvConf
      return { read = function() return body end, close = noop }
    end
    if path == "/data/codex/cloud_blocker.conf" then
      return { read = function() return "1" end, close = noop }
    end
    return nil
  end,
}
io.open = fakeIo.open
io.popen = function() return { read = function() return "" end, close = noop } end
fakeIo.popen = io.popen  -- the script reaches io as system.io

local realOs = os
package.loaded["os"] = setmetatable({
  time = function(...) if select("#", ...) == 0 then return HUB_TIME end return realOs.time(...) end,
  execute = function(cmd) executes[#executes + 1] = cmd return 0 end,
}, { __index = realOs })

local netlink = {
  receive = function() return coroutine.yield("need-events") end,
  close = noop,
}
package.preload["system"] = function()
  local s = anything()
  rawset(s, "io", fakeIo)
  rawset(s, "getFirmwareVersion", function() return "4.15.600" end)
  rawset(s, "isMessageRegistered", function() return true end)
  rawset(s, "netlinkOpen", function() return netlink end)
  rawset(s, "addTask", function(name, fn) tasks[name] = fn return name end)
  rawset(s, "taskStatus", function() return "running" end)
  rawset(s, "sleep", function(ms) coroutine.yield(ms) end)
  rawset(s, "uniqueId", function() return "uuid" end)
  return s
end
package.preload["json"] = function() return { encode = function() return "{}" end, decode = noop, null = {} } end
package.preload["log"] = function()
  local logger = { notice = function(...)
    local parts = {}
    for i = 1, select("#", ...) do parts[i] = tostring((select(i, ...))) end
    logged[#logged + 1] = table.concat(parts, " ")
  end, error = function(...) print("script error:", ...) end, warning = noop, debug = noop, info = noop }
  return { logger = function() return logger end }
end
package.preload["tasks.hal.core.hbus"] = function() return { instance = function() return anything() end } end
package.preload["socket.http"] = function() return { request = noop } end
package.preload["socket"] = function()
  local s = anything()
  rawset(s, "dns", {
    toip = function(name)
      lookups[#lookups + 1] = name
      if dns[name] then return dns[name] end
      return nil, dnsError
    end,
  })
  rawset(s, "udp", function()
    local u = { peer = nil, port = nil }
    function u:settimeout(t) self.timeout = t end
    function u:setpeername(ip, port) self.peer = ip self.port = port or 0 return 1 end
    function u:send(data)
      if self.port == 53 then
        local labels, pos = {}, 13
        while pos <= #data do
          local b = string.byte(data, pos)
          if b == 0 then break end
          labels[#labels + 1] = string.sub(data, pos + 1, pos + b)
          pos = pos + b + 1
        end
        self.sent = data
        self.qname = table.concat(labels, ".")
        dnsQueries[#dnsQueries + 1] = { server = self.peer, name = self.qname, timeout = self.timeout }
        return #data
      end
      queries[#queries + 1] = self.peer
      return 48
    end
    function u:receive()
      if self.port == 53 then
        local id = string.byte(self.sent, 1) * 256 + string.byte(self.sent, 2)
        local question = string.sub(self.sent, 13)
        local function packet(rcode, ip)
          local hdr = string.char(math.floor(id / 256), id % 256, 0x81, 0x80 + rcode,
            0, 1, 0, (ip and 1 or 0), 0, 0, 0, 0)
          if not ip then return hdr .. question end
          local a, b, c, d = string.match(ip, "^(%d+)%.(%d+)%.(%d+)%.(%d+)$")
          local rdata = string.char(tonumber(a), tonumber(b), tonumber(c), tonumber(d))
          return hdr .. question .. string.char(0xC0, 0x0C, 0, 1, 0, 1, 0, 0, 0, 60, 0, 4) .. rdata
        end
        if dns[self.qname] then return packet(0, dns[self.qname]) end
        local e = tostring(dnsError or "host not found")
        if e == "timeout" then return nil, "timeout" end
        if string.find(e, "refus", 1, true) then return packet(5, nil) end
        if string.find(e, "host not found", 1, true) then return packet(3, nil) end
        return packet(2, nil)
      end
      if not answering[self.peer] then return nil, "timeout" end
      local t = SERVER_TIME + NTP_EPOCH_OFFSET
      local b = {}
      for i = 4, 1, -1 do b[i] = t % 256 t = math.floor(t / 256) end
      -- LI 0, version 3, mode 4 (server); stratum 2; transmit time at byte 41.
      return string.char(0x1C, 2) .. string.rep("\0", 38) .. string.char(b[1], b[2], b[3], b[4]) .. string.rep("\0", 4)
    end
    function u:close() end
    return u
  end)
  return s
end
package.preload["tasks.connectserver.core.utils"] = function() return anything() end
package.preload["tasks.connectserver.core.engine"] = function() return { registerMessage = noop } end
package.preload["tasks.mfg.core.mfgdata"] = function() return { hasNetwork = true } end
package.preload["tasks.harmonywebservices.core.session"] = function()
  return { setIp = noop, getIp = noop, getAccount = noop }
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
local stockAttr = function(attribute)
  if attribute == "ipaddr" then return "192.168.1.65" end
end
package.preload["common.config"] = function() return { getNetworkAttribute = stockAttr } end
package.preload["works.system"] = function() return { getNetworkAttribute = stockAttr } end

local chunk = assert(loadfile(repoRoot .. "/payload/scripts/netservicestarter.lua"))
local main = coroutine.create(chunk)
local ok, why = coroutine.resume(main)
assert(ok and why == "need-events", "the script didn't reach its netlink loop: " .. tostring(why))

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

local function reset()
  lookups, dnsQueries, queries, executes, logged = {}, {}, {}, {}, {}
end
local function dnsNames()
  local out = {}
  for i, q in ipairs(dnsQueries) do out[i] = q.name end
  return out
end
local function logLine(needle)
  for _, line in ipairs(logged) do
    if string.find(line, needle, 1, true) then return line end
  end
  return nil
end
local function routeAdds()
  local n = 0
  for _, cmd in ipairs(executes) do
    if cmd:match("^route add ") then n = n + 1 end
  end
  return n
end
local function clockSet()
  for _, cmd in ipairs(executes) do
    if cmd:match("^date %-u %-s ") then return true end
  end
  return false
end

-- Boot: Wi-Fi gets its address, which starts the sync task. Nothing set in
-- System: the public servers, each through a temporary host route.
local okE, whyE = coroutine.resume(main, { { family = "inet", msgtype = "newaddr", label = "ath0", address = "192.168.1.65" } })
assert(okE, whyE)
local syncTask = tasks["codex time sync"]
assert(type(syncTask) == "function", "no codex time sync task")
local syncCo = coroutine.create(syncTask)
local function step()
  local ok2, slept = coroutine.resume(syncCo)
  assert(ok2, slept)
  return slept
end

local slept = step()
check("no setting: the public servers are asked, in order",
  table.concat(dnsNames(), ",") == "pool.ntp.org,time.google.com,time.cloudflare.com", table.concat(dnsNames(), ","))
check("clock sync uses our short UDP DNS query, not shared socket.dns.toip",
  #lookups == 0 and #dnsQueries == 3 and dnsQueries[1].timeout == 1,
  string.format("lookups=%d dnsQueries=%d timeout=%s", #lookups, #dnsQueries,
    tostring(dnsQueries[1] and dnsQueries[1].timeout)))
check("no setting: each public server gets a temporary host route", routeAdds() == 3, routeAdds())
check("no setting: no answer leaves the clock alone", not clockSet())
check("a failed sync waits in 30 s steps", slept == 30000, slept)

-- Saved in System while the task waits: the next step notices and asks it.
reset()
ntpConf = "ntp.example.com\n"
answering["192.168.1.5"] = true
step()
check("a changed setting is picked up after one step", dnsQueries[1] and dnsQueries[1].name == "ntp.example.com",
  dnsQueries[1] and dnsQueries[1].name)
check("set: only the configured server is asked", #dnsQueries == 1 and #queries == 1, #dnsQueries .. "/" .. #queries)
check("set: a LAN server is asked directly, with no route add", routeAdds() == 0, routeAdds())
check("set: its answer sets the clock", clockSet())

-- A sync that worked waits for the 6-hour resync, still in steps, and stops
-- early when the setting changes.
reset()
local steps = 0
for _ = 1, 5 do step() steps = steps + 1 end
check("after a good sync no server is asked while waiting", #dnsQueries == 0 and #queries == 0, #dnsQueries)
ntpConf = "clock.example\n"
answering["203.0.113.7"] = true
step()
check("a change during the 6-hour wait is picked up within a step",
  dnsQueries[1] and dnsQueries[1].name == "clock.example", dnsQueries[1] and dnsQueries[1].name)
check("a server off the hub's routes gets a temporary host route", routeAdds() == 1, routeAdds())

-- Comments, blank lines, bad entries and the cap of 3.
reset()
answering = {}
ntpConf = "# local first\n\nntp.example.com, ntp2.example.com\nbad;host\n-bad\n192.168.1.9 clock.example extra.example\n"
step()
check("parsing: comments, blanks and bad entries are skipped; at most 3 servers",
  table.concat(dnsNames(), ",") == "ntp.example.com,ntp2.example.com", table.concat(dnsNames(), ","))
check("parsing: an IPv4 address is asked without a DNS lookup",
  table.concat(queries, ",") == "192.168.1.5,192.168.1.6,192.168.1.9", table.concat(queries, ","))
check("set: the public servers are never asked when servers are set", #queries == 3, #queries)

-- A file with nothing usable in it falls back to the public servers.
reset()
ntpConf = "# nothing here\nbad;host\n"
step()
check("a file with no valid server falls back to the public servers",
  table.concat(dnsNames(), ",") == "pool.ntp.org,time.google.com,time.cloudflare.com", table.concat(dnsNames(), ","))

-- #551: what a failed sync says. The hub on 192.168.1.65, no default route.
-- A new sync runs when the setting changes, so each case asks a new name.
local nameN = 0
local function syncFails(resolv, err)
  nameN = nameN + 1
  reset()
  resolvConf, dnsError = resolv, err
  ntpConf = "unresolvable" .. nameN .. ".example\n"
  step()
  return "unresolvable" .. nameN .. ".example", table.concat(logged, " | ")
end

local name, all = syncFails(nil, nil)
check("no resolver: says there is no DNS server in resolv.conf",
  logLine("cannot resolve " .. name .. ": no DNS server in /etc/resolv.conf"), all)

name, all = syncFails("search local\nnameserver 8.8.8.8\nnameserver 1.1.1.1\n", "timeout")
check("a public resolver with no route to it: says so, naming it",
  logLine("cannot resolve " .. name .. ": no route to the DNS servers 8.8.8.8, 1.1.1.1"), all)

name, all = syncFails("nameserver 192.168.1.1\n", "timeout")   -- on the Wi-Fi subnet: routed
check("a routed resolver that doesn't answer: says timeout",
  logLine("cannot resolve " .. name .. ": the DNS server 192.168.1.1 did not answer (timeout)"), all)
check("a routed resolver that doesn't answer gets one short UDP query",
  #lookups == 0 and #dnsQueries == 1 and dnsQueries[1].server == "192.168.1.1" and
  dnsQueries[1].timeout == 1,
  string.format("lookups=%d dnsQueries=%d timeout=%s", #lookups, #dnsQueries,
    tostring(dnsQueries[1] and dnsQueries[1].timeout)))

name, all = syncFails("nameserver 8.8.8.8\n", "timeout")   -- unrouted, no default route
check("an unrouted resolver is never looked up at all",
  #lookups == 0 and #dnsQueries == 0 and
  logLine("cannot resolve " .. name .. ": no route to the DNS server 8.8.8.8"),
  string.format("lookups=%d dnsQueries=%d logs=%s", #lookups, #dnsQueries, all))

name, all = syncFails("nameserver 192.168.1.1\n", "connection refused")
check("a routed resolver that refuses: says refused",
  logLine("cannot resolve " .. name .. ": the DNS server 192.168.1.1 refused the lookup (connection refused)"), all)

name, all = syncFails("nameserver 192.168.1.1\n", "host not found")
check("any other answer is shown as it came",
  logLine("cannot resolve " .. name .. ": the DNS server 192.168.1.1 could not resolve it (host not found)"), all)

name, all = syncFails("nameserver 10.9.9.9\nnameserver 8.8.8.8\n", "timeout")   -- 10.9.9.9 is in a private range the guard routes
check("one routed resolver among unrouted ones is enough: timeout, not no route",
  logLine("did not answer (timeout)") and not logLine("no route"), all)

-- The guard's host route to the public resolver (a /32 via the gateway) is a route.
table.insert(routeLines, "ath0\t08080808\tC0A80101\t0007\t0\t0\t0\tFFFFFFFF\t0\t0\t0")
name, all = syncFails("nameserver 8.8.8.8\n", "timeout")
check("with the guard's host route to the resolver: a timeout, not no route",
  logLine("cannot resolve " .. name .. ": the DNS server 8.8.8.8 did not answer (timeout)"), all)
table.remove(routeLines)

-- Once the name resolves, the NTP query's own failures read plainly too.
reset()
resolvConf, dnsError = "nameserver 192.168.1.1\n", nil
ntpConf = "clock.example\n"
answering = {}
step()
check("an NTP server that doesn't answer: says timeout, with the name and address",
  logLine("NTP server clock.example (203.0.113.7): no answer within 2 s (timeout)"), table.concat(logged, " | "))

-- Logitech's stock crashlog task deletes every crash log over its own cap of
-- 20 in one non-yielding loop at 15 minutes (13-17 s watchdog stall in the
-- VM). Our startup trim keeps that cap, removing one old file per yield.
do
  local lfsFiles = {}
  for i = 1, 25 do
    lfsFiles[string.format("/cache/crashlog-%025d.json", i)] = 1000 + i
  end
  lfsFiles[string.format("/cache/crashlog-%025d.json", 26)] = 1005.5
  lfsFiles["/cache/keep-me.log"] = 1
  package.loaded["lfs"] = nil
  package.preload["lfs"] = function()
    return {
      dir = function(path)
        assert(path == "/cache")
        local names = {}
        for pathName in pairs(lfsFiles) do
          names[#names + 1] = string.match(pathName, "^/cache/(.*)$")
        end
        local i = 0
        return function() i = i + 1 return names[i] end
      end,
      attributes = function(path)
        if lfsFiles[path] ~= nil then
          return { mode = "file", modification = lfsFiles[path] }
        end
        return nil
      end,
    }
  end
  local trimTask = tasks["codex crashlog trim"]
  check("clock sync starts a yielding crash-log trim task", type(trimTask) == "function")
  if type(trimTask) == "function" then
    local removed, removedPaths = 0, {}
    local osModule = package.loaded["os"]
    local savedRemove = osModule.remove
    osModule.remove = function(path)
      removed = removed + 1
      removedPaths[#removedPaths + 1] = path
      return true
    end
    local trimCo = coroutine.create(trimTask)
    local yields = 0
    while coroutine.status(trimCo) ~= "dead" do
      local ok, why = coroutine.resume(trimCo)
      assert(ok, why)
      if coroutine.status(trimCo) ~= "dead" then yields = yields + 1 end
    end
    osModule.remove = savedRemove
    local expected = {}
    for _, n in ipairs({1, 2, 3, 4, 5, 26}) do
      expected[#expected + 1] = string.format("/cache/crashlog-%025d.json", n)
    end
    check("crash-log trim removes only the 6 oldest crash logs",
      removed == 6 and table.concat(removedPaths, "|") == table.concat(expected, "|"),
      table.concat(removedPaths, "|"))
    check("crash-log trim yields between deletions", yields == 6, tostring(yields))
  end
end

print(string.format("%d/%d checks passed", count - failures, count))
io.open = realOpen
os.exit(failures == 0 and 0 or 1)
