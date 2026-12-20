-- Lua 5.1 / LuaJIT tests for the fire-and-forget connectUtils.broadcastEvent
-- wrap installed by payload/scripts/netservicestarter.lua (A3).
--
-- Loads the real stock tasks/connectserver/core/utils.lua from re/luaworks/
-- when present locally (and also runs against a minimal module(..., package.seeall)
-- model so CI, where re/ is untracked, exercises the exact same real
-- netservicestarter.lua wrap paths).
--
-- Checks:
--   (a) wrapped broadcastEvent, directBroadcast, and no-error/nil-clientId
--       sendResponse call system.broadcastMessageNoWarning and never sendMessage;
--   (b) queued message name and payload are deep-equal to stock, including
--       targeted clientId and nil request -> {};
--   (c) directResponse (and error-bearing sendResponse) still uses sendMessage;
--   (d) Firmware 4.11.6 fallback: missing broadcastMessageNoWarning keeps stock;
--   (e) red-test proof: putting the stock broadcastEvent body back fails the
--       fire-and-forget invariant check;
--   (f) idempotence guard (double load), install timing (before any transport
--       task or netlink loop starts), cloud_blocker=0 (still installed), and
--       /etc/melodious-off (left stock).
--
-- Run from the repo root:
--   luajit tools/touch-validator/netservicestarter-broadcast-wrap-test.lua

local scriptDir = debug.getinfo(1, "S").source:match("^@(.*/)") or "./"
local repoRoot = scriptDir .. "../.."

local function noop() return nil end
local function anything()
  return setmetatable({}, { __index = function() return noop end })
end

local function fileExists(path)
  local f = io.open(path, "r")
  if f then f:close() return true end
  return false
end

local function findRealUtilsPath()
  local candidates = {
    repoRoot .. "/re/luaworks/tasks/connectserver/core/utils.lua",
    repoRoot .. "/../re/luaworks/tasks/connectserver/core/utils.lua",
  }
  local envDir = os.getenv("STOCK_LUAWORKS_DIR")
  if envDir and envDir ~= "" then
    table.insert(candidates, 1, envDir .. "/tasks/connectserver/core/utils.lua")
  end
  for _, p in ipairs(candidates) do
    if fileExists(p) then
      return p
    end
  end
  return nil
end

local function deepEqual(a, b, path)
  path = path or "root"
  if type(a) ~= type(b) then
    return false, string.format("%s: type %s ~= %s", path, type(a), type(b))
  end
  if type(a) ~= "table" then
    if a ~= b then
      return false, string.format("%s: %s ~= %s", path, tostring(a), tostring(b))
    end
    return true
  end
  for k, v in pairs(a) do
    local ok, err = deepEqual(v, b[k], path .. "." .. tostring(k))
    if not ok then return false, err end
  end
  for k in pairs(b) do
    if a[k] == nil then
      return false, string.format("%s.%s: extra key in second table", path, tostring(k))
    end
  end
  return true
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

