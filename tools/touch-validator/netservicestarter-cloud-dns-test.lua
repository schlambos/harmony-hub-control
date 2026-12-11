-- LuaJIT tests for the cloud blocker's DNS and async-HTTP coverage in
-- payload/scripts/netservicestarter.lua.
--
-- The HTTP guard refuses a cloud URL before any socket is opened, but stock
-- code also asks for a Logitech host by name with no URL at all:
-- tasks/harmonywebservices/core/common.lua's isInternetAvailable() calls
-- socket.dns.toip(prefMgr.environment or "ping.myharmony.com") and
-- works/socket.lua parks the calling task on the resolver for up to
-- DNS_POLL_TIMEOUT (60 s). That lookup never reaches the HTTP guard, so with
-- Logitech's resolvers slow, hanging or gone every caller waited them out.
-- works/http.lua's asyncRequest is the other gap: it calls the raw
-- socket.http request it captured at load, not the guarded works.http.request.
--
-- Loads the script with stubbed hub modules (mfgData.hasNetwork = false, so
-- it only "loads" its transport tasks) and drives socket.dns and socket.http
-- with the blocker on and off, and with Melodious off. No hub is contacted
-- and nothing is written.
--
-- Run from the repo root:
--   luajit tools/touch-validator/netservicestarter-cloud-dns-test.lua

local scriptDir = debug.getinfo(1, "S").source:match("^@(.*/)") or "./"
local repoRoot = scriptDir .. "../.."

local blocker = "1"
local melodiousOff = false
local dnsLookups, httpRequests, asyncRequests, tasks = {}, {}, {}, {}
local notices = {}

local function noop() return nil end
local function anything()
  return setmetatable({}, { __index = function() return noop end })
end

local fakeIo = {
  open = function(path)
    if path == "/etc/melodious-off" or path == "/data/codex/melodious-off" then
      return melodiousOff and { close = noop } or nil
    end
    if path ~= "/data/codex/cloud_blocker.conf" or blocker == nil then return nil end
    return { read = function() return blocker end, close = noop }
  end,
  popen = function() return nil end,
}

package.preload["system"] = function()
  local s = anything()
  rawset(s, "io", fakeIo)
  rawset(s, "getFirmwareVersion", function() return "4.15.600" end)
  rawset(s, "addTask", function(name, fn)
    tasks[#tasks + 1] = { name = name, fn = fn }
    return { name = name }
  end)
  return s
end
package.preload["json"] = function()
  return { encode = function() return "{}" end, decode = noop, null = {} }
end
package.preload["log"] = function()
  local logger = {
    notice = function(...) notices[#notices + 1] = table.concat({...}, " ") end,
    error = noop, warning = noop, debug = noop, info = noop,
  }
  return { logger = function() return logger end }
end
package.preload["tasks.hal.core.hbus"] = function() return { instance = function() return anything() end } end

-- The shared works.http table: request, plus asyncRequest, which calls the raw
-- socket.http request and so never sees the guard's wrapper.
package.preload["socket.http"] = function()
  return {
    request = function(req) httpRequests[#httpRequests + 1] = req return 1, 200, {} end,
    asyncRequest = function(req) asyncRequests[#asyncRequests + 1] = req return true end,
  }
end

-- The shared works.socket table. dns is the LuaSocket dns table
-- works/socket.lua writes its own toip/resolveip onto, so every stock caller
-- of socket.dns.toip goes through this one table.
package.preload["socket"] = function()
  local dns = {
    toip = function(hostname, timeout)
      dnsLookups[#dnsLookups + 1] = { hostname = hostname, timeout = timeout }
      return "203.0.113.7", { ip = { "203.0.113.7" } }
    end,
    resolveip = function(hostname, timeout)
      dnsLookups[#dnsLookups + 1] = { hostname = hostname, timeout = timeout, resolveip = true }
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
  return { registerMessage = noop, processMessage = noop }
end
package.preload["tasks.mfg.core.mfgdata"] = function() return { hasNetwork = false } end
for _, name in ipairs({
  "tasks.harmonywebservices.apihandler.resource",
  "tasks.setup.apihandler.sync",
  "tasks.harmonywebservices.core.preferencemanager",
  "tasks.harmonywebservices.core.session",
  "tasks.harmonywebservices.core.resourcemanager",
  "tasks.harmonywebservices.core.statedigest",
  "tasks.harmonyengine.apihandler.harmonyengine",
  "tasks.setup.apihandler.firmware",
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

local function reset()
  dnsLookups, httpRequests, asyncRequests, tasks = {}, {}, {}, {}
end

-- ---------------------------------------------------------------- the guard
reset()
check("the DNS guard is installed on the shared dns table",
  type(socket.dns) == "table" and socket.dns.__codexCloudDnsGuard == true)
check("the async HTTP guard is installed on the shared http table",
  type(http.asyncRequest) == "function" and http.__codexCloudAsyncGuard == true)

-- Blocker on: the stock online check's lookup is refused before the resolver
-- is ever queued, with the same clean failure the HTTP guard returns.
blocker, melodiousOff = "1", false
reset()
local ip, err = socket.dns.toip("ping.myharmony.com")
check("blocker on: ping.myharmony.com is refused without a lookup",
  ip == nil and err == "host not found" and #dnsLookups == 0, tostring(err))
reset()
ip, err = socket.dns.resolveip("ping.myharmony.com")
check("blocker on: resolveip of a cloud host is refused without a lookup",
  ip == nil and err == "host not found" and #dnsLookups == 0, tostring(err))

-- Every host the stock code or a cached discovery record can name.
for _, host in ipairs({
  "ping.myharmony.com",
  "svcs.myharmony.com",
  "lb-svcs.myharmony.com",
  "sus.dhg.myharmony.com",
  "tobasco.dynamite.myharmony.com",
  "MYHARMONY.COM",
  "myharmony.com.",
  "www.logitech.com",
  "logitechharmony.com",
  "pubsub.pubnub.com",
  "ps.pndsn.com.pubnub.net",
}) do
  reset()
  ip = socket.dns.toip(host)
  check("blocker on: " .. host .. " is refused", ip == nil and #dnsLookups == 0)
end

-- A lookup that is not Logitech's still happens: the hub's own NTP sync and
-- every LAN device name must keep resolving.
for _, host in ipairs({ "pool.ntp.org", "time.google.com", "time.cloudflare.com", "192.168.1.10" }) do
  reset()
  ip = socket.dns.toip(host, 10000)
  check("blocker on: " .. host .. " still resolves",
    ip == "203.0.113.7" and #dnsLookups == 1 and dnsLookups[1].hostname == host and
    dnsLookups[1].timeout == 10000)
end

-- A non-string argument must not crash the wrapper.
reset()
ip, err = socket.dns.toip(nil)
check("blocker on: a nil hostname goes to the stock lookup",
  ip == "203.0.113.7" and #dnsLookups == 1)

-- Blocker off: the stock lookup runs.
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
-- works/http.lua answers a failure from its own task; ours does the same.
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
reset()
body, code = http.request("http://192.168.1.10/sonos")
check("blocker on: a synchronous LAN request still goes out",
  body == 1 and code == 200 and #httpRequests == 1)

print(string.format("%d/%d checks passed", count - failures, count))
os.exit(failures == 0 and 0 or 1)