-- Build a fresh Lua module environment and load either the real stock
-- re/luaworks/tasks/connectserver/core/utils.lua or a clean-room model of its
-- module((...), package.seeall) public API.
local function newHarness(opts)
  opts = opts or {}
  local sendCalls = {}
  local broadcastCalls = {}
  local loadTaskEvents = {}
  local netlinkOpenedWhileWrapped = nil
  local loadTaskWrappedStates = {}

  local modulesToReset = {
    "system", "works.system", "json", "log", "base64",
    "socket", "socket.http", "common.config",
    "tasks.connectserver.core.utils",
    "tasks.connectserver.core.engine",
    "tasks.hal.core.hbus",
    "tasks.mfg.core.mfgdata",
    "tasks.harmonywebservices.apihandler.resource",
    "tasks.setup.apihandler.sync",
    "tasks.harmonywebservices.core.preferencemanager",
    "tasks.harmonywebservices.core.resourcemanager",
    "tasks.harmonywebservices.core.session",
    "tasks.harmonywebservices.core.statedigest",
    "tasks.crashlog.apihandler.usagelog",
  }
  for _, name in ipairs(modulesToReset) do
    package.loaded[name] = nil
    package.preload[name] = nil
  end
  -- Clear any global created by Lua 5.1 module("tasks.connectserver.core.utils", ...)
  _G.tasks = nil

  local fakeIo = {
    open = function(path)
      if path == "/etc/melodious-off" and opts.melodiousOff then
        return { read = function() return "" end, close = noop }
      end
      if path == "/data/codex/cloud_blocker.conf" then
        local v = opts.cloudBlockerOff and "0" or "1"
        return { read = function() return v end, close = noop }
      end
      return nil
    end,
    popen = function() return { read = function() return "" end, close = noop } end,
  }

  local sys = {
    io = fakeIo,
    sendMessage = function(msg, payload)
      sendCalls[#sendCalls + 1] = { msg = msg, payload = payload }
      return true
    end,
    getFirmwareVersion = function() return opts.fw4116 and "4.11.6" or "4.15.600" end,
    isMessageRegistered = function() return true end,
    addTask = function(name, fn) return name end,
    taskStatus = function() return "running" end,
    sleep = function() coroutine.yield("slept") end,
    yield = function() coroutine.yield("yielded") end,
    yieldSocketRecv = function() coroutine.yield("need-events") end,
    uniqueId = function() return "uuid-1" end,
    broadcastMessageExceptMeNoWarning = noop,
    tiggleWatchDog = noop,
    getNetworkAttribute = function() return nil end,
  }
  if not opts.fw4116 then
    sys.broadcastMessageNoWarning = function(msg, payload)
      broadcastCalls[#broadcastCalls + 1] = { msg = msg, payload = payload }
      return true
    end
  end
  sys.netlinkOpen = function()
    local u = package.loaded["tasks.connectserver.core.utils"]
    netlinkOpenedWhileWrapped = (type(u) == "table" and rawget(u, "__codexFireAndForgetBroadcast") == true)
    return {
      receive = function() return coroutine.yield("need-events") end,
      close = noop,
    }
  end
  sys.loadTask = function(path)
    local u = package.loaded["tasks.connectserver.core.utils"]
    loadTaskEvents[#loadTaskEvents + 1] = path
    loadTaskWrappedStates[path] = (type(u) == "table" and rawget(u, "__codexFireAndForgetBroadcast") == true)
    return path
  end

  package.preload["system"] = function() return sys end
  package.preload["works.system"] = function() return sys end
  package.preload["base64"] = function() return { decode = function(x) return x end } end
  package.preload["json"] = function()
    return {
      encode = function(x) return tostring(x) end,
      decode = function() return {} end,
      null = {},
    }
  end
  package.preload["log"] = function()
    local logger = {
      notice = noop, error = noop, warning = noop, debug = noop,
      information = noop, bt = function() return "" end, loggly = {},
    }
    return { logger = function() return logger end }
  end
  package.preload["socket"] = function() return anything() end
  package.preload["socket.http"] = function() return { request = noop } end
  package.preload["common.config"] = function() return { getNetworkAttribute = noop } end
  package.preload["tasks.hal.core.hbus"] = function() return { instance = function() return anything() end } end
  package.preload["tasks.connectserver.core.engine"] = function() return { registerMessage = noop } end
  package.preload["tasks.mfg.core.mfgdata"] = function()
    return { hasNetwork = opts.hasNetwork ~= false }
  end
  package.preload["tasks.harmonywebservices.core.session"] = function()
    return { getIp = noop, setIp = noop, getAccount = noop }
  end
  for _, name in ipairs({
    "tasks.harmonywebservices.apihandler.resource",
    "tasks.setup.apihandler.sync",
    "tasks.harmonywebservices.core.preferencemanager",
    "tasks.harmonywebservices.core.resourcemanager",
    "tasks.harmonywebservices.core.statedigest",
    "tasks.crashlog.apihandler.usagelog",
  }) do
    package.preload[name] = function() return anything() end
  end

  if opts.realUtilsPath then
    package.preload["tasks.connectserver.core.utils"] = function(modname)
      local chunk = assert(loadfile(opts.realUtilsPath))
      return chunk(modname)
    end
  else
    -- Clean-room model matching stock module((...), package.seeall) lookup
    -- semantics so CI (without untracked re/) still exercises the full wrap.
    package.preload["tasks.connectserver.core.utils"] = function(modname)
      local chunk = assert(loadstring([[
        module((...), package.seeall)
        local system = require("system")
        function createResponse(cmd, errorCode, errorString, body, identity, binary)
          local data = { cmd = cmd }
          if errorCode then data.errorCode = errorCode end
          if errorString then data.errorString = errorString end
          if body then data.body = body end
          if identity then data.identity = identity end
          if binary then data.binary = binary end
          return { data = data }
        end
        function directResponse(clientId, cmd, errorCode, errorString, body, id, request)
          request = request or {}
          local response = createResponse(cmd, errorCode, errorString, body)
          system.sendMessage("connectserver_send_response", {
            clientId = clientId, id = id, request = request, response = response
          })
        end
        function broadcastEvent(cmd, body, id, request, clientId)
          request = request or {}
          local response = createResponse(cmd, nil, nil, body)
          system.sendMessage("connectserver_broadcast_event", {
            clientId = clientId, id = id, request = request, response = response
          })
        end
        function directBroadcast(clientId, cmd, body, id, request)
          broadcastEvent(cmd, body, id, request, clientId)
        end
        function sendResponse(clientId, cmd, errorCode, errorString, body, id, request)
          if clientId then
            if not errorCode and not errorString then
              directBroadcast(clientId, cmd, body, id, request)
            else
              directResponse(clientId, cmd, errorCode, errorString, body, id, request)
            end
          else
            broadcastEvent(cmd, body, id, request)
          end
        end
      ]], "@mock-connectserver-utils.lua"))
      return chunk(modname)
    end
  end

  local utils = require("tasks.connectserver.core.utils")

  local function resetCalls()
    for i = #sendCalls, 1, -1 do sendCalls[i] = nil end
    for i = #broadcastCalls, 1, -1 do broadcastCalls[i] = nil end
  end

  local function runNetServiceStarter()
    local chunk = assert(loadfile(repoRoot .. "/payload/scripts/netservicestarter.lua"))
    local co = coroutine.create(chunk)
    local ok, why = coroutine.resume(co)
    assert(ok, "netservicestarter.lua failed: " .. tostring(why))
    return co, why
  end

  return {
    utils = utils,
    sys = sys,
    sendCalls = sendCalls,
    broadcastCalls = broadcastCalls,
    resetCalls = resetCalls,
    runNetServiceStarter = runNetServiceStarter,
    getNetlinkWrapped = function() return netlinkOpenedWhileWrapped end,
    getLoadTaskEvents = function() return loadTaskEvents end,
    getLoadTaskWrappedStates = function() return loadTaskWrappedStates end,
  }
end

-- Core invariant checked on both the wrapped broadcastEvent (must PASS) and
-- with the stock broadcastEvent put back (must FAIL — red-test proof).
local function assertFireAndForgetContract(h)
  h.resetCalls()
  h.utils.broadcastEvent("connect.stateDigest?notify", '{"activityId":"-1"}', nil, { noHttpResponse = true })
  if #h.sendCalls ~= 0 then
    return false, "broadcastEvent called sendMessage (" .. tostring(#h.sendCalls) .. " times)"
  end
  if #h.broadcastCalls ~= 1 then
    return false, "broadcastEvent did not call broadcastMessageNoWarning (" .. tostring(#h.broadcastCalls) .. " times)"
  end
  h.resetCalls()
  h.utils.sendResponse("client-99", "harmony.engine?changeChannelFinished", nil, nil, "errorCode=565", "req-7", { headers = { origin = "lan" } })
  if #h.sendCalls ~= 0 or #h.broadcastCalls ~= 1 then
    return false, "no-error sendResponse did not route via broadcastMessageNoWarning"
  end
  return true
end

local function runSuite(label, realUtilsPath)
  print("--- suite: " .. label .. " ---")

  -- 1. Capture stock payloads BEFORE netservicestarter.lua wraps broadcastEvent.
  local h = newHarness({ realUtilsPath = realUtilsPath })
  local stockBroadcastEvent = h.utils.broadcastEvent
  local stockDirectResponse = h.utils.directResponse

  local cases = {
    {
      name = "all-client broadcast with explicit request",
      invoke = function(u)
        return u.broadcastEvent("connect.stateDigest?notify", '{"activityId":"123"}', "id-1", { noHttpResponse = true })
      end,
    },
    {
      name = "all-client broadcast with nil request (defaults to {})",
      invoke = function(u)
        return u.broadcastEvent("setup.sync", '{"status":"0"}', nil, nil)
      end,
    },
    {
      name = "targeted clientId passed directly to broadcastEvent",
      invoke = function(u)
        return u.broadcastEvent("harmony.engine?changeChannelFinished", "errorCode=565", "id-2", { headers = { origin = "http://hub" } }, "client-42")
      end,
    },
    {
      name = "directBroadcast(clientId, ...) internal call",
      invoke = function(u)
        return u.directBroadcast("client-77", "harmony.engine?changeChannelFinished", "channel=12:errorCode=560", "id-3", { headers = {} })
      end,
    },
    {
      name = "sendResponse(clientId, ...) with no errorCode/errorString",
      invoke = function(u)
        return u.sendResponse("client-88", "harmony.engine?changeChannelFinished", nil, nil, ":errorCode=500:errorString=Err", "id-4", nil)
      end,
    },
    {
      name = "sendResponse(nil, ...) with nil clientId",
      invoke = function(u)
        return u.sendResponse(nil, "harmony.engine?startActivityFinished", nil, nil, "errorCode=200:activityId=-1", "id-5", { noHttpResponse = true })
      end,
    },
  }

  local stockExpected = {}
  for _, tc in ipairs(cases) do
    h.resetCalls()
    local ret = tc.invoke(h.utils)
    assert(#h.sendCalls == 1 and #h.broadcastCalls == 0,
      label .. ": stock " .. tc.name .. " should call sendMessage once")
    stockExpected[tc.name] = {
      ret = ret,
      msg = h.sendCalls[1].msg,
      payload = h.sendCalls[1].payload,
    }
  end

  -- 2. Run netservicestarter.lua: installs wrap BEFORE netlink / client handling.
  local _, why = h.runNetServiceStarter()
  check(label .. ": netservicestarter reached netlink loop", why == "need-events", why)
  check(label .. ": wrap installed before netlinkOpen / client handling", h.getNetlinkWrapped() == true)
  check(label .. ": broadcastEvent replaced on shared connectUtils table", h.utils.broadcastEvent ~= stockBroadcastEvent)
  check(label .. ": directResponse function identity unchanged", h.utils.directResponse == stockDirectResponse)

  -- 3. (a) & (b): Wrapped calls NEVER call sendMessage, ALWAYS call
  -- broadcastMessageNoWarning with identical message name, payload, and nil return.
  for _, tc in ipairs(cases) do
    h.resetCalls()
    local ret = tc.invoke(h.utils)
    check(label .. " (a) " .. tc.name .. ": never calls sendMessage", #h.sendCalls == 0, #h.sendCalls)
    check(label .. " (a) " .. tc.name .. ": calls broadcastMessageNoWarning once", #h.broadcastCalls == 1, #h.broadcastCalls)
    local exp = stockExpected[tc.name]
    local got = h.broadcastCalls[1] or {}
    check(label .. " (b) " .. tc.name .. ": identical message name", got.msg == exp.msg, got.msg)
    local eq, diff = deepEqual(exp.payload, got.payload)
    check(label .. " (b) " .. tc.name .. ": identical payload (incl. clientId/request/response)", eq, diff)
    check(label .. " (b) " .. tc.name .. ": identical return value (nil)", ret == exp.ret, tostring(ret))
  end

  -- 4. (c): directResponse and error-bearing sendResponse STILL use sendMessage.
  h.resetCalls()
  h.utils.directResponse("client-5", "harmony.engine?getCurrentActivity", "200", "OK", "result=-1", "id-9", { noHttpResponse = true })
  check(label .. " (c) directResponse still calls sendMessage", #h.sendCalls == 1 and h.sendCalls[1].msg == "connectserver_send_response")
  check(label .. " (c) directResponse never calls broadcastMessageNoWarning", #h.broadcastCalls == 0)

  h.resetCalls()
  h.utils.sendResponse("client-6", "harmony.engine?startActivity", "560", "No account", nil, "id-10", { noHttpResponse = true })
  check(label .. " (c) error sendResponse still calls sendMessage via directResponse",
    #h.sendCalls == 1 and h.sendCalls[1].msg == "connectserver_send_response" and #h.broadcastCalls == 0)

  -- 5. Idempotence guard: loading netservicestarter.lua again does not double-wrap.
  local wrappedFn = h.utils.broadcastEvent
  h.runNetServiceStarter()
  check(label .. " (f) double-install guard keeps the same wrapped function", h.utils.broadcastEvent == wrappedFn)

  -- 6. (e) Red-test proof: contract passes wrapped, FAILS when stock body is restored.
  local passWrapped, wrapErr = assertFireAndForgetContract(h)
  check(label .. " (e) contract passes with wrapped broadcastEvent", passWrapped, wrapErr)
  h.utils.broadcastEvent = stockBroadcastEvent
  local passStock, stockErr = assertFireAndForgetContract(h)
  check(label .. " (e) red-test: contract FAILS with stock broadcastEvent put back",
    not passStock and type(stockErr) == "string" and stockErr:find("sendMessage", 1, true) ~= nil,
    tostring(stockErr))

  -- 7. (d) Firmware 4.11.6 fallback: broadcastMessageNoWarning missing -> keep stock.
  local h411 = newHarness({ realUtilsPath = realUtilsPath, fw4116 = true })
  local stock411 = h411.utils.broadcastEvent
  h411.runNetServiceStarter()
  check(label .. " (d) 4.11.6 fallback keeps stock broadcastEvent", h411.utils.broadcastEvent == stock411)
  h411.resetCalls()
  h411.utils.broadcastEvent("connect.stateDigest?notify", "{}", nil, { noHttpResponse = true })
  check(label .. " (d) 4.11.6 fallback still queues via sendMessage",
    #h411.sendCalls == 1 and h411.sendCalls[1].msg == "connectserver_broadcast_event")

  -- 8. Timing on the hasNetwork == false branch: wrapped BEFORE loadTask starts connectors.
  local hNoNet = newHarness({ realUtilsPath = realUtilsPath, hasNetwork = false })
  hNoNet.runNetServiceStarter()
  local states = hNoNet.getLoadTaskWrappedStates()
  check(label .. " (f) hasNetwork=false: wrap installed before hbushttpserverconnector loads",
    states["tasks/connectserver/transport/hbushttpserverconnector.lua"] == true)
  check(label .. " (f) hasNetwork=false: wrap installed before ltcpserverconnector loads",
    states["tasks/connectserver/transport/ltcpserverconnector.lua"] == true)

  -- 9. cloud_blocker.conf=0 (--skip-cloud-suppression): stall fix STILL installs.
  local hNoBlock = newHarness({ realUtilsPath = realUtilsPath, cloudBlockerOff = true })
  local stockNoBlock = hNoBlock.utils.broadcastEvent
  hNoBlock.runNetServiceStarter()
  check(label .. " (f) cloud_blocker=0 still installs broadcastEvent wrap",
    hNoBlock.utils.broadcastEvent ~= stockNoBlock and assertFireAndForgetContract(hNoBlock))

  -- 10. /etc/melodious-off: restores stock broadcastEvent.
  local hOff = newHarness({ realUtilsPath = realUtilsPath, melodiousOff = true })
  local stockOff = hOff.utils.broadcastEvent
  hOff.runNetServiceStarter()
  check(label .. " (f) /etc/melodious-off keeps stock broadcastEvent",
    hOff.utils.broadcastEvent == stockOff)
end

local realUtilsPath = findRealUtilsPath()
if realUtilsPath then
  runSuite("real-stock-utils.lua", realUtilsPath)
else
  print("NOTE: re/luaworks/tasks/connectserver/core/utils.lua not present; running portable suite only")
end
runSuite("portable-utils-model", nil)

print(string.format("%d/%d checks passed", count - failures, count))
os.exit(failures == 0 and 0 or 1)
