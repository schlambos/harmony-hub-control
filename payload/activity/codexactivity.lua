module(..., package.seeall)

local system = require("system")
local json = require("json")
local log = require("log").logger("auto.p.codexactivity")
local resources = require("tasks.harmonywebservices.core.resourcemanager")
local digest = require("tasks.harmonywebservices.core.statedigest"):instance()
local connect = require("tasks.connectserver.core.utils")
-- The main chunk is close to Lua's 200 locals limit: keep the pcall result
-- in a block so it does not take a slot of its own.
local bit
do
  local ok, mod = pcall(require, "bit")
  if ok and type(mod) == "table" and
      type(mod.bxor) == "function" and
      type(mod.lshift) == "function" and
      type(mod.tohex) == "function" then
    bit = mod
  end
end
local strByte = string.byte

local REQUEST_FILE = "/var/volatile/codex-activity-request.json"
local RESPONSE_FILE = "/var/volatile/codex-activity-response.json"
local CLOUD_BLOCKER_FILE = "/data/codex/cloud_blocker.conf"
local MELODIOUS_OFF_FILE = "/etc/melodious-off"
-- The activityengine task is the only listener for process_activity, so a
-- synchronous send is a FIFO barrier behind the init_activity_engine that
-- harmonyengine broadcasts while handling config_new.
local ACTIVITY_ENGINE_BARRIER_MESSAGE = "process_activity"
-- A long activity start can hold the engine; bound the wait. codex_webui
-- gives the whole transaction 120 s (offline_writer_request) and rolls the
-- save back when no answer comes, even though the reloaded engine already
-- runs the new config. So the wait ends well inside that, by the clock;
-- the step count only backs it up if the clock can't be read.
local ACTIVITY_ENGINE_BARRIER_MS = 8000
local ACTIVITY_ENGINE_BARRIER_STEPS = 80
-- codex_webui leaves this flag (resource names, one per line) after it edits
-- IR devices or commands. codexmqtt used to be its only reader and never looks
-- while its broker is unreachable, so the reload lives here, with the other
-- local config writes.
local RESOURCE_RELOAD_FLAG = "/data/codex/reload_resources"
local PAIRED_DEVICE_MAP_FLAG = "/var/volatile/codex-repair-paired-device-maps"
local RELOADABLE_RESOURCES = {
  ActivityList = true,
  AutomationConfig = true,
  DeviceList = true,
  FunctionList = true,
  MapList = true,
  ProtocolList = true
}

local moduleObj
local workerTask
local barrierTask
local stopRequested = false
local tokenCounter = 0
-- A blank boot needs harmonyengine's loadAll(), not its named-resource path:
-- the latter is a no-op until loadAll() has initialized the account. Keep
-- asking for "all" until that load is accepted, including reloads requested by
-- activity commits in the same boot.
local needFullEngineLoad = false

local function new(self)
  local obj = {}
  setmetatable(obj, self)
  self.__index = self
  return obj
end

function instance(self)
  if not moduleObj then
    moduleObj = new(self)
  end
  return moduleObj
end

local function readFile(path)
  local f = io.open(path, "rb")
  if not f then
    return nil
  end
  local data = f:read("*a")
  f:close()
  return data
end

local function writeFileAtomic(path, data)
  local temporary = path .. ".new"
  local f = io.open(temporary, "wb")
  if not f then
    return nil, "could not open local response file"
  end
  local ok, err = f:write(data, "\n")
  f:close()
  if not ok then
    os.remove(temporary)
    return nil, tostring(err or "could not write local response file")
  end
  os.remove(path)
  local renamed, renameErr = os.rename(temporary, path)
  if not renamed then
    os.remove(temporary)
    return nil, tostring(renameErr or "could not publish local response file")
  end
  return true
end

-- One read of each mode file per worker pass (an idle pass used to open them
-- 9 times every 500 ms). melodiousOff(true) starts a pass and
-- melodiousOff("end") ends it; any other caller reads the files afresh.
-- One local pair for both, in a closure: the chunk is at Lua's local limit.
local melodiousOff, blockerActive = (function()
  local pass, offPass, offValue, activePass, activeValue = 0, -1, false, -1, false
  local inPass = false
  local function off(mode)
    if mode == true then
      pass = pass + 1
      inPass = true
    elseif mode == "end" then
      inPass = false
      return offValue
    end
    if inPass and offPass == pass then
      return offValue
    end
    local f = io.open(MELODIOUS_OFF_FILE, "r")
    offValue = f ~= nil
    if f then
      f:close()
    end
    offPass = pass
    return offValue
  end
  local function active()
    if inPass and activePass == pass then
      return activeValue
    end
    if off() then
      activeValue = false
    else
      local value = readFile(CLOUD_BLOCKER_FILE)
      activeValue = value ~= nil and string.match(value, "^%s*1[%s]*$") ~= nil
    end
    activePass = pass
    return activeValue
  end
  return off, active
end)()

local function nextToken()
  tokenCounter = tokenCounter + 1
  local ok, value = pcall(system.uuid)
  if ok and value then
    return tostring(value) .. "-" .. tostring(tokenCounter)
  end
  local millis = 0
  pcall(function()
    millis = system.jiffies():tomillis()
  end)
  return tostring(os.time() or 0) .. "-" .. tostring(millis) .. "-" .. tostring(tokenCounter)
end

local function localEtag()
  local token = nextToken()
  local uuid = string.match(
    token,
    "^([%da-fA-F]+%-%x+%-%x+%-%x+%-%x+)"
  )
  if uuid then
    return '"' .. uuid .. '"'
  end
  return '"00000000-0000-4000-8000-' ..
    string.format("%012d", tokenCounter % 1000000000000) .. '"'
end

-- Milliseconds since boot, or nil when the clock can't be read.
local function nowMillis()
  local ok, millis = pcall(function()
    return system.jiffies():tomillis()
  end)
  return ok and tonumber(millis) or nil
end

local function localHetag()
  local millis = nowMillis() or 0
  local value = (
    ((tonumber(os.time()) or 0) % 1000000) * 1000 +
    (tonumber(millis) or 0) % 1000 +
    tokenCounter
  ) % 2147483646 + 1
  return tostring(math.floor(value))
end

-- The blank-hub check's state, the import-readiness report's, and the
-- low-memory streaming save helpers share this one table: the chunk is near
-- Lua's 200-local limit, so attaching helpers here avoids adding top-level locals.
local configReady = {
  file = "/var/volatile/codex-config-ready.json",
  pollIntervalMs = 500,
  refreshPasses = 4, -- rewritten about every 2 s at one pass per 500 ms
  written = nil,
  passes = 0,
  blankHubChecked = false, -- the blank-hub check has started this boot
  functionListChecked = false,
  seedFailed = false, -- the blank-hub check ran and could not finish
  -- What every writer answers while the hub is in cloud mode: what it means
  -- and what to do, for the person who pressed Save.
  blockerOff = "The cloud blocker is off, so nothing was changed. Melodious only changes a hub " ..
    "that is cut off from Logitech's servers. Turn the cloud blocker on in Settings, System, " ..
    "then try again.",
}

-- Keep /var/watchdog/luaworks fresh and give luaworks' cooperative scheduler
-- a turn between heavy hash/JSON/disk phases so a large save cannot starve
-- /usr/bin/watchdog (15 s reboot timeout) or stall port-8088 /api/state polls.
local function keepAlive()
  if type(system.tiggleWatchDog) == "function" then
    pcall(system.tiggleWatchDog)
  end
  -- The worker's heartbeat, from the same calls that feed the watchdog: a
  -- large save spends minutes between two passes on a 32 MB hub, and
  -- codex_webui reads a heartbeat that has not moved for 150 s as a writer
  -- that stopped. Only the worker task beats; at most once every 2 s.
  if configReady.workerTask ~= nil and coroutine.running() == configReady.workerTask then
    local now = nowMillis()
    if now and (not configReady.beatAt or now - configReady.beatAt >= 2000 or now < configReady.beatAt) then
      configReady.beatAt = now
      pcall(configReady.publish, true)
    end
  end
  if type(system.yield) == "function" and coroutine.running() ~= nil then
    system.yield()
  end
end

local function sameValue(left, right, seen, budget)
  if left == right then
    return true
  end
  if type(left) ~= type(right) then
    return false
  end
  if type(left) ~= "table" then
    return false
  end
  seen = seen or {}
  if seen[left] == right then
    return true
  end
  seen[left] = right
  budget = budget or {n = 0}
  budget.n = budget.n + 1
  if budget.n >= 256 then
    budget.n = 0
    keepAlive()
  end
  for key, value in pairs(left) do
    if not sameValue(value, right[key], seen, budget) then
      return false
    end
  end
  for key in pairs(right) do
    if left[key] == nil then
      return false
    end
  end
  return true
end

local function resourceSnapshot(name)
  local status, etag, resource = resources.getResource(name)
  keepAlive()
  if tostring(status or "") ~= "200" or type(resource) ~= "table" then
    return nil, "could not read local " .. tostring(name)
  end
  return {
    etag = etag,
    hetag = resources.getHubEtag(name),
    resource = resource
  }
end

local function saveResource(name, value, etag, hetag, text, stillCurrent)
  keepAlive()
  if stillCurrent and not stillCurrent() then
    return nil, "local resources changed during remote map repair", true
  end
  local expectLen, expectHash
  if value == nil and type(text) == "string" then
    expectLen = #text
    expectHash = configReady.fnv1a32(text)
  end
  local ok, detail = resources.saveResource(
    "application/json", etag, text or value, name, nil, hetag
  )
  text = nil
  keepAlive()
  if not ok then
    return nil, tostring(detail or ("could not save local " .. tostring(name)))
  end
  if expectHash ~= nil then
    local status, actualEtag, actual = resources.getResource(name, true)
    keepAlive()
    if tostring(status or "") ~= "200" or actualEtag ~= etag then
      return nil, "local " .. tostring(name) .. " verification failed"
    end
    if type(actual) == "string" then
      if #actual ~= expectLen or configReady.fnv1a32(actual) ~= expectHash then
        return nil, "local " .. tostring(name) .. " verification failed"
      end
    else
      local diskHash, diskLen = configReady.fnv1a32File("/data/resources/" .. name .. ".json")
      keepAlive()
      if diskHash ~= nil then
        if diskLen ~= expectLen or diskHash ~= expectHash then
          return nil, "local " .. tostring(name) .. " verification failed"
        end
      elseif type(actual) ~= "table" then
        return nil, "local " .. tostring(name) .. " verification failed"
      end
    end
    return true
  end
  local status, actualEtag, actual = resources.getResource(name)
  keepAlive()
  if tostring(status or "") ~= "200" or actualEtag ~= etag or
      type(actual) ~= "table" or not sameValue(value, actual) then
    return nil, "local " .. tostring(name) .. " verification failed"
  end
  keepAlive()
  return true
end

-- Remote images (activity icons and favorite logos); filled in further down.
-- Declared here so the activity save can drop icons no activity uses any more.
local remoteImages = {}

-- config_new has no timeout and a reload can wait on hal forever, so every
-- reload uses a helper task and a clock. One helper may be outstanding; other
-- reloads are refused, and a refused/given-up reload leaves the engine behind
-- the files until one full load succeeds. After stuckMs, changes say restart
-- and /api/config-ready reports "reload-stuck".
-- Other tasks' hal requests cannot be held off, so ours never sit beside a
-- reload: none is sent during one, and no reload starts while ours is out.
local engineReload = {
  -- Longer than any reload measured on a hub, shorter than codex_webui's
  -- 120 s for the whole transaction with the save and the rollback around it.
  waitMs = 90000,
  waitSteps = 900,
  -- stuckMs is the extra time after waitMs before a reload is called stuck
  -- (four and a half minutes total). Split reload parts share the first part's
  -- waitMs deadline and get only the time left.
  stuckMs = 180000,
  -- The helper inside a reload the worker gave up on and is still outstanding.
  helper = nil,
  -- The helper inside the reload the worker is waiting for now.
  asked = nil,
  -- True while a split multi-resource reload is sending its parts: the
  -- engine is inside that reload between the parts too.
  sending = false,
  -- When the worker gave up on the helper above (ms).
  gaveUpAt = nil,
  behind = false,
  -- Whether the stuck answer has been logged (once per stuck reload).
  stuckLogged = false,
  -- The two answers to a change while the engine is inside a reload the
  -- worker gave up on. The first is also for the time a reload is merely
  -- being waited for. codex_webui and the editors read the words of the
  -- second; the key restartNeeded tells them apart without the words.
  busyError = "The hub is still loading its last change. Nothing was saved: try again in a minute.",
  restartError = "The hub has not finished loading its last change and is not going to. " ..
    "Nothing was saved. Restart the hub (unplug it for ten seconds), wait two minutes and try again."
}

function engineReload.alive(task)
  return task ~= nil and system.taskStatus(task) ~= "dead"
end

-- Whether the engine is inside a reload of ours: one being waited for, or
-- one given up on that has not come back.
function engineReload.busy()
  if engineReload.sending then
    return true
  end
  if engineReload.alive(engineReload.asked) then
    return true
  end
  engineReload.asked = nil
  if engineReload.alive(engineReload.helper) then
    return true
  end
  if engineReload.helper then
    engineReload.helper = nil
    engineReload.gaveUpAt = nil
    engineReload.stuckLogged = false
  end
  return false
end

-- The reload given up on has not come back within stuckMs: the engine is
-- not going to finish it.
function engineReload.stuck()
  if not engineReload.helper or not engineReload.busy() or not engineReload.gaveUpAt then
    return false
  end
  local now = nowMillis()
  return now ~= nil and now - engineReload.gaveUpAt >= engineReload.stuckMs
end

-- "busy", engineReload.busyError while the engine may still come back;
-- "restart", engineReload.restartError once it will not.
function engineReload.refusal()
  if not engineReload.stuck() then
    return "busy", engineReload.busyError
  end
  if not engineReload.stuckLogged then
    engineReload.stuckLogged = true
    log.notice("codexactivity: the engine has not come back from its reload",
      tostring(engineReload.stuckMs), "ms after the worker gave up on it; nothing more will be " ..
      "loaded until the hub restarts")
  end
  return "restart", engineReload.restartError
end

-- In place of system.sendMessage("config_new", ...): the same answer, or
-- false when the engine did not finish within waitMs or is still inside an
-- earlier reload. Raises what sendMessage raised.
function engineReload._sendOne(message, names, budget, continuing)
  if type(system.addTask) ~= "function" or type(system.blockingSleep) ~= "function" or
      type(system.taskStatus) ~= "function" then
    return system.sendMessage(message, names)
  end
  if not continuing and engineReload.busy() then
    engineReload.behind = true
    return false
  end
  -- A hal request of ours still out would sit beside the engine's own
  -- requests inside the reload (see the top of this table). Give it up to
  -- halWaitMs to come back first, once per request: one that never does
  -- must not delay every later reload, and the engine is asked then.
  if type(system.blockingSleep) == "function" and engineReload.alive(engineReload.halHelper) and
      engineReload.halWaitedFor ~= engineReload.halHelper then
    engineReload.halWaitedFor = engineReload.halHelper
    local steps = 0
    while engineReload.alive(engineReload.halHelper) and steps < engineReload.halSteps do
      steps = steps + 1
      system.blockingSleep(20)
    end
  end
  local state = {done = false}
  local helper = system.addTask("codexactivity-reload", function()
    local ok, result = pcall(system.sendMessage, message, names)
    state.ok, state.result, state.done = ok, result, true
  end)
  if not helper then
    return system.sendMessage(message, names)
  end
  -- From here until the engine answers, the hub is inside this reload.
  engineReload.asked = helper
  -- A split reload passes one budget table so every part shares the single
  -- waitMs/waitSteps deadline of the reload as a whole.
  local started = budget and budget.started or nowMillis()
  local steps = budget and budget.steps or 0
  if budget and not budget.started then
    budget.started = started
  end
  while not state.done do
    local now = nowMillis()
    if steps >= engineReload.waitSteps or
        (started and now and now - started >= engineReload.waitMs) then
      engineReload.helper = helper
      engineReload.asked = nil
      engineReload.behind = true
      engineReload.gaveUpAt = now
      engineReload.stuckLogged = false
      if budget then
        budget.steps = steps
      end
      log.notice("codexactivity: the engine has not finished a reload after",
        tostring(started and now and (now - started) or "?"), "ms; not waiting for it")
      return false
    end
    steps = steps + 1
    if budget then
      budget.steps = steps
    end
    -- Waiting is not being stuck: keep the heartbeat codex_webui reads moving
    -- (about every 2 s), or a reload that takes its 90 s reads as a writer
    -- that has stopped. The report says "reload-pending" meanwhile: the
    -- engine is inside this reload, so nothing else may be loaded now.
    if steps % 20 == 0 then
      configReady.beatAt = nowMillis()
      pcall(configReady.publish, true)
    end
    system.blockingSleep(100)
  end
  engineReload.asked = nil
  if not state.ok then
    error(state.result, 0)
  end
  return state.result
end

-- Stock loads every named resource in one non-yielding task; a full reload
-- held the engine and watchdog for 27 s on a 32 MB hub. Split config_new into
-- yielding groups: DeviceList first (it also loads ProtocolList), then
-- ActivityList/FunctionList/MapList, and AutomationConfig last. FunctionList
-- is a no-op. All parts share one busy state and the first part's wait budget.
function engineReload.send(message, names)
  if message == "config_new" and type(names) == "table" and #names > 0 then
    local want = {}
    for _, name in ipairs(names) do
      want[name] = true
    end
    local sends = {}
    if want.DeviceList then sends[#sends + 1] = {"DeviceList"}
    elseif want.ProtocolList then sends[#sends + 1] = {"ProtocolList"} end
    local group = {}
    if want.ActivityList then group[#group + 1] = "ActivityList" end
    if want.FunctionList then group[#group + 1] = "FunctionList" end
    if want.MapList then group[#group + 1] = "MapList" end
    if #group == 1 then sends[#sends + 1] = {group[1]}
    elseif #group > 1 then sends[#sends + 1] = group end
    if want.AutomationConfig then sends[#sends + 1] = {"AutomationConfig"} end
    for _, name in ipairs(names) do
      if name ~= "DeviceList" and name ~= "ProtocolList" and name ~= "ActivityList" and
          name ~= "FunctionList" and name ~= "MapList" and name ~= "AutomationConfig" then
        sends[#sends + 1] = {name}
      end
    end
    if engineReload.busy() then
      engineReload.behind = true
      return false
    end
    local budget = {}
    engineReload.sending = true
    for _, item in ipairs(sends) do
      local ok, result = pcall(engineReload._sendOne, message, item, budget, true)
      if not ok then
        engineReload.sending = false
        error(result, 0)
      end
      if result ~= true then
        engineReload.sending = false
        return result
      end
      -- Each stock config_new handler can block this Lua task for tens of
      -- seconds; refresh the readiness file between messages even when its
      -- state text has not changed, so back-to-back restores never look like
      -- a stopped plugin to codex_webui.
      if type(configReady) == "table" and type(configReady.publish) == "function" then
        pcall(configReady.publish, true)
      end
    end
    engineReload.sending = false
    return true
  end
  return engineReload._sendOne(message, names)
end

-- This worker's own hal commands (rf.info). Stock's hal task remembers one
-- sender per turn, so while hal isn't answering a second command steals the
-- first one's answer for good and its sender never runs again. So ours go
-- out from a helper task, waited for by the clock; one at a time, and none
-- beside our own reload.
engineReload.halWaitMs = 8000
engineReload.halSteps = 400

function engineReload.hal(command)
  if engineReload.busy() then
    return nil, "the engine is still inside a reload"
  end
  if engineReload.halHelper and system.taskStatus(engineReload.halHelper) ~= "dead" then
    return nil, "hal has not answered an earlier request"
  end
  engineReload.halHelper = nil
  local okReq, hbusMod = pcall(require, "tasks.hal.core.hbus")
  if not okReq or type(hbusMod) ~= "table" or type(hbusMod.instance) ~= "function" then
    return nil, "HAL hbus module is unavailable"
  end
  local function call()
    return hbusMod:instance():command(command)
  end
  local state = {done = false}
  local helper = type(system.addTask) == "function" and type(system.blockingSleep) == "function" and
    type(system.taskStatus) == "function" and
    system.addTask("codexactivity-hal", function()
      local ok, resp = pcall(call)
      state.resp, state.done = ok and resp or nil, true
    end)
  if not helper then
    local ok, resp = pcall(call)
    return ok and resp or nil
  end
  local started = nowMillis()
  local steps = 0
  while not state.done do
    local now = nowMillis()
    if steps >= engineReload.halSteps or
        (started and now and now - started >= engineReload.halWaitMs) then
      engineReload.halHelper = helper
      log.notice("codexactivity: hal has not answered", tostring(command), "after",
        tostring(started and now and (now - started) or "?"), "ms; not waiting for it")
      return nil, "hal did not answer"
    end
    steps = steps + 1
    system.blockingSleep(20)
  end
  return state.resp
end

-- Once the engine is back from a reload the worker gave up on: true, once,
-- so the caller asks for the full load that brings it level with the files.
function engineReload.caughtUp()
  if not engineReload.behind or engineReload.busy() then
    return false
  end
  engineReload.behind = false
  return true
end

function engineReload.gc()
  if type(system.gc) == "function" then
    pcall(system.gc)
  else
    collectgarbage("collect")
  end
  keepAlive()
end

function engineReload.unloadMaps()
  if system.isMessageRegistered("config_unload") and not engineReload.busy() then
    pcall(engineReload.send, "config_unload", {"MapList"})
    engineReload.gc()
  end
end

local function reloadActivityEngine(requestedNames)
  if not system.isMessageRegistered("config_new") then
    return nil, "Harmony activity engine reload handler is unavailable"
  end
  local names = needFullEngineLoad and "all" or
    ((type(requestedNames) == "table" and #requestedNames > 0) and requestedNames or
      {"ActivityList", "FunctionList", "MapList"})
  local unloadMaps = (names == "all")
  if type(names) == "table" then
    for _, item in ipairs(names) do
      if item == "MapList" then
        unloadMaps = true
        break
      end
    end
  end
  if unloadMaps then
    engineReload.unloadMaps()
  end
  local ok, result = pcall(engineReload.send, "config_new", names)
  if not ok or result ~= true then
    return nil, "Harmony activity engine rejected the local resource reload"
  end
  if names == "all" then
    needFullEngineLoad = false
  end
  engineReload.gc()
  return true
end

-- system.sendMessage has no timeout, so send the barrier from a helper task
-- and poll it. A timed-out helper stays parked until the engine replies; only
-- one may be outstanding.
local function waitForActivityEngine()
  if not system.isMessageRegistered(ACTIVITY_ENGINE_BARRIER_MESSAGE) then
    return nil, "activity engine barrier is unavailable"
  end
  if barrierTask and system.taskStatus(barrierTask) ~= "dead" then
    return nil, "previous activity engine barrier is still pending"
  end
  local state = {done = false}
  barrierTask = system.addTask("codexactivity-barrier", function()
    local ok, result = pcall(
      system.sendMessage,
      ACTIVITY_ENGINE_BARRIER_MESSAGE,
      {}
    )
    state.ok, state.result, state.done = ok, result, true
  end)
  local started = nowMillis()
  local steps = 0
  while not state.done do
    local now = nowMillis()
    if steps >= ACTIVITY_ENGINE_BARRIER_STEPS or
        (started and now and now - started >= ACTIVITY_ENGINE_BARRIER_MS) then
      return nil, "activity engine did not finish rebuilding in time"
    end
    steps = steps + 1
    system.blockingSleep(100)
  end
  barrierTask = nil
  if not state.ok then
    return nil, "activity engine barrier failed: " .. tostring(state.result)
  end
  return true
end

local function notifyLocalClients()
  local encoded = json.encode(digest)
  connect.broadcastEvent("connect.stateDigest?notify", encoded, nil, {
    noHttpResponse = true
  })
end

local function restoreSnapshots(
  activitySnapshot,
  mapSnapshot,
  functionSnapshot,
  configVersion
)
  local activityOk = saveResource(
    "ActivityList",
    activitySnapshot.resource,
    activitySnapshot.etag,
    activitySnapshot.hetag
  )
  local mapOk = saveResource(
    "MapList",
    mapSnapshot.resource,
    mapSnapshot.etag,
    mapSnapshot.hetag
  )
  local functionOk = saveResource(
    "FunctionList",
    functionSnapshot.resource,
    functionSnapshot.etag,
    functionSnapshot.hetag
  )
  local reloadOk = reloadActivityEngine()
  digest.configVersion = configVersion
  pcall(function()
    digest:saveStateDigest()
    notifyLocalClients()
  end)
  return activityOk and mapOk and functionOk and reloadOk
end

local function normalizedId(value)
  if type(value) == "number" then
    if value ~= math.floor(value) then
      return nil
    end
    return tostring(value)
  end
  if type(value) == "string" and string.match(value, "^%-?%d+$") then
    return value
  end
  return nil
end

local function deviceIdsFrom(deviceList)
  local ids = {}
  if type(deviceList) ~= "table" then
    return nil
  end
  local entries = deviceList.DevicesWithFeatures or deviceList.Devices
  if type(entries) ~= "table" then
    return nil
  end
  for _, entry in ipairs(entries) do
    local device = type(entry) == "table" and (entry.Device or entry) or nil
    local id = device and normalizedId(device["Id-"] or device.Id)
    if id then
      ids[id] = true
    end
  end
  return ids
end

local function validateDeviceReference(deviceIds, rawId, context)
  if rawId == nil or rawId == json.null then
    return true
  end
  local id = normalizedId(rawId)
  if not id or not deviceIds[id] then
    return nil, context .. " references missing device " .. tostring(id or rawId)
  end
  return true
end

local function validateActivityReference(activityIds, rawId, context)
  if rawId == nil or rawId == json.null then
    return true
  end
  local id = normalizedId(rawId)
  if not id then
    return nil, context .. " contains an invalid activity reference"
  end
  if id ~= "-1" and not activityIds[id] then
    return nil, context .. " references missing activity " .. id
  end
  return true
end

local function baselineActivitySlotCounts(oldMapList)
  local counts = {}
  if type(oldMapList) ~= "table" or type(oldMapList.ButtonMaps) ~= "table" then
    return counts
  end
  for mapIndex, oldMap in ipairs(oldMapList.ButtonMaps) do
    if mapIndex % 4 == 0 then
      keepAlive()
    end
    if type(oldMap) == "table" then
      local oldType = type(oldMap.__type) == "string" and oldMap.__type or ""
      local identifier = type(oldMap.ButtonMapIdentifier) == "string" and
        oldMap.ButtonMapIdentifier ~= "" and oldMap.ButtonMapIdentifier or nil
      if identifier and not counts[identifier] and
          string.find(oldType, "ActivityButtonMap", 1, true) and
          type(oldMap.Buttons) == "table" then
        local mapCounts = {}
        counts[identifier] = mapCounts
        for _, button in ipairs(oldMap.Buttons) do
          local buttonType = type(button) == "table" and
            type(button.__type) == "string" and button.__type or ""
          if string.find(buttonType, "SoftRemoteButton", 1, true) then
            local menuItem = button.MenuItem
            local index = type(menuItem) == "table" and menuItem ~= json.null and
              menuItem.IndexInMenu or nil
            if type(index) == "number" and index == math.floor(index) and index >= 0 then
              local slotKey = (button.FunctionGroupType == 2 and "pad:" or "soft:") ..
                tostring(index)
              mapCounts[slotKey] = (mapCounts[slotKey] or 0) + 1
            end
          end
        end
      end
    end
  end
  return counts
end

function configReady.validateButtonMap(buttonMap, activityIds, deviceIds, baselineSlots, skipDuplicateSlotCheck)
  if type(buttonMap) ~= "table" then
    return nil, "MapList contains a non-object button map"
  end
  local mapOk, mapError = validateActivityReference(
    activityIds,
    buttonMap["ActivityId-"],
    "MapList"
  )
  if not mapOk then
    return nil, mapError
  end
  local mapDeviceOk, mapDeviceError = validateDeviceReference(
    deviceIds,
    buttonMap["DeviceId-"],
    "MapList device map"
  )
  if not mapDeviceOk then
    return nil, mapDeviceError
  end
  -- The stock reader that builds the hub's and the Touch's button maps
  -- throws on maps and buttons shaped unlike the ones below, and a map
  -- it cannot load leaves the Touch without a screen until the next
  -- good sync. Reject those shapes here, before anything is saved.
  local mapLabel = tostring(
    buttonMap.ButtonMapIdentifier or buttonMap["ButtonMapId-"] or "unknown"
  )
  local mapType = type(buttonMap.__type) == "string" and buttonMap.__type or ""
  local isActivityMap = string.find(mapType, "ActivityButtonMap", 1, true) ~= nil
  if not isActivityMap and
      not string.find(mapType, "DeviceButtonMap", 1, true) and
      not string.find(mapType, "RootButtonMap", 1, true) then
    return nil, "MapList map " .. mapLabel .. " has an unknown or missing __type"
  end
  if type(buttonMap.Buttons) ~= "table" then
    return nil, "MapList map " .. mapLabel .. " is missing its Buttons array"
  end
  local sequenceIds = {}
  if buttonMap.Sequences ~= nil and buttonMap.Sequences ~= json.null then
    if type(buttonMap.Sequences) ~= "table" then
      return nil, "MapList map " .. mapLabel .. " has an invalid Sequences value"
    end
    for _, sequence in ipairs(buttonMap.Sequences) do
      if type(sequence) ~= "table" or sequence.SequenceId == nil or
          sequence.SequenceId == json.null then
        return nil, "MapList map " .. mapLabel .. " has a sequence without a SequenceId"
      end
      local sequenceLabel = tostring(sequence.SequenceId)
      if type(sequence.Actions) ~= "table" then
        return nil, "MapList map " .. mapLabel .. " sequence " ..
          sequenceLabel .. " is missing its Actions array"
      end
      sequenceIds[sequenceLabel] = true
      for _, step in ipairs(sequence.Actions) do
        local stepType = type(step) == "table" and step.__type or nil
        if type(stepType) ~= "string" then
          return nil, "MapList map " .. mapLabel .. " sequence " ..
            sequenceLabel .. " has a step with an unknown or missing __type"
        end
        if string.find(stepType, "ButtonCommandAction", 1, true) then
          local stepDeviceOk, stepDeviceError = validateDeviceReference(
            deviceIds,
            step["DeviceId-"],
            "MapList sequence " .. sequenceLabel .. " step"
          )
          if not stepDeviceOk then
            return nil, stepDeviceError
          end
        elseif string.find(stepType, "ButtonDelayAction", 1, true) then
          if type(step.Duration) ~= "number" then
            return nil, "MapList map " .. mapLabel .. " sequence " ..
              sequenceLabel .. " has a delay step without a numeric Duration"
          end
        else
          return nil, "MapList map " .. mapLabel .. " sequence " ..
            sequenceLabel .. " has a step with an unknown or missing __type"
        end
      end
    end
  end
  local mapIdentifier = type(buttonMap.ButtonMapIdentifier) == "string" and
    buttonMap.ButtonMapIdentifier ~= "" and buttonMap.ButtonMapIdentifier or nil
  local baselineMapSlots = mapIdentifier and baselineSlots and baselineSlots[mapIdentifier] or nil
  local seenSlots = {}
  for _, button in ipairs(buttonMap.Buttons) do
    if type(button) ~= "table" then
      return nil, "MapList map " .. mapLabel .. " contains a non-object button"
    end
    local buttonType = type(button.__type) == "string" and button.__type or ""
    local isSoft = string.find(buttonType, "SoftRemoteButton", 1, true) ~= nil
    local isHard = string.find(buttonType, "HardRemoteButton", 1, true) ~= nil
    local isGesture = string.find(buttonType, "GestureRemoteButton", 1, true) ~= nil
    if not isSoft and not isHard and not isGesture then
      return nil, "MapList map " .. mapLabel ..
        " has a button with an unknown or missing __type"
    end
    if isHard or isGesture then
      if type(button.ButtonKey) ~= "string" or button.ButtonKey == "" then
        return nil, "MapList map " .. mapLabel .. " button is missing ButtonKey"
      end
    end
    if isSoft then
      local menuItem = button.MenuItem
      local index = type(menuItem) == "table" and menuItem ~= json.null and
        menuItem.IndexInMenu or nil
      if type(index) ~= "number" or index ~= math.floor(index) or index < 0 then
        return nil, "MapList map " .. mapLabel ..
          " soft button has an invalid MenuItem.IndexInMenu"
      end
      -- Stock keys on-screen buttons only by IndexInMenu, so duplicates shadow.
      -- Reject new duplicates in activity maps; device maps keep their slots
      -- until the editor sets their rule. The number pad has a separate space.
      -- Allow Logitech's pre-existing duplicates up to oldMapList's count.
      if isActivityMap and not skipDuplicateSlotCheck then
        local slotKey = (button.FunctionGroupType == 2 and "pad:" or "soft:") ..
          tostring(index)
        local slotCount = (seenSlots[slotKey] or 0) + 1
        seenSlots[slotKey] = slotCount
        local baselineCount = baselineMapSlots and baselineMapSlots[slotKey] or 0
        if slotCount > 1 and (baselineCount <= 1 or slotCount > baselineCount) then
          return nil, "MapList map " .. mapLabel ..
            " has duplicate IndexInMenu " .. tostring(index) ..
            " for on-screen buttons"
        end
      end
    end
    for _, field in ipairs({
      "ButtonAction",
      "ButtonLongPressAction",
      "ButtonDoublePressAction"
    }) do
      local action = button[field]
      if type(action) == "table" then
        local actionDeviceOk, actionDeviceError = validateDeviceReference(
          deviceIds,
          action["DeviceId-"],
          "MapList " .. field
        )
        if not actionDeviceOk then
          return nil, actionDeviceError
        end
        local actionActivityOk, actionActivityError =
          validateActivityReference(
            activityIds,
            action["ActivityId-"],
            "MapList " .. field
          )
        if not actionActivityOk then
          return nil, actionActivityError
        end
        local actionType = type(action.__type) == "string" and action.__type or ""
        if string.find(actionType, "ButtonSequenceAction", 1, true) and
            not sequenceIds[tostring(action.SequenceId)] then
          return nil, "MapList map " .. mapLabel ..
            " button references missing sequence " .. tostring(action.SequenceId)
        end
      end
    end
  end
  return true
end

function configReady.forEachJsonArrayObject(text, arrayKey, callback)
  if type(text) ~= "string" then
    return nil, arrayKey .. " resource is unavailable"
  end
  local len = #text
  local function findStringEnd(quotePos)
    local p = quotePos + 1
    while p <= len do
      local q = string.find(text, '["\\]', p)
      if not q then
        return nil
      end
      if strByte(text, q) == 92 then
        p = q + 2
      else
        return q
      end
    end
    return nil
  end
  local pos = string.match(text, "^%s*()", 1)
  if pos > len or strByte(text, pos) ~= 123 then
    return nil, arrayKey .. " resource must be a JSON object"
  end
  local depth = 0
  local arrPos
  local scan = pos
  while scan <= len do
    local hit = string.find(text, '["{}%[%]]', scan)
    if not hit then
      return nil, arrayKey .. " resource contains unbalanced JSON"
    end
    local ch = strByte(text, hit)
    if ch == 34 then
      local q = findStringEnd(hit)
      if not q then
        return nil, arrayKey .. " resource contains an unterminated string"
      end
      if depth == 1 and string.sub(text, hit + 1, q - 1) == arrayKey then
        local afterColon = string.match(text, "^%s*:()", q + 1)
        if afterColon then
          local valPos = string.match(text, "^%s*()", afterColon)
          if valPos > len or strByte(text, valPos) ~= 91 then
            return nil, arrayKey .. " must be an array"
          end
          arrPos = valPos
          break
        end
      end
      scan = q + 1
    elseif ch == 123 or ch == 91 then
      depth = depth + 1
      scan = hit + 1
    else
      depth = depth - 1
      if depth <= 0 then
        return nil, "missing " .. arrayKey
      end
      scan = hit + 1
    end
  end
  if not arrPos then
    return nil, "missing " .. arrayKey
  end
  local p = string.match(text, "^%s*()", arrPos + 1)
  if p > len then
    return nil, "unclosed " .. arrayKey .. " array"
  end
  if strByte(text, p) == 93 then
    return true, 0
  end
  local idx = 0
  while true do
    p = string.match(text, "^%s*()", p)
    if p > len or strByte(text, p) ~= 123 then
      return nil, arrayKey .. " contains a non-object element"
    end
    local elemStart, elemEnd, elemDepth, s = p, nil, 0, p
    while s <= len do
      local h = string.find(text, '["{}]', s)
      if not h then
        return nil, arrayKey .. " element has unbalanced JSON"
      end
      local c = strByte(text, h)
      if c == 34 then
        local q = findStringEnd(h)
        if not q then
          return nil, arrayKey .. " element has an unterminated string"
        end
        s = q + 1
      elseif c == 123 then
        elemDepth = elemDepth + 1
        s = h + 1
      else
        elemDepth = elemDepth - 1
        if elemDepth == 0 then
          elemEnd = h
          break
        end
        s = h + 1
      end
    end
    if not elemEnd then
      return nil, arrayKey .. " element has unbalanced JSON"
    end
    local slice = string.sub(text, elemStart, elemEnd)
    local ok, elem = pcall(json.decode, slice)
    slice = nil
    if not ok or type(elem) ~= "table" then
      return nil, arrayKey .. " contains invalid JSON element"
    end
    idx = idx + 1
    local cbOk, cbErr = callback(elem, idx)
    elem = nil
    if idx % 4 == 0 then
      keepAlive()
    end
    if idx % 8 == 0 then
      engineReload.gc()
    end
    if not cbOk then
      return nil, cbErr
    end
    p = string.match(text, "^%s*()", elemEnd + 1)
    if p > len then
      return nil, "unclosed " .. arrayKey .. " array"
    end
    local nextCh = strByte(text, p)
    if nextCh == 93 then
      return true, idx
    elseif nextCh == 44 then
      p = p + 1
    else
      return nil, "invalid delimiter in " .. arrayKey .. " array"
    end
  end
end

function configReady.baselineSlotsFromText(mapText)
  local counts = {}
  if type(mapText) ~= "string" then
    return counts
  end
  local ok = configReady.forEachJsonArrayObject(mapText, "ButtonMaps", function(oldMap)
    local oldType = type(oldMap.__type) == "string" and oldMap.__type or ""
    local identifier = type(oldMap.ButtonMapIdentifier) == "string" and
      oldMap.ButtonMapIdentifier ~= "" and oldMap.ButtonMapIdentifier or nil
    if identifier and not counts[identifier] and
        string.find(oldType, "ActivityButtonMap", 1, true) and
        type(oldMap.Buttons) == "table" then
      local mapCounts = {}
      counts[identifier] = mapCounts
      for _, button in ipairs(oldMap.Buttons) do
        local buttonType = type(button) == "table" and
          type(button.__type) == "string" and button.__type or ""
        if string.find(buttonType, "SoftRemoteButton", 1, true) then
          local menuItem = button.MenuItem
          local index = type(menuItem) == "table" and menuItem ~= json.null and
            menuItem.IndexInMenu or nil
          if type(index) == "number" and index == math.floor(index) and index >= 0 then
            local slotKey = (button.FunctionGroupType == 2 and "pad:" or "soft:") ..
              tostring(index)
            mapCounts[slotKey] = (mapCounts[slotKey] or 0) + 1
          end
        end
      end
    end
    return true
  end)
  if not ok then
    return {}
  end
  return counts
end

local function validateGraph(activityList, mapList, functionList, deviceList, oldMapList)
  if type(activityList) ~= "table" or type(activityList.Activities) ~= "table" then
    return nil, "ActivityList.Activities must be an array"
  end
  if type(mapList) ~= "table" or type(mapList.ButtonMaps) ~= "table" then
    return nil, "MapList.ButtonMaps must be an array"
  end
  if type(functionList) ~= "table" or type(functionList.FunctionMaps) ~= "table" then
    return nil, "FunctionList.FunctionMaps must be an array"
  end
  local deviceIds = deviceIdsFrom(deviceList)
  if not deviceIds then
    return nil, "DeviceList.DevicesWithFeatures must be an array"
  end
  local baselineSlots = baselineActivitySlotCounts(oldMapList)
  local activityIds = {}
  for _, activity in ipairs(activityList.Activities) do
    if type(activity) ~= "table" then
      return nil, "ActivityList contains a non-object activity"
    end
    local id = normalizedId(activity["Id-"])
    if not id or id == "-1" then
      return nil, "ActivityList contains an invalid activity ID"
    end
    if activityIds[id] then
      return nil, "ActivityList contains duplicate activity ID " .. id
    end
    activityIds[id] = true
    if type(activity.Roles) ~= "table" then
      return nil, "Activity " .. id .. " has an invalid Roles value"
    end
    for _, role in ipairs(activity.Roles) do
      local roleOk, roleError = validateDeviceReference(
        deviceIds,
        type(role) == "table" and role["DeviceId-"] or nil,
        "Activity " .. id .. " role"
      )
      if not roleOk then
        return nil, roleError
      end
    end
  end
  for mapIndex, buttonMap in ipairs(mapList.ButtonMaps) do
    if mapIndex % 4 == 0 then
      keepAlive()
    end
    local mapOk, mapError = configReady.validateButtonMap(
      buttonMap, activityIds, deviceIds, baselineSlots
    )
    if not mapOk then
      return mapOk, mapError
    end
  end
  local activityFunctionMaps = {}
  for _, functionMap in ipairs(functionList.FunctionMaps) do
    if type(functionMap) ~= "table" then
      return nil, "FunctionList contains a non-object function map"
    end
    local mapType = tostring(functionMap.__type or "")
    if string.find(mapType, "ActivityFunctionMap", 1, true) then
      local id = normalizedId(functionMap["ActivityId-"])
      if not id or not activityIds[id] then
        return nil, "FunctionList references missing activity " .. tostring(id or "")
      end
      if activityFunctionMaps[id] then
        return nil, "FunctionList contains duplicate activity map " .. id
      end
      activityFunctionMaps[id] = true
    elseif string.find(mapType, "DeviceFunctionMap", 1, true) then
      local functionDeviceOk, functionDeviceError = validateDeviceReference(
        deviceIds,
        functionMap["DeviceId-"],
        "FunctionList device map"
      )
      if not functionDeviceOk then
        return nil, functionDeviceError
      end
    else
      return nil, "FunctionList contains unknown function map type " .. mapType
    end
    if type(functionMap.FunctionGroups) ~= "table" then
      return nil, "FunctionList contains a map without FunctionGroups"
    end
    for _, group in ipairs(functionMap.FunctionGroups) do
      if type(group) ~= "table" or type(group.Functions) ~= "table" then
        return nil, "FunctionList contains an invalid function group"
      end
      for _, action in ipairs(group.Functions) do
        local functionOk, functionError = validateDeviceReference(
          deviceIds,
          type(action) == "table" and action["DeviceId-"] or nil,
          "FunctionList action"
        )
        if not functionOk then
          return nil, functionError
        end
      end
    end
  end
  for id in pairs(activityIds) do
    if not activityFunctionMaps[id] then
      return nil, "FunctionList is missing activity map " .. id
    end
  end
  return true
end

local FNV_BIT_CHUNK_BYTES = 16384
local FNV_FALLBACK_CHUNK_BYTES = 4096
local XOR4

local function getXor4()
  if XOR4 then
    return XOR4
  end
  XOR4 = {}
  for a = 0, 15 do
    local row = {}
    for b = 0, 15 do
      local x, p, u, v = 0, 1, a, b
      while u > 0 or v > 0 do
        local ru, rv = u % 2, v % 2
        if ru ~= rv then
          x = x + p
        end
        u = (u - ru) / 2
        v = (v - rv) / 2
        p = p * 2
      end
      row[b] = x
    end
    XOR4[a] = row
  end
  return XOR4
end

-- FNV-1a 32-bit matching resource_hash() in codex_webui.c.
-- On the hub (400 MHz MIPS 24Kc without a hardware FPU), luaworks.so embeds
-- LuaBitOp (`require("bit")`). Using native 32-bit bit ops and yielding every
-- chunk keeps a 340 KB MapList hash under ~1 s instead of starving
-- /usr/bin/watchdog (15 s reboot timeout) in a soft-float bit loop (#224).
local function fnv1a32(data)
  local n = #data
  if bit then
    local bxor = bit.bxor
    local lshift = bit.lshift
    local h = -2128831035 -- 2166136261 (0x811c9dc5) as signed 32-bit
    local i = 1
    while i <= n do
      local stop = i + FNV_BIT_CHUNK_BYTES - 1
      if stop > n then
        stop = n
      end
      for j = i, stop do
        h = bxor(h, strByte(data, j))
        -- 16777619 = 2^24 + 403; |h * 403| < 2^40 stays exact in double, and
        -- LuaBitOp wraps arguments modulo 2^32 on the next bxor/tohex.
        h = lshift(h, 24) + h * 403
      end
      i = stop + 1
      if i <= n then
        keepAlive()
      end
    end
    return bit.tohex(h, 8)
  end
  local xor4 = getXor4()
  local h = 2166136261
  local i = 1
  while i <= n do
    local stop = i + FNV_FALLBACK_CHUNK_BYTES - 1
    if stop > n then
      stop = n
    end
    for j = i, stop do
      local b = strByte(data, j)
      local lo = h % 256
      local hi = h - lo
      local lo0 = lo % 16
      local b0 = b % 16
      h = hi + xor4[(lo - lo0) / 16][(b - b0) / 16] * 16 + xor4[lo0][b0]
      local h_lo = h % 65536
      local h_hi = (h - h_lo) / 65536
      h = (((h_lo * 256 + h_hi * 403) % 65536) * 65536 + h_lo * 403) % 4294967296
    end
    i = stop + 1
    if i <= n then
      keepAlive()
    end
  end
  -- The hub's Lua 5.1 converts a %x argument through a 32-bit signed long,
  -- so any h >= 2^31 prints as 7fffffff and never matches the revision
  -- codex_webui.c computes. Print the two 16-bit halves instead.
  local lo16 = h % 65536
  return string.format("%04x%04x", (h - lo16) / 65536, lo16)
end

configReady.fnv1a32 = fnv1a32

function configReady.fnv1a32File(path)
  local f = io.open(path, "rb")
  if not f then
    return nil
  end
  if type(io.type) ~= "function" or io.type(f) ~= "file" then
    local data = f:read("*a")
    f:close()
    if type(data) ~= "string" then
      return nil
    end
    return fnv1a32(data), #data
  end
  local total = 0
  if bit then
    local bxor = bit.bxor
    local lshift = bit.lshift
    local h = -2128831035
    while true do
      local chunk = f:read(FNV_BIT_CHUNK_BYTES)
      if not chunk or #chunk == 0 then
        break
      end
      for j = 1, #chunk do
        h = bxor(h, strByte(chunk, j))
        h = lshift(h, 24) + h * 403
      end
      total = total + #chunk
      keepAlive()
    end
    f:close()
    return bit.tohex(h, 8), total
  end
  local xor4 = getXor4()
  local h = 2166136261
  while true do
    local chunk = f:read(FNV_FALLBACK_CHUNK_BYTES)
    if not chunk or #chunk == 0 then
      break
    end
    for j = 1, #chunk do
      local b = strByte(chunk, j)
      local lo = h % 256
      local hi = h - lo
      local lo0 = lo % 16
      local b0 = b % 16
      h = hi + xor4[(lo - lo0) / 16][(b - b0) / 16] * 16 + xor4[lo0][b0]
      local h_lo = h % 65536
      local h_hi = (h - h_lo) / 65536
      h = (((h_lo * 256 + h_hi * 403) % 65536) * 65536 + h_lo * 403) % 4294967296
    end
    total = total + #chunk
    keepAlive()
  end
  f:close()
  local lo16 = h % 65536
  return string.format("%04x%04x", (h - lo16) / 65536, lo16), total
end

local function currentActivityRevision()
  local actHash = configReady.fnv1a32File("/data/resources/ActivityList.json")
  local mapHash = configReady.fnv1a32File("/data/resources/MapList.json")
  local fnHash = configReady.fnv1a32File("/data/resources/FunctionList.json")
  if not actHash or not mapHash or not fnHash then
    return nil
  end
  return actHash .. "-" .. mapHash .. "-" .. fnHash
end

function configReady.validateStagedFunctionList(fnText, activityIds, deviceIds)
  if type(fnText) ~= "string" then
    return nil, "FunctionList is unavailable"
  end
  local activityFunctionMaps = {}
  local ok, countOrErr = configReady.forEachJsonArrayObject(fnText, "FunctionMaps", function(functionMap)
    local mapType = tostring(functionMap.__type or "")
    if string.find(mapType, "ActivityFunctionMap", 1, true) then
      local id = normalizedId(functionMap["ActivityId-"])
      if not id or not activityIds[id] then
        return nil, "FunctionList references missing activity " .. tostring(id or "")
      end
      if activityFunctionMaps[id] then
        return nil, "FunctionList contains duplicate activity map " .. id
      end
      activityFunctionMaps[id] = true
    elseif string.find(mapType, "DeviceFunctionMap", 1, true) then
      local functionDeviceOk, functionDeviceError = validateDeviceReference(
        deviceIds,
        functionMap["DeviceId-"],
        "FunctionList device map"
      )
      if not functionDeviceOk then
        return nil, functionDeviceError
      end
    else
      return nil, "FunctionList contains unknown function map type " .. mapType
    end
    if type(functionMap.FunctionGroups) ~= "table" then
      return nil, "FunctionList contains a map without FunctionGroups"
    end
    for _, group in ipairs(functionMap.FunctionGroups) do
      if type(group) ~= "table" or type(group.Functions) ~= "table" then
        return nil, "FunctionList contains an invalid function group"
      end
      for _, action in ipairs(group.Functions) do
        local functionOk, functionError = validateDeviceReference(
          deviceIds,
          type(action) == "table" and action["DeviceId-"] or nil,
          "FunctionList action"
        )
        if not functionOk then
          return nil, functionError
        end
      end
    end
    return true
  end)
  if not ok then
    if countOrErr == "missing FunctionMaps" or countOrErr == "FunctionMaps must be an array" then
      return nil, "FunctionList.FunctionMaps must be an array"
    end
    if countOrErr == "FunctionMaps contains a non-object element" then
      return nil, "FunctionList contains a non-object function map"
    end
    return nil, countOrErr
  end
  for id in pairs(activityIds) do
    if not activityFunctionMaps[id] then
      return nil, "FunctionList is missing activity map " .. id
    end
  end
  return true
end

function configReady.commitStagedActivityResources(request)
  local isRestore = request.restoreFromBackup == true
  local function removeStageFile(path)
    if isRestore or type(path) ~= "string" or path == "" then
      return
    end
    if type(request.backupDir) == "string" and request.backupDir ~= "" and
        string.sub(path, 1, #request.backupDir) == request.backupDir then
      return
    end
    os.remove(path)
  end
  local function removeAllStageFiles()
    removeStageFile(request.activityListFile)
    removeStageFile(request.mapListFile)
    removeStageFile(request.functionListFile)
  end
  if not blockerActive() then
    removeAllStageFiles()
    return {
      ok = false,
      localOnly = true,
      error = configReady.blockerOff
    }
  end
  if type(request.baseRevision) == "string" and request.baseRevision ~= "" then
    local currentRevision = currentActivityRevision()
    if currentRevision and currentRevision ~= request.baseRevision then
      removeAllStageFiles()
      return {
        ok = false,
        conflict = true,
        localOnly = true,
        revision = currentRevision,
        error = "activity resources changed since this editor loaded"
      }
    end
  end
  local function metaSnapshot(name)
    local st, etag = resources.getResource(name, true)
    keepAlive()
    if tostring(st or "") ~= "200" then
      local st2, etag2 = resources.getResource(name)
      keepAlive()
      st, etag = st2, etag2
    end
    if tostring(st or "") ~= "200" then
      return nil, "could not read local " .. tostring(name)
    end
    return {etag = etag, hetag = resources.getHubEtag(name)}
  end
  local oldActMeta, actMetaErr = metaSnapshot("ActivityList")
  if not oldActMeta then
    removeAllStageFiles()
    return {ok = false, localOnly = true, error = actMetaErr}
  end
  local oldMapMeta, mapMetaErr = metaSnapshot("MapList")
  if not oldMapMeta then
    removeAllStageFiles()
    return {ok = false, localOnly = true, error = mapMetaErr}
  end
  local oldFnMeta, fnMetaErr = metaSnapshot("FunctionList")
  if not oldFnMeta then
    removeAllStageFiles()
    return {ok = false, localOnly = true, error = fnMetaErr}
  end
  local deviceIds
  do
    local devText = readFile("/data/resources/DeviceList.json")
    local devTbl
    if type(devText) == "string" then
      local ok, decoded = pcall(json.decode, devText)
      devText = nil
      if ok and type(decoded) == "table" then
        devTbl = decoded
      end
    end
    if not devTbl then
      local st, _, res = resources.getResource("DeviceList")
      if tostring(st or "") ~= "200" or type(res) ~= "table" then
        removeAllStageFiles()
        return {ok = false, localOnly = true, error = "could not read local DeviceList"}
      end
      devTbl = res
    end
    deviceIds = deviceIdsFrom(devTbl)
    devTbl = nil
    engineReload.gc()
    if not deviceIds then
      removeAllStageFiles()
      return {ok = false, localOnly = true, error = "DeviceList.DevicesWithFeatures must be an array"}
    end
  end

  local actChanged = request.activityChanged == true
  local mapChanged = request.mapChanged == true
  local fnChanged = request.functionChanged == true

  local oldActTbl, newActTbl, newActText
  do
    local oldActText = readFile("/data/resources/ActivityList.json")
    if type(oldActText) == "string" then
      local ok, decoded = pcall(json.decode, oldActText)
      oldActText = nil
      if not ok or type(decoded) ~= "table" then
        removeAllStageFiles()
        return {ok = false, localOnly = true, error = "could not read local ActivityList"}
      end
      oldActTbl = decoded
    else
      local st, _, res = resources.getResource("ActivityList")
      if tostring(st or "") ~= "200" or type(res) ~= "table" then
        removeAllStageFiles()
        return {ok = false, localOnly = true, error = "could not read local ActivityList"}
      end
      oldActTbl = res
    end
  end

  if actChanged then
    newActText = type(request.activityListFile) == "string" and readFile(request.activityListFile) or nil
    removeStageFile(request.activityListFile)
    if type(newActText) ~= "string" then
      removeAllStageFiles()
      return {ok = false, localOnly = true, error = "staged ActivityList is unavailable"}
    end
    local ok, decoded = pcall(json.decode, newActText)
    if not ok or type(decoded) ~= "table" then
      removeAllStageFiles()
      return {ok = false, localOnly = true, error = "ActivityList contains invalid JSON"}
    end
    newActTbl = decoded
  end

  local actToCheck = actChanged and newActTbl or oldActTbl
  if type(actToCheck) ~= "table" or type(actToCheck.Activities) ~= "table" then
    removeAllStageFiles()
    return {ok = false, localOnly = true, error = "ActivityList.Activities must be an array"}
  end
  local activityIds = {}
  for _, activity in ipairs(actToCheck.Activities) do
    if type(activity) ~= "table" then
      removeAllStageFiles()
      return {ok = false, localOnly = true, error = "ActivityList contains a non-object activity"}
    end
    local id = normalizedId(activity["Id-"])
    if not id or id == "-1" then
      removeAllStageFiles()
      return {ok = false, localOnly = true, error = "ActivityList contains an invalid activity ID"}
    end
    if activityIds[id] then
      removeAllStageFiles()
      return {ok = false, localOnly = true, error = "ActivityList contains duplicate activity ID " .. id}
    end
    activityIds[id] = true
    if type(activity.Roles) ~= "table" then
      removeAllStageFiles()
      return {ok = false, localOnly = true, error = "Activity " .. id .. " has an invalid Roles value"}
    end
    for _, role in ipairs(activity.Roles) do
      local roleOk, roleError = validateDeviceReference(
        deviceIds,
        type(role) == "table" and role["DeviceId-"] or nil,
        "Activity " .. id .. " role"
      )
      if not roleOk then
        removeAllStageFiles()
        return {ok = false, localOnly = true, error = roleError}
      end
    end
  end
  if not actChanged then
    oldActTbl = nil
  end
  engineReload.gc()

  local newMapText
  if mapChanged then
    local baselineSlots = {}
    do
      local oldMapText = readFile("/data/resources/MapList.json")
      if type(oldMapText) == "string" then
        baselineSlots = configReady.baselineSlotsFromText(oldMapText)
        oldMapText = nil
        engineReload.gc()
      end
    end
    newMapText = type(request.mapListFile) == "string" and readFile(request.mapListFile) or nil
    removeStageFile(request.mapListFile)
    if type(newMapText) ~= "string" then
      removeAllStageFiles()
      return {ok = false, localOnly = true, error = "staged MapList is unavailable"}
    end
    local mapOk, mapErr = configReady.forEachJsonArrayObject(newMapText, "ButtonMaps", function(buttonMap)
      return configReady.validateButtonMap(buttonMap, activityIds, deviceIds, baselineSlots)
    end)
    baselineSlots = nil
    engineReload.gc()
    if not mapOk then
      removeAllStageFiles()
      if mapErr == "missing ButtonMaps" or mapErr == "ButtonMaps must be an array" then
        mapErr = "MapList.ButtonMaps must be an array"
      elseif mapErr == "ButtonMaps contains a non-object element" then
        mapErr = "MapList contains a non-object button map"
      end
      return {ok = false, localOnly = true, error = mapErr}
    end
  elseif actChanged then
    local curMapText = readFile("/data/resources/MapList.json")
    if type(curMapText) == "string" then
      local mapOk, mapErr = configReady.forEachJsonArrayObject(curMapText, "ButtonMaps", function(buttonMap)
        return configReady.validateButtonMap(buttonMap, activityIds, deviceIds, nil, true)
      end)
      curMapText = nil
      engineReload.gc()
      if not mapOk then
        removeAllStageFiles()
        return {ok = false, localOnly = true, error = mapErr}
      end
    end
  end

  local newFnText
  if fnChanged then
    newFnText = type(request.functionListFile) == "string" and readFile(request.functionListFile) or nil
    removeStageFile(request.functionListFile)
    if type(newFnText) ~= "string" then
      return {ok = false, localOnly = true, error = "staged FunctionList is unavailable"}
    end
    local fnOk, fnErr = configReady.validateStagedFunctionList(newFnText, activityIds, deviceIds)
    engineReload.gc()
    if not fnOk then
      return {ok = false, localOnly = true, error = fnErr}
    end
  elseif actChanged then
    local curFnText = readFile("/data/resources/FunctionList.json")
    if type(curFnText) == "string" then
      local fnOk, fnErr = configReady.validateStagedFunctionList(curFnText, activityIds, deviceIds)
      curFnText = nil
      engineReload.gc()
      if not fnOk then
        return {ok = false, localOnly = true, error = fnErr}
      end
    end
  end
  deviceIds = nil
  activityIds = nil
  engineReload.gc()

  if resources.isAnySyncInProgress() then
    return {
      ok = false,
      localOnly = true,
      error = "a Harmony sync is in progress; try again when it finishes"
    }
  end

  local previousConfigVersion = tonumber(digest.configVersion) or 0
  local actEtag, mapEtag, fnEtag = oldActMeta.etag, oldMapMeta.etag, oldFnMeta.etag
  local wroteResources = {}
  local function rollbackChanged()
    if not next(wroteResources) then
      return true
    end
    local bdir = type(request.backupDir) == "string" and request.backupDir or ""
    if bdir == "" then
      return false
    end
    local allOk = true
    local rbNames = {}
    local specs = {
      {flag = "ActivityList", file = "ActivityList.json", meta = oldActMeta},
      {flag = "MapList", file = "MapList.json", meta = oldMapMeta},
      {flag = "FunctionList", file = "FunctionList.json", meta = oldFnMeta},
    }
    for _, sp in ipairs(specs) do
      if wroteResources[sp.flag] then
        local btext = readFile(bdir .. "/" .. sp.file)
        if type(btext) ~= "string" then
          allOk = false
        else
          local okRb = saveResource(sp.flag, nil, sp.meta.etag, sp.meta.hetag, btext)
          btext = nil
          engineReload.gc()
          if okRb then
            table.insert(rbNames, sp.flag)
          else
            allOk = false
          end
        end
      end
    end
    local reloadOk = (#rbNames == 0) or reloadActivityEngine(rbNames)
    digest.configVersion = previousConfigVersion
    pcall(function()
      digest:saveStateDigest()
      notifyLocalClients()
    end)
    return allOk and reloadOk
  end

  local reloadNames = {}
  if actChanged then
    actEtag = localEtag()
    local actHetag = localHetag()
    wroteResources.ActivityList = true
    local ok, err = saveResource("ActivityList", nil, actEtag, actHetag, newActText)
    newActText = nil
    engineReload.gc()
    if not ok then
      return {ok = false, localOnly = true, rolledBack = rollbackChanged() and true or false, error = err}
    end
    table.insert(reloadNames, "ActivityList")
  end
  if fnChanged then
    tokenCounter = tokenCounter + 1
    fnEtag = localEtag()
    local fnHetag = localHetag()
    wroteResources.FunctionList = true
    local ok, err = saveResource("FunctionList", nil, fnEtag, fnHetag, newFnText)
    newFnText = nil
    engineReload.gc()
    if not ok then
      return {ok = false, localOnly = true, rolledBack = rollbackChanged() and true or false, error = err}
    end
    table.insert(reloadNames, "FunctionList")
  end
  if mapChanged then
    tokenCounter = tokenCounter + 1
    mapEtag = localEtag()
    local mapHetag = localHetag()
    wroteResources.MapList = true
    local ok, err = saveResource("MapList", nil, mapEtag, mapHetag, newMapText)
    newMapText = nil
    engineReload.gc()
    if not ok then
      return {ok = false, localOnly = true, rolledBack = rollbackChanged() and true or false, error = err}
    end
    table.insert(reloadNames, "MapList")
  end
  if #reloadNames == 0 then
    reloadNames = {"ActivityList", "FunctionList", "MapList"}
  end
  local reloadOk, reloadErr = reloadActivityEngine(reloadNames)
  if not reloadOk then
    return {
      ok = false,
      localOnly = true,
      rolledBack = rollbackChanged() and true or false,
      error = reloadErr
    }
  end
  local engineReady, engineError = waitForActivityEngine()
  if not engineReady then
    log.notice("activity engine barrier:", engineError)
  end
  digest.configVersion = previousConfigVersion + 1
  if actChanged then
    local iconsChecked, iconsChanged = pcall(
      remoteImages.activityIconsChanged, oldActTbl, newActTbl
    )
    if not iconsChecked or iconsChanged then
      digest.contentVersion = (tonumber(digest.contentVersion) or 0) + 1
    end
  end
  digest.stateVersion = (tonumber(digest.stateVersion) or 0) + 1
  local digestOk, digestError = pcall(function()
    digest:saveStateDigest()
    notifyLocalClients()
  end)
  if not digestOk then
    return {
      ok = false,
      localOnly = true,
      rolledBack = rollbackChanged() and true or false,
      error = "could not publish the local configuration revision: " ..
        tostring(digestError)
    }
  end
  if actChanged then
    local pruned, pruneError = pcall(remoteImages.pruneActivityIcons, oldActTbl, newActTbl)
    if not pruned then
      log.notice("codexactivity: could not remove unused activity icons:", tostring(pruneError))
    end
  end
  oldActTbl = nil
  newActTbl = nil
  engineReload.gc()
  return {
    ok = true,
    localOnly = true,
    reloaded = true,
    activityEngineReady = engineReady and true or false,
    activityEngineDetail = engineError,
    configVersion = digest.configVersion,
    activityEtag = actEtag,
    mapEtag = mapEtag,
    functionEtag = fnEtag,
    activityChanged = actChanged,
    mapChanged = mapChanged,
    functionChanged = fnChanged
  }
end

local function commitActivityResources(request)
  if request.staged == true then
    return configReady.commitStagedActivityResources(request)
  end
  if not blockerActive() then
    return {
      ok = false,
      localOnly = true,
      error = configReady.blockerOff
    }
  end
  if type(request.baseRevision) == "string" and request.baseRevision ~= "" then
    local currentRevision = currentActivityRevision()
    if currentRevision and currentRevision ~= request.baseRevision then
      return {
        ok = false,
        conflict = true,
        localOnly = true,
        revision = currentRevision,
        error = "activity resources changed since this editor loaded"
      }
    end
  end
  local oldActivities, activityReadError = resourceSnapshot("ActivityList")
  if not oldActivities then
    return {ok = false, localOnly = true, error = activityReadError}
  end
  local oldMaps, mapReadError = resourceSnapshot("MapList")
  if not oldMaps then
    return {ok = false, localOnly = true, error = mapReadError}
  end
  local oldFunctions, functionReadError = resourceSnapshot("FunctionList")
  if not oldFunctions then
    return {ok = false, localOnly = true, error = functionReadError}
  end
  local devices, deviceReadError = resourceSnapshot("DeviceList")
  if not devices then
    return {ok = false, localOnly = true, error = deviceReadError}
  end
  local valid, validationError = validateGraph(
    request.activityList,
    request.mapList,
    request.functionList,
    devices.resource,
    oldMaps.resource
  )
  keepAlive()
  if not valid then
    return {ok = false, localOnly = true, error = validationError}
  end

  if resources.isAnySyncInProgress() then
    return {
      ok = false,
      localOnly = true,
      error = "a Harmony sync is in progress; try again when it finishes"
    }
  end

  local previousConfigVersion = tonumber(digest.configVersion) or 0
  local activityEtag = localEtag()
  local mapEtag = localEtag()
  local functionEtag = localEtag()
  local activityHetag = localHetag()
  tokenCounter = tokenCounter + 1
  local mapHetag = localHetag()
  tokenCounter = tokenCounter + 1
  local functionHetag = localHetag()

  local ok, err = saveResource(
    "ActivityList", request.activityList, activityEtag, activityHetag
  )
  if not ok then
    local restored = restoreSnapshots(
      oldActivities, oldMaps, oldFunctions, previousConfigVersion
    )
    return {
      ok = false,
      localOnly = true,
      rolledBack = restored and true or false,
      error = err
    }
  end
  ok, err = saveResource("MapList", request.mapList, mapEtag, mapHetag)
  if not ok then
    local restored = restoreSnapshots(
      oldActivities, oldMaps, oldFunctions, previousConfigVersion
    )
    return {
      ok = false,
      localOnly = true,
      rolledBack = restored and true or false,
      error = err
    }
  end
  ok, err = saveResource(
    "FunctionList",
    request.functionList,
    functionEtag,
    functionHetag
  )
  if not ok then
    local restored = restoreSnapshots(
      oldActivities, oldMaps, oldFunctions, previousConfigVersion
    )
    return {
      ok = false,
      localOnly = true,
      rolledBack = restored and true or false,
      error = err
    }
  end
  ok, err = reloadActivityEngine()
  if not ok then
    local restored = restoreSnapshots(
      oldActivities, oldMaps, oldFunctions, previousConfigVersion
    )
    return {
      ok = false,
      localOnly = true,
      rolledBack = restored and true or false,
      error = err
    }
  end
  -- harmonyengine is already live with the new config, so a slow activity
  -- engine is not a reason to roll back: its queued init runs next. Wait so
  -- remotes don't see the new revision early, and report a timeout.
  local engineReady, engineError = waitForActivityEngine()
  if not engineReady then
    log.notice("activity engine barrier:", engineError)
  end

  digest.configVersion = previousConfigVersion + 1
  -- A screen remote fetches activity icons only when contentVersion moves.
  local iconsChecked, iconsChanged = pcall(
    remoteImages.activityIconsChanged, oldActivities.resource, request.activityList
  )
  if not iconsChecked or iconsChanged then
    digest.contentVersion = (tonumber(digest.contentVersion) or 0) + 1
  end
  -- connect.statedigest?get answers 304 unless stateVersion changes.
  digest.stateVersion = (tonumber(digest.stateVersion) or 0) + 1
  local digestOk, digestError = pcall(function()
    digest:saveStateDigest()
    notifyLocalClients()
  end)
  if not digestOk then
    local restored = restoreSnapshots(
      oldActivities, oldMaps, oldFunctions, previousConfigVersion
    )
    return {
      ok = false,
      localOnly = true,
      rolledBack = restored and true or false,
      error = "could not publish the local configuration revision: " ..
        tostring(digestError)
    }
  end

  -- The save is published; icons only the old list used can go.
  local pruned, pruneError = pcall(remoteImages.pruneActivityIcons, oldActivities.resource, request.activityList)
  if not pruned then
    log.notice("codexactivity: could not remove unused activity icons:", tostring(pruneError))
  end

  return {
    ok = true,
    localOnly = true,
    reloaded = true,
    activityEngineReady = engineReady and true or false,
    activityEngineDetail = engineError,
    configVersion = digest.configVersion,
    activityEtag = activityEtag,
    mapEtag = mapEtag,
    functionEtag = functionEtag,
    activityChanged = request.activityChanged and true or false,
    mapChanged = request.mapChanged and true or false,
    functionChanged = request.functionChanged and true or false
  }
end

local function statusResponse()
  local activities = resourceSnapshot("ActivityList")
  local maps = resourceSnapshot("MapList")
  local functions = resourceSnapshot("FunctionList")
  return {
    ok = activities ~= nil and maps ~= nil and functions ~= nil and blockerActive(),
    localOnly = true,
    blockerActive = blockerActive(),
    state = workerTask and "running" or "stopped",
    configVersion = digest.configVersion,
    activityEtag = activities and activities.etag or nil,
    mapEtag = maps and maps.etag or nil,
    functionEtag = functions and functions.etag or nil
  }
end

-- Publish a new revision so the remote and /api/state see a change.
-- contentChanged: images changed too. A screen remote's quick sync (on
-- wake) fetches images only when contentVersion moves, as the stock
-- setup.sync?contentchanged handler does.
local function bumpRevision(contentChanged)
  digest.configVersion = (tonumber(digest.configVersion) or 0) + 1
  if contentChanged then
    digest.contentVersion = (tonumber(digest.contentVersion) or 0) + 1
  end
  -- connect.statedigest?get answers 304 unless stateVersion changes.
  digest.stateVersion = (tonumber(digest.stateVersion) or 0) + 1
  local digestOk, digestError = pcall(function()
    digest:saveStateDigest()
    notifyLocalClients()
  end)
  if not digestOk then
    log.warning("codexactivity: could not publish the revision:", tostring(digestError))
  end
end

-- After a reload: wait for the activity engine, then publish a new revision.
local function publishLocalRevision()
  local engineReady, engineError = waitForActivityEngine()
  if not engineReady then
    log.notice("activity engine barrier:", engineError)
  end
  bumpRevision()
  return engineReady and true or false
end

local POWER_TYPE_IDS = {none = 0, discrete = 1, toggle = 2}
local DEVICE_LIST_FILE = "/data/resources/DeviceList.json"
local DEVICE_ENTRY_KEYS = {"Device", "Commands", "DeviceFeatures"}

-- codex_webui edits DeviceList as text: it finds a device by its
-- "Device":{...} object and that device's commands at the next "Commands":[.
-- json.encode writes keys in hash order, so write each entry's keys in the
-- order those scanners expect.
local function encodeDeviceList(deviceList)
  local entries = {}
  for i, entry in ipairs(deviceList.DevicesWithFeatures) do
    local parts = {}
    for _, key in ipairs(DEVICE_ENTRY_KEYS) do
      if entry[key] ~= nil then
        parts[#parts + 1] = '"' .. key .. '":' .. json.encode(entry[key])
      end
    end
    for key, value in pairs(entry) do
      if key ~= "Device" and key ~= "Commands" and key ~= "DeviceFeatures" then
        parts[#parts + 1] = json.encode(tostring(key)) .. ":" .. json.encode(value)
      end
    end
    entries[i] = "{" .. table.concat(parts, ",") .. "}"
  end
  local tail = {}
  for key, value in pairs(deviceList) do
    if key ~= "DevicesWithFeatures" then
      tail[#tail + 1] = "," .. json.encode(tostring(key)) .. ":" .. json.encode(value)
    end
  end
  return '{"DevicesWithFeatures":[' .. table.concat(entries, ",") .. "]" ..
    table.concat(tail) .. "}"
end

local function saveDeviceListText(text, expected, etag, hetag, stillCurrent)
  keepAlive()
  if stillCurrent and not stillCurrent() then return nil, "DeviceList changed", true end
  local ok, detail = resources.saveResource("application/json", etag, text, "DeviceList", nil, hetag)
  keepAlive()
  if not ok then return nil, tostring(detail or "could not save local DeviceList") end
  local status, actualEtag, actual = resources.getResource("DeviceList")
  keepAlive()
  if tostring(status or "") ~= "200" or actualEtag ~= etag or
      type(actual) ~= "table" or not sameValue(expected, actual) then
    return nil, "local DeviceList verification failed"
  end
  keepAlive()
  return true
end

local function wholeNumber(value, low, high)
  if type(value) ~= "number" or value ~= math.floor(value) or
      value < low or value > high then
    return nil
  end
  return value
end

local function deviceEntry(deviceList, deviceId)
  if type(deviceList) ~= "table" or
      type(deviceList.DevicesWithFeatures) ~= "table" then
    return nil
  end
  for _, entry in ipairs(deviceList.DevicesWithFeatures) do
    local device = type(entry) == "table" and entry.Device or nil
    if type(device) == "table" and normalizedId(device["Id-"]) == deviceId then
      return entry
    end
  end
  return nil
end

-- The engine keys commands by lower-cased name; return the stored spelling.
local function storedCommandName(entry, name)
  if type(name) ~= "string" or name == "" or type(entry.Commands) ~= "table" then
    return nil
  end
  local wanted = string.lower(name)
  for _, command in ipairs(entry.Commands) do
    if type(command) == "table" and type(command.Name) == "string" and
        string.lower(command.Name) == wanted then
      return command.Name
    end
  end
  return nil
end

local function pressActions(commandName)
  if not commandName then
    return {}
  end
  return {{
    __type = "IRPressAction",
    IRCommandName = commandName,
    Order = 0,
    Duration = json.null,
    ActionId = 0
  }}
end

-- Device settings carry only command names, so a stored list that already
-- starts with that command is kept as stored: waits, extra presses, Duration.
local function keptActions(list, commandName)
  if commandName and type(list) == "table" then
    for _, action in ipairs(list) do
      if type(action) == "table" and type(action.IRCommandName) == "string" and action.IRCommandName ~= "" then
        if string.lower(action.IRCommandName) == string.lower(commandName) then
          return list
        end
        break
      end
    end
  end
  return pressActions(commandName)
end

local function powerFeatureOf(entry)
  if type(entry.DeviceFeatures) ~= "table" then
    entry.DeviceFeatures = {}
  end
  for _, feature in ipairs(entry.DeviceFeatures) do
    if type(feature) == "table" and
        string.find(tostring(feature.__type or ""), "PowerFeature", 1, true) then
      return feature
    end
  end
  local feature = {
    __type = "PowerFeature",
    ["DeviceId-"] = tonumber(entry.Device["Id-"]) or entry.Device["Id-"],
    Id = 0,
    State = 1,
    PowerOnActionId = 0,
    PowerOffActionId = 0,
    PowerToggleActionId = 0,
    PowerOnSetType = 0,
    PowerOffSetType = 0,
    PowerOnResetActions = {},
    PowerOnResetInputName = json.null,
    ConnectedAppPowerOnDelay = 0,
    HasAdditionalActions = false
  }
  table.insert(entry.DeviceFeatures, feature)
  return feature
end

local SWITCH2_DEVICE_TAG = "melodious-switch2-"
local WOL_DEVICE_TAG = "melodious-wol-"

-- Device.ControlPort values as stock Harmony stores them: 7 all of the hub's
-- outputs (built-in and both external mini-blasters, not the remote), 0 the
-- remote's IR blaster, 1 the hub's built-in emitters, 2 and 4 the external
-- mini-blasters.
local IR_OUTPUTS = {[0] = true, [1] = true, [2] = true, [4] = true, [7] = true}

-- Check one device's power and timing settings against its own commands.
local function deviceSettingsFrom(entry, settings)
  if type(settings) ~= "table" or type(settings.power) ~= "table" then
    return nil, "settings.power is required"
  end
  local power = settings.power
  local out = {
    typeId = POWER_TYPE_IDS[power.type],
    interKeyDelay = wholeNumber(settings.interKeyDelayMs, 0, 5000),
    interDeviceDelay = wholeNumber(settings.interDeviceDelayMs, 0, 10000),
    repeats = wholeNumber(settings.repeats, 0, 10),
    powerOnDelay = wholeNumber(power.delayMs, 0, 60000)
  }
  if not out.typeId then
    return nil, "power.type must be discrete, toggle or none"
  end
  if not out.interKeyDelay then
    return nil, "interKeyDelayMs must be a whole number from 0 to 5000"
  end
  if not out.interDeviceDelay then
    return nil, "interDeviceDelayMs must be a whole number from 0 to 10000"
  end
  if not out.repeats then
    return nil, "repeats must be a whole number from 0 to 10"
  end
  if not out.powerOnDelay then
    return nil, "power.delayMs must be a whole number from 0 to 60000"
  end
  if type(power.alwaysOn) ~= "boolean" or
      type(power.onBetweenActivities) ~= "boolean" then
    return nil, "power.alwaysOn and power.onBetweenActivities must be true or false"
  end
  out.alwaysOn = power.alwaysOn
  out.onBetweenActivities = power.onBetweenActivities
  -- Device.ControlPort: which IR emitter sends the device's commands. Optional;
  -- left alone when absent.
  if settings.irOutput ~= nil and settings.irOutput ~= json.null then
    local device = type(entry) == "table" and entry.Device or nil
    -- Transport is a bitmask (1 IR, 32 Bluetooth, 64 IP): any device with the
    -- IR bit has an output, a Sony TV's 65 too. Missing means IR, as the
    -- editors read it.
    if type(device) ~= "table" or (device.Transport ~= nil and device.Transport ~= json.null and
        not (type(device.Transport) == "number" and device.Transport >= 1 and device.Transport % 2 == 1)) then
      return nil, "irOutput applies only to IR devices"
    end
    if not IR_OUTPUTS[settings.irOutput] then
      return nil, "irOutput must be 7 (all hub outputs), 1 (hub), 2 (external 1), 4 (external 2) or 0 (remote)"
    end
    out.irOutput = settings.irOutput
  end
  if out.typeId == 1 then
    local device = type(entry) == "table" and entry.Device or nil
    local detected = type(device) == "table" and device.AutoDetectedDevice or nil
    local isSwitch2 = type(detected) == "table" and type(detected.Id) == "string" and
      string.sub(detected.Id, 1, #SWITCH2_DEVICE_TAG) == SWITCH2_DEVICE_TAG
    local isWol = type(detected) == "table" and type(detected.Id) == "string" and
      string.sub(detected.Id, 1, #WOL_DEVICE_TAG) == WOL_DEVICE_TAG
    out.on = storedCommandName(entry, power.on)
    if (isSwitch2 or isWol) and (power.off == nil or power.off == json.null or power.off == "") then
      out.off = nil
    else
      out.off = storedCommandName(entry, power.off)
    end
    if not out.on or (not isSwitch2 and not isWol and not out.off) then
      return nil, "separate power needs an On and an Off command that the device has"
    end
    if out.off and out.on == out.off then
      return nil, "On and Off are the same command; choose one power button instead"
    end
  elseif out.typeId == 2 then
    out.toggle = storedCommandName(entry, power.toggle)
    if not out.toggle then
      return nil, "one power button needs a command that the device has"
    end
  end
  return out
end

-- InputFeature.InputType: 1 discrete; 2 toggle, which the engine cycles as a
-- relative state.
local INPUT_TYPE_IDS = {discrete = 1, cycle = 2}
local MAX_INPUTS = 32

local function present(value)
  return value ~= nil and value ~= json.null and value ~= ""
end

-- Check the input settings; nil inputs means "leave the inputs alone".
local function inputSettingsFrom(entry, inputs)
  if inputs == nil or inputs == json.null then
    return nil
  end
  if type(inputs) ~= "table" then
    return nil, "settings.inputs must be an object"
  end
  local out = {type = inputs.type, delay = wholeNumber(inputs.delayMs, 0, 60000), list = {}}
  if out.type ~= "none" and not INPUT_TYPE_IDS[out.type] then
    return nil, "inputs.type must be discrete, cycle or none"
  end
  if not out.delay then
    return nil, "inputs.delayMs must be a whole number from 0 to 60000"
  end
  if out.type == "none" then
    return out
  end
  if type(inputs.list) ~= "table" or #inputs.list == 0 or #inputs.list > MAX_INPUTS then
    return nil, "inputs.list must have 1 to " .. MAX_INPUTS .. " inputs"
  end
  local seen = {}
  for i, input in ipairs(inputs.list) do
    local name = type(input) == "table" and type(input.name) == "string" and
      string.match(input.name, "^%s*(.-)%s*$") or ""
    if name == "" or #name > 64 or string.find(name, '[%c"\\]') then
      return nil, "input names must be 1-64 characters without quotes or backslashes"
    end
    if seen[string.lower(name)] then
      return nil, "input " .. name .. " is listed twice"
    end
    seen[string.lower(name)] = name
    local command
    -- A discrete input may have no command (it is selected by doing nothing).
    if out.type == "discrete" and present(input.command) then
      command = storedCommandName(entry, input.command)
      if not command then
        return nil, "input " .. name .. " needs a command that the device has"
      end
    end
    out.list[i] = {name = name, command = command}
  end
  if out.type == "cycle" then
    if #out.list < 2 then
      return nil, "cycling needs at least two inputs"
    end
    out.next = storedCommandName(entry, inputs.next)
    if not out.next then
      return nil, "cycling needs the device's next-input command"
    end
    if present(inputs.previous) then
      out.previous = storedCommandName(entry, inputs.previous)
      if not out.previous then
        return nil, "the previous-input command is not on the device"
      end
    end
    if present(inputs.afterPowerOn) then
      out.afterPowerOn = seen[string.lower(tostring(inputs.afterPowerOn))]
      if not out.afterPowerOn then
        return nil, "the input after power-on must be one of the inputs"
      end
    end
  end
  return out
end

-- Activities name an input by its exact InputName; refuse to drop one that a
-- role still selects, since the engine would silently skip the switch.
local function inputsInUse(deviceId, inputs)
  local activities = resourceSnapshot("ActivityList")
  if not activities or type(activities.resource.Activities) ~= "table" then
    return {"ActivityList could not be read"}
  end
  local names = {}
  for _, input in ipairs(inputs.list) do
    names[input.name] = true
  end
  local problems = {}
  for _, activity in ipairs(activities.resource.Activities) do
    for _, role in ipairs(type(activity.Roles) == "table" and activity.Roles or {}) do
      local selected = type(role) == "table" and role.SelectedInput
      if normalizedId(role["DeviceId-"]) == deviceId and type(selected) == "table" and
          type(selected.Name) == "string" and not names[selected.Name] then
        problems[#problems + 1] = '"' .. tostring(activity.Name or activity["Id-"]) ..
          '" switches it to ' .. selected.Name
      end
    end
  end
  return problems
end

local function featureOf(entry, typeName)
  for i, feature in ipairs(entry.DeviceFeatures) do
    if type(feature) == "table" and
        string.find(tostring(feature.__type or ""), typeName, 1, true) then
      return feature, i
    end
  end
  return nil
end

local function applyInputs(entry, power, inputs)
  local feature, index = featureOf(entry, "InputFeature")
  if inputs.type == "none" then
    if index then
      table.remove(entry.DeviceFeatures, index)
    end
  else
    if not feature then
      feature = {
        __type = "InputFeature",
        ["DeviceId-"] = tonumber(entry.Device["Id-"]) or entry.Device["Id-"],
        Id = 0,
        State = 1,
        CanSkipInputs = 0,
        StartActions = {},
        FinishActions = {},
        HasAdditionalActions = false
      }
      table.insert(entry.DeviceFeatures, 1, feature)
    end
    -- Keep each input's other fields (PortTypes, Id, IsOnline, ...) by name.
    local byName = {}
    for _, old in ipairs(type(feature.Inputs) == "table" and feature.Inputs or {}) do
      if type(old) == "table" and type(old.InputName) == "string" then
        byName[old.InputName] = old
      end
    end
    feature.InputType = INPUT_TYPE_IDS[inputs.type]
    feature.InputDelay = inputs.delay
    if type(feature.DefaultInputDelay) ~= "number" then
      feature.DefaultInputDelay = inputs.delay
    end
    feature.Inputs = {}
    for i, input in ipairs(inputs.list) do
      local item = byName[input.name] or {
        Id = 0,
        ActionId = 0,
        ActionName = json.null,
        StateName = json.null,
        StateValue = json.null,
        Attributes = json.null,
        IsOnline = false,
        IsAutoSwitch = json.null,
        PressDuration = 0,
        PortTypes = json.null,
        DevActionType = 0,
        HasAdditionalActions = false
      }
      item.InputName = input.name
      item.InputOrder = i
      item.IsActiveInput = true
      item.ActionSetTypeId = 1
      item.Actions = pressActions(input.command)
      feature.Inputs[i] = item
    end
    feature.NextActions = pressActions(inputs.next)
    feature.PreviousActions = pressActions(inputs.previous)
  end
  -- A cycled input has to be known after power-on: a ForceValue power-on
  -- reset tells the engine without sending anything.
  local resets = {}
  for _, action in ipairs(type(power.PowerOnResetActions) == "table" and power.PowerOnResetActions or {}) do
    if not (type(action) == "table" and action.StateName == "Input" and action.DevActionType == 1) then
      resets[#resets + 1] = action
    end
  end
  if inputs.afterPowerOn then
    resets[#resets + 1] = {
      __type = "IRDevAction",
      DevActionType = 1,
      StateName = "Input",
      StateValue = inputs.afterPowerOn,
      IRCommandName = json.null,
      Order = #resets,
      ActionId = 0
    }
  end
  power.PowerOnResetActions = resets
end

local function commitDeviceSettings(request)
  if not blockerActive() then
    return {
      ok = false,
      localOnly = true,
      error = configReady.blockerOff
    }
  end
  if resources.isAnySyncInProgress() then
    return {
      ok = false,
      localOnly = true,
      error = "a Harmony sync is in progress; try again when it finishes"
    }
  end
  local deviceId = normalizedId(request.deviceId)
  if not deviceId then
    return {ok = false, localOnly = true, error = "deviceId must be a device ID"}
  end
  local old, readError = resourceSnapshot("DeviceList")
  local oldText = readFile(DEVICE_LIST_FILE)
  if not old or not oldText then
    return {
      ok = false,
      localOnly = true,
      error = readError or "could not read the local DeviceList"
    }
  end
  -- Edit a copy; a failed reload restores the file's exact old text.
  local copied, deviceList = pcall(json.decode, oldText)
  if not copied or type(deviceList) ~= "table" then
    return {ok = false, localOnly = true, error = "could not copy the local DeviceList"}
  end
  local entry = deviceEntry(deviceList, deviceId)
  if not entry then
    return {ok = false, localOnly = true, error = "DeviceList has no device " .. deviceId}
  end
  local settings, settingsError = deviceSettingsFrom(entry, request.settings)
  if not settings then
    return {ok = false, localOnly = true, error = settingsError}
  end
  local inputs, inputsError = inputSettingsFrom(entry, request.settings.inputs)
  if inputsError then
    return {ok = false, localOnly = true, error = inputsError}
  end
  if inputs then
    local problems = inputsInUse(deviceId, inputs)
    if #problems > 0 then
      return {
        ok = false,
        localOnly = true,
        error = "activities still use inputs this change removes: " ..
          table.concat(problems, "; ")
      }
    end
  end

  local device = entry.Device
  device.InterKeyDelay = settings.interKeyDelay
  device.InterDeviceDelay = settings.interDeviceDelay
  device.PressMinRepeats = settings.repeats
  if settings.irOutput ~= nil then
    device.ControlPort = settings.irOutput
  end
  local feature = powerFeatureOf(entry)
  -- A changed power type writes every list afresh.
  local before = feature.PowerTypeId == settings.typeId and feature or {}
  feature.PowerTypeId = settings.typeId
  feature.PowerOnActions = keptActions(before.PowerOnActions, settings.on)
  feature.PowerOffActions = keptActions(before.PowerOffActions, settings.off)
  feature.PowerToggleActions = keptActions(before.PowerToggleActions, settings.toggle)
  feature.PowerOnDelay = settings.powerOnDelay
  if type(feature.DefaultPowerOnDelay) ~= "number" then
    feature.DefaultPowerOnDelay = settings.powerOnDelay
  end
  feature.IsPowerAlwaysOn = settings.alwaysOn
  feature.IsPoweredOnBetweenActivities = settings.onBetweenActivities
  if inputs then
    applyInputs(entry, feature, inputs)
  end

  local deviceEtag = localEtag()
  local encoded, text = pcall(encodeDeviceList, deviceList)
  if not encoded then
    return {ok = false, localOnly = true, error = "could not encode DeviceList: " .. tostring(text)}
  end
  local saved, saveError = saveDeviceListText(text, deviceList, deviceEtag, localHetag())
  if not saved then
    local restored = saveDeviceListText(oldText, old.resource, old.etag, old.hetag)
    return {
      ok = false,
      localOnly = true,
      rolledBack = restored and true or false,
      error = saveError
    }
  end
  local sent, reloaded = pcall(engineReload.send, "config_new", {"DeviceList"})
  if not sent or reloaded ~= true then
    local restored = saveDeviceListText(oldText, old.resource, old.etag, old.hetag)
    pcall(engineReload.send, "config_new", {"DeviceList"})
    return {
      ok = false,
      localOnly = true,
      rolledBack = restored and true or false,
      error = "Harmony engine rejected the device settings reload"
    }
  end
  local engineReady = publishLocalRevision()
  return {
    ok = true,
    localOnly = true,
    reloaded = true,
    deviceId = deviceId,
    activityEngineReady = engineReady,
    configVersion = digest.configVersion,
    deviceEtag = deviceEtag
  }
end

-- Touch device screens. The Touch opens a device (Devices, then the device)
-- from its 16417Device<id> map alone: its sync never pulls FunctionList
-- (sync.lua getResourceListForHub), so no DeviceFunctionMap is needed. A
-- device without the map is listed but opens nothing.
-- Keep helpers in one table so the main chunk stays well below Lua 5.1's
-- 200-local limit.
local deviceScreens = {}
do
  local TOUCH_SCREEN_PREFIX = "16417Device"
-- Logitech issued every map and button ID at or below these floors, so a
-- screen above the floor was made here and may be rebuilt. Same floors as
-- the web wizard's createAllocator.
local MAP_ID_FLOOR = 52944089
local BUTTON_ID_FLOOR = 1878029713
local ID_CEILING = 2147483000
local IDENTITY_KEYS = {
  Id = true,
  ["Id-"] = true,
  ButtonId = true,
  ButtonMapId = true,
  ["ButtonMapId-"] = true
}
-- The Touch's hard keys and the command names the activity wizard matches
-- to each (remote-layout.js REMOTE_BUTTONS, in its order). A lamp's
-- brightness rides on the volume keys.
local TOUCH_SCREEN_KEYS = {
  {"Rewind", "rewind|rev|skipback|previous track"},
  {"Play", "play"},
  {"FastForward", "fastforward|forward|ffwd|next track|skipforward"},
  {"Record", "record|rec"},
  {"Pause", "pause"},
  {"Stop", "stop"},
  {"Red", "red"},
  {"Green", "green"},
  {"Yellow", "yellow"},
  {"Blue", "blue"},
  {"DVR", "dvr|recordings"},
  {"Guide", "guide|epg"},
  {"Info", "info|information|displayinfo|settings|setting|setup|option|options"},
  {"Exit", "exit|clear|cancel"},
  -- Home is its own Touch hard key (the firmware's 29-name key table has both
  -- Menu and Home), so a Home-named command gets a real Home key instead of
  -- hiding behind Menu.
  {"Home", "home"},
  {"Menu", "menu"},
  {"DirectionUp", "up|directionup|arrowup|cursorup"},
  {"DirectionLeft", "left|directionleft|arrowleft|cursorleft"},
  {"DirectionRight", "right|directionright|arrowright|cursorright"},
  {"DirectionDown", "down|directiondown|arrowdown|cursordown"},
  {"Select", "ok|select|enter"},
  {"VolumeUp", "volumeup|volup|vol up|vol_up|volume up|brightnessup"},
  {"VolumeDown", "volumedown|voldown|voldn|vol down|vol_down|vol_dn|volume down|brightnessdown"},
  {"ChannelUp", "channelup|chup|chnext|ch_next|ch up|channel next|channelnext|pageup|pgup"},
  {"ChannelDown", "channeldown|chdown|chdn|chprev|ch_prev|ch down|ch_dn|channel prev|" ..
    "channel previous|channel down|channelprev|channeldn|pagedown|pgdown"},
  {"VolumeMute", "mute"},
  -- Logitech's maps store the Back key as PrevChannel.
  {"PrevChannel", "back|return|previous"}
}

-- Used only when the wizard's aliases above find nothing. These fill otherwise
-- dead keys with an obvious command; they never replace a wizard-alias match.
local TOUCH_SCREEN_FALLBACK_ALIASES = {
  Play = "playpause",
  Pause = "playpause",
  DVR = "list|recordlist|reclist",
  Info = "display",
  Exit = "return|back",
  PrevChannel = "channelprev|channelprevious",
}
local TOUCH_SCREEN_FALLBACK_SUFFIXES = {Rewind = "rewind", FastForward = "fastforward"}

-- The remote's numpad chooses a physical key by CommandName and fires the
-- button's own IndexInMenu. Slots match Logitech's maps; FGT 2 has its own
-- index space, separate from ordinary rows and the FGT 36 `123` row.
local TOUCH_PAD_SLOTS = {
  ["1"] = 0, ["2"] = 1, ["3"] = 2, ["4"] = 3, ["5"] = 4,
  ["6"] = 5, ["7"] = 6, ["8"] = 7, ["9"] = 8,
  ["-"] = 9, ["."] = 9, ["*"] = 9, numberplus = 9,
  ["0"] = 10,
  enter = 11, numberenter = 11, ["#"] = 11, ent = 11,
}

-- One-shot HA / toggle commands (P11, proven G3/G4/S1/S3/S5/S6): a plain
-- button double-fires when held >=300ms. Giving the generated device screen
-- a self-long (ButtonLongPressAction == ButtonAction, EventType 2) makes the
-- hub fire exactly once per press (short at release <600ms, long at 2nd hold).
local ONE_SHOT_COMMANDS = {
  powertoggle = true,
  playpause = true,
  mute = true,
  skipforward = true,
  skipback = true,
  run = true,
  activate = true,
  press = true,
  wake = true,
}

local function isOneShotCommand(name)
  if type(name) == "table" then
    for _, param in ipairs(type(name.Parameters) == "table" and name.Parameters or {}) do
      if type(param) == "table" and param.Key == "{pluginMode}" then return param.Value == "once" end
    end
    name = name.Name
  end
  if type(name) ~= "string" or name == "" then return false end
  local key = string.lower(name):gsub("[^%w]", "")
  return ONE_SHOT_COMMANDS[key] == true
end

-- Gesture keys the Touch resolves locally (P18, proven G1d & S4).
local GESTURE_KEYS = {
  SwipeUp = true,
  SwipeDown = true,
  SwipeLeft = true,
  SwipeRight = true,
  Tap = true,
}

-- Every map and button ID in use, and the next free one above the floors.
local function identityAllocator(...)
  local seen, nextMap, nextButton = {}, MAP_ID_FLOOR + 1, BUTTON_ID_FLOOR + 1
  local walked = 0
  local function walk(value)
    if type(value) ~= "table" then
      return
    end
    walked = walked + 1
    if walked >= 256 then
      walked = 0
      keepAlive()
    end
    for key, child in pairs(value) do
      if IDENTITY_KEYS[key] then
        local n = tonumber(child)
        if n and n > 0 then
          seen[n] = true
          if string.sub(key, 1, 11) == "ButtonMapId" then
            nextMap = math.max(nextMap, n + 1)
          else
            nextButton = math.max(nextButton, n + 1)
          end
        end
      else
        walk(child)
      end
    end
  end
  for i = 1, select("#", ...) do
    walk((select(i, ...)))
  end
  local function take(cursor)
    while seen[cursor] do
      cursor = cursor + 1
    end
    if cursor >= ID_CEILING then
      return nil
    end
    seen[cursor] = true
    return cursor
  end
  return {
    mapId = function()
      local id = take(nextMap)
      nextMap = (id or nextMap) + 1
      return id
    end,
    buttonId = function()
      local id = take(nextButton)
      nextButton = (id or nextButton) + 1
      return id
    end
  }
end

-- ir_command_key: lower case, letters and digits only.
local function screenCommandKey(name)
  return (string.gsub(string.lower(tostring(name or "")), "[^%w]", ""))
end

local function abbreviateScreenLabel(text)
  if #text <= 14 then return text end
  return string.sub(text, 1, 13) .. "."
end

-- The remote splits CamelCase, uppercases, then hard-breaks at byte 14. Keep
-- short names as they are. For a longer name, pre-split at words and pad the
-- first line to byte 14 with printable spaces so the remote breaks there too.
local function screenLabel(name)
  local spaced = name
  if name ~= "TiVo" and name ~= "SetUp" then
    spaced = string.gsub(name, "(%l)(%u)", "%1 %2")
  end
  spaced = string.gsub(spaced, "%s+", " ")
  spaced = string.gsub(spaced, "^%s+", "")
  spaced = string.gsub(spaced, "%s+$", "")
  if #spaced <= 14 then return name end
  local words = {}
  for word in string.gmatch(spaced, "%S+") do words[#words + 1] = word end
  local first = table.remove(words, 1) or spaced
  while #words > 0 do
    local candidate = first .. " " .. words[1]
    if #candidate > 14 then break end
    first = candidate
    table.remove(words, 1)
  end
  first = abbreviateScreenLabel(first)
  if #words == 0 then return first end
  local second = abbreviateScreenLabel(table.concat(words, " "))
  return first .. string.rep(" ", 15 - #first) .. second
end

-- The first command named exactly as one of the aliases. Unlike the
-- wizard, no substring matches: "right" is in "BrightnessUp" and "clear" in
-- "ClearVoice", and a command no key takes is still on screen.
local function screenCommandFor(commandsByKey, key, aliases)
  local first = commandsByKey[screenCommandKey(key)]
  for alias in string.gmatch(aliases, "[^|]+") do
    local candidate = commandsByKey[screenCommandKey(alias)]
    if candidate and (not first or candidate.order < first.order) then
      first = candidate
    end
  end
  return first and first.command
end

local function screenCommandEnding(commandsByKey, suffix)
  local first
  for key, candidate in pairs(commandsByKey) do
    if #key > #suffix and string.sub(key, -#suffix) == suffix and
        (not first or candidate.order < first.order) then
      first = candidate
    end
  end
  return first and first.command
end

local function isTouchScreenId(identifier)
  return type(identifier) == "string" and
    string.sub(identifier, 1, #TOUCH_SCREEN_PREFIX) == TOUCH_SCREEN_PREFIX
end

local function touchScreenOf(buttonMaps, deviceId)
  for _, map in ipairs(buttonMaps) do
    if type(map) == "table" and map.ButtonMapIdentifier == TOUCH_SCREEN_PREFIX .. deviceId then
      return map
    end
  end
  return nil
end

-- Logitech's own screens are never rebuilt or removed.
local function isLocalTouchScreen(map)
  local id = tonumber(map["ButtonMapId-"])
  return id ~= nil and id > MAP_ID_FLOOR
end

-- A new screen copies its surface and remote from one the Touch already has.
local function touchScreenTemplate(buttonMaps)
  local found
  for i, map in ipairs(buttonMaps) do
    if i % 16 == 0 then keepAlive() end
    if type(map) == "table" and type(map.ButtonMapIdentifier) == "string" and
        string.sub(map.ButtonMapIdentifier, 1, 5) == "16417" and
        tonumber(map["SurfaceId-"]) and tonumber(map["RemoteId-"]) then
      if isTouchScreenId(map.ButtonMapIdentifier) then
        return map
      end
      found = found or map
    end
  end
  return found
end

-- Build a device's screen from its commands: the hard keys the wizard's
-- aliases and obvious fallbacks find, and every other command in device order.
-- Ordinary rows and `123` have unique non-pad slots; FGT 2 digits have their
-- own pad slots. Buttons that keep their key or command keep their ButtonId.
--
-- An edited row keeps its text, FunctionId and place on rebuild (#310); new
-- commands go at the end and rows whose command is gone are dropped. Hidden
-- rows are kept in MelodiousDeviceHiddenRows on the map so they survive a
-- Home Assistant push. On the first row edit, commands never on the screen
-- start hidden, so one edit doesn't fill the screen.
--
-- rowEdits: {commandName, text (1-64 printable), functionId (0-300), hidden,
-- index (0-255, below the row count)}; every commandName must be a row here.
local function touchScreenMap(entry, old, template, alloc, ensureSoft, keyChanges, resetKeys, rowEdits)
  local deviceId = normalizedId(entry.Device["Id-"])
  local commands, commandsByKey, commandsByName, seenNames = {}, {}, {}, {}
  for i, command in ipairs(type(entry.Commands) == "table" and entry.Commands or {}) do
    if i % 64 == 0 then keepAlive() end
    if type(command) == "table" and type(command.Name) == "string" and command.Name ~= "" then
      commandsByName[command.Name] = commandsByName[command.Name] or command
      local name = string.lower(command.Name)
      if not seenNames[name] then
        seenNames[name] = true
        commands[#commands + 1] = command
        local key = screenCommandKey(name)
        commandsByKey[key] = commandsByKey[key] or {command = command, order = i}
      end
    end
  end
  if not deviceId or (#commands == 0 and not (ensureSoft or keyChanges or resetKeys)) then
    return nil, "the device has no commands to put on its screen"
  end
  -- MapList is also the sync resource. The stock readers consume Buttons;
  -- the map-level field records our choices even when there's no hard button.
  -- False means explicitly cleared. A missing command leaves the key blank
  -- and keeps the choice in case that command comes back.
  local overrides, validKeys = {}, {}
  for _, key in ipairs(TOUCH_SCREEN_KEYS) do
    local name = key[1]
    validKeys[name] = true
    if not resetKeys and old and type(old.MelodiousDeviceKeyOverrides) == "table" then
      local choice = old.MelodiousDeviceKeyOverrides[name]
      if type(choice) == "string" or choice == false then overrides[name] = choice end
    end
  end
  for key, change in pairs(keyChanges or {}) do
    -- Only screen remotes have device maps. Smart Control's separate hard-key
    -- set is for its activity maps, and includes keys (e.g. digits) not here.
    if not validKeys[key] then return nil, "hardKeys contains a key not supported in Touch device mode" end
    if type(change) ~= "table" or change == json.null then
      return nil, "hardKeys." .. key .. " must specify command or clear"
    end
    for field in pairs(change) do
      if field ~= "command" and field ~= "clear" then return nil, "unexpected field in hardKeys." .. key end
    end
    if change.clear == true and change.command == nil then
      overrides[key] = false
    elseif change.clear == nil and type(change.command) == "string" and commandsByName[change.command] then
      overrides[key] = change.command
    else
      return nil, "hardKeys." .. key .. " must clear the key or name a command on this device"
    end
  end
  local oldIds, oldLooks = {}, {}
  for i, button in ipairs(old and type(old.Buttons) == "table" and old.Buttons or {}) do
    if i % 64 == 0 then keepAlive() end
    local kind = type(button) == "table" and tostring(button.__type or "") or ""
    local action = type(button) == "table" and button.ButtonAction or nil
    local id = type(button) == "table" and tonumber(button.ButtonId) or nil
    if id and id > 0 then
      if string.find(kind, "HardRemoteButton", 1, true) and type(button.ButtonKey) == "string" then
        oldIds["hard:" .. button.ButtonKey] = id
      elseif string.find(kind, "SoftRemoteButton", 1, true) and type(action) == "table" then
        local softKey
        if action.ActionName == "Numpad" then
          softKey = "numpad"
        elseif type(action.CommandName) == "string" then
          softKey = "soft:" .. string.lower(action.CommandName)
        end
        if softKey then
          oldIds[softKey] = oldIds[softKey] or id
          -- The row as it is on the screen now: a custom name, an icon and a
          -- place keep their values. Text still equal to the command name is
          -- the builder's old default, so a rebuild can polish that label.
          if not oldLooks[softKey] then
            local menu = type(button.MenuItem) == "table" and button.MenuItem or {}
            local text = type(button.TextOnRemote) == "string" and button.TextOnRemote ~= "" and
              button.TextOnRemote or nil
            if text == action.CommandName and softKey ~= "numpad" then text = nil end
            oldLooks[softKey] = {
              text = text,
              functionId = tonumber(action["FunctionId-"]),
              index = tonumber(menu.IndexInMenu)
            }
          end
        end
      end
    end
  end
  -- Rows the user hid. They have no button, so their look lives on the map:
  -- {hidden = true} plus whichever of text, functionId, index and pad was set.
  -- A command that is gone keeps its entry, like a hard-key choice does.
  local hiddenRows, hiddenFlags = {}, {}
  for name, value in pairs(old and type(old.MelodiousDeviceHiddenRows) == "table" and
      old.MelodiousDeviceHiddenRows or {}) do
    if type(name) == "string" and (value == true or type(value) == "table") then
      local kept = type(value) == "table" and value or {}
      hiddenRows[name] = {
        hidden = true,
        text = type(kept.text) == "string" and kept.text or nil,
        functionId = type(kept.functionId) == "number" and kept.functionId or nil,
        index = type(kept.index) == "number" and kept.index or nil,
        pad = type(kept.pad) == "number" and kept.pad or nil
      }
      hiddenFlags[name] = true
    end
  end
  local edits = {}
  if rowEdits ~= nil then
    if type(rowEdits) ~= "table" or rowEdits == json.null then
      return nil, "rows must be an array"
    end
    for key in pairs(rowEdits) do
      if type(key) ~= "number" or key < 1 or key ~= math.floor(key) then
        return nil, "rows must be an array"
      end
    end
    if next(rowEdits) == nil then
      return nil, "rows must name at least one row"
    end
    for _, edit in ipairs(rowEdits) do
      if type(edit) ~= "table" or edit == json.null then
        return nil, "each row edit must be an object"
      end
      for field in pairs(edit) do
        if field ~= "commandName" and field ~= "text" and field ~= "functionId" and
            field ~= "hidden" and field ~= "index" then
          return nil, "unexpected field in rows." .. tostring(field)
        end
      end
      if type(edit.commandName) ~= "string" or edit.commandName == "" or #edit.commandName > 64 then
        return nil, "each row edit needs the name of a command on this device"
      end
      local key = string.lower(edit.commandName)
      if edits[key] then
        return nil, "rows names " .. edit.commandName .. " twice"
      end
      if edit.text ~= nil and (type(edit.text) ~= "string" or edit.text == "" or #edit.text > 64 or
          string.find(edit.text, "%c")) then
        return nil, "rows." .. edit.commandName .. ".text must be 1 to 64 printable characters"
      end
      if edit.functionId ~= nil and (type(edit.functionId) ~= "number" or
          edit.functionId ~= math.floor(edit.functionId) or edit.functionId < 0 or edit.functionId > 300) then
        return nil, "rows." .. edit.commandName .. ".functionId must be an integer from 0 to 300"
      end
      if edit.hidden ~= nil and type(edit.hidden) ~= "boolean" then
        return nil, "rows." .. edit.commandName .. ".hidden must be true or false"
      end
      if edit.index ~= nil and (type(edit.index) ~= "number" or edit.index ~= math.floor(edit.index) or
          edit.index < 0 or edit.index > 255) then
        return nil, "rows." .. edit.commandName .. ".index must be an integer from 0 to 255"
      end
      if edit.text == nil and edit.functionId == nil and edit.hidden == nil and edit.index == nil then
        return nil, "the row edit for " .. edit.commandName .. " changes nothing"
      end
      edits[key] = edit
      if edit.hidden == true then
        hiddenFlags[key] = true
      elseif edit.hidden == false then
        hiddenFlags[key] = nil
      end
    end
  end
  local function buttonId(key)
    return oldIds[key] or alloc.buttonId()
  end
  local function commandAction(command, eventType)
    return {
      ["DeviceId-"] = tonumber(deviceId),
      __type = "ButtonCommandAction",
      ["FunctionId-"] = tonumber(command.FunctionId) or tonumber(command["FunctionId-"]) or 0,
      Order = 0,
      CommandName = command.Name,
      EventType = eventType,
      Id = 0
    }
  end
  local padSlots, padSlotTaken = {}, {}
  for i, command in ipairs(commands) do
    if i % 64 == 0 then keepAlive() end
    local lower = string.lower(command.Name)
    local key = screenCommandKey(lower)
    if key == "" then key = lower end
    local slot = TOUCH_PAD_SLOTS[key]
    if slot ~= nil and not padSlotTaken[slot] then
      padSlots[lower] = slot
      padSlotTaken[slot] = true
    end
  end
  local hard, onKey = {}, {}
  for _, key in ipairs(TOUCH_SCREEN_KEYS) do
    local command = screenCommandFor(commandsByKey, key[1], key[2])
    local fallback = false
    if not command then
      local aliases = TOUCH_SCREEN_FALLBACK_ALIASES[key[1]]
      if aliases then command = screenCommandFor(commandsByKey, key[1], aliases) end
      local suffix = TOUCH_SCREEN_FALLBACK_SUFFIXES[key[1]]
      if not command and suffix then command = screenCommandEnding(commandsByKey, suffix) end
      fallback = command ~= nil
    end
    -- New screens keep key commands off ordinary rows. On an existing screen,
    -- a fallback adds its key without erasing a row the owner already has.
    if command then
      local lower = string.lower(command.Name)
      local keptRow = old and not resetKeys and (oldLooks["soft:" .. lower] or hiddenRows[lower])
      if not fallback or not keptRow then onKey[command] = true end
    end
    if overrides[key[1]] ~= nil then command = commandsByName[overrides[key[1]]] end
    if command then
      -- P11 Option B: one-shot commands get a self-long so the hub fires
      -- exactly once per press (proven S1/S6 on hard and soft rows).
      local longPress = json.null
      if isOneShotCommand(command) then
        longPress = commandAction(command, 2)
      end
      hard[#hard + 1] = {
        ButtonId = buttonId("hard:" .. key[1]),
        __type = "HardRemoteButton",
        ButtonAction = commandAction(command, 1),
        ButtonDoublePressAction = json.null,
        FunctionGroupType = 0,
        ButtonState = 1,
        ButtonKey = key[1],
        ButtonLongPressAction = longPress
      }
    end
  end
  local buttons, rows, rowLooks = {}, {}, {}
  local pad = {}
  for i, command in ipairs(commands) do
    if i % 64 == 0 then keepAlive() end
    local lower = string.lower(command.Name)
    local padSlot = padSlots[lower]
    -- A device whose commands all matched physical keys still needs a row
    -- on the screen. Keep one hard-key command as a touch target too. A pad
    -- command keeps its pad row even when the same command has a hard key.
    if padSlot or not onKey[command] or
        ((ensureSoft or (#hard == 0 and next(overrides))) and i == #commands and #buttons == 0) then
      rows[lower] = true
      -- The row's look: what the screen has now, then what a hidden row
      -- kept, then this request's edit.
      local look = {}
      local fromOld = oldLooks["soft:" .. lower]
      if fromOld then
        look.text, look.functionId, look.index = fromOld.text, fromOld.functionId, fromOld.index
      end
      local kept = hiddenRows[lower]
      if type(kept) == "table" then
        if kept.text ~= nil and kept.text ~= command.Name then look.text = kept.text end
        if kept.functionId ~= nil then look.functionId = kept.functionId end
        if kept.index ~= nil then look.index = kept.index end
      end
      local edit = edits[lower]
      if edit then
        if edit.text ~= nil then look.text = edit.text end
        if edit.functionId ~= nil then look.functionId = edit.functionId end
        if edit.index ~= nil then look.index = edit.index end
      end
      -- The first row edit starts previously unseen commands hidden unless the
      -- edit shows them, so rebuild doesn't fill the screen (#310). Plain rebuild
      -- still appends; a command forced on as the only soft row is exempt.
      if rowEdits ~= nil and not onKey[command] and not oldLooks["soft:" .. lower] and
          not hiddenFlags[lower] and not (edit and edit.hidden == false) then
        hiddenFlags[lower] = true
      end
      if hiddenFlags[lower] then
        hiddenRows[lower] = {
          hidden = true, text = look.text, functionId = look.functionId, index = look.index, pad = padSlot
        }
      else
        hiddenRows[lower] = nil
        if not padSlot then rowLooks[lower] = look end
        local action = commandAction(command, 0)
        local longPress = json.null
        if isOneShotCommand(command) then
          longPress = commandAction(command, 2)
        end
        if look.functionId and look.functionId > 0 then
          action["FunctionId-"] = look.functionId
          if type(longPress) == "table" then
            longPress["FunctionId-"] = look.functionId
          end
        end
        local target, group, index, label = buttons, 0, #buttons, screenLabel(command.Name)
        if padSlot then target, group, index, label = pad, 2, padSlot, command.Name end
        target[#target + 1] = {
          FunctionGroupType = group,
          ButtonImageKey = json.null,
          ["ImageId-"] = 0,
          MenuItem = {IndexInMenu = index, MenuName = "Device." .. deviceId},
          ButtonId = buttonId("soft:" .. lower),
          ButtonState = 1,
          ButtonAction = action,
          TextOnRemote = look.text or label,
          __type = "SoftRemoteButton",
          ButtonImagePath = json.null,
          ButtonDoublePressAction = json.null,
          ButtonLongPressAction = longPress
        }
      end
    end
  end
  local rowCount = #buttons
  if #pad > 0 then
    local look = {index = oldLooks.numpad and oldLooks.numpad.index or nil}
    -- Ordinary row edits use indexes without the client row. Put `123` after
    -- those rows on an edit; a plain rebuild keeps its on-remote place.
    if rowEdits ~= nil then look.index = nil end
    rowLooks.numpad = look
    buttons[#buttons + 1] = {
      FunctionGroupType = 36,
      ButtonImageKey = json.null,
      ["ImageId-"] = 0,
      MenuItem = {IndexInMenu = #buttons, MenuName = "Device." .. deviceId},
      ButtonId = buttonId("numpad"),
      ButtonState = 1,
      ButtonAction = {__type = "ButtonClientAction", ActionName = "Numpad", Order = 0, EventType = 0, Id = 0},
      TextOnRemote = "123",
      __type = "SoftRemoteButton",
      ButtonImagePath = json.null,
      ButtonDoublePressAction = json.null,
      ButtonLongPressAction = json.null
    }
  end
  local takenIndexes = {}
  for key, edit in pairs(edits) do
    if not rows[key] then
      return nil, "rows names " .. tostring(edit.commandName) .. ", which has no row on this device's screen"
    end
    if edit.index ~= nil and rowLooks[key] then
      if edit.index >= rowCount then
        return nil, "rows." .. tostring(edit.commandName) .. ".index is past the last row on the screen"
      end
      if takenIndexes[edit.index] then
        return nil, "two rows are given index " .. tostring(edit.index)
      end
      takenIndexes[edit.index] = true
    end
  end
  -- Rows already on the screen keep their order; new rows follow in the
  -- device's order. Slots are renumbered so no two rows share one. A row this
  -- request placed wins a slot another row already had.
  local ranked = {}
  for i, button in ipairs(buttons) do
    local commandName = button.ButtonAction.CommandName
    local lower = commandName and string.lower(commandName) or "numpad"
    local look = rowLooks[lower]
    local placed = edits[lower] ~= nil and edits[lower].index ~= nil
    ranked[i] = {button = button, rank = look and look.index or (100000 + i), placed = placed, at = i}
  end
  table.sort(ranked, function(a, b)
    if a.rank ~= b.rank then
      return a.rank < b.rank
    end
    if a.placed ~= b.placed then
      return a.placed
    end
    return a.at < b.at
  end)
  for i, item in ipairs(ranked) do
    buttons[i] = item.button
    buttons[i].MenuItem.IndexInMenu = i - 1
  end
  for _, button in ipairs(pad) do
    buttons[#buttons + 1] = button
  end
  for _, button in ipairs(hard) do
    buttons[#buttons + 1] = button
  end
  local surface = old or template or {}
  local map = {
    ["ButtonMapId-"] = old and tonumber(old["ButtonMapId-"]) or alloc.mapId(),
    ["ButtonMapSurfaceId-"] = surface["ButtonMapSurfaceId-"] or json.null,
    ["DeviceId-"] = tonumber(deviceId),
    __type = "DeviceButtonMap",
    ["RemoteId-"] = surface["RemoteId-"] or json.null,
    ButtonMapIdentifier = TOUCH_SCREEN_PREFIX .. deviceId,
    DateModified = json.null,
    Sequences = json.null,
    ["SurfaceId-"] = surface["SurfaceId-"] or json.null,
    Buttons = buttons
  }
  if next(overrides) then map.MelodiousDeviceKeyOverrides = overrides end
  if next(hiddenRows) then map.MelodiousDeviceHiddenRows = hiddenRows end
  for _, button in ipairs(buttons) do
    if not button.ButtonId then
      return nil, "no free button IDs are left"
    end
  end
  if not map["ButtonMapId-"] then
    return nil, "no free map IDs are left"
  end
  return map
end

local function pairedRfDevices()
  if not system.isMessageRegistered("hal_transaction") then
    return nil, "HAL transaction handler is unavailable"
  end
  keepAlive()
  local resp, halError = engineReload.hal("rf.info")
  keepAlive()
  if type(resp) ~= "table" or tonumber(resp.code) ~= 200 or
      type(resp.data) ~= "table" or type(resp.data.Devices) ~= "table" then
    if halError == "HAL hbus module is unavailable" then
      return nil, halError
    end
    return nil, "could not read paired remotes from HAL rf.info"
  end
  return resp.data.Devices
end

local function hasPairedScreen(devices)
  for _, item in ipairs(devices or {}) do
    if type(item) == "table" and tostring(item.EquadID) == "16417" and
        (tonumber(item.DeviceIndex) or 0) > 0 then
      return true
    end
  end
  return false
end

-- The map list with a device's screen put in place of its old one, or
-- after the other device screens; map nil takes the screen out.
local function withTouchScreen(buttonMaps, deviceId, map)
  local identifier = TOUCH_SCREEN_PREFIX .. deviceId
  local out, at = {}, nil
  for _, existing in ipairs(buttonMaps) do
    if type(existing) == "table" and existing.ButtonMapIdentifier == identifier then
      at = at or #out + 1
    else
      out[#out + 1] = existing
    end
  end
  if map then
    if not at then
      at = #out + 1
      for i, existing in ipairs(out) do
        if type(existing) == "table" and isTouchScreenId(existing.ButtonMapIdentifier) then
          at = i + 1
        end
      end
    end
    table.insert(out, at, map)
  end
  return out
end

local function touchScreenSummary(map)
  local summary = {hardKeys = {}, onScreen = 0}
  for _, button in ipairs(map and map.Buttons or {}) do
    if button.ButtonKey then
      summary.hardKeys[#summary.hardKeys + 1] = button.ButtonKey
    elseif button.FunctionGroupType ~= 2 then
      summary.onScreen = summary.onScreen + 1
    end
  end
  return summary
end

-- Touch Gesture Lookup Simulator (P18): replicate juniper/gesturepad.lua +
-- harmony.lua key-gate over a MapList. Returns {ok, reason, deviceId, command,
-- functionId, resolved, hardKey, hardGateOk, warnings[]}.
local function simulateGestureLookup(mapList, activityId, gestureKey)
  local id = tostring(activityId or "")
  local maps = type(mapList) == "table" and mapList.ButtonMaps or {}
  local activityMap
  for _, m in ipairs(type(maps) == "table" and maps or {}) do
    if type(m) == "table" and m.ButtonMapIdentifier == "16417Activity" .. id then
      activityMap = m
      break
    end
  end
  if not activityMap then
    return {ok = false, reason = "no-activity-map", warnings = {"No Touch screen for this activity yet."}}
  end
  local gesture
  for _, b in ipairs(type(activityMap.Buttons) == "table" and activityMap.Buttons or {}) do
    if type(b) == "table" and tostring(b.__type or ""):find("GestureRemoteButton", 1, true)
        and tostring(b.ButtonKey or "") == tostring(gestureKey) then
      gesture = b
      break
    end
  end
  if not gesture then
    return {ok = false, reason = "no-gesture", warnings = {"No " .. tostring(gestureKey) .. " gesture on this activity yet."}}
  end
  local action = type(gesture) == "table" and gesture.ButtonAction or nil
  if type(action) ~= "table" or type(action.CommandName) ~= "string" or action.CommandName == "" then
    return {ok = false, reason = "no-action", warnings = {tostring(gestureKey) .. " has no command assigned."}}
  end
  local deviceId = tostring(action["DeviceId-"] or "")
  local command = tostring(action.CommandName or "")
  local functionId = tonumber(action["FunctionId-"]) or 0
  local deviceMap
  for _, m in ipairs(type(maps) == "table" and maps or {}) do
    if type(m) == "table" and m.ButtonMapIdentifier == "16417Device" .. deviceId then
      deviceMap = m
      break
    end
  end
  if not deviceMap then
    return {ok = false, reason = "no-device-screen", deviceId = deviceId, command = command,
      functionId = functionId, warnings = {"Device " .. deviceId .. " has no Touch screen, so " .. tostring(gestureKey) .. " does nothing."}}
  end
  local buttons = type(deviceMap.Buttons) == "table" and deviceMap.Buttons or {}
  local target
  if functionId > 0 then
    for _, b in ipairs(buttons) do
      local a = type(b) == "table" and b.ButtonAction or nil
      if type(a) == "table" and tonumber(a["FunctionId-"]) == functionId then
        target = b
        break
      end
    end
  end
  if not target then
    local want = string.lower(command)
    for _, b in ipairs(buttons) do
      if type(b) == "table" then
        local a = b.ButtonAction
        if type(a) == "table" and type(a.__type) == "string" and not a.__type:find("ButtonClientAction", 1, true) then
          if type(a.CommandName) == "string" and string.lower(a.CommandName) == want then
            target = b
            break
          end
          if type(b.ButtonKey) == "string" and string.lower(b.ButtonKey) == want then
            target = b
            break
          end
        end
      end
    end
  end
  if not target then
    return {ok = false, reason = "no-command-on-screen", deviceId = deviceId, command = command,
      functionId = functionId, warnings = {"Device " .. deviceId .. " has no " .. command .. " on its Touch screen."}}
  end
  local warnings = {}
  if isOneShotCommand(command) then
    warnings[#warnings + 1] = "Raw toggles (" .. command .. ") on gestures can double-fire: gestures cannot use hub one-shot protection. Prefer discrete On/Off or Up/Down."
  end
  local isHard = type(target.__type) == "string" and target.__type:find("HardRemoteButton", 1, true) ~= nil
  if isHard then
    local key = tostring(target.ButtonKey or "")
    local activityHard = {}
    for _, b in ipairs(type(activityMap.Buttons) == "table" and activityMap.Buttons or {}) do
      if type(b) == "table" and tostring(b.__type or ""):find("HardRemoteButton", 1, true) then
        activityHard[tostring(b.ButtonKey or "")] = true
      end
    end
    if not activityHard[key] then
      return {ok = false, reason = "hard-gate-blocked", deviceId = deviceId, command = command,
        functionId = functionId, resolved = "hard", hardKey = key, hardGateOk = false,
        warnings = {tostring(gestureKey) .. " resolves to hard key " .. key .. ", which is not mapped in this activity (Touch key gate drops it)."}}
    end
    return {ok = true, reason = "hard", deviceId = deviceId, command = command,
      functionId = functionId, resolved = "hard", hardKey = key, hardGateOk = true, warnings = warnings}
  end
  return {ok = true, reason = "soft", deviceId = deviceId, command = command,
    functionId = functionId, resolved = "soft", hardGateOk = true, warnings = warnings}
end

-- Warnings for every gesture in an activity map (P07 warning, P18).
local function gestureWarningsForActivity(mapList, activityId)
  local out = {}
  local id = tostring(activityId or "")
  local maps = type(mapList) == "table" and mapList.ButtonMaps or {}
  local activityMap
  for _, m in ipairs(type(maps) == "table" and maps or {}) do
    if type(m) == "table" and m.ButtonMapIdentifier == "16417Activity" .. id then
      activityMap = m
      break
    end
  end
  if not activityMap then return out end
  for _, b in ipairs(type(activityMap.Buttons) == "table" and activityMap.Buttons or {}) do
    if type(b) == "table" and tostring(b.__type or ""):find("GestureRemoteButton", 1, true) then
      local key = tostring(b.ButtonKey or "")
      if not GESTURE_KEYS[key] then
        out[#out + 1] = {key = key, level = "warn", message = "Unknown gesture key " .. key .. "; the Touch only resolves SwipeUp/Down/Left/Right and Tap."}
      else
        local sim = simulateGestureLookup(mapList, id, key)
        for _, w in ipairs(sim.warnings or {}) do
          out[#out + 1] = {key = key, level = sim.ok and "warn" or "error", message = w}
        end
      end
    end
  end
  return out
end

-- Make, rebuild, edit keys or rows or remove one device's Touch screen. Only
-- MapList changes, with a new etag, so the Touch pulls just that list.
local function commitDeviceScreen(request)
  if not blockerActive() then
    return {
      ok = false,
      localOnly = true,
      error = configReady.blockerOff
    }
  end
  if resources.isAnySyncInProgress() then
    return {
      ok = false,
      localOnly = true,
      error = "a Harmony sync is in progress; try again when it finishes"
    }
  end
  local deviceId = normalizedId(request.deviceId)
  if not deviceId then
    return {ok = false, localOnly = true, error = "deviceId must be a device ID"}
  end
  local snapshots = {}
  for _, name in ipairs({"ActivityList", "MapList", "FunctionList", "DeviceList"}) do
    local snapshot, readError = resourceSnapshot(name)
    if not snapshot then
      return {ok = false, localOnly = true, error = readError}
    end
    snapshots[name] = snapshot
  end
  local oldMaps = snapshots.MapList
  if type(oldMaps.resource.ButtonMaps) ~= "table" then
    return {ok = false, localOnly = true, error = "MapList.ButtonMaps must be an array"}
  end
  local old = touchScreenOf(oldMaps.resource.ButtonMaps, deviceId)
  if old and not isLocalTouchScreen(old) then
    return {
      ok = false,
      localOnly = true,
      error = "device " .. deviceId .. " keeps the Touch screen Logitech made for it"
    }
  end
  local keyChanges, resetKeys, rowEdits = request.hardKeys, request.resetKeys, request.rows
  if keyChanges ~= nil and (type(keyChanges) ~= "table" or keyChanges == json.null) then
    return {ok = false, localOnly = true, error = "hardKeys must be an object"}
  end
  if resetKeys ~= nil and type(resetKeys) ~= "boolean" then
    return {ok = false, localOnly = true, error = "resetKeys must be a boolean"}
  end
  if rowEdits ~= nil and (type(rowEdits) ~= "table" or rowEdits == json.null) then
    return {ok = false, localOnly = true, error = "rows must be an array"}
  end
  if (keyChanges or resetKeys or rowEdits) and
      (request.remove == true or (keyChanges and resetKeys) or (rowEdits and resetKeys)) then
    return {ok = false, localOnly = true, error = "edit, reset and remove are separate operations"}
  end
  if (keyChanges or resetKeys) and not old then
    return {ok = false, localOnly = true, error = "make a remote screen for this device before editing its keys"}
  end
  if rowEdits and not old then
    return {ok = false, localOnly = true, error = "make a remote screen for this device before editing its rows"}
  end
  local map
  if request.remove ~= true then
    local entry = deviceEntry(snapshots.DeviceList.resource, deviceId)
    if not entry then
      return {ok = false, localOnly = true, error = "DeviceList has no device " .. deviceId}
    end
    -- Offline hubs have no Logitech 16417 map to copy (#297), so build a paired
    -- screen remote's map from nothing with null surface IDs, matching wizard
    -- and boot-repair maps; the remote and engine look it up by name.
    local template = old or touchScreenTemplate(oldMaps.resource.ButtonMaps)
    if not template then
      local paired, pairedError = pairedRfDevices()
      if not paired then
        return {ok = false, localOnly = true,
          error = "couldn't check which remotes are paired (" .. tostring(pairedError) .. "); try again"}
      end
      if not hasPairedScreen(paired) then
        return {ok = false, localOnly = true, error = "no remote with a screen is paired to this hub"}
      end
    end
    local mapError
    map, mapError = touchScreenMap(entry, old, template, identityAllocator(
      snapshots.ActivityList.resource, oldMaps.resource,
      snapshots.FunctionList.resource, snapshots.DeviceList.resource
    ), old and old.MelodiousAutoDeviceMap == true, keyChanges, resetKeys, rowEdits)
    if not map then
      return {ok = false, localOnly = true, error = mapError}
    end
    if old then map.MelodiousAutoDeviceMap = old.MelodiousAutoDeviceMap end
  end
  local mapList = {}
  for key, value in pairs(oldMaps.resource) do
    mapList[key] = value
  end
  mapList.ButtonMaps = withTouchScreen(oldMaps.resource.ButtonMaps, deviceId, map)
  local summary = touchScreenSummary(map)
  local result = {
    ok = true,
    localOnly = true,
    deviceId = deviceId,
    changed = not sameValue(old, map),
    removed = map == nil and old ~= nil,
    hardKeys = summary.hardKeys,
    onScreen = summary.onScreen
  }
  if keyChanges or resetKeys then result.keysEdited = true end
  if rowEdits then result.rowsEdited = true end
  if request.dryRun == true or not result.changed then
    result.dryRun = request.dryRun == true
    return result
  end
  local valid, validationError = validateGraph(
    snapshots.ActivityList.resource, mapList,
    snapshots.FunctionList.resource, snapshots.DeviceList.resource,
    oldMaps.resource
  )
  if not valid then
    return {ok = false, localOnly = true, error = validationError}
  end
  local mapEtag = localEtag()
  local saved, saveError = saveResource("MapList", mapList, mapEtag, localHetag())
  if not saved then
    local restored = saveResource("MapList", oldMaps.resource, oldMaps.etag, oldMaps.hetag)
    return {ok = false, localOnly = true, rolledBack = restored and true or false, error = saveError}
  end
  local sent, reloaded = pcall(engineReload.send, "config_new", {"MapList"})
  if not sent or reloaded ~= true then
    local restored = saveResource("MapList", oldMaps.resource, oldMaps.etag, oldMaps.hetag)
    pcall(engineReload.send, "config_new", {"MapList"})
    return {
      ok = false,
      localOnly = true,
      rolledBack = restored and true or false,
      error = "Harmony engine rejected the Touch screen reload"
    }
  end
  result.reloaded = true
  result.activityEngineReady = publishLocalRevision()
  result.configVersion = digest.configVersion
  result.mapEtag = mapEtag
  return result
end

  deviceScreens.TOUCH_SCREEN_PREFIX = TOUCH_SCREEN_PREFIX
  deviceScreens.identityAllocator = identityAllocator
  deviceScreens.isTouchScreenId = isTouchScreenId
  deviceScreens.touchScreenOf = touchScreenOf
  deviceScreens.isLocalTouchScreen = isLocalTouchScreen
  deviceScreens.touchScreenTemplate = touchScreenTemplate
  deviceScreens.touchScreenMap = touchScreenMap
  deviceScreens.pairedRfDevices = pairedRfDevices
  deviceScreens.hasPairedScreen = hasPairedScreen
  deviceScreens.withTouchScreen = withTouchScreen
  deviceScreens.simulateGestureLookup = simulateGestureLookup
  deviceScreens.gestureWarningsForActivity = gestureWarningsForActivity
  deviceScreens.commit = commitDeviceScreen
end

-- Remote backgrounds (docs/REMOTE_BACKGROUNDS.md): save the checked upload and
-- thumbnail, make it the background and publish contentVersion; no engine reload.
-- A picture dropping from UserImages loses its files. Keep this section in
-- remoteImages to avoid another main-chunk local.
do
local REMOTE_BACKGROUND_FILE = "^/var/volatile/codex%-remote%-background%-%d+%.png$"
local REMOTE_BACKGROUND_SMALL_FILE = "^/var/volatile/codex%-remote%-background%-%d+%-small%.png$"
local REMOTE_BACKGROUND_SIZE = {width = 240, height = 320}
local REMOTE_BACKGROUND_SMALL_SIZE = {width = 60, height = 80}
-- An exact-size picture (a background, an activity icon) is stored small
-- enough for a screen remote to fetch it well inside the hub watchdog's
-- 15 s: remotes pull pictures at about 7 KB/s, so 32 KB is a few seconds'
-- transfer (#463). Pictures of any size (favorite logos synced from
-- Logitech) keep the wider limit.
local REMOTE_BACKGROUND_MAX_BYTES = 32 * 1024
local REMOTE_IMAGE_NAME = "^[%w_%-]+%.png$"

local function uint32At(data, offset)
  local a, b, c, d = string.byte(data, offset, offset + 3)
  if not d then
    return nil
  end
  return ((a * 256 + b) * 256 + c) * 256 + d
end

-- The staged PNG, when it is one of the expected size; nil and why otherwise.
local function stagedPng(path, pattern, size, what)
  if type(path) ~= "string" or not string.match(path, pattern) then
    return nil, "the " .. what .. " wasn't received"
  end
  local data = readFile(path)
  if not data or #data == 0 then
    return nil, "the " .. what .. " wasn't received"
  end
  -- Not a new top-level local: this chunk is at Lua's 200-locals limit.
  local limit = size and REMOTE_BACKGROUND_MAX_BYTES or (512 * 1024)
  if #data > limit then
    return nil, string.format("the %s is larger than %d KB", what, limit / 1024)
  end
  if string.sub(data, 1, 8) ~= "\137PNG\r\n\26\n" or string.sub(data, 13, 16) ~= "IHDR" then
    return nil, "the " .. what .. " isn't a PNG"
  end
  if size and (uint32At(data, 17) ~= size.width or uint32At(data, 21) ~= size.height) then
    return nil, string.format("the %s must be %dx%d", what, size.width, size.height)
  end
  -- A screen remote shows only some PNG kinds: 8-bit RGBA (what a browser
  -- canvas writes) and 8-bit palette (what an Elite shows); an RGB picture
  -- stays blank on an Ultimate (#238, #462). Exact-size pictures only, the
  -- same check codex_webui makes; pictures of any size (Logitech's own
  -- logos and icons) keep whatever kind Logitech sent.
  if size and (string.byte(data, 25) ~= 8 or
      (string.byte(data, 26) ~= 6 and string.byte(data, 26) ~= 3)) then
    return nil, "the " .. what .. " must be an 8-bit RGBA or palette PNG"
  end
  return data
end

local function settingsEntry(settings, name)
  if type(settings.Settings) ~= "table" then
    return nil
  end
  for _, entry in ipairs(settings.Settings) do
    if type(entry) == "table" and entry.Name == name then
      return entry
    end
  end
  return nil
end

-- Logitech named a user's pictures <account id>_<uuid>.png; keep that form
-- when the hub knows its account, else the uuid alone.
local function newRemoteImageName()
  local id = string.match(nextToken(), "^([%da-fA-F]+%-%x+%-%x+%-%x+%-%x+)") or
    string.format("%08x-0000-4000-8000-%012d", os.time() or 0, tokenCounter)
  local account
  pcall(function()
    local prefs = require("tasks.harmonywebservices.core.preferencemanager")
    account = prefs and prefs.accountId
  end)
  account = tostring(account or "")
  if string.match(account, "^%d+$") then
    return account .. "_" .. string.lower(id)
  end
  return string.lower(id)
end

-- Save one PNG and read the store's answer back: 200 and a file path.
local function saveRemoteImage(name, data)
  local ok, detail = resources.saveResource("image/png", localEtag(), data, name, nil, localHetag())
  if not ok then
    return nil, tostring(detail or ("could not save " .. name))
  end
  local status, _, path = resources.getResource(name)
  if tostring(status or "") ~= "200" or type(path) ~= "string" or
      string.sub(path, -4) ~= ".png" then
    return nil, "saved picture " .. name .. " could not be read back"
  end
  return true
end

local function deleteRemoteImage(fileName)
  local base = string.match(fileName, "^([%w_%-]+)%.png$")
  if not base then
    return
  end
  for _, name in ipairs({base, base .. "_small"}) do
    local status = resources.getResource(name)
    if tostring(status or "") == "200" then
      pcall(resources.deleteResource, "image/png", name)
    end
  end
end

local function stringValues(entry)
  local values = {}
  if type(entry.Values) == "table" then
    for _, value in ipairs(entry.Values) do
      if type(value) == "string" then
        values[#values + 1] = value
      end
    end
  end
  return values
end

local function validRemoteRfid(raw)
  local s
  if type(raw) == "string" then
    if not string.match(raw, "^[1-9]%d*$") then return nil end
    s = raw
  elseif type(raw) == "number" and raw >= 1 and raw <= 4294967295 and raw == math.floor(raw) then
    s = string.format("%.0f", raw)
  else
    return nil
  end
  local n = tonumber(s)
  if not n or n < 1 or n > 4294967295 or n ~= math.floor(n) then return nil end
  return s, n
end

local function loadPerRemoteRecord(rfid)
  if type(system.loadDataFile) ~= "function" then return nil, nil end
  local ok, text = pcall(system.loadDataFile, "settings.json", "codex/per-remote/" .. rfid)
  if not ok or type(text) ~= "string" or text == "" or #text > 4096 then
    return nil, nil
  end
  local dok, doc = pcall(json.decode, text)
  if not dok or type(doc) ~= "table" or doc == json.null or doc.version ~= 1 then
    return nil, text
  end
  return doc, text
end

local function savePerRemoteRecord(rfid, doc)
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
  if not okEnc or type(encoded) ~= "string" or #encoded > 4096 then
    return nil, "per-remote settings could not be encoded"
  end
  local ok, saved, err = pcall(system.saveDataFile, "settings.json", encoded, "codex/per-remote/" .. rfid)
  if not ok then return nil, tostring(saved) end
  if not saved then return nil, tostring(err) end
  return true
end

local function otherRemoteImages(excludeRfid)
  local kept = {}
  local okLfs, lfs = pcall(require, "lfs")
  if not okLfs or type(lfs) ~= "table" or type(lfs.dir) ~= "function" then
    return kept, false
  end
  local base = (type(system.getDataPath) == "function" and system.getDataPath() or "/data") ..
    "/codex/per-remote"
  local okDir, iter, state = pcall(lfs.dir, base)
  if not okDir then
    return kept, true
  end
  for entry in iter, state do
    if entry ~= excludeRfid and string.match(entry, "^[1-9]%d*$") then
      local doc = loadPerRemoteRecord(entry)
      if doc then
        if type(doc.backgroundImage) == "table" then
          for _, v in ipairs(doc.backgroundImage) do
            if type(v) == "string" then kept[v] = true end
          end
        end
        if type(doc.userImages) == "table" then
          for _, v in ipairs(doc.userImages) do
            if type(v) == "string" then kept[v] = true end
          end
        end
      end
    end
  end
  return kept, true
end

local function commitRemoteBackground(request)
  if not blockerActive() then
    return {
      ok = false,
      localOnly = true,
      error = configReady.blockerOff
    }
  end
  if resources.isAnySyncInProgress() then
    return {
      ok = false,
      localOnly = true,
      error = "a Harmony sync is in progress; try again when it finishes"
    }
  end
  local targetRfid, targetRfidNum
  if request.rfid ~= nil and request.rfid ~= "" then
    targetRfid, targetRfidNum = validRemoteRfid(request.rfid)
    if not targetRfid then
      return {ok = false, localOnly = true, error = "invalid remote id"}
    end
  end
  local snapshot = resourceSnapshot("Settings")
  if not snapshot then
    return {
      ok = false,
      localOnly = true,
      error = "this hub has no settings for a remote with a screen yet; " ..
        "pair one and let it sync with the hub once"
    }
  end
  local settings = snapshot.resource
  local background = settingsEntry(settings, "BackgroundImage")
  local userImages = settingsEntry(settings, "UserImages")
  if not background or not userImages then
    return {ok = false, localOnly = true, error = "this remote's settings have no background"}
  end
  local originalBackground, originalUserImages = background.Values, userImages.Values
  local perRemoteDoc, previousText
  local oldBackground = stringValues(background)
  local oldUserImages = stringValues(userImages)
  if targetRfid then
    perRemoteDoc, previousText = loadPerRemoteRecord(targetRfid)
    if perRemoteDoc then
      if type(perRemoteDoc.backgroundImage) == "table" then
        oldBackground = stringValues({Values = perRemoteDoc.backgroundImage})
      end
      if type(perRemoteDoc.userImages) == "table" then
        oldUserImages = stringValues({Values = perRemoteDoc.userImages})
      end
    end
  end
  local newBackground, newUserImages = oldBackground, oldUserImages
  local saved

  if request.action == "upload" then
    local image, imageError = stagedPng(
      request.imageFile, REMOTE_BACKGROUND_FILE, REMOTE_BACKGROUND_SIZE, "picture"
    )
    if not image then
      return {ok = false, localOnly = true, error = imageError}
    end
    local small, smallError = stagedPng(
      request.thumbnailFile, REMOTE_BACKGROUND_SMALL_FILE, REMOTE_BACKGROUND_SMALL_SIZE, "thumbnail"
    )
    if not small then
      return {ok = false, localOnly = true, error = smallError}
    end
    local name = newRemoteImageName()
    local ok, saveError = saveRemoteImage(name, image)
    if ok then
      ok, saveError = saveRemoteImage(name .. "_small", small)
    end
    if not ok then
      deleteRemoteImage(name .. ".png")
      return {ok = false, localOnly = true, error = saveError}
    end
    saved = name .. ".png"
    local limit = math.max(1, math.floor(tonumber(userImages.MaxCount) or 5))
    newUserImages = {saved}
    for _, value in ipairs(oldUserImages) do
      if #newUserImages >= limit then
        break
      end
      if value ~= saved then
        newUserImages[#newUserImages + 1] = value
      end
    end
    newBackground = {saved}
  elseif request.action == "select" then
    local wanted = type(request.image) == "string" and request.image or ""
    local found = false
    for _, value in ipairs(oldUserImages) do
      if value == wanted then
        found = true
      end
    end
    if not found then
      return {ok = false, localOnly = true, error = "that picture isn't one of this remote's pictures"}
    end
    newBackground = {wanted}
  elseif request.action == "default" then
    newBackground = type(background.DefaultValue) == "string" and {background.DefaultValue} or {}
  else
    return {ok = false, localOnly = true, error = "action must be upload, select or default"}
  end

  local result = {
    ok = true,
    localOnly = true,
    rfid = targetRfid,
    saved = saved,
    background = newBackground[1],
    userImages = newUserImages,
    changed = not (sameValue(oldBackground, newBackground) and sameValue(oldUserImages, newUserImages))
  }
  if not result.changed then
    return result
  end
  if targetRfid then
    local nextDoc = {
      rfid = targetRfidNum,
      slot = perRemoteDoc and perRemoteDoc.slot,
      version = 1,
      rev = (perRemoteDoc and type(perRemoteDoc.rev) == "number" and perRemoteDoc.rev or 0) + 1,
      values = perRemoteDoc and type(perRemoteDoc.values) == "table" and perRemoteDoc.values or {},
      backgroundImage = newBackground,
      userImages = newUserImages,
    }
    local ok, saveError = savePerRemoteRecord(targetRfid, nextDoc)
    if not ok then
      local restored = false
      if previousText then
        local rok, rsaved = pcall(system.saveDataFile, "settings.json", previousText, "codex/per-remote/" .. targetRfid)
        restored = rok and rsaved and true or false
      end
      if saved then
        deleteRemoteImage(saved)
      end
      return {ok = false, localOnly = true, rolledBack = restored, error = saveError}
    end
    local otherKept, canDelete = otherRemoteImages(targetRfid)
    if canDelete then
      local kept = otherKept
      for _, value in ipairs(newUserImages) do kept[value] = true end
      for _, value in ipairs(stringValues(background)) do kept[value] = true end
      for _, value in ipairs(stringValues(userImages)) do kept[value] = true end
      for _, value in ipairs(oldUserImages) do
        if not kept[value] and string.match(value, REMOTE_IMAGE_NAME) then
          deleteRemoteImage(value)
        end
      end
    end
    bumpRevision(true)
    result.configVersion = digest.configVersion
    result.contentVersion = digest.contentVersion
    return result
  end
  background.Values = newBackground
  userImages.Values = newUserImages
  local settingsEtag = localEtag()
  local ok, saveError = saveResource("Settings", settings, settingsEtag, localHetag())
  if not ok then
    background.Values = originalBackground
    userImages.Values = originalUserImages
    local restored = saveResource("Settings", settings, snapshot.etag, snapshot.hetag)
    if saved then
      deleteRemoteImage(saved)
    end
    return {ok = false, localOnly = true, rolledBack = restored and true or false, error = saveError}
  end
  local kept = otherRemoteImages(nil)
  for _, value in ipairs(newUserImages) do
    kept[value] = true
  end
  for _, value in ipairs(oldUserImages) do
    if not kept[value] and string.match(value, REMOTE_IMAGE_NAME) then
      deleteRemoteImage(value)
    end
  end
  -- Pictures changed too, so the revision must move contentVersion: a
  -- screen remote fetches its background only when it moves, and without
  -- it the remote learned the new picture's name but never asked for the
  -- picture itself, leaving the screen black (#462).
  bumpRevision(true)
  result.configVersion = digest.configVersion
  result.contentVersion = digest.contentVersion
  result.settingsEtag = settingsEtag
  return result
end

-- Remote images (docs/REMOTE_IMAGES.md): icons use <name> and <name>_small,
-- logos ci_<uuid>. List and store only requested images; new icons get fresh names.
-- Roku favorite pictures come from the stick itself (neededRemoteImages).
  local REMOTE_IMAGE_FILE = "^/var/volatile/codex%-remote%-image%-%d+%-%d+%.png$"
  local ACTIVITY_ICON_FILE = "^/var/volatile/codex%-activity%-icon%-%d+%.png$"
  local ACTIVITY_ICON_SMALL_FILE = "^/var/volatile/codex%-activity%-icon%-%d+%-small%.png$"
  local ACTIVITY_ICON_SIZE = {width = 70, height = 70}
  local ACTIVITY_ICON_SMALL_SIZE = {width = 38, height = 38}
  local REMOTE_IMAGE_MAX_SIDE = 512
  local REMOTE_IMAGES_MAX = 128
  local REMOTE_IMAGES_LIST_MAX = 100
  local REMOTE_IMAGES_LIST_BYTES = 24 * 1024
  local RESOURCE_INDEX_FILE = "/data/resources/index.json"
  local DISCOVERY_FILE = "/data/discovery/RuntimeConfig.json"

  -- A staged PNG of any size up to REMOTE_IMAGE_MAX_SIDE a side.
  local function stagedPngAnySize(path, pattern, what)
    local data, problem = stagedPng(path, pattern, nil, what)
    if not data then
      return nil, problem
    end
    local width, height = uint32At(data, 17), uint32At(data, 21)
    if not width or not height or width < 1 or height < 1 or
        width > REMOTE_IMAGE_MAX_SIDE or height > REMOTE_IMAGE_MAX_SIDE then
      return nil, string.format("the %s must be at most %dx%d", what,
        REMOTE_IMAGE_MAX_SIDE, REMOTE_IMAGE_MAX_SIDE)
    end
    return data
  end

  local function imageStored(name)
    local status, _, path = resources.getResource(name)
    return tostring(status or "") == "200" and type(path) == "string" and
      string.sub(path, -4) == ".png"
  end

  -- Names of the CD_<deviceId> resources (favorites) in the store's index.
  local function favoriteResourceNames()
    local names = {}
    local text = readFile(RESOURCE_INDEX_FILE)
    if not text then
      return names
    end
    local ok, index = pcall(json.decode, text)
    if not ok or type(index) ~= "table" then
      return names
    end
    for name in pairs(index) do
      if type(name) == "string" and string.match(name, "^CD_%d+$") then
        names[#names + 1] = name
      end
    end
    table.sort(names)
    return names
  end

  -- Every image the hub's data asks for, in a stable order, without duplicates.
  local function neededRemoteImages()
    local images, seen = {}, {}
    -- Roku pictures live on the stick (port 8060, /query/icon/<app id>).
    local rokuAddr, rokuScheme = {}, {}
    local function rokuAddress(contentKey)
      if rokuAddr[contentKey] ~= nil then
        return rokuAddr[contentKey] or nil, rokuScheme[contentKey]
      end
      rokuAddr[contentKey] = false
      local devices = resourceSnapshot("DeviceList")
      local list = devices and devices.resource.DevicesWithFeatures
      if type(list) ~= "table" then
        list = {}
      end
      local uid
      for _, entry in ipairs(list) do
        local device = type(entry) == "table" and entry.Device
        local detected = type(device) == "table" and device.AutoDetectedDevice
        if type(detected) == "table" and type(detected.Id) == "string" and detected.Id ~= "" and
            (tostring(device.ContentProfileKey) == contentKey or
              tostring(device["Id-"]) == contentKey) then
          uid = detected.Id
          break
        end
      end
      if not uid then
        return nil
      end
      local ok, ssdp = pcall(require, "tasks.connectserver.apihandler.ssdp")
      local okScan, results
      if ok and type(ssdp) == "table" then
        okScan, results = pcall(ssdp.lastScanResults, ssdp)
      end
      local found = okScan and type(results) == "table" and results[uid] or nil
      local scheme, address
      if type(found) == "table" and type(found.ipAddress) == "string" then
        scheme, address = string.match(found.ipAddress, "^(https?)://(%d+%.%d+%.%d+%.%d+)")
      end
      if address then
        rokuAddr[contentKey] = address
        rokuScheme[contentKey] = scheme
        return address, scheme
      end
      return nil
    end
    local function add(image)
      if not seen[image.name] then
        seen[image.name] = true
        image.stored = imageStored(image.name)
        images[#images + 1] = image
      end
    end
    local activities = resourceSnapshot("ActivityList")
    if activities and type(activities.resource.Activities) == "table" then
      for _, activity in ipairs(activities.resource.Activities) do
        local key = type(activity) == "table" and activity.ImageKey
        local name = type(key) == "string" and string.match(key, "^Activity/([%w_%-]+)%.png$")
        if name and not string.match(name, "_small$") then
          local base = type(activity.BaseImageUri) == "string" and activity.BaseImageUri or ""
          for _, variant in ipairs({name, name .. "_small"}) do
            add({
              kind = "activity",
              name = variant,
              activityId = activity["Id-"] ~= nil and tostring(activity["Id-"]) or nil,
              activityName = type(activity.Name) == "string" and activity.Name or nil,
              uri = base ~= "" and (base .. "Activity/" .. variant .. ".png") or nil
            })
          end
        end
      end
    end
    for _, resourceName in ipairs(favoriteResourceNames()) do
      local favorites = resourceSnapshot(resourceName)
      local services = favorites and favorites.resource.services
      if type(services) == "table" then
        local serviceIds = {}
        for serviceId in pairs(services) do
          serviceIds[#serviceIds + 1] = serviceId
        end
        table.sort(serviceIds)
        for _, serviceId in ipairs(serviceIds) do
          local service = services[serviceId]
          local positions = type(service) == "table" and service.dialPositions
          if type(positions) == "table" then
            for _, position in ipairs(positions) do
              local image = type(position) == "table" and position.image
              local uuid = type(image) == "string" and string.match(image, "^([%w%-]+)%.png$")
              local contentKey = string.match(resourceName, "^CD_(%d+)$")
              local appId = serviceId == "RokuApps" and remoteImages.rokuAppId(position) or nil
              local address, scheme
              if appId then
                address, scheme = rokuAddress(contentKey)
              end
              if appId and (address or uuid) then
                -- ci_<uuid> if recorded; ci_roku<app id> otherwise.
                add({
                  kind = "logo",
                  name = uuid and ("ci_" .. uuid) or ("ci_roku" .. appId),
                  deviceId = contentKey,
                  channel = type(position.name) == "string" and position.name or nil,
                  number = type(position.number) == "string" and position.number or nil,
                  uri = address and (scheme .. "://" .. address .. ":8060/query/icon/" .. appId) or
                    ("content-image://1.0/image/" .. uuid .. ".png"),
                  rokuAddress = address
                })
              elseif uuid then
                add({
                  kind = "logo",
                  name = "ci_" .. uuid,
                  deviceId = contentKey,
                  channel = type(position.name) == "string" and position.name or nil,
                  number = type(position.number) == "string" and position.number or nil,
                  uri = "content-image://1.0/image/" .. uuid .. ".png"
                })
              end
            end
          end
        end
      end
    end
    return images
  end

  -- Where the hub's discovery data says channel logos live
  -- (ContentImageService/Image): its scheme and host, which stand in for
  -- content-image:// in a logo's uri. nil when the hub has no such entry.
  local function contentImageHost()
    local text = readFile(DISCOVERY_FILE)
    local ok, discovery = pcall(json.decode, text or "")
    if not ok or type(discovery) ~= "table" or type(discovery.discoveryUrls) ~= "table" then
      return nil
    end
    for _, entry in ipairs(discovery.discoveryUrls) do
      if type(entry) == "table" and entry.Identifier == "ContentImageService/Image" and
          type(entry.Address) == "string" then
        return string.match(entry.Address, "^(https?://[%w%.%-]+)/")
      end
    end
    return nil
  end

  -- codex_webui reads the answer file up to 32 KB and waits (120 s) on a
  -- larger one, so the list stops at REMOTE_IMAGES_LIST_BYTES of entries or
  -- REMOTE_IMAGES_LIST_MAX of them (truncated = true). Missing images come
  -- first; request.offset skips that many of them, so a caller can get past
  -- ones it could not sync.
  local function remoteImagesStatus(request)
    local images = neededRemoteImages()
    local offset = math.max(0, math.floor(tonumber(request and request.offset) or 0))
    local missing, listed, bytes, full = 0, {}, 0, false
    local function list(image)
      if full then
        return
      end
      local size = #json.encode(image) + 1
      if #listed >= REMOTE_IMAGES_LIST_MAX or bytes + size > REMOTE_IMAGES_LIST_BYTES then
        full = true
        return
      end
      bytes = bytes + size
      listed[#listed + 1] = image
    end
    for _, image in ipairs(images) do
      if not image.stored then
        missing = missing + 1
        if missing > offset then
          list(image)
        end
      end
    end
    for _, image in ipairs(images) do
      if image.stored then
        list(image)
      end
    end
    return {
      ok = true,
      localOnly = true,
      images = listed,
      total = #images,
      missing = missing,
      offset = offset,
      truncated = #listed < #images,
      contentImageHost = contentImageHost()
    }
  end

  -- After an activity save: delete the stored icon (and thumbnail) of every
  -- ImageKey the old list used and the new one doesn't.
  local function pruneActivityIcons(oldList, newList)
    local function iconNames(activityList)
      local names = {}
      if type(activityList) == "table" and type(activityList.Activities) == "table" then
        for _, activity in ipairs(activityList.Activities) do
          local key = type(activity) == "table" and activity.ImageKey
          local name = type(key) == "string" and string.match(key, "^Activity/([%w_%-]+)%.png$")
          if name then
            names[name] = true
          end
        end
      end
      return names
    end
    local kept = iconNames(newList)
    for name in pairs(iconNames(oldList)) do
      if not kept[name] then
        deleteRemoteImage(name .. ".png")
      end
    end
  end

  -- True when any activity's icon (BaseImageUri + ImageKey) differs between
  -- the two lists, including activities added or removed with an icon.
  local function activityIconsChanged(oldList, newList)
    local function icons(activityList)
      local found = {}
      if type(activityList) == "table" and type(activityList.Activities) == "table" then
        for index, activity in ipairs(activityList.Activities) do
          if type(activity) == "table" then
            local key = activity.ImageKey
            if type(key) == "string" and key ~= "" then
              local id = activity["Id-"] or activity.Id or ("#" .. index)
              local base = activity.BaseImageUri
              found[tostring(id)] = (type(base) == "string" and base or "") .. key
            end
          end
        end
      end
      return found
    end
    local old, new = icons(oldList), icons(newList)
    for id, icon in pairs(new) do
      if old[id] ~= icon then
        return true
      end
    end
    for id in pairs(old) do
      if new[id] == nil then
        return true
      end
    end
    return false
  end

  local function imageWriterRefusal()
    if not blockerActive() then
      return {
        ok = false,
        localOnly = true,
        error = configReady.blockerOff
      }
    end
    if resources.isAnySyncInProgress() then
      return {ok = false, localOnly = true, error = "a Harmony sync is in progress; try again when it finishes"}
    end
    return nil
  end

  -- {images = [{name, file}]}: store each listed, still needed image.
  -- One revision afterwards, so the screen remotes sync and fetch them again.
  local function commitRemoteImages(request)
    local refusal = imageWriterRefusal()
    if refusal then
      return refusal
    end
    if type(request.images) ~= "table" or #request.images == 0 then
      return {ok = false, localOnly = true, error = "no images were sent"}
    end
    if #request.images > REMOTE_IMAGES_MAX then
      return {ok = false, localOnly = true, error = "too many images in one request"}
    end
    local needed = {}
    for _, image in ipairs(neededRemoteImages()) do
      needed[image.name] = true
    end
    local saved, failed = {}, {}
    for _, image in ipairs(request.images) do
      local name = type(image) == "table" and image.name
      local problem
      if type(name) ~= "string" or not needed[name] then
        problem = "not an image this hub's activities or favorites use"
      else
        local data, dataProblem = stagedPngAnySize(image.file, REMOTE_IMAGE_FILE, "image")
        if not data then
          problem = dataProblem
        else
          local ok, saveError = saveRemoteImage(name, data)
          if ok then
            -- A ci_roku<app id> picture is asked for only once recorded.
            local recorded, recordProblem = remoteImages.recordRokuPicture(name)
            if recorded then
              saved[#saved + 1] = name
            else
              deleteRemoteImage(name .. ".png")
              problem = recordProblem or "the hub could not record the picture"
            end
          else
            problem = saveError
          end
        end
      end
      if problem then
        failed[#failed + 1] = {name = type(name) == "string" and name or "", error = problem}
      end
    end
    local result = {ok = #saved > 0, localOnly = true, saved = saved, failed = failed}
    if #saved == 0 then
      result.error = failed[1] and failed[1].error or "nothing was saved"
      return result
    end
    bumpRevision(true)
    result.configVersion = digest.configVersion
    return result
  end

  -- {imageFile, thumbnailFile}: a new 70x70 icon and its 38x38 thumbnail (Logitech's own size),
  -- stored under a fresh <account>_<uuid> name. The editor then saves the
  -- activity with ImageKey "Activity/<name>.png"; that save publishes the
  -- revision.
  local function commitActivityIcon(request)
    local refusal = imageWriterRefusal()
    if refusal then
      return refusal
    end
    local image, imageError = stagedPng(request.imageFile, ACTIVITY_ICON_FILE, ACTIVITY_ICON_SIZE, "icon")
    if not image then
      return {ok = false, localOnly = true, error = imageError}
    end
    local small, smallError = stagedPng(
      request.thumbnailFile, ACTIVITY_ICON_SMALL_FILE, ACTIVITY_ICON_SMALL_SIZE, "icon thumbnail"
    )
    if not small then
      return {ok = false, localOnly = true, error = smallError}
    end
    local name = newRemoteImageName()
    local ok, saveError = saveRemoteImage(name, image)
    if ok then
      ok, saveError = saveRemoteImage(name .. "_small", small)
    end
    if not ok then
      deleteRemoteImage(name .. ".png")
      return {ok = false, localOnly = true, error = saveError}
    end
    return {ok = true, localOnly = true, name = name, imageKey = "Activity/" .. name .. ".png"}
  end

  -- Favorite channels (docs/REMOTE_IMAGES.md): CommitFavorites replaces the list.
  -- logo indexes logoFiles and gets a fresh stored name; action {deviceId,command}
  -- is stored in the favorite (#310), with null removing it and absent keeping it.
  local FAVORITE_LOGO_FILE = "^/var/volatile/codex%-favorite%-logo%-%d+%-%d+%.png$"
  local FAVORITES_MAX = 64
  local FAVORITE_NAME_BYTES = 64
  local FAVORITE_NUMBER_BYTES = 8
  local FAVORITE_ARRAYS = {dialPositions = true, stations = true}
  -- Action tiles: a module table, not locals (this chunk is at Lua 5.1's
  -- limit of 200 locals).
  remoteImages.favoriteActions = {COMMAND_BYTES = 64}

  -- json.encode can't tell an empty array from an empty object, and a list
  -- with no favorites left must stay a list, so these two resources are
  -- written as text: a table is an array when its key says so or it has a
  -- first element, else an object with sorted keys.
  local function favoritesJson(value, key)
    if value == nil or value == json.null then
      return "null"
    end
    local kind = type(value)
    if kind == "boolean" then
      return value and "true" or "false"
    end
    if kind == "number" then
      if value == math.floor(value) and math.abs(value) < 1e15 then
        return string.format("%d", value)
      end
      return string.format("%.14g", value)
    end
    if kind == "string" then
      return '"' .. string.gsub(value, '[%c"\\]', function(char)
        if char == '"' or char == "\\" then
          return "\\" .. char
        end
        return string.format("\\u%04x", string.byte(char))
      end) .. '"'
    end
    if kind ~= "table" then
      return "null"
    end
    local parts = {}
    if FAVORITE_ARRAYS[key] or value[1] ~= nil then
      for _, item in ipairs(value) do
        parts[#parts + 1] = favoritesJson(item)
      end
      return "[" .. table.concat(parts, ",") .. "]"
    end
    local keys = {}
    for name in pairs(value) do
      keys[#keys + 1] = tostring(name)
    end
    table.sort(keys)
    for _, name in ipairs(keys) do
      local item = value[name]
      if item == nil then
        item = value[tonumber(name)]
      end
      parts[#parts + 1] = favoritesJson(name) .. ":" .. favoritesJson(item, name)
    end
    return "{" .. table.concat(parts, ",") .. "}"
  end

  local function saveFavoritesResource(name, value, etag, hetag)
    local text = favoritesJson(value)
    local decoded, expected = pcall(json.decode, text)
    if not decoded or type(expected) ~= "table" then
      return nil, "could not write local " .. name
    end
    keepAlive()
    local ok, detail = resources.saveResource("application/json", etag, text, name, nil, hetag)
    keepAlive()
    if not ok then
      return nil, tostring(detail or ("could not save local " .. name))
    end
    local status, actualEtag, actual = resources.getResource(name)
    if tostring(status or "") ~= "200" or actualEtag ~= etag or
        type(actual) ~= "table" or not sameValue(expected, actual) then
      return nil, "local " .. name .. " verification failed"
    end
    return true
  end

  -- A RokuApps entry's app id: its station suffix, else its number.
  remoteImages.rokuAppId = function(position)
    if type(position) ~= "table" then return nil end
    local station = position.station
    local appId = type(station) == "string" and string.match(station, "^RokuApps-(%d+)$")
    if not appId and type(position.number) == "string" then
      appId = string.match(position.number, "^(%d+)$")
    end
    return appId
  end

  -- Name a stored ci_roku<app id> picture on its entry. True, or nil and why.
  remoteImages.recordRokuPicture = function(name)
    local appId = type(name) == "string" and string.match(name, "^ci_roku(%d+)$")
    if not appId then return true end
    for _, resourceName in ipairs(favoriteResourceNames()) do
      local snapshot = resourceSnapshot(resourceName)
      local services = snapshot and snapshot.resource.services
      local service = type(services) == "table" and services.RokuApps
      local positions = type(service) == "table" and service.dialPositions
      if type(positions) == "table" then
        local changed = false
        for _, position in ipairs(positions) do
          if type(position) == "table" and position.image == nil and
              remoteImages.rokuAppId(position) == appId then
            position.image = "roku" .. appId .. ".png"
            changed = true
          end
        end
        if changed then
          local ok, problem = saveFavoritesResource(
            resourceName, snapshot.resource, localEtag(), localHetag())
          if not ok then
            return nil, problem or "the hub could not record the picture"
          end
          return true
        end
      end
    end
    return nil, "that Roku favourite is not in the list"
  end

  local function freshUuid()
    local id = string.match(nextToken(), "^([%da-fA-F]+%-%x+%-%x+%-%x+%-%x+)") or
      string.format("%08x-0000-4000-8000-%012d", os.time() or 0, tokenCounter)
    return string.lower(id)
  end

  local function favoriteDeviceId(value)
    local id = (type(value) == "string" or type(value) == "number") and tostring(value) or ""
    if string.match(id, "^%d+$") and #id <= 12 then
      return id
    end
    return nil
  end

  -- The device's record in DeviceList.
  remoteImages.favoriteDevice = function(deviceId)
    local devices = resourceSnapshot("DeviceList")
    local list = devices and type(devices.resource) == "table" and
      devices.resource.DevicesWithFeatures
    if type(list) ~= "table" then
      return nil
    end
    for _, entry in ipairs(list) do
      local device = type(entry) == "table" and entry.Device
      if type(device) == "table" and tostring(device["Id-"]) == deviceId then
        return device
      end
    end
    return nil
  end

  -- The resource the stock remote and hub use for this device's favorites:
  -- CD_<ContentProfileKey>, not CD_<deviceId> (sync.getContentProfileKey).
  -- A device made on this hub has no key and keeps its own name.
  remoteImages.favoriteContentKey = function(deviceId)
    local device = remoteImages.favoriteDevice(deviceId)
    if not device then
      return nil
    end
    local key = device.ContentProfileKey
    if (type(key) ~= "string" and type(key) ~= "number") or
        not string.match(tostring(key), "^%d+$") then
      key = deviceId
    end
    return tostring(key), device
  end

  -- The service whose dialPositions are the device's favorites: the first
  -- one, by id, that has a list. Used only where the remote has no
  -- ContentUser service to name it (a new list, or another device's record).
  local function favoriteService(content)
    local services = type(content) == "table" and content.services
    if type(services) ~= "table" then
      return nil
    end
    local ids = {}
    for id in pairs(services) do
      if type(id) == "string" and type(services[id]) == "table" and
          type(services[id].dialPositions) == "table" then
        ids[#ids + 1] = id
      end
    end
    table.sort(ids)
    return ids[1]
  end

  -- The service the stock remote shows: ContentUser names it by the device's
  -- ContentProfileKey (favoritesmanager.updateInfoFromContentUser). Without
  -- that record the remote has no service and shows no list.
  remoteImages.favoriteServiceFor = function(contentUser, contentKey)
    local preferences = contentUser and type(contentUser.resource) == "table" and
      contentUser.resource.preferences
    local entry = type(preferences) == "table" and preferences[tostring(contentKey)]
    if type(entry) ~= "table" then
      return nil
    end
    -- The stock remote takes the first service pairs() yields, so do the same.
    for id in pairs(entry) do
      if type(id) == "string" then
        return id
      end
    end
    return nil
  end

  -- The station ids the remote lists, in its order. The remote draws this
  -- list, not every dialPositions entry: Roku syncs all apps into
  -- dialPositions, and a user's stations are the ones they kept.
  remoteImages.favoriteStations = function(contentUser, contentKey, serviceId)
    local preferences = contentUser and type(contentUser.resource) == "table" and
      contentUser.resource.preferences
    local services = type(preferences) == "table" and preferences[tostring(contentKey)]
    local service = type(services) == "table" and services[serviceId]
    local stations = type(service) == "table" and service.stations
    return type(stations) == "table" and stations or {}
  end

  remoteImages.favoriteStationKey = function(value)
    if type(value) == "string" then
      return value
    end
    if type(value) == "number" then
      return tostring(value)
    end
    if type(value) == "table" then
      return remoteImages.favoriteStationKey(value.id)
    end
    return nil
  end

  -- Services whose dialPositions come from an IP device (Roku apps, Sonos
  -- and HEOS favorites). The remote edits which of them it shows, in
  -- ContentUser stations; it never removes one from dialPositions
  -- (favoritechannel.lua removeIPDevFavoriteChannel), because the next
  -- sync from the device rebuilds that list anyway.
  remoteImages.favoriteAppService = function(serviceId)
    return serviceId == "RokuApps" or serviceId == "SonosFavorites" or
      serviceId == "HeosFavorites"
  end

  local function logoUuid(image)
    return type(image) == "string" and string.match(image, "^([%w%-]+)%.png$") or nil
  end

  -- An address for a device made on this hub, which has its own key and none:
  -- why not, or nil, the address and the DeviceList text it was chosen from.
  -- The remote asks for a list by address and the hub finds CD_<key> by the
  -- number in it (netservicestarter.lua localResourceName), so no other
  -- device's key or address may mean the same list.
  remoteImages.localProfile = function(key)
    local text = readFile(DEVICE_LIST_FILE)
    local decoded, deviceList = pcall(json.decode, text or "")
    local entry = decoded and deviceEntry(deviceList, key)
    if not entry or entry.Device.ContentProfileKey ~= tonumber(key) or present(entry.Device.DeviceProfileUri) then
      return nil
    end
    for _, other in ipairs(deviceList.DevicesWithFeatures) do
      local device = type(other) == "table" and other ~= entry and other.Device
      if type(device) == "table" and (tostring(device.ContentProfileKey) == key or
          string.match(tostring(device.DeviceProfileUri), "/device/(%d+)%-") == key) then
        return "another device on this hub uses this device's channel list"
      end
    end
    return nil, "svcs.melodious.invalid/res/device/" .. key .. "-melodious", text
  end

  -- Why this device can't be given a favorites resource, or nil and the
  -- profile address the resource names, plus its ContentProfileKey and, for
  -- an address the device doesn't have yet, localProfile's DeviceList text. A
  -- device whose key is another device's id uses that device's profile and
  -- resource.
  local function favoritesProfile(deviceId)
    local key, device = remoteImages.favoriteContentKey(deviceId)
    if not device then
      return "that device isn't on this hub"
    end
    local profile = device.DeviceProfileUri
    local problem, unsaved
    if key ~= deviceId then
      local owner = remoteImages.favoriteDevice(key)
      local ownerProfile = owner and owner.DeviceProfileUri
      if type(ownerProfile) == "string" and ownerProfile ~= "" then
        profile = ownerProfile
      end
    elseif not present(profile) then
      problem, profile, unsaved = remoteImages.localProfile(key)
      if problem then
        return problem, nil, key
      end
    end
    if type(profile) ~= "string" or profile == "" then
      return "this device was made on the hub and has no channel list to add favorites to", nil, key
    end
    if (string.match(profile, "/device/(%d+)%-") or key) ~= key then
      return "this device's records name two different channel lists", nil, key
    end
    return nil, profile, key, unsaved
  end

  -- True only when the store has no file for this record. A read that fails
  -- any other way (damaged, not listed, not opened) is not a missing record.
  remoteImages.recordAbsent = function(name)
    local file, _, code = io.open("/data/resources/" .. name .. ".json", "rb")
    if file then
      file:close()
    end
    return not file and code == 2 -- ENOENT
  end

  -- Take back a record this save made. The stock store keeps its index entry,
  -- which reads as missing without the file.
  remoteImages.dropRecord = function(name)
    pcall(resources.deleteResource, "application/json", name)
    return remoteImages.recordAbsent(name)
  end

  -- Why a device without a list isn't a blank setup, or nil: a record that is
  -- there but can't be read, or stations kept for a list that is missing.
  remoteImages.firstListProblem = function(contentKey, contentUser)
    local preferences = contentUser and contentUser.resource.preferences
    local entry = type(preferences) == "table" and preferences[contentKey] or nil
    if not remoteImages.recordAbsent("CD_" .. contentKey) or
        not contentUser and not remoteImages.recordAbsent("ContentUser") or
        present(preferences) and type(preferences) ~= "table" or
        present(entry) and type(entry) ~= "table" then
      return "the hub couldn't read this device's favorites"
    end
    for _, service in pairs(present(entry) and entry or {}) do
      local stations = type(service) ~= "table" or service.stations
      if present(stations) and (type(stations) ~= "table" or next(stations) ~= nil) then
        return "the hub has favorites for this device but their channel list is missing"
      end
    end
    return nil
  end

  -- Save a device's address through the DeviceList writer, if the list is
  -- still the one the address was chosen from: true, or nil, why not and
  -- whether DeviceList is as it was. The engine only passes the address on
  -- in its config, so it isn't reloaded for it.
  remoteImages.saveProfileAddress = function(deviceId, profile, oldText)
    local old = resourceSnapshot("DeviceList")
    local copied, deviceList = pcall(json.decode, oldText)
    local entry = old and copied and deviceEntry(deviceList, deviceId)
    if not entry then
      return nil, "could not copy the local DeviceList", true
    end
    entry.Device.DeviceProfileUri = profile
    local encoded, text = pcall(encodeDeviceList, deviceList)
    if not encoded then
      return nil, "could not encode DeviceList: " .. tostring(text), true
    end
    local saved, problem, stale = saveDeviceListText(text, deviceList, localEtag(), localHetag(), function()
      return readFile(DEVICE_LIST_FILE) == oldText
    end)
    if saved then
      return true
    end
    if stale then
      return nil, "the devices changed on the hub; reload and try again", true
    end
    return nil, problem, saveDeviceListText(oldText, old.resource, old.etag, old.hetag, function()
      -- Only over what was written here, whole or cut short, or not at all. A
      -- file that can't be read, twice, may hold another client's changes.
      local now = readFile(DEVICE_LIST_FILE) or readFile(DEVICE_LIST_FILE)
      return now ~= nil and (now == oldText or now == string.sub(text, 1, #now))
    end) == true
  end

  -- Station numbers and names from a provider lineup (CS_<serviceId>
  -- channels[].station), keyed by normalized station id. Names are trimmed
  -- and cut to the bytes CommitFavorites accepts. A module field, not a
  -- local: this chunk is at Lua's 200-locals limit.
  remoteImages.stationLineup = function(serviceId)
    local byStation = {}
    local lineup = serviceId and resourceSnapshot("CS_" .. serviceId)
    local channels = lineup and type(lineup.resource) == "table" and
      type(lineup.resource.channels) == "table" and lineup.resource.channels or {}
    for _, channel in ipairs(channels) do
      local station = type(channel) == "table" and channel.station
      local id = remoteImages.favoriteStationKey(station)
      if id then
        local name = type(station) == "table" and (station.fullName or station.shortName) or ""
        if type(name) ~= "string" then name = "" end
        name = string.match(name, "^%s*(.-)%s*$") or ""
        local number = channel.number
        byStation[id] = {
          number = type(number) == "number" and tostring(number) or
            (type(number) == "string" and number or ""),
          name = string.sub(name, 1, FAVORITE_NAME_BYTES),
          station = id,
        }
      end
    end
    return byStation
  end

  -- {deviceId}: the device's favorites as the remote shows them: ContentUser
  -- station order, with CD dial-position overrides and CS lineup fallback.
  local function favoritesStatus(request)
    local deviceId = favoriteDeviceId(request and request.deviceId)
    if not deviceId then
      return {ok = false, localOnly = true, error = "deviceId must be a device's number"}
    end
    local result = {ok = true, localOnly = true, deviceId = deviceId, max = FAVORITES_MAX, count = 0}
    -- This hub runs action tiles, so an app may offer them.
    result.actionTiles = true
    local contentKey = remoteImages.favoriteContentKey(deviceId)
    local resourceName = contentKey and ("CD_" .. contentKey) or ("CD_" .. deviceId)
    local snapshot = resourceSnapshot(resourceName)
    if not snapshot then
      local problem = favoritesProfile(deviceId) or
        remoteImages.firstListProblem(contentKey or deviceId, resourceSnapshot("ContentUser"))
      result.exists = false
      result.canCreate = problem == nil
      result.reason = problem
      return result
    end
    result.exists = true
    result.canCreate = true
    result.etag = snapshot.etag
    local contentUser = resourceSnapshot("ContentUser")
    local serviceId = remoteImages.favoriteServiceFor(contentUser, contentKey)
    result.serviceId = serviceId
    if serviceId then
      local service = type(snapshot.resource.services) == "table" and
        snapshot.resource.services[serviceId]
      if type(service) ~= "table" then
        return result
      end
      local appService = remoteImages.favoriteAppService(serviceId)
      local lineup = remoteImages.stationLineup(serviceId)
      local dialPositions = type(service.dialPositions) == "table" and service.dialPositions or {}
      -- The remote draws the ContentUser station list; dialPositions entries
      -- it does not name are hidden (Roku's other apps, for example).
      local byStation = {}
      for _, position in ipairs(dialPositions) do
        if type(position) == "table" then
          local station = remoteImages.favoriteStationKey(position.station)
          if station and byStation[station] == nil then
            byStation[station] = position
          end
        end
      end
      -- An empty list is left out: json.encode would send it as an object.
      local positions = {}
      for _, item in ipairs(remoteImages.favoriteStations(contentUser, contentKey, serviceId)) do
        local station = remoteImages.favoriteStationKey(item)
        local position = station and byStation[station] or nil
        local fallback = station and not appService and lineup[station] or nil
        if type(position) == "table" or type(fallback) == "table" then
          position = position or fallback
          local uuid = logoUuid(position.image)
          local given = type(position.name) == "string" and position.name or ""
          local number = type(position.number) == "string" and position.number or
            (type(position.number) == "number" and tostring(position.number) or "")
          if number == "" and type(fallback) == "table" then number = fallback.number end
          local listed = {
            number = number,
            name = given:match("^%s*$") == nil and given or
              (station and lineup[station] and lineup[station].name) or "",
            station = station,
          }
          if uuid then
            listed.image = position.image
            listed.logo = "ci_" .. uuid
            listed.stored = imageStored("ci_" .. uuid)
          end
          listed.action = remoteImages.favoriteActions.clean(position.action)
          positions[#positions + 1] = listed
        end
      end
      result.count = #positions
      if #positions > 0 then
        result.positions = positions
      end
    end
    return result
  end

  -- The service a device's favorites go under. ContentUser's service for
  -- its ContentProfileKey when there is one, else one its own preferences
  -- name, else the household's, else a new one.
  local function favoriteLineupId(deviceId, contentUser)
    local contentKey = remoteImages.favoriteContentKey(deviceId) or deviceId
    local named = remoteImages.favoriteServiceFor(contentUser, contentKey)
    if named then
      return named
    end
    local preferences = contentUser and type(contentUser.resource) == "table" and
      contentUser.resource.preferences
    if type(preferences) == "table" then
      local function firstKey(entry)
        local ids = {}
        if type(entry) == "table" then
          for id in pairs(entry) do
            if type(id) == "string" then
              ids[#ids + 1] = id
            end
          end
        end
        table.sort(ids)
        return ids[1]
      end
      local devices = {}
      for id in pairs(preferences) do
        devices[#devices + 1] = tostring(id)
      end
      table.sort(devices)
      for _, id in ipairs(devices) do
        local other = firstKey(preferences[id])
        if other then
          return other
        end
      end
    end
    for _, resourceName in ipairs(favoriteResourceNames()) do
      local other = resourceSnapshot(resourceName)
      local id = other and favoriteService(other.resource)
      if id then
        return id
      end
    end
    return "{" .. freshUuid() .. "}"
  end

  -- Logo files (uuid.png) every device's favorites use.
  local function favoriteLogosInUse()
    local used = {}
    for _, resourceName in ipairs(favoriteResourceNames()) do
      local content = resourceSnapshot(resourceName)
      local services = content and content.resource.services
      if type(services) == "table" then
        for _, service in pairs(services) do
          local positions = type(service) == "table" and service.dialPositions
          if type(positions) == "table" then
            for _, position in ipairs(positions) do
              local uuid = type(position) == "table" and logoUuid(position.image)
              if uuid then
                used[uuid] = true
              end
            end
          end
        end
      end
    end
    return used
  end

  local function commitFavorites(request)
    local refusal = imageWriterRefusal()
    if refusal then
      return refusal
    end
    local function refuse(message)
      return {ok = false, localOnly = true, error = message}
    end
    local deviceId = favoriteDeviceId(request.deviceId)
    if not deviceId then
      return refuse("deviceId must be a device's number")
    end
    -- A request with no favorites left has no positions, or an empty table.
    local wanted = request.positions
    if wanted == nil or wanted == json.null then
      wanted = {}
    end
    if type(wanted) ~= "table" then
      return refuse("positions must be a list")
    end
    local logoFiles = type(request.logoFiles) == "table" and request.logoFiles or {}
    if #wanted > FAVORITES_MAX then
      return refuse("a device can have at most " .. FAVORITES_MAX .. " favorites")
    end

    local resourceName = "CD_" .. (remoteImages.favoriteContentKey(deviceId) or deviceId)
    local snapshot = resourceSnapshot(resourceName)
    local contentUser = resourceSnapshot("ContentUser")
    local problem, profile, contentKey, unsaved = favoritesProfile(deviceId)
    contentKey = contentKey or deviceId
    local content, serviceId
    if snapshot then
      if request.etag ~= nil and request.etag ~= json.null and request.etag ~= snapshot.etag then
        return refuse("the favorites changed on the hub; reload and try again")
      end
      if not contentUser and not remoteImages.recordAbsent("ContentUser") then
        return refuse("the hub couldn't read this device's favorites")
      end
      content = snapshot.resource
      -- A list made here whose device has lost its address gives it back.
      unsaved = content.device_profile_uri == profile and unsaved
      serviceId = remoteImages.favoriteServiceFor(contentUser, contentKey)
      if not serviceId then
        serviceId = favoriteService(content)
      end
    else
      problem = problem or remoteImages.firstListProblem(contentKey, contentUser)
      if problem then
        return refuse(problem)
      end
      content = {id = freshUuid(), device_profile_uri = profile, services = {}}
    end
    if type(content.services) ~= "table" then
      content.services = {}
    end
    if not serviceId then
      serviceId = favoriteLineupId(deviceId, contentUser)
      if type(content.services[serviceId]) ~= "table" then
        content.services[serviceId] = {}
      end
    end
    local service = content.services[serviceId]
    if type(service) ~= "table" then
      service = {}
      content.services[serviceId] = service
    end
    local oldPositions = type(service.dialPositions) == "table" and service.dialPositions or {}
    local lineup = not remoteImages.favoriteAppService(serviceId) and
      remoteImages.stationLineup(serviceId) or {}

    local oldByStation, oldImages = {}, {}
    -- Keep, in order, the dialPositions the remote does not show (Roku apps
    -- the user removed from ContentUser): saving must not delete them.
    local oldShown, oldShownPositions, kept = {}, {}, {}
    for _, position in ipairs(oldPositions) do
      if type(position) == "table" then
        local station = remoteImages.favoriteStationKey(position.station)
        if station and not oldByStation[station] then
          oldByStation[station] = position
        end
        if logoUuid(position.image) then
          oldImages[position.image] = true
        end
      end
    end
    for _, station in ipairs(remoteImages.favoriteStations(contentUser, contentKey, serviceId)) do
      local id = remoteImages.favoriteStationKey(station)
      if id then
        oldShown[id] = true
        if oldShownPositions[id] == nil then
          oldShownPositions[id] = oldByStation[id] or lineup[id]
        end
      end
    end
    for _, position in ipairs(oldPositions) do
      local station = type(position) == "table" and
        remoteImages.favoriteStationKey(position.station) or nil
      if not station or not oldShown[station] then
        kept[#kept + 1] = position
      end
    end

    -- Check everything before anything is stored.
    local entries, usedStations = {}, {}
    local numbers, tiles = {}, {}
    for index, item in ipairs(wanted) do
      local label = "favorite " .. index
      if type(item) ~= "table" then
        return refuse(label .. " isn't an entry")
      end
      local number = type(item.number) == "number" and tostring(item.number) or item.number
      if type(number) ~= "string" or not string.match(number, "^[%d%.%-]+$") or
          #number > FAVORITE_NUMBER_BYTES then
        return refuse(label .. ": the channel number may only have digits, '.' and '-' (at most " ..
          FAVORITE_NUMBER_BYTES .. " characters)")
      end
      local name = type(item.name) == "string" and string.match(item.name, "^%s*(.-)%s*$") or ""
      if name == "" or #name > FAVORITE_NAME_BYTES or string.find(name, "%c") then
        return refuse(label .. ": the name must be 1 to " .. FAVORITE_NAME_BYTES .. " bytes of plain text")
      end
      local entry = {}
      local station = item.station
      local lineupEntry
      if station ~= nil and station ~= json.null then
        station = remoteImages.favoriteStationKey(station)
        local old = station and oldShownPositions[station]
        if not old or usedStations[station] then
          return refuse(label .. ": that isn't one of this device's favorites")
        end
        lineupEntry = not oldByStation[station] and lineup[station] or nil
        for key, value in pairs(old) do
          entry[key] = value
        end
        entry.station = station
        usedStations[station] = true
      end
      entry.number = number
      entry.name = name
      entry.image = nil
      if item.action == json.null then
        entry.action = nil
      elseif item.action ~= nil then
        local action, actionProblem = remoteImages.favoriteActions.clean(item.action)
        actionProblem = actionProblem or remoteImages.favoriteActions.unknown(action)
        if actionProblem then
          return refuse(label .. ": " .. actionProblem)
        end
        entry.action = action
      else
        -- Not said: an entry keeps what it had, if that is still an action.
        entry.action = remoteImages.favoriteActions.clean(entry.action)
      end
      -- A tile is found by its number, so no other favorite may share it.
      if entry.action then
        tiles[#tiles + 1] = {number = number, label = label}
      end
      numbers[number] = (numbers[number] or 0) + 1
      local data
      if item.logo ~= nil and item.logo ~= json.null then
        local problem
        local file = type(item.logo) == "number" and logoFiles[item.logo + 1] or nil
        data, problem = stagedPngAnySize(file, FAVORITE_LOGO_FILE, "logo")
        if not data then
          return refuse(label .. ": " .. problem)
        end
      elseif item.image ~= nil and item.image ~= json.null then
        if type(item.image) ~= "string" or not oldImages[item.image] then
          return refuse(label .. ": that logo isn't one of this device's logos")
        end
        entry.image = item.image
      end
      entries[#entries + 1] = {entry = entry, data = data, lineup = lineupEntry}
    end
    for _, tile in ipairs(tiles) do
      if numbers[tile.number] > 1 then
        return refuse(tile.label .. ": an action tile needs a number no other favorite uses")
      end
    end
    if unsaved and not snapshot and #entries == 0 then
      local result = favoritesStatus({deviceId = deviceId})
      result.configVersion = digest.configVersion
      return result
    end

    -- New logos first: a list never names a logo the hub doesn't hold.
    local newLogos = {}
    local function dropNewLogos()
      for _, uuid in ipairs(newLogos) do
        deleteRemoteImage("ci_" .. uuid .. ".png")
      end
    end
    local positions = {}
    for _, item in ipairs(entries) do
      local entry = item.entry
      if item.data then
        local uuid = freshUuid()
        newLogos[#newLogos + 1] = uuid
        local ok, saveError = saveRemoteImage("ci_" .. uuid, item.data)
        if not ok then
          dropNewLogos()
          return refuse(saveError)
        end
        entry.image = uuid .. ".png"
      end
      if type(entry.station) ~= "string" then
        entry.station = freshUuid()
        entry.added = true
      end
      positions[#positions + 1] = entry
    end

    local previous = snapshot and favoritesJson(snapshot.resource)
    -- The stock store answers true whatever it wrote, so a record is back only
    -- once it reads as it was.
    local function putBack(name, old, text)
      resources.saveResource("application/json", old.etag, text, name, nil, old.hetag)
      local now = resourceSnapshot(name)
      return now ~= nil and now.etag == old.etag and sameValue(json.decode(text), now.resource)
    end
    local function restoreContent()
      if not snapshot then
        return remoteImages.dropRecord(resourceName)
      end
      return putBack(resourceName, snapshot, previous)
    end
    -- Saved CD entries are the editor's overrides, then the dialPositions
    -- the remote wasn't showing. App services are different: the remote keeps
    -- every app the device reported in dialPositions (it only edits the
    -- ContentUser stations), so a save leaves those records alone.
    local savedPositions = {}
    if remoteImages.favoriteAppService(serviceId) then
      local replacement = {}
      for _, position in ipairs(positions) do
        local station = type(position) == "table" and
          remoteImages.favoriteStationKey(position.station) or nil
        if station then replacement[station] = position end
      end
      for _, position in ipairs(oldPositions) do
        local station = type(position) == "table" and
          remoteImages.favoriteStationKey(position.station) or nil
        savedPositions[#savedPositions + 1] = (station and replacement[station]) or position
        if station then replacement[station] = nil end
      end
      for _, position in ipairs(positions) do
        local station = type(position) == "table" and
          remoteImages.favoriteStationKey(position.station) or nil
        if not station or not oldByStation[station] then
          savedPositions[#savedPositions + 1] = position
        end
      end
    else
      for _, item in ipairs(entries) do
        local position, fallback = item.entry, item.lineup
        if not fallback or position.number ~= fallback.number or position.name ~= fallback.name or
            position.image ~= nil or position.action ~= nil then
          savedPositions[#savedPositions + 1] = position
        end
      end
      for _, position in ipairs(kept) do
        savedPositions[#savedPositions + 1] = position
      end
    end
    service.dialPositions = savedPositions
    local etag = localEtag()
    local ok, saveError = saveFavoritesResource(resourceName, content, etag, localHetag())
    if not ok then
      local restored = restoreContent()
      -- A list that stays may name the new logos.
      if restored then dropNewLogos() end
      return {ok = false, localOnly = true, rolledBack = restored, error = saveError}
    end

    -- The user record repeats the station ids, in order. The remote shows no
    -- list without it, so a hub that has none gets it with its first favorites.
    local newUser = not contentUser and #positions > 0
    if newUser then
      local context = resourceSnapshot("Context")
      contentUser = {resource = {id = freshUuid(), preferences = {},
        user_profile_uri = context and context.resource.HouseholdUserProfileUri}}
    end
    if contentUser then
      local user = contentUser.resource
      local previousUser = favoritesJson(user)
      if type(user.preferences) ~= "table" then
        user.preferences = {}
      end
      local stations = {}
      for _, position in ipairs(positions) do
        stations[#stations + 1] = {id = position.station}
      end
      -- syncChannels writes both the device's own id and its
      -- ContentProfileKey, so the stock remote and the Logitech app see the
      -- same list (content.lua:97-104).
      for _, key in ipairs({deviceId, contentKey}) do
        if type(user.preferences[key]) ~= "table" then
          user.preferences[key] = {}
        end
        local preference = user.preferences[key][serviceId]
        if type(preference) ~= "table" then
          preference = {}
          user.preferences[key][serviceId] = preference
        end
        preference.stations = stations
      end
      ok, saveError = saveFavoritesResource("ContentUser", user, localEtag(), localHetag())
      if ok and (newUser or not snapshot) and favoritesStatus({deviceId = deviceId}).count ~= #positions then
        ok, saveError = false, "the hub couldn't read the saved favorites back"
      end
      -- DeviceList last: a full flash fails on the small records before it.
      local restored = true
      if ok and unsaved then
        ok, saveError, restored = remoteImages.saveProfileAddress(deviceId, profile, unsaved)
      end
      if not ok then
        -- An old user record that doesn't read as it was is put back once more.
        if newUser and not remoteImages.dropRecord("ContentUser") or not newUser and
            not putBack("ContentUser", contentUser, previousUser) and
            not putBack("ContentUser", contentUser, previousUser) then
          -- It stays, so the list and logos it names stay with it.
          return {ok = false, localOnly = true, rolledBack = false, error = saveError}
        end
        local listRestored = restoreContent()
        if listRestored then dropNewLogos() end
        return {ok = false, localOnly = true, rolledBack = listRestored and restored, error = saveError}
      end
    end

    -- Logos this device used before and no favorite uses now.
    local pruned = pcall(function()
      local used = favoriteLogosInUse()
      for image in pairs(oldImages) do
        local uuid = logoUuid(image)
        if uuid and not used[uuid] then
          deleteRemoteImage("ci_" .. uuid .. ".png")
        end
      end
    end)
    if not pruned then
      log.notice("codexactivity: could not remove unused favorite logos")
    end

    bumpRevision(true)
    local result = favoritesStatus({deviceId = deviceId})
    result.configVersion = digest.configVersion
    return result
  end

  remoteImages.favorites = favoritesStatus
  remoteImages.commitFavorites = commitFavorites

  -- A favorite's action as {deviceId, command}, or nil and why it isn't one.
  function remoteImages.favoriteActions.clean(value)
    if type(value) ~= "table" then
      return nil, "the action must name a device and a command"
    end
    local deviceId = favoriteDeviceId(value.deviceId)
    if not deviceId then
      return nil, "the action's deviceId must be a device's number"
    end
    local command = value.command
    if type(command) ~= "string" or command == "" or
        #command > remoteImages.favoriteActions.COMMAND_BYTES or string.find(command, "%c") then
      return nil, "the action's command must be 1 to " ..
        remoteImages.favoriteActions.COMMAND_BYTES .. " bytes of plain text"
    end
    return {deviceId = deviceId, command = command}
  end

  -- Why the hub can't run this action, or nil: the device must be on the hub
  -- and have the command.
  function remoteImages.favoriteActions.unknown(action)
    local devices = resourceSnapshot("DeviceList")
    local entry = devices and deviceEntry(devices.resource, action.deviceId)
    if not entry then
      return "the action's device isn't on this hub"
    end
    if not storedCommandName(entry, action.command) then
      return "the action's device has no command named " .. action.command
    end
    return nil
  end

  -- What the favorite with this number does in one device's list: its
  -- action; false when it is a plain channel; nil when the list has no such
  -- favorite (or the device has no list).
  function remoteImages.favoriteActions.inList(deviceId, channel)
    local contentKey = remoteImages.favoriteContentKey(deviceId) or deviceId
    local snapshot = resourceSnapshot("CD_" .. contentKey)
    local contentUser = resourceSnapshot("ContentUser")
    local serviceId = remoteImages.favoriteServiceFor(contentUser, contentKey)
    if not serviceId then
      serviceId = snapshot and favoriteService(snapshot.resource)
    end
    local service = snapshot and type(snapshot.resource.services) == "table" and
      snapshot.resource.services[serviceId]
    if type(service) ~= "table" or type(service.dialPositions) ~= "table" then
      return nil
    end
    for _, position in ipairs(service.dialPositions) do
      if type(position) == "table" and position.number ~= nil and tostring(position.number) == channel then
        return remoteImages.favoriteActions.clean(position.action) or false
      end
    end
    return nil
  end

  -- With no device to ask: the action every list that has the number agrees
  -- on. A plain channel anywhere, or two different actions, is no action.
  function remoteImages.favoriteActions.inAnyList(channel)
    local found
    for _, resourceName in ipairs(favoriteResourceNames()) do
      local deviceId = string.match(resourceName, "^CD_(%d+)$")
      local action = deviceId and remoteImages.favoriteActions.inList(deviceId, channel)
      if action == false then
        return nil
      elseif action then
        if found and (found.deviceId ~= action.deviceId or found.command ~= action.command) then
          return nil
        end
        found = action
      end
    end
    return found
  end

  remoteImages.commitBackground = commitRemoteBackground
  remoteImages.status = remoteImagesStatus
  remoteImages.pruneActivityIcons = pruneActivityIcons
  remoteImages.activityIconsChanged = activityIconsChanged
  remoteImages.commit = commitRemoteImages
  remoteImages.commitIcon = commitActivityIcon
end

-- HA entities are TransportType 64 devices; the engine renders ControlSection
-- into the integration webhook POST, filling {d} from Tokens and {c} from Parameters.
local HA_PROTOCOL_NAME = "Melodious Home Assistant"
local HA_DEVICE_TAG = "melodious-ha-"
local HA_MANUFACTURER = "Home Assistant"
local HA_DEFAULT_MODEL = "Home Assistant entity"
local HA_MAX_DEVICES = 64
local HA_MAX_COMMANDS = 128
-- codex_webui numbers new commands from here too.
local HA_MIN_ID = 39000000
local HA_REFERENCE_RESOURCES = {"ActivityList", "MapList", "FunctionList"}

-- Android and Google TVs (codex_androidtv): TransportType 64 commands as an
-- HTTP POST to codex_androidtv on the hub ({d} the TV's id, {c} the
-- command). Inputs are slot commands InputHdmi1-4 or Input5-32; a commit
-- without inputs keeps the TV's current ones (a new TV gets HDMI 1-4).
local ANDROIDTV_INPUTS = {
  {name = "HDMI 1", command = "InputHdmi1"}, {name = "HDMI 2", command = "InputHdmi2"},
  {name = "HDMI 3", command = "InputHdmi3"}, {name = "HDMI 4", command = "InputHdmi4"}
}
local ANDROIDTV_COMMAND_NAMES = {
  "PowerOn", "PowerOff", "PowerToggle", "DirectionUp", "DirectionDown", "DirectionLeft",
  "DirectionRight", "Select", "Back", "Home", "Menu", "Settings", "Info", "Guide",
  "VolumeUp", "VolumeDown", "Mute", "ChannelUp", "ChannelDown", "PrevChannel", "Play",
  "Pause", "PlayPause", "Stop", "FastForward", "Rewind", "SkipForward", "SkipBack",
  "Record", "Captions", "Search", "Assistant", "InputHdmi1", "InputHdmi2", "InputHdmi3",
  "InputHdmi4", "InputNext", "Red", "Green", "Yellow", "Blue", "Number0", "Number1",
  "Number2", "Number3", "Number4", "Number5", "Number6", "Number7", "Number8", "Number9"
}

-- What differs between the two kinds of devices this writer owns. Only the
-- Home Assistant family takes v2 (merged) devices.
local HA_FAMILY = {
  label = "Home Assistant", tag = HA_DEVICE_TAG, protocolName = HA_PROTOCOL_NAME,
  manufacturer = HA_MANUFACTURER, defaultModel = HA_DEFAULT_MODEL,
  deviceType = 44, typeName = "Home Appliance", icon = 44, mergedDevices = true,
  retainReferenced = true,
  idPattern = "^[a-z0-9_]+%.[a-z0-9_]+$", idHint = "an entity ID such as light.kitchen"
}
-- One-action entities: a script or scene runs, a button is pressed. They have
-- a single command and no power, so the integration sends them with power
-- null. What each one's command may be (the service the integration's
-- webhook runs), and so what may stand in for its Power On.
HA_FAMILY.oneAction = {
  domains = {script = "turn_on", scene = "turn_on", button = "press", input_button = "press"},
  actions = {turn_on = true, press = true}, bootChecked = false, retryCount = 0, cooldownTicks = 0
}
-- The command that is a spec's whole job, or nil: exactly one command, on an
-- entity of one of those domains, running that domain's action. A v2 command
-- value is alias:action; a v1 value is the action alone.
function HA_FAMILY.oneAction.commandOf(spec, isV2)
  if type(spec.commands) ~= "table" or #spec.commands ~= 1 then
    return nil
  end
  local command = spec.commands[1]
  local entity, action = spec.entity, command.value
  if isV2 then
    local alias
    alias, action = string.match(command.value, "^([^:]+):(.+)$")
    entity = alias and spec.aliasToEntity[alias] or nil
  end
  return HA_FAMILY.oneAction.matchValue(entity, action, command.name, false)
end
-- Logging for calls the hub makes to Home Assistant, kept on the family
-- table: the chunk is at Lua's 200-local limit, so this adds no local.
-- The engine answers 200 once an IP command is queued and a later webhook
-- failure was logged nowhere, so these wraps log a failed or discarded Home
-- Assistant call with device, command, target and reason.
HA_FAMILY.callLog = {}
function HA_FAMILY.callLog.isHaCall(params)
  return type(params) == "table" and type(params.protocol) == "table" and
    params.protocol.name == HA_PROTOCOL_NAME
end
function HA_FAMILY.callLog.isWolCall(params)
  return type(params) == "table" and type(params.protocol) == "table" and
    params.protocol.name == "Melodious Wake on LAN"
end
function HA_FAMILY.callLog.origin(url)
  -- Only the origin is safe to log: the webhook path contains a secret.
  local scheme, host = string.match(type(url) == "string" and url or "", "^(https?://)([^/?#]+)")
  if host and (string.match(host, "^[%w%.%-]+$") or string.match(host, "^[%w%.%-]+:%d+$")) then
    return scheme .. host
  end
  return "unknown target"
end
function HA_FAMILY.callLog.describe(params)
  local device = type(params.device) == "table" and params.device or {}
  local name = device.label or device.id or "unknown device"
  local section = type(params.protocol) == "table" and params.protocol.controlSection
  local url = type(section) == "table" and section.Url
  return tostring(name), tostring(params.name or ""), HA_FAMILY.callLog.origin(url)
end
-- A failed or discarded call is also handed to HA_FAMILY.callLog.sink when
-- one is set (#291): the activity outcome file, which codexmqtt publishes.
-- The sink is set later in the file (remoteMapRepair is declared below this
-- point, so it can't be named here) and gets the same origin-only facts as
-- the log line, never the webhook URL.
function HA_FAMILY.callLog.report(params, code)
  local sink = HA_FAMILY.callLog.sink
  if type(sink) ~= "function" then
    return
  end
  local device, command, origin = HA_FAMILY.callLog.describe(params)
  local deviceId = type(params.device) == "table" and params.device.id or nil
  local called, err = pcall(sink, {
    device = device, deviceId = deviceId ~= nil and tostring(deviceId) or nil,
    command = command, origin = origin, code = tonumber(code)
  })
  if not called then
    log.notice("codexactivity: Home Assistant call outcome not recorded: " .. tostring(err))
  end
end
function HA_FAMILY.callLog.wrapSend(original)
  return function(params, fallback)
    local ok, code, msg = original(params, fallback)
    if ok ~= true then
      if HA_FAMILY.callLog.isHaCall(params) then
        local device, command, origin = HA_FAMILY.callLog.describe(params)
        -- Free-form error text can echo the request URL.
        local status = tonumber(code) or "unknown status"
        log.notice("codexactivity: Home Assistant call failed: " .. device ..
          " command " .. command .. " to " .. origin .. ": " .. status)
        HA_FAMILY.callLog.report(params, code)
      elseif HA_FAMILY.callLog.isWolCall(params) then
        local device, command = HA_FAMILY.callLog.describe(params)
        local status = tonumber(code) or "unknown status"
        log.notice("codexactivity: Wake on LAN call failed: " .. device ..
          " command " .. command .. ": " .. status)
      end
    end
    return ok, code, msg
  end
end
function HA_FAMILY.callLog.wrapProcess(original)
  return function(params)
    if HA_FAMILY.callLog.isWolCall(params) and (params.command == nil or params.command == "") and
        type(params.name) == "string" and params.name ~= "" then
      params.command = params.name
    end
    local ok, code, msg = original(params)
    if ok ~= true and code == 595 then
      if HA_FAMILY.callLog.isHaCall(params) then
        local device, command, origin = HA_FAMILY.callLog.describe(params)
        log.notice("codexactivity: Home Assistant call discarded: " .. device ..
          " command " .. command .. " to " .. origin ..
          ": queued too long on the hub, never sent")
        HA_FAMILY.callLog.report(params, code)
      elseif HA_FAMILY.callLog.isWolCall(params) then
        local device, command = HA_FAMILY.callLog.describe(params)
        log.notice("codexactivity: Wake on LAN call discarded: " .. device ..
          " command " .. command .. ": queued too long on the hub, never sent")
      end
    end
    return ok, code, msg
  end
end
function HA_FAMILY.callLog.install()
  local ok, ip = pcall(require, "tasks.harmonyengine.core.ipmanager")
  if not ok or type(ip) ~= "table" or ip.codexHaCallLog then
    return false
  end
  if type(ip.sendDeviceCommand) == "function" then
    ip.sendDeviceCommand = HA_FAMILY.callLog.wrapSend(ip.sendDeviceCommand)
  end
  if type(ip.ipProcessCommand) == "function" then
    ip.ipProcessCommand = HA_FAMILY.callLog.wrapProcess(ip.ipProcessCommand)
  end
  ip.codexHaCallLog = true
  return true
end

-- Firmware 4.11.6's ipmanager drops TransportType 64 commands ("no matching
-- plugin found") and its reader drops the Tokens, Parameters and
-- ControlSection 4.15.600 renders. This installs that path for our devices
-- only when the engine has none, reading the raw resources because 4.11.6
-- has already dropped those fields by the time this plugin loads.
HA_FAMILY.ipSend = (function()
  local cache

  local function tokensInto(list, out)
    if type(list) == "table" then
      for _, item in pairs(list) do
        if type(item) == "table" and type(item.Key) == "string" then
          out[#out + 1] = {Key = item.Key, Value = tostring(item.Value or "")}
        end
      end
    end
    return out
  end

  -- The stock engine fills a placeholder with string.gsub(data, Key, Value);
  -- the function form keeps a value holding a % out of gsub's replacement.
  local function fill(text, list)
    if type(text) ~= "string" then
      return nil
    end
    for _, item in ipairs(list) do
      text = string.gsub(text, item.Key, function() return item.Value end)
    end
    return text
  end

  local function snapshot(name)
    local ok, snap = pcall(resourceSnapshot, name)
    if ok and type(snap) == "table" and type(snap.resource) == "table" then
      return snap.resource
    end
    local text = readFile("/data/resources/" .. name .. ".json")
    if type(text) ~= "string" then
      return nil
    end
    local decoded, value = pcall(json.decode, text)
    return decoded and type(value) == "table" and value or nil
  end

  local function hubEtag(name)
    local ok, value = pcall(resources.getHubEtag, name)
    return ok and value or nil
  end

  -- deviceId -> {tokens = Device.Tokens, commands = [lower name] = Parameters}
  -- protocolId -> the raw protocol, ControlSection included.
  local function load()
    local deviceEtag, protocolEtag = hubEtag("DeviceList"), hubEtag("ProtocolList")
    if cache and cache.deviceEtag == deviceEtag and cache.protocolEtag == protocolEtag then
      return cache
    end
    local devices, protocols = {}, {}
    local deviceList = snapshot("DeviceList")
    for _, entry in ipairs(type(deviceList) == "table" and deviceList.DevicesWithFeatures or {}) do
      local device = type(entry) == "table" and type(entry.Device) == "table" and entry.Device or nil
      local id = device and tostring(device["Id-"] or "") or ""
      if id ~= "" then
        local commands = {}
        for _, command in ipairs(type(entry.Commands) == "table" and entry.Commands or {}) do
          if type(command) == "table" and type(command.Name) == "string" then
            commands[string.lower(command.Name)] = command.Parameters
          end
        end
        devices[id] = {tokens = device.Tokens, commands = commands}
      end
    end
    local protocolList = snapshot("ProtocolList")
    for _, protocol in ipairs(type(protocolList) == "table" and protocolList.Protocols or {}) do
      if type(protocol) == "table" and protocol["Id-"] ~= nil then
        protocols[tostring(protocol["Id-"])] = protocol
      end
    end
    cache = {
      deviceEtag = deviceEtag, protocolEtag = protocolEtag,
      devices = devices, protocols = protocols
    }
    return cache
  end

  -- What 4.15.600's ipmanager sendDeviceCommand does: fill the protocol's
  -- ControlSection from the device Tokens and the command Parameters, and
  -- post it. Never logs the URL: a webhook path is a secret.
  local function render(params)
    local section = type(params) == "table" and type(params.protocol) == "table" and
      params.protocol.controlSection
    if type(section) ~= "table" then
      return false, 593, "Failed to send Command / Code for IP device"
    end
    local list = {}
    tokensInto(type(params.tokens) == "table" and params.tokens.Parameters, list)
    tokensInto(params.parameters, list)
    local headers = {}
    local headerText = fill(section.Header, list)
    if type(headerText) == "string" then
      local ok, decoded = pcall(json.decode, headerText)
      if not ok or type(decoded) ~= "table" then
        return false, 607, "sendDeviceCommand json decode failed"
      end
      headers = decoded
    end
    local body = fill(section.Body, list)
    if type(body) == "string" then
      headers["content-length"] = tostring(string.len(body))
    end
    local httpOk, http = pcall(require, "socket.http")
    local ltnOk, ltn12 = pcall(require, "ltn12")
    if not httpOk or not ltnOk or type(http) ~= "table" or type(http.request) ~= "function" or
        type(ltn12) ~= "table" then
      return false, 607, "sendDeviceCommand http unavailable"
    end
    local response = {}
    local request = {
      url = fill(section.Url, list),
      method = fill(section.Method, list) or "POST",
      headers = headers,
      redirect = true,
      timeout = tonumber(section.Timeout) or 2,
      sink = ltn12.sink.table(response)
    }
    if type(body) == "string" then
      request.source = ltn12.source.string(body)
    end
    local ok, code = http.request(request)
    code = tonumber(code) or 593
    if code == 200 then
      return true, 200, "OK"
    end
    if HA_FAMILY.callLog.isWolCall(params) then
      local name, command = HA_FAMILY.callLog.describe(params)
      log.notice("codexactivity: Wake on LAN call failed: " .. name ..
        " command " .. command .. ": " .. tostring(code))
    else
      local device = type(params.device) == "table" and params.device or {}
      log.notice("codexactivity: network device call failed: device " .. tostring(device.id or "?") ..
        " command " .. tostring(params.name or "?") .. " status " .. tostring(code))
    end
    return false, code, "Failed to send Command / Code for IP device"
  end

  -- Only the devices this file writes: every one of them carries a
  -- "melodious-" AutoDetectedDevice id. Anything else keeps stock behaviour.
  local function ours(uid)
    return type(uid) == "string" and string.sub(uid, 1, 10) == "melodious-"
  end

  local function install()
    local ipOk, ip = pcall(require, "tasks.harmonyengine.core.ipmanager")
    if not ipOk or type(ip) ~= "table" or type(ip.sendDeviceCommand) == "function" or
        type(ip.ipProcessCommand) ~= "function" or type(ip.ipManagerQueue) ~= "function" then
      return false
    end
    local deviceOk, deviceClass = pcall(require, "tasks.harmonyengine.model.device")
    if not deviceOk or type(deviceClass) ~= "table" or deviceClass.codexIpSendHook or
        type(deviceClass.sendIpCommand) ~= "function" then
      return false
    end
    local stockProcess = ip.ipProcessCommand
    ip.sendDeviceCommand = function(params)
      return render(params)
    end
    ip.ipProcessCommand = function(params)
      -- Stock first: it keeps the dummy-activity check, the 500 ms queue
      -- discard and plugin routing, and it is what answers a real plugin.
      local ok, code, message = stockProcess(params)
      if ok == true or tonumber(code) ~= 592 or type(params) ~= "table" or
          type(params.protocol) ~= "table" or type(params.protocol.controlSection) ~= "table" then
        return ok, code, message
      end
      if params.action == "release" then
        return true, 200, "OK"
      end
      return render(params)
    end
    deviceClass.sendIpCommand = function(self, command, modifier)
      local uid = type(self) == "table" and type(self.properties) == "table" and self.properties.uId
      if not ours(uid) or type(command) ~= "table" then
        return ip.ipManagerQueue({
          uid = uid, command = command and command.code, action = modifier
        })
      end
      local data = load()
      local entry = data.devices[tostring(self.id or "")]
      local protocol = data.protocols[tostring(command.protocolId or "")]
      local params = {
        name = command.name,
        uid = uid,
        command = command.code,
        action = modifier,
        device = self,
        tokens = entry and entry.tokens or nil,
        parameters = (entry and entry.commands[string.lower(tostring(command.name or ""))]) or
          command.parameters
      }
      if type(protocol) == "table" and type(protocol.ControlSection) == "table" then
        params.protocol = {name = protocol.Name, controlSection = protocol.ControlSection}
      end
      return ip.ipManagerQueue(params)
    end
    deviceClass.codexIpSendHook = true
    return true
  end

  return {install = install, render = render}
end)()

local ANDROIDTV_FAMILY = {
  label = "Android TV", tag = "melodious-androidtv-", protocolName = "Melodious Android TV",
  defaultManufacturer = "Android TV", defaultModel = "Android TV",
  deviceType = 1, typeName = "Television", icon = 1,
  idPattern = "^androidtv[0-9a-f]+$", idHint = "a paired TV id such as androidtv1a2b3c4d",
  webhook = "http://127.0.0.1:8095/cmd",
  commandNames = ANDROIDTV_COMMAND_NAMES, inputs = ANDROIDTV_INPUTS, slotInputs = true,
  power = {on = "PowerOn", off = "PowerOff"}
}

-- Nintendo Switch 2 wake-only devices (Option C BLE beacon). Follows the same
-- TransportType 64 local-HTTP pattern as Android TV: Power On sends Wake to
-- codex_webui on 127.0.0.1:8080, which fires the 2-second BLE wake burst over
-- hci0 with Own_Address_Type = 0x01 (random address = bonded controller MAC).
-- Power Off is a documented no-op (empty PowerOffActions).
local SWITCH2_COMMAND_NAMES = {"Wake"}
local SWITCH2_FAMILY = {
  label = "Nintendo Switch 2", tag = SWITCH2_DEVICE_TAG, protocolName = "Melodious Switch 2 Wake",
  defaultManufacturer = "Nintendo", defaultModel = "Switch 2",
  deviceType = 23, typeName = "GameConsole", icon = 23,
  idPattern = "^switch2[0-9a-f]+$", idHint = "a Switch 2 wake id such as switch21a2b3c4d",
  webhook = "http://127.0.0.1:8080/api/switch2/cmd",
  protocolBody = '{"device":"{d}","command":"{c}","switch2Mac":"{s2mac}","controllerMac":"{cmac}","pid":"{pid}"}',
  protocolTimeout = "6",
  commandNames = SWITCH2_COMMAND_NAMES, inputs = {}, switch2 = true,
  power = {on = "Wake", off = nil}
}

-- Wake on LAN targets: a name and a MAC address, woken by codex_webui's
-- /api/wol/cmd (the magic packet the TV sidecars send, from the web UI
-- process). Wake only, like the Switch 2: Power Off is a no-op.
local WOL_FAMILY = {
  label = "Wake on LAN", tag = WOL_DEVICE_TAG, protocolName = "Melodious Wake on LAN",
  defaultManufacturer = "Melodious", defaultModel = "Wake on LAN",
  deviceType = 44, typeName = "Home Appliance", icon = 44,
  idPattern = "^wol[0-9a-f]+$", idHint = "a Wake-on-LAN id such as wol1a2b3c4d",
  webhook = "http://127.0.0.1:8080/api/wol/cmd",
  protocolBody = '{"device":"{d}","command":"{c}","mac":"{mac}"}',
  commandNames = {"Wake"}, inputs = {}, wol = true,
  power = {on = "Wake", off = nil}
}

-- LG webOS TVs use codex_webos local HTTP like Android TV's TransportType 64.
-- Pairing client-keys stay only in codex_webos's private 0600 storage, never
-- DeviceList.json. With a WoL MAC, PowerOn/Off wire discrete PowerFeature;
-- without one, emit no fake PowerOn and use PowerToggle.
local WEBOS_INPUTS = {
  {name = "HDMI 1", command = "Input HDMI 1"},
  {name = "HDMI 2", command = "Input HDMI 2"},
  {name = "HDMI 3", command = "Input HDMI 3"},
  {name = "HDMI 4", command = "Input HDMI 4"}
}
local WEBOS_BASE_COMMAND_NAMES = {
  "PowerOff", "PowerToggle",
  "VolumeUp", "VolumeDown", "Mute",
  "Play", "Pause", "PlayPause", "Stop",
  "Back",
  "DirectionUp", "DirectionDown", "DirectionLeft", "DirectionRight", "Select",
  "Menu", "Home", "Guide", "Info", "Exit",
  "ChannelUp", "ChannelDown",
  "Red", "Green", "Yellow", "Blue",
  "0", "1", "2", "3", "4", "5", "6", "7", "8", "9",
  "Dash", "Record",
  "Input HDMI 1", "Input HDMI 2", "Input HDMI 3", "Input HDMI 4"
}
local WEBOS_FAMILY = {
  label = "LG webOS TV", tag = "melodious-webos-", protocolName = "Melodious LG webOS TV",
  defaultManufacturer = "LG", defaultModel = "webOS TV",
  deviceType = 1, typeName = "Television", icon = 1,
  idPattern = "^webos[0-9a-f]+$", idHint = "a webOS TV id such as webos1a2b3c4d",
  webhook = "http://127.0.0.1:8096/cmd",
  commandNames = WEBOS_BASE_COMMAND_NAMES, inputs = WEBOS_INPUTS, webos = true
}

-- Roku players and Roku TVs (com.melodious.roku): a fixed command set driven
-- over ECP by the plugin worker, projected like the generic plugin family
-- (8097 ingress, revision-free body) but with the Roku tag, fixed commands,
-- discrete inputs and one command per installed app. On the module table for
-- the same 200-local reason as the plugin family below.
HA_FAMILY.roku = {
  label = "Roku", tag = "melodious-roku-", protocolName = "Melodious Roku",
  defaultManufacturer = "Roku", defaultModel = "Roku",
  deviceType = 1, typeName = "Television", icon = 1,
  idPattern = "^roku[0-9a-f]+$", idHint = "a Roku id such as roku1a2b3c4d",
  webhook = "http://127.0.0.1:8097/cmd",
  protocolBody = '{"plugin":"com.melodious.roku","device":"{d}","command":"{c}"}',
  commandNames = {
    "PowerOn", "PowerOff", "Home", "Back", "DirectionUp", "DirectionDown",
    "DirectionLeft", "DirectionRight", "Select", "Info", "Search",
    "InstantReplay", "Backspace", "Enter", "PlayPause", "FastForward",
    "Rewind", "ChannelUp", "ChannelDown", "VolumeUp", "VolumeDown", "Mute",
    "FindRemote", "Input Tuner", "Input HDMI 1", "Input HDMI 2",
    "Input HDMI 3", "Input HDMI 4", "Input AV 1"
  },
  inputs = {
    {name = "Tuner", command = "Input Tuner"},
    {name = "HDMI 1", command = "Input HDMI 1"}, {name = "HDMI 2", command = "Input HDMI 2"},
    {name = "HDMI 3", command = "Input HDMI 3"}, {name = "HDMI 4", command = "Input HDMI 4"},
    {name = "AV 1", command = "Input AV 1"}
  },
  power = {on = "PowerOn", off = "PowerOff"},
  roku = true
}

-- Keep a Roku's existing app commands when a re-commit omits apps, and add
-- one command per listed app (bounded by the shared command cap).
function HA_FAMILY.rokuResolveApps(spec, old)
  if spec.apps == nil and old then
    spec.apps = {}
    for _, command in ipairs(type(old.Commands) == "table" and old.Commands or {}) do
      if type(command) == "table" and type(command.Name) == "string" and string.sub(command.Name, 1, 4) == "App " then
        local val = command.Name
        for _, p in ipairs(type(command.Parameters) == "table" and command.Parameters or {}) do
          if type(p) == "table" and p.Key == "{c}" and type(p.Value) == "string" and p.Value ~= "" then
            val = p.Value
            break
          end
        end
        spec.apps[#spec.apps + 1] = {name = command.Name, value = val}
      end
    end
  end
  local have = {}
  for _, command in ipairs(spec.commands) do
    have[string.lower(command.name)] = true
  end
  for _, app in ipairs(spec.apps or {}) do
    if not have[string.lower(app.name)] and #spec.commands < HA_MAX_COMMANDS then
      spec.commands[#spec.commands + 1] = {name = app.name, value = app.value}
      have[string.lower(app.name)] = true
    end
  end
end

-- Strict IPv4 validator -> canonical dotted-quad string, or nil.
local function webosHostFrom(value)
  if type(value) ~= "string" then
    return nil
  end
  local trimmed = string.match(value, "^%s*(.-)%s*$")
  local a, b, c, d = string.match(trimmed, "^(%d+)%.(%d+)%.(%d+)%.(%d+)$")
  if not a then
    return nil
  end
  local na, nb, nc, nd = tonumber(a), tonumber(b), tonumber(c), tonumber(d)
  if not na or na > 255 or nb > 255 or nc > 255 or nd > 255 then
    return nil
  end
  return string.format("%d.%d.%d.%d", na, nb, nc, nd)
end

-- Normalize a webOS HDMI input command ("Input HDMI 1".."Input HDMI 16", or "InputHdmi1".."InputHdmi16").
local function webosInputCommand(name)
  if type(name) ~= "string" then
    return nil
  end
  local trimmed = string.match(name, "^%s*(.-)%s*$")
  local n = tonumber(string.match(string.lower(trimmed), "^input%s+hdmi%s+([1-9]%d?)$")) or
            tonumber(string.match(string.lower(trimmed), "^inputhdmi([1-9]%d?)$"))
  if n and n >= 1 and n <= 16 then
    return "Input HDMI " .. n
  end
  return nil
end

-- Strict 6-byte Bluetooth MAC validator -> canonical "AA:BB:CC:DD:EE:FF".
-- Accepts colon-separated, dash-separated, or 12 bare hex digits; rejects
-- non-hex, mixed separators, all-00 and all-FF.
local function switch2MacFrom(value)
  if type(value) ~= "string" then
    return nil
  end
  local trimmed = string.match(value, "^%s*(.-)%s*$")
  local a, b, c, d, e, f = string.match(trimmed, "^(%x%x):(%x%x):(%x%x):(%x%x):(%x%x):(%x%x)$")
  if not a then
    a, b, c, d, e, f = string.match(trimmed, "^(%x%x)%-(%x%x)%-(%x%x)%-(%x%x)%-(%x%x)%-(%x%x)$")
  end
  if not a then
    a, b, c, d, e, f = string.match(trimmed, "^(%x%x)(%x%x)(%x%x)(%x%x)(%x%x)(%x%x)$")
  end
  if not a then
    return nil
  end
  local norm = string.upper(a .. ":" .. b .. ":" .. c .. ":" .. d .. ":" .. e .. ":" .. f)
  if norm == "00:00:00:00:00:00" or norm == "FF:FF:FF:FF:FF:FF" then
    return nil
  end
  return norm
end

-- Strict 2-byte controller PID in BLE wire order (e.g. "66 20", "6620", "66:20",
-- "66-20") -> canonical 4-char uppercase hex ("6620").
local function switch2PidFrom(value)
  if type(value) ~= "string" then
    return nil
  end
  local trimmed = string.match(value, "^%s*(.-)%s*$")
  local lo, hi = string.match(trimmed, "^(%x%x)[%s:%-]?(%x%x)$")
  if not lo then
    return nil
  end
  return string.upper(lo .. hi)
end

-- Saved Bluetooth keyboards from codex_webui's bt-devices.json. Presses post
-- to the hub's codex_webui, which sends the HID key; {d} is the saved id and
-- {c} its key name. Unlike network TVs, webui sends the command list, so names
-- can differ (Home -> tvhome).
local BT_FAMILY = {
  label = "Bluetooth keyboard", tag = "melodious-bt-", protocolName = "Melodious Bluetooth keyboard",
  manufacturer = "Melodious Bluetooth", defaultModel = "Bluetooth keyboard target",
  deviceType = 44, typeName = "Home Appliance", icon = 44,
  idPattern = "^bt_[0-9]+_[0-9]+$", idHint = "a saved Bluetooth device ID such as bt_1730000000_42",
  -- Only codex_webui on this hub; never a URL from the request.
  webhook = "http://127.0.0.1:8080/api/bt-webhook",
  -- Deleting or renaming a saved script that an activity or button still uses
  -- keeps that command on the Harmony device until those references are gone,
  -- instead of refusing the sync or leaving a dangling reference.
  retainUsedCommands = true
}

-- Bluetooth LE devices on the USB dongle (codex_ble, W7): TransportType 64
-- like the other Melodious families, posting {"device":"{d}","command":"{c}"}
-- to codex_ble on 127.0.0.1:8098/cmd, which answers at once and drives
-- hci1 (HOGP key or GATT action). Bonds never appear here: they live only
-- in codex_ble's private /data/codex/ble/bonds.tsv (0600). Kept on
-- HA_FAMILY (the shared family writer table) because this chunk is at
-- Lua's 200-local limit. Command names are the daemon's HOGP key names.
HA_FAMILY.bleCommands = {
  "PowerOn", "PowerOff",
  "DirectionUp", "DirectionDown", "DirectionLeft", "DirectionRight",
  "Select", "Back", "Home", "Menu", "Info",
  "VolumeUp", "VolumeDown", "Mute", "ChannelUp", "ChannelDown",
  "Play", "Pause", "PlayPause", "Stop", "FastForward", "Rewind",
  "SkipForward", "SkipBack", "Record",
  "Number0", "Number1", "Number2", "Number3", "Number4",
  "Number5", "Number6", "Number7", "Number8", "Number9"
}
HA_FAMILY.ble = {
  label = "Bluetooth LE", tag = "melodious-ble-", protocolName = "Melodious Bluetooth LE",
  manufacturer = "Melodious Bluetooth LE", defaultModel = "Bluetooth LE device",
  deviceType = 44, typeName = "Home Appliance", icon = 44,
  idPattern = "^ble[0-9a-f]+$", idHint = "a Bluetooth LE device ID such as bleaabbccddeeff",
  webhook = "http://127.0.0.1:8098/cmd",
  commandNames = HA_FAMILY.bleCommands, inputs = {}, ble = true,
  power = {on = "PowerOn", off = "PowerOff"}
}

-- The engine clears capodDeviceList[uid] after every answered IP command,
-- and a device without AutoDetectedDevice.Id has no uid: that throws and
-- kills the IP command task until the hub reboots. The tag is never a real
-- SSDP uuid, so nothing else matches it, and it marks the devices this
-- writer owns.
local function isHaDevice(entry, family)
  local tag = (family or HA_FAMILY).tag
  local device = type(entry) == "table" and entry.Device or nil
  local detected = type(device) == "table" and device.AutoDetectedDevice or nil
  return type(detected) == "table" and type(detected.Id) == "string" and
    string.sub(detected.Id, 1, #tag) == tag
end

local function isHaProtocol(protocol, family)
  return type(protocol) == "table" and protocol.Name == (family or HA_FAMILY).protocolName
end

-- A placeholder value lands in a JSON body and in string.gsub's
-- replacement, so it may not carry quotes, backslashes, % or braces.
local function haValue(value, maxLength)
  if type(value) ~= "string" or value == "" or #value > maxLength or
      string.find(value, '[%c"\\%%{}]') then
    return nil
  end
  return value
end

local function haLabel(value, maxLength)
  local text = type(value) == "string" and string.match(value, "^%s*(.-)%s*$") or ""
  if text == "" or #text > maxLength or string.find(text, '[%c"\\]') then
    return nil
  end
  return text
end

-- The hub's trust store lacks the Let's Encrypt root, so plain http only.
local function haWebhook(value)
  local host, path = string.match(type(value) == "string" and value or "", "^http://([^/]+)(/.*)$")
  if not host or #value > 256 or
      not (string.match(host, "^[%w%.%-]+$") or string.match(host, "^[%w%.%-]+:%d+$")) or
      not string.match(path, "^/[%w%-%._~/]*$") then
    return nil
  end
  return value
end

local function haList(value)
  if value == nil or value == json.null then
    return {}
  end
  if type(value) ~= "table" or (next(value) ~= nil and #value == 0) then
    return nil
  end
  return value
end

-- Amazon Fire TVs (com.melodious.firetv): a fixed command set driven over ADB
-- by the plugin worker, projected like the generic plugin family (8097
-- ingress, revision token) but with the TV tag and fixed commands. On the
-- module table for the same 200-local reason as the plugin family below.
HA_FAMILY.firetv = {
  label = "Fire TV", tag = "melodious-firetv-", protocolName = "Melodious Fire TV",
  defaultManufacturer = "Amazon", defaultModel = "Fire TV",
  deviceType = 1, typeName = "Television", icon = 1,
  idPattern = "^firetv[0-9a-f]+$", idHint = "a Fire TV id such as firetv1a2b3c4d",
  webhook = "http://127.0.0.1:8097/cmd",
  protocolBody = '{"plugin":"com.melodious.firetv","device":"{d}","command":"{c}"}',
  commandNames = {
    "PowerOn", "PowerOff", "PowerToggle", "DirectionUp", "DirectionDown", "DirectionLeft",
    "DirectionRight", "Select", "Back", "Home", "Menu", "Settings",
    "VolumeUp", "VolumeDown", "Mute", "ChannelUp", "ChannelDown", "PlayPause", "Stop",
    "FastForward", "Rewind", "SkipForward", "SkipBack", "Search", "PairRemote",
    "InputMenu", "InputHdmi1", "InputHdmi2", "InputHdmi3", "InputHdmi4"
  },
  inputs = {
    {name = "HDMI 1", command = "InputHdmi1"}, {name = "HDMI 2", command = "InputHdmi2"},
    {name = "HDMI 3", command = "InputHdmi3"}, {name = "HDMI 4", command = "InputHdmi4"}
  },
  power = {on = "PowerOn", off = "PowerOff"}
}

-- Sonos speakers (com.melodious.sonos): a fixed command set driven over
-- UPnP by the plugin worker, projected like the Roku family (8097 ingress,
-- revision-free body) but with the Sonos tag, fixed commands, Line-In/TV
-- inputs and one command per Sonos Favourite. Sonos has no power commands:
-- Play, Stop and Favourites are ordinary commands. To start music with an
-- activity, add Play or a Favourite as a start step. On the module table for
-- the same 200-local reason as the plugin family below.
HA_FAMILY.sonos = {
  label = "Sonos", tag = "melodious-sonos-", protocolName = "Melodious Sonos",
  defaultManufacturer = "Sonos", defaultModel = "Sonos speaker",
  deviceType = 44, typeName = "Speaker", icon = 44,
  idPattern = "^sonos[0-9a-f]+$", idHint = "a Sonos id such as sonos1a2b3c4d",
  webhook = "http://127.0.0.1:8097/cmd",
  protocolBody = '{"plugin":"com.melodious.sonos","device":"{d}","command":"{c}"}',
  commandNames = {
    "Play", "Pause", "Stop", "Next", "Previous",
    "VolumeUp", "VolumeDown", "Mute", "InputLineIn", "InputTv"
  },
  inputs = {
    {name = "Line-In", command = "InputLineIn"},
    {name = "TV", command = "InputTv"}
  },
  power = {mode = "none"},
  sonos = true
}

-- Keep a speaker's existing Favourite commands when a re-commit omits
-- favourites, and add one command per listed favourite (bounded by the
-- shared command cap).
function HA_FAMILY.sonosResolveFavs(spec, old)
  if spec.favs == nil and old then
    spec.favs = {}
    for _, command in ipairs(type(old.Commands) == "table" and old.Commands or {}) do
      if type(command) == "table" and type(command.Name) == "string" and string.sub(command.Name, 1, 10) == "Favourite " then
        local val = command.Name
        for _, p in ipairs(type(command.Parameters) == "table" and command.Parameters or {}) do
          if type(p) == "table" and p.Key == "{c}" and type(p.Value) == "string" and p.Value ~= "" then
            val = p.Value
            break
          end
        end
        spec.favs[#spec.favs + 1] = {name = command.Name, value = val}
      end
    end
  end
  local have = {}
  for _, command in ipairs(spec.commands) do
    have[string.lower(command.name)] = true
  end
  for _, fav in ipairs(spec.favs or {}) do
    if not have[string.lower(fav.name)] and #spec.commands < HA_MAX_COMMANDS then
      spec.commands[#spec.commands + 1] = {name = fav.name, value = fav.value}
      have[string.lower(fav.name)] = true
    end
  end
end

-- Enigma2 receivers (com.melodious.enigma2): a fixed command set driven over
-- OpenWebif HTTP/HTTPS by the plugin worker, projected like the Fire TV
-- family above (8097 ingress). Power on/off are the discrete powerstate
-- wake/standby; a receiver has no HDMI inputs of its own to switch.
HA_FAMILY.enigma2 = {
  label = "Enigma2 receiver", tag = "melodious-enigma2-", protocolName = "Melodious Enigma2",
  defaultManufacturer = "Enigma2", defaultModel = "Enigma2 receiver",
  deviceType = 1, typeName = "Television", icon = 1,
  idPattern = "^enigma2[0-9a-f]+$", idHint = "an Enigma2 receiver id such as enigma21a2b3c4d",
  webhook = "http://127.0.0.1:8097/cmd",
  protocolBody = '{"plugin":"com.melodious.enigma2","device":"{d}","command":"{c}"}',
  commandNames = {
    "PowerOn", "PowerOff", "PowerToggle", "Mute", "VolumeUp", "VolumeDown",
    "DirectionUp", "DirectionDown", "DirectionLeft", "DirectionRight", "Select",
    "Menu", "Exit", "Back", "Home", "Red", "Green", "Yellow", "Blue",
    "ChannelUp", "ChannelDown", "Play", "Pause", "Stop", "Record", "Rewind",
    "FastForward", "Previous", "Next", "SkipBack", "SkipForward", "Info", "Guide",
    "PVR", "Timer", "Subtitle", "Audio", "Teletext", "Aspect", "TV", "Radio",
    "List", "Favorites", "PiP", "Help", "Settings", "Portal", "Sleep", "Options",
    "ContextMenu", "F1", "F2", "VOD", "Enter",
    "Number0", "Number1", "Number2", "Number3", "Number4",
    "Number5", "Number6", "Number7", "Number8", "Number9"
  },
  inputs = {},
  power = {on = "PowerOn", off = "PowerOff"}
}

-- Denon and Marantz receivers (com.melodious.denon, avr type): fixed command
-- set over the telnet line protocol, projected like the Fire TV family, with
-- the receiver's renamed inputs applied by denonResolveInputs below.
HA_FAMILY.denonavr = {
  label = "Denon / Marantz receiver", tag = "melodious-denonavr-", protocolName = "Melodious Denon",
  defaultManufacturer = "Denon", defaultModel = "Denon receiver",
  deviceType = 44, typeName = "Home Appliance", icon = 44,
  idPattern = "^denonavr[0-9a-f]+$", idHint = "a receiver id such as denonavr1a2b3c4d",
  webhook = "http://127.0.0.1:8097/cmd",
  protocolBody = '{"plugin":"com.melodious.denon","device":"{d}","command":"{c}"}',
  commandNames = {
    "PowerOn", "PowerOff", "VolumeUp", "VolumeDown", "MuteOn", "MuteOff", "Mute",
    "InputHdmi1", "InputHdmi2", "InputHdmi3", "InputHdmi4", "InputHdmi5", "InputHdmi6",
    "InputHdmi7", "InputSatCbl", "InputDvd", "InputBd", "InputGame", "InputMplay",
    "InputTv", "InputTuner", "InputNet", "InputUsb", "InputBt", "InputCd",
    "InputAux1", "InputPhono",
    "SoundModeDirect", "SoundModePure", "SoundModeStereo", "SoundModeMovie",
    "SoundModeMusic", "SoundModeGame",
    "Zone2PowerOn", "Zone2PowerOff", "Zone2VolumeUp", "Zone2VolumeDown", "Zone2Mute",
    "Zone3PowerOn", "Zone3PowerOff", "Zone3VolumeUp", "Zone3VolumeDown", "Zone3Mute"
  },
  inputs = {
    {name = "HDMI 1", command = "InputHdmi1"}, {name = "HDMI 2", command = "InputHdmi2"},
    {name = "HDMI 3", command = "InputHdmi3"}, {name = "HDMI 4", command = "InputHdmi4"},
    {name = "HDMI 5", command = "InputHdmi5"}, {name = "HDMI 6", command = "InputHdmi6"},
    {name = "HDMI 7", command = "InputHdmi7"}, {name = "SAT/CBL", command = "InputSatCbl"},
    {name = "DVD", command = "InputDvd"}, {name = "Blu-ray", command = "InputBd"},
    {name = "Game", command = "InputGame"}, {name = "Media Player", command = "InputMplay"},
    {name = "TV", command = "InputTv"}, {name = "Tuner", command = "InputTuner"},
    {name = "Network", command = "InputNet"}, {name = "USB/iPod", command = "InputUsb"},
    {name = "Bluetooth", command = "InputBt"}, {name = "CD", command = "InputCd"},
    {name = "AUX 1", command = "InputAux1"}, {name = "Phono", command = "InputPhono"}
  },
  power = {on = "PowerOn", off = "PowerOff"}
}

-- HEOS players (com.melodious.denon, heos type): transport/volume/presets over
-- the HEOS CLI, with one dynamic command per favourite (denonResolveFavourites).
-- A HEOS player has no discrete power on the wire: Play wakes it and Stop is
-- the activity stop.
HA_FAMILY.denonheos = {
  label = "HEOS player", tag = "melodious-heos-", protocolName = "Melodious HEOS",
  defaultManufacturer = "HEOS", defaultModel = "HEOS player",
  deviceType = 44, typeName = "Home Appliance", icon = 44,
  idPattern = "^heos[0-9a-f]+$", idHint = "a HEOS id such as heos1a2b3c4d",
  webhook = "http://127.0.0.1:8097/cmd",
  protocolBody = '{"plugin":"com.melodious.denon","device":"{d}","command":"{c}"}',
  commandNames = {
    "Play", "Pause", "PlayPause", "Stop", "Next", "Previous",
    "VolumeUp", "VolumeDown", "MuteOn", "MuteOff", "Mute",
    "Preset1", "Preset2", "Preset3", "Preset4", "Preset5", "Preset6"
  },
  inputs = {
    {name = "Preset 1", command = "Preset1"}, {name = "Preset 2", command = "Preset2"},
    {name = "Preset 3", command = "Preset3"}, {name = "Preset 4", command = "Preset4"},
    {name = "Preset 5", command = "Preset5"}, {name = "Preset 6", command = "Preset6"}
  },
  power = {on = "Play", off = "Stop"}
}

-- Xbox consoles (com.melodious.xbox): wake and status over the network only.
-- Power On is discrete (the worker checks status first, so activities don't
-- wake a console that is already on); there is no network Power Off for an
-- Xbox, so power.off is nil and no PowerOff command is published (the worker
-- still answers PowerOff plainly for generic plugin devices). Everything
-- beyond wake and status is the catalog's IR Xbox device. On the module
-- table for the same 200-local reason as the plugin family below.
HA_FAMILY.xbox = {
  label = "Xbox", tag = "melodious-xbox-", protocolName = "Melodious Xbox",
  defaultManufacturer = "Microsoft", defaultModel = "Xbox",
  deviceType = 23, typeName = "GameConsole", icon = 23,
  idPattern = "^xbox[0-9a-f]+$", idHint = "an Xbox id such as xbox1a2b3c4d",
  webhook = "http://127.0.0.1:8097/cmd",
  protocolBody = '{"plugin":"com.melodious.xbox","device":"{d}","command":"{c}"}',
  commandNames = {"PowerOn"},
  inputs = {},
  power = {on = "PowerOn", off = nil}
}

-- Sony Bravia TVs (com.melodious.sony): a fixed command set driven over the
-- Bravia ScalarWebAPI by the plugin worker, projected like the generic
-- plugin family (8097 ingress, revision token) but with the TV tag and
-- fixed commands. Normalizing a name (lowercase, no spaces) gives its
-- manifest command id; the worker resolves each button to the IRCC code
-- the TV itself reported. On the module table for the same 200-local
-- reason as the plugin family below.
HA_FAMILY.sony = {
  label = "Sony Bravia TV", tag = "melodious-sony-", protocolName = "Melodious Sony TV",
  defaultManufacturer = "Sony", defaultModel = "Sony Bravia TV",
  deviceType = 1, typeName = "Television", icon = 1,
  idPattern = "^sony[0-9a-f]+$", idHint = "a Sony TV id such as sony1a2b3c4d",
  webhook = "http://127.0.0.1:8097/cmd",
  protocolBody = '{"plugin":"com.melodious.sony","device":"{d}","command":"{c}"}',
  commandNames = {
    "PowerOn", "PowerOff", "PowerToggle", "VolumeUp", "VolumeDown", "Mute",
    "DirectionUp", "DirectionDown", "DirectionLeft", "DirectionRight", "Select",
    "Back", "Home", "Exit", "Menu", "Display", "Guide", "Source",
    "Number0", "Number1", "Number2", "Number3", "Number4", "Number5", "Number6",
    "Number7", "Number8", "Number9", "Enter", "ChannelUp", "ChannelDown",
    "PreviousChannel", "Play", "Pause", "Stop", "FastForward", "Rewind",
    "Next", "Previous", "Record", "Red", "Green", "Yellow", "Blue",
    "Subtitles", "ClosedCaptions", "AudioTrack", "Dot", "Help", "Netflix",
    "YouTube", "PictureOff", "Wide", "TenKey", "Apps", "TopMenu",
    "SleepTimer", "Assistant", "InputHdmi1", "InputHdmi2", "InputHdmi3",
    "InputHdmi4", "InputTuner"
  },
  inputs = {
    {name = "TV (tuner)", command = "InputTuner"},
    {name = "HDMI 1", command = "InputHdmi1"}, {name = "HDMI 2", command = "InputHdmi2"},
    {name = "HDMI 3", command = "InputHdmi3"}, {name = "HDMI 4", command = "InputHdmi4"}
  },
  power = {on = "PowerOn", off = "PowerOff"}
}

-- Plugin-family descriptors stay on a module table to avoid adding chunk
-- locals to the stock Lua 5.1 writer. The web broker never supplies a URL.
HA_FAMILY.plugins = {}
function HA_FAMILY.plugins.id(value, namespaced)
  if type(value) ~= "string" or #value > 48 then return false end
  if not namespaced then return value:match("^[a-z0-9][a-z0-9_-]*$") ~= nil end
  return value:match("^[a-z0-9][a-z0-9_.-]*$") ~= nil and
    value:find("%.[a-z0-9]") ~= nil and value:find("%.[^a-z0-9]") == nil and
    value:sub(-1) ~= "."
end

function HA_FAMILY.plugins.family(set)
  local id = type(set) == "table" and set.pluginId
  if not HA_FAMILY.plugins.id(id, true) then return nil end
  return {
    plugin = true,
    tag = "melodious-plugin-" .. id .. ":",
    protocolName = "Melodious Plugin " .. id,
    defaultManufacturer = "Melodious Plugin", defaultModel = "LAN device",
    deviceType = 44, typeName = "Home Appliance", icon = 44,
    idPattern = "^[a-z0-9][a-z0-9_-]*$", idHint = "a plugin device ID",
    webhook = "http://127.0.0.1:8097/cmd",
    protocolBody = '{"plugin":"' .. id .. '","device":"{d}","command":"{c}","revision":"{pluginRevision}"}'
  }
end

function HA_FAMILY.plugins.token(entry, key)
  local device = type(entry) == "table" and entry.Device
  local tokens = type(device) == "table" and type(device.Tokens) == "table" and device.Tokens.Parameters
  for _, param in ipairs(type(tokens) == "table" and tokens or {}) do
    if type(param) == "table" and param.Key == key then return param.Value end
  end
end

function HA_FAMILY.plugins.keepCommandLabels(spec, old, ref)
  local byId, finalId, finalName, projected, renames = {}, {}, {}, {}, {}
  for _, command in ipairs(type(old.Commands) == "table" and old.Commands or {}) do
    for _, param in ipairs(type(command.Parameters) == "table" and command.Parameters or {}) do
      if param.Key == "{c}" and type(command.Name) == "string" then
        byId[param.Value] = command.Name
      end
    end
  end
  for _, command in ipairs(spec.commands) do
    local oldName = byId[command.value]
    local final = (command.rowCommand or not oldName) and command.name or oldName
    local lower = string.lower(final)
    if finalName[lower] and finalName[lower] ~= command.value then
      return nil, "an existing command label belongs to another plugin command"
    end
    finalName[lower], finalId[command.value] = command.value, true
    projected[command.name] = final
    command.name = final
    if oldName and oldName ~= final then renames[string.lower(oldName)] = final end
  end
  for id, oldName in pairs(byId) do
    if not finalId[id] and ref and ref.commands and ref.commands[string.lower(oldName)] then
      return nil, spec.name .. ": an activity, button or sequence still uses command " .. oldName
    end
  end
  for _, input in ipairs(spec.inputs) do input.command = projected[input.command] or input.command end
  for _, key in ipairs({"on", "off", "toggle"}) do
    spec.power[key] = projected[spec.power[key]] or spec.power[key]
  end
  return renames
end

function HA_FAMILY.plugins.renameReferences(value, deviceId, renames, apply)
  local changed, budget = false, {n = 0}
  local function visit(node)
    if type(node) ~= "table" then return end
    budget.n = budget.n + 1
    if budget.n >= 256 then
      budget.n = 0
      keepAlive()
    end
    if normalizedId(node["DeviceId-"]) == deviceId then
      for _, key in ipairs({"CommandName", "IRCommandName"}) do
        if type(node[key]) == "string" then
          local name = renames[string.lower(node[key])]
          if name and node[key] ~= name then
            changed = true
            if apply ~= false then node[key] = name end
          end
        end
      end
    end
    for _, item in pairs(node) do visit(item) end
  end
  visit(value)
  return changed
end

function HA_FAMILY.plugins.renameScreen(map, renames, apply)
  local changed = false
  local hidden = type(map.MelodiousDeviceHiddenRows) == "table" and map.MelodiousDeviceHiddenRows or nil
  if hidden then
    local updated = {}
    for name, value in pairs(hidden) do
      local final = type(name) == "string" and renames[string.lower(name)] or nil
      updated[final or name] = value
      if final and final ~= name then changed = true end
    end
    if changed and apply ~= false then map.MelodiousDeviceHiddenRows = updated end
  end
  local overrides = type(map.MelodiousDeviceKeyOverrides) == "table" and map.MelodiousDeviceKeyOverrides or nil
  for key, value in pairs(overrides or {}) do
    if type(value) == "string" then
      local final = renames[string.lower(value)]
      if final and final ~= value then
        changed = true
        if apply ~= false then overrides[key] = final end
      end
    end
  end
  return changed
end

-- Check one device of the set; command references resolve to the spelling
-- the device itself uses. v1 devices carry {entity}; v2 devices carry
-- {key, entities = {{alias, entity}}} and command values <alias>:<action>.
local HA_DEFAULT_V2_MODEL = "Home Assistant device"

local function haAlias(value)
  if type(value) ~= "string" or value == "" or #value > 64 or
      string.find(value, ":") or not string.match(value, "^[a-z0-9_.]+$") then
    return nil
  end
  return value
end

-- A network TV's input slot command: InputHdmi1-4, then Input5-Input32, in
-- that spelling. nil for anything else.
local function androidTvSlotCommand(name)
  if type(name) ~= "string" then
    return nil
  end
  local hdmi = string.match(string.lower(name), "^inputhdmi([1-4])$")
  if hdmi then
    return "InputHdmi" .. hdmi
  end
  local n = tonumber(string.match(string.lower(name), "^input(%d%d?)$"))
  if n and n >= 5 and n <= MAX_INPUTS then
    return "Input" .. n
  end
  return nil
end

-- A network TV's inputs from a request: nil when it lists none (keep the TV's
-- current inputs), else names, order and one slot command each.
local function androidTvInputsFrom(raw, label)
  if raw == nil or raw == json.null then
    return nil
  end
  local list = haList(raw)
  if not list or #list > MAX_INPUTS then
    return nil, label .. ": inputs must list at most " .. MAX_INPUTS .. " inputs"
  end
  local inputs, names, slots = {}, {}, {}
  for i, input in ipairs(list) do
    local name = type(input) == "table" and haLabel(input.name, 64)
    if not name then
      return nil, label .. ": input names must be 1-64 characters without quotes or backslashes"
    end
    if names[string.lower(name)] then
      return nil, label .. ": input " .. name .. " is listed twice"
    end
    names[string.lower(name)] = true
    local command = androidTvSlotCommand(input.command)
    if not command then
      return nil, label .. ": input " .. name .. " needs an input slot command (InputHdmi1-4, Input5-Input" .. MAX_INPUTS .. ")"
    end
    if slots[command] then
      return nil, label .. ": two inputs use " .. command
    end
    slots[command] = true
    inputs[i] = {name = name, command = command}
  end
  return inputs
end

local function webosInputsFrom(raw, label)
  if raw == nil or raw == json.null then
    return nil
  end
  local list = haList(raw)
  if not list or #list > MAX_INPUTS then
    return nil, label .. ": inputs must list at most " .. MAX_INPUTS .. " inputs"
  end
  local inputs, names, cmds = {}, {}, {}
  for i, input in ipairs(list) do
    local name = type(input) == "table" and haLabel(input.name, 64)
    if not name then
      return nil, label .. ": input names must be 1-64 characters without quotes or backslashes"
    end
    if names[string.lower(name)] then
      return nil, label .. ": input " .. name .. " is listed twice"
    end
    names[string.lower(name)] = true
    local command = webosInputCommand(input.command)
    if not command then
      return nil, label .. ": input " .. name .. " needs a webOS HDMI command (Input HDMI 1-16)"
    end
    if cmds[command] then
      return nil, label .. ": two inputs use " .. command
    end
    cmds[command] = true
    inputs[i] = {name = name, command = command}
  end
  return inputs
end

local function webosAppsFrom(raw, label)
  if raw == nil or raw == json.null then
    return nil
  end
  local list = haList(raw)
  if not list or #list > 48 then
    return nil, label .. ": apps must list at most 48 apps"
  end
  local apps, seen = {}, {}
  for i, item in ipairs(list) do
    if type(item) ~= "table" then
      return nil, label .. ": app " .. i .. " must be an object"
    end
    local name = haLabel(item.name, 48)
    if not name or not string.match(name, "^App [%w][%w _%.%+%-]*$") then
      return nil, label .. ": app " .. i .. " needs a name like 'App Netflix'"
    end
    if seen[string.lower(name)] then
      return nil, label .. ": app " .. name .. " is listed twice"
    end
    seen[string.lower(name)] = true
    local value = name
    if item.id ~= nil and item.id ~= json.null and item.id ~= "" then
      local aid = haValue(item.id, 90)
      if not aid then
        return nil, label .. ": app " .. name .. " has an invalid app id"
      end
      value = "app:" .. aid
    end
    apps[i] = {name = name, value = value}
  end
  return apps
end

-- A Roku's installed apps: {name = "App Netflix", id = "12"} from the worker's
-- app list; the command value the engine sends is "app:12". Returns nil (keep
-- the device's current app commands) when the request omits apps.
function HA_FAMILY.rokuAppsFrom(raw, label)
  if raw == nil or raw == json.null then
    return nil
  end
  local list = haList(raw)
  if not list or #list > 96 then
    return nil, label .. ": apps must list at most 96 apps"
  end
  local apps, seen = {}, {}
  for i, item in ipairs(list) do
    if type(item) ~= "table" then
      return nil, label .. ": app " .. i .. " must be an object"
    end
    local name = haLabel(item.name, 48)
    if not name or not string.match(name, "^App [%w][%w _%.%+%-]*$") then
      return nil, label .. ": app " .. i .. " needs a name like 'App Netflix'"
    end
    if seen[string.lower(name)] then
      return nil, label .. ": app " .. name .. " is listed twice"
    end
    seen[string.lower(name)] = true
    local aid = haValue(item.id, 90)
    if not aid or not string.match(aid, "^[%w_-]+$") then
      return nil, label .. ": app " .. name .. " has an invalid app id"
    end
    apps[i] = {name = name, value = "app:" .. aid}
  end
  return apps
end

-- Denon receiver input codes the worker reports -> fixed command names.
HA_FAMILY.denonInputCommands = {
  HDMI1 = "InputHdmi1", HDMI2 = "InputHdmi2", HDMI3 = "InputHdmi3", HDMI4 = "InputHdmi4",
  HDMI5 = "InputHdmi5", HDMI6 = "InputHdmi6", HDMI7 = "InputHdmi7",
  ["SAT/CBL"] = "InputSatCbl", DVD = "InputDvd", BD = "InputBd", GAME = "InputGame",
  MPLAY = "InputMplay", TV = "InputTv", TUNER = "InputTuner", NET = "InputNet",
  ["USB/IPOD"] = "InputUsb", BT = "InputBt", CD = "InputCd", AUX1 = "InputAux1",
  PHONO = "InputPhono"
}

-- A receiver's present, renamed inputs: {code = "HDMI1", name = "Apple TV"}
-- from the worker's list. Returns nil (keep current labels) when omitted.
function HA_FAMILY.denonInputsFrom(raw, label)
  if raw == nil or raw == json.null then
    return nil
  end
  local list = haList(raw)
  if not list or #list > 24 then
    return nil, label .. ": inputs must list at most 24 inputs"
  end
  local inputs, seen = {}, {}
  for i, item in ipairs(list) do
    if type(item) ~= "table" then
      return nil, label .. ": input " .. i .. " must be an object"
    end
    local code = type(item.code) == "string" and string.upper(item.code) or nil
    if not code or not HA_FAMILY.denonInputCommands[code] then
      return nil, label .. ": input " .. i .. " has an unknown input code"
    end
    if seen[code] then
      return nil, label .. ": input " .. code .. " is listed twice"
    end
    seen[code] = true
    inputs[i] = {code = code, name = haLabel(item.name, 48) or code}
  end
  return inputs
end

-- A HEOS player's favourites: {name = "Favourite Radio Paradise", mid = "..."}
-- from the worker's list. Returns nil (keep current favourites) when omitted.
function HA_FAMILY.denonFavsFrom(raw, label)
  if raw == nil or raw == json.null then
    return nil
  end
  local list = haList(raw)
  if not list or #list > 24 then
    return nil, label .. ": favourites must list at most 24 favourites"
  end
  local favs, seen = {}, {}
  for i, item in ipairs(list) do
    if type(item) ~= "table" then
      return nil, label .. ": favourite " .. i .. " must be an object"
    end
    local name = haLabel(item.name, 48)
    if not name or not string.match(name, "^Favourite [%w][%w _%.%+%-]*$") then
      return nil, label .. ": favourite " .. i .. " needs a name like 'Favourite Radio Paradise'"
    end
    if seen[string.lower(name)] then
      return nil, label .. ": favourite " .. name .. " is listed twice"
    end
    seen[string.lower(name)] = true
    local mid = haValue(item.mid, 90)
    if not mid or not string.match(mid, "^[%w_%.%+%-]+$") then
      return nil, label .. ": favourite " .. name .. " has an invalid id"
    end
    favs[i] = {name = name, value = "fav:" .. mid}
  end
  return favs
end

-- Apply a receiver's renamed inputs: rename the matching fixed commands to
-- "Input <name>" (the worker still receives the manifest command id), and
-- limit the engine input list to the inputs the receiver reports. A
-- re-commit that omits inputs keeps the labels the device already has.
function HA_FAMILY.denonResolveInputs(spec, old)
  local byCommand, reported = {}, {}
  if spec.denonInputs then
    for _, input in ipairs(spec.denonInputs) do
      local commandName = HA_FAMILY.denonInputCommands[input.code]
      byCommand[commandName] = {fixedName = commandName, commandLabel = "Input " .. input.name, inputLabel = input.name}
      reported[commandName] = true
    end
  elseif old then
    local byValue = {}
    for _, commandName in ipairs(HA_FAMILY.denonavr.commandNames) do
      byValue[string.lower(commandName)] = commandName
    end
    for _, command in ipairs(type(old.Commands) == "table" and old.Commands or {}) do
      if type(command) == "table" and type(command.Name) == "string" then
        local value
        for _, param in ipairs(type(command.Parameters) == "table" and command.Parameters or {}) do
          if param.Key == "{c}" and type(param.Value) == "string" then
            value = param.Value
            break
          end
        end
        local commandName = byValue[string.lower(value or "")]
        if commandName and string.sub(command.Name, 1, 6) == "Input " then
          byCommand[commandName] = {
            fixedName = commandName, commandLabel = command.Name,
            inputLabel = string.sub(command.Name, 7)
          }
          reported[commandName] = true
        end
      end
    end
  end
  for _, command in ipairs(spec.commands) do
    local rename = byCommand[command.name]
    if rename then
      command.name = rename.commandLabel
      command.value = string.lower(rename.fixedName)
    end
  end
  if spec.denonInputs then
    local inputs = {}
    for _, input in ipairs(spec.inputs) do
      if reported[input.command] and byCommand[input.command] then
        inputs[#inputs + 1] = {name = byCommand[input.command].inputLabel, command = byCommand[input.command].commandLabel}
      end
    end
    if #inputs > 0 then
      spec.inputs = inputs
    end
  elseif old then
    for _, input in ipairs(spec.inputs) do
      local rename = byCommand[input.command]
      if rename then
        input.name = rename.inputLabel
        input.command = rename.commandLabel
      end
    end
  end
end

-- Keep a HEOS player's existing favourite commands when a re-commit omits
-- favourites, and add one command per listed favourite.
function HA_FAMILY.denonResolveFavourites(spec, old)
  if spec.denonFavs == nil and old then
    spec.denonFavs = {}
    for _, command in ipairs(type(old.Commands) == "table" and old.Commands or {}) do
      if type(command) == "table" and type(command.Name) == "string" and
          string.sub(command.Name, 1, 10) == "Favourite " then
        local val = command.Name
        for _, param in ipairs(type(command.Parameters) == "table" and command.Parameters or {}) do
          if type(param) == "table" and param.Key == "{c}" and type(param.Value) == "string" and param.Value ~= "" then
            val = param.Value
            break
          end
        end
        spec.denonFavs[#spec.denonFavs + 1] = {name = command.Name, value = val}
      end
    end
  end
  local have = {}
  for _, command in ipairs(spec.commands) do
    have[string.lower(command.name)] = true
  end
  for _, fav in ipairs(spec.denonFavs or {}) do
    if not have[string.lower(fav.name)] and #spec.commands < HA_MAX_COMMANDS then
      spec.commands[#spec.commands + 1] = {name = fav.name, value = fav.value}
      have[string.lower(fav.name)] = true
    end
  end
end


-- A speaker's Sonos Favourites: {name = "Favourite BBC Radio 2", id = "1"}
-- from the worker's list; the command value the engine sends is "fav:1".
-- Returns nil (keep the device's current Favourite commands) when the
-- request omits favourites.
function HA_FAMILY.sonosFavsFrom(raw, label)
  if raw == nil or raw == json.null then
    return nil
  end
  local list = haList(raw)
  if not list or #list > 48 then
    return nil, label .. ": favourites must list at most 48 favourites"
  end
  local favs, seen = {}, {}
  for i, item in ipairs(list) do
    if type(item) ~= "table" then
      return nil, label .. ": favourite " .. i .. " must be an object"
    end
    local name = haLabel(item.name, 48)
    if not name or not string.match(name, "^Favourite [%w][%w _%.%+%-]*$") then
      return nil, label .. ": favourite " .. i .. " needs a name like 'Favourite BBC Radio 2'"
    end
    if seen[string.lower(name)] then
      return nil, label .. ": favourite " .. name .. " is listed twice"
    end
    seen[string.lower(name)] = true
    local fid = haValue(item.id, 90)
    if not fid or not string.match(fid, "^[%w_-]+$") then
      return nil, label .. ": favourite " .. name .. " has an invalid favourite id"
    end
    favs[i] = {name = name, value = "fav:" .. fid}
  end
  return favs
end

local function haDeviceSpecFrom(raw, index, family)
  family = family or HA_FAMILY
  local label = "device " .. index
  if type(raw) ~= "table" then
    return nil, label .. " must be an object"
  end
  local isV2 = family.mergedDevices and (raw.key ~= nil or raw.entities ~= nil) or false
  local spec = {
    name = haLabel(raw.name, 64),
    model = (raw.model == nil or raw.model == json.null) and
      (isV2 and HA_DEFAULT_V2_MODEL or family.defaultModel) or
      haLabel(raw.model, 64),
    manufacturer = family.manufacturer or
      ((raw.manufacturer == nil or raw.manufacturer == json.null) and family.defaultManufacturer or
        haLabel(raw.manufacturer, 64)),
    commands = {},
    inputs = {}
  }
  if isV2 then
    spec.key = haValue(raw.key, 128)
    if not spec.key or not string.match(spec.key, "^[a-z0-9_]+%.[a-z0-9_]+$") then
      return nil, label .. " needs a key such as media_player.living_room"
    end
    label = spec.key
    local entities = haList(raw.entities)
    if not entities or #entities == 0 or #entities > 32 then
      return nil, label .. ": entities must list 1 to 32 objects"
    end
    spec.entities = {}
    spec.aliasToEntity = {}
    local seenAlias, seenEntity = {}, {}
    for i, item in ipairs(entities) do
      if type(item) ~= "table" then
        return nil, label .. ": entity " .. i .. " must be an object"
      end
      local alias = haAlias(item.alias)
      local entity = haValue(item.entity, 128)
      if not alias then
        return nil, label .. ": entity " .. i .. " needs an alias of letters, digits, . or _"
      end
      if not entity or not string.match(entity, "^[a-z0-9_]+%.[a-z0-9_]+$") then
        return nil, label .. ": entity " .. i .. " needs an entity ID such as light.kitchen"
      end
      if seenAlias[string.lower(alias)] then
        return nil, label .. ": alias " .. alias .. " is listed twice"
      end
      if seenEntity[entity] then
        return nil, label .. ": " .. entity .. " is listed twice"
      end
      seenAlias[string.lower(alias)] = true
      seenEntity[entity] = true
      spec.entities[i] = {alias = alias, entity = entity}
      spec.aliasToEntity[alias] = entity
    end
  else
    spec.key = nil
    spec.entity = haValue(raw.entity, 128)
    if not spec.entity or not string.match(spec.entity, family.idPattern) then
      return nil, label .. " needs " .. family.idHint
    end
    label = spec.entity
    spec.entities = {{alias = spec.entity, entity = spec.entity}}
    spec.aliasToEntity = {[spec.entity] = spec.entity}
  end
  if not spec.name then
    return nil, label .. ": name must be 1-64 characters without quotes or backslashes"
  end
  if not spec.model then
    return nil, label .. ": model must be 1-64 characters without quotes or backslashes"
  end
  if not spec.manufacturer then
    return nil, label .. ": manufacturer must be 1-64 characters without quotes or backslashes"
  end
  if family.commandNames then
    if family.wol then
      spec.mac = switch2MacFrom(raw.mac)
      if not spec.mac then
        return nil, label .. ": mac must be a valid 6-byte MAC address (e.g. AA:BB:CC:11:22:33)"
      end
    end
    if family.switch2 then
      spec.switch2Mac = switch2MacFrom(raw.switch2Mac)
      if not spec.switch2Mac then
        return nil, label .. ": switch2Mac must be a valid 6-byte Bluetooth MAC address (e.g. AA:BB:CC:11:22:33)"
      end
      spec.controllerMac = switch2MacFrom(raw.controllerMac)
      if not spec.controllerMac then
        return nil, label .. ": controllerMac must be a valid 6-byte Bluetooth MAC address (e.g. 12:34:56:78:9A:BC)"
      end
      if spec.switch2Mac == spec.controllerMac then
        return nil, label .. ": controllerMac must be a bonded controller's MAC, not the Switch 2's own MAC"
      end
      spec.pid = switch2PidFrom(raw.pid)
      if not spec.pid then
        return nil, label .. ": pid must be 2 hex bytes in wire order (e.g. 66 20, 67 20, or 69 20)"
      end
    end
    if family.webos then
      if raw.clientKey ~= nil or raw.client_key ~= nil or raw["client-key"] ~= nil then
        return nil, label .. ": client-key must never be stored in hub device config"
      end
      spec.host = webosHostFrom(raw.host)
      if not spec.host then
        return nil, label .. ": host must be a valid IPv4 address (e.g. 192.168.1.40)"
      end
      if raw.mac ~= nil and raw.mac ~= json.null and raw.mac ~= "" then
        spec.mac = switch2MacFrom(raw.mac)
        if not spec.mac then
          return nil, label .. ": mac must be a valid 6-byte MAC address (e.g. AA:BB:CC:11:22:33)"
        end
      else
        spec.mac = ""
      end
      if raw.paired ~= nil and raw.paired ~= json.null and type(raw.paired) ~= "boolean" then
        return nil, label .. ": paired must be true or false"
      end
      spec.paired = raw.paired == true
      local inputs, inputsError = webosInputsFrom(raw.inputs, label)
      if inputsError then
        return nil, inputsError
      end
      spec.inputs = inputs
      local apps, appsError = webosAppsFrom(raw.apps, label)
      if appsError then
        return nil, appsError
      end
      spec.apps = apps
      if raw.inputDelay ~= nil and raw.inputDelay ~= json.null then
        local delay = tonumber(raw.inputDelay)
        if not delay or delay < 0 or delay > 60000 or delay % 1 ~= 0 then
          return nil, label .. ": inputDelay must be 0-60000 ms"
        end
        spec.inputDelay = delay
      end
      if spec.mac ~= "" then
        spec.commands[#spec.commands + 1] = {name = "PowerOn", value = "PowerOn"}
        spec.power = {type = 1, on = "PowerOn", off = "PowerOff"}
      else
        spec.power = {type = 2, toggle = "PowerToggle"}
      end
      for _, name in ipairs(family.commandNames) do
        spec.commands[#spec.commands + 1] = {name = name, value = name}
      end
      return spec
    end
    -- A fixed command set: each command's value is its own name.
    for i, name in ipairs(family.commandNames) do
      spec.commands[i] = {name = name, value = name}
    end
    if family.power.mode == "none" then
      spec.power = {type = 0}
    else
      spec.power = {type = 1, on = family.power.on, off = family.power.off}
    end
    if family.slotInputs then
      local inputs, inputsError = androidTvInputsFrom(raw.inputs, label)
      if inputsError then
        return nil, inputsError
      end
      -- nil: keep the TV's current inputs; settled once the old device is known.
      spec.inputs = inputs
      if raw.inputDelay ~= nil and raw.inputDelay ~= json.null then
        local delay = tonumber(raw.inputDelay)
        if not delay or delay < 0 or delay > 60000 or delay % 1 ~= 0 then
          return nil, label .. ": inputDelay must be 0-60000 ms"
        end
        spec.inputDelay = delay
      end
    else
      for i, input in ipairs(family.inputs) do
        spec.inputs[i] = {name = input.name, command = input.command}
      end
    end
    if family.sonos then
      local favs, favsError = HA_FAMILY.sonosFavsFrom(raw.favourites or raw.favs, label)
      if favsError then
        return nil, favsError
      end
      spec.favs = favs
    elseif family.roku then
      local apps, appsError = HA_FAMILY.rokuAppsFrom(raw.apps, label)
      if appsError then
        return nil, appsError
      end
      spec.apps = apps
    elseif family == HA_FAMILY.denonavr then
      local inputs, inputsError = HA_FAMILY.denonInputsFrom(raw.inputs, label)
      if inputsError then
        return nil, inputsError
      end
      spec.denonInputs = inputs
    elseif family == HA_FAMILY.denonheos then
      local favs, favsError = HA_FAMILY.denonFavsFrom(raw.favourites, label)
      if favsError then
        return nil, favsError
      end
      spec.denonFavs = favs
    end
    return spec
  end
  local commands = haList(raw.commands)
  if not commands or #commands == 0 or #commands > HA_MAX_COMMANDS then
    return nil, label .. ": commands must list 1 to " .. HA_MAX_COMMANDS .. " commands"
  end
  if family.plugin and (not HA_FAMILY.plugins.id(spec.entity) or #commands > 64) then
    return nil, label .. ": invalid plugin device ID or command count"
  end
  if family.plugin then
    if not HA_FAMILY.plugins.id(raw.revision) or not HA_FAMILY.plugins.id(raw.typeId) or
        (raw.expectedRevision ~= nil and not HA_FAMILY.plugins.id(raw.expectedRevision)) then
      return nil, label .. ": invalid plugin settings revision or device type"
    end
    spec.revision, spec.expectedRevision, spec.typeId = raw.revision, raw.expectedRevision, raw.typeId
  end
  local byName, byId = {}, {}
  for i, command in ipairs(commands) do
    local name = type(command) == "table" and command.name
    if type(name) ~= "string" or #name > 48 or not string.match(name, "^[%w][%w _%.%+%-]*$") then
      return nil, label .. ": command " .. i ..
        " needs a name of letters, digits, spaces, . _ + or -"
    end
    if byName[string.lower(name)] then
      return nil, label .. ": command " .. name .. " is listed twice"
    end
    local value = haValue(command.value, 96)
    if not value then
      return nil, label .. ": command " .. name ..
        " needs a value without quotes, backslashes, % or braces"
    end
    if family.plugin then
      if not HA_FAMILY.plugins.id(value) or byId[value] then
        return nil, label .. ": command IDs must be unique plugin tokens"
      end
      if command.mode ~= "once" and command.mode ~= "repeatStep" and
          not (command.mode == "phased" and command.fireFallback == true) then
        return nil, label .. ": the command must support fire on a remote"
      end
      byId[value] = true
    elseif isV2 then
      local alias = string.match(value, "^([^:]+):(.+)$")
      if not alias or not spec.aliasToEntity[alias] then
        return nil, label .. ": command " .. name ..
          " must start with a known alias"
      end
      local action = string.sub(value, #alias + 2)
      if action == "" then
        return nil, label .. ": command " .. name .. " needs an action after the alias"
      end
    end
    byName[string.lower(name)] = name
    spec.commands[i] = {name = name, value = value, mode = family.plugin and command.mode or nil,
      rowCommand = family.plugin and command.rowCommand == true or nil}
  end
  local function commandNamed(name)
    return type(name) == "string" and byName[string.lower(name)] or nil
  end
  local power = raw.power
  if family.plugin and type(power) == "table" and power.mode == "wakeOnly" then
    spec.power = {type = 1, on = commandNamed(power.on)}
    if not spec.power.on then return nil, label .. ": wakeOnly must name an on command" end
  elseif family.plugin and (type(power) ~= "table" or
      (power.mode ~= "none" and power.mode ~= "toggle" and power.mode ~= "discrete") or
      (power.mode == "toggle" and not commandNamed(power.toggle)) or
      (power.mode == "discrete" and (power.toggle ~= nil or not commandNamed(power.on) or not commandNamed(power.off)))) then
    return nil, label .. ": invalid plugin power mode"
  elseif power == nil or power == json.null or (family.plugin and power.mode == "none") then
    if family.plugin then
      spec.power = {type = 0}
    else
      -- A script, scene or button device is one action with no power of its
      -- own. Written as "no power" (type 0) the stock reader marks it
      -- ManualPower and its Power On step never sends, so the activity
      -- editor's "turns on last" run nothing (#552). Wire the one action as its
      -- Power On, like the wake-only Switch 2, so the activity runs it.
      local action = HA_FAMILY.oneAction.commandOf(spec, isV2)
      spec.power = action and {type = 1, on = action} or {type = 0}
    end
  elseif type(power) ~= "table" then
    return nil, label .. ": power must be an object"
  elseif power.toggle ~= nil and power.toggle ~= json.null then
    spec.power = {type = 2, toggle = commandNamed(power.toggle)}
    if not spec.power.toggle then
      return nil, label .. ": power.toggle must name one of its commands"
    end
  else
    spec.power = {type = 1, on = commandNamed(power.on), off = commandNamed(power.off)}
    if not spec.power.on or not spec.power.off or spec.power.on == spec.power.off then
      return nil, label .. ": power needs separate on and off commands from its list"
    end
  end
  local inputs = haList(raw.inputs)
  if not inputs or #inputs > MAX_INPUTS or (family.plugin and #inputs > 16) then
    return nil, label .. ": inputs must list at most " .. MAX_INPUTS .. " inputs"
  end
  local seen = {}
  for i, input in ipairs(inputs) do
    local name = type(input) == "table" and haLabel(input.name, 64)
    if not name then
      return nil, label .. ": input names must be 1-64 characters without quotes or backslashes"
    end
    if seen[string.lower(name)] then
      return nil, label .. ": input " .. name .. " is listed twice"
    end
    seen[string.lower(name)] = true
    local command = commandNamed(input.command)
    if not command then
      return nil, label .. ": input " .. name .. " must name one of its commands"
    end
    spec.inputs[i] = {name = name, command = command}
  end
  return spec
end

local function haSetFrom(set, family)
  family = family or HA_FAMILY
  if type(set) ~= "table" then
    return nil, "the device set must be an object"
  end
  local devices = haList(set.devices)
  if not devices or #devices > HA_MAX_DEVICES then
    return nil, "devices must be a list of at most " .. HA_MAX_DEVICES .. " devices"
  end
  local out = {devices = {}, webhook = family.webhook or haWebhook(set.webhook)}
  if family.plugin and #devices ~= 1 then
    return nil, "a plugin settings change must describe one device"
  end
  if family == HA_FAMILY and set.automation ~= nil then
    local autoSet, autoErr = HA_FAMILY.automation.validate(set.automation, out.webhook)
    if not autoSet then
      return nil, autoErr
    end
    out.automation = autoSet
  end
  if (#devices > 0 or (out.automation and #out.automation.devices > 0)) and not out.webhook then
    return nil, "webhook must be a plain http:// URL the hub can reach"
  end
  local keys, entities, names = {}, {}, {}
  for i, raw in ipairs(devices) do
    local spec, specError = haDeviceSpecFrom(raw, i, family)
    if not spec then
      return nil, specError
    end
    local key = spec.key or spec.entity
    if keys[key] then
      return nil, key .. " is listed twice"
    end
    if names[string.lower(spec.name)] then
      return nil, "two devices are named " .. spec.name
    end
    keys[key] = true
    names[string.lower(spec.name)] = true
    for _, item in ipairs(spec.entities) do
      if entities[item.entity] then
        return nil, item.entity .. " is listed in two devices"
      end
      entities[item.entity] = key
    end
    out.devices[i] = spec
  end
  return out
end

local function haEntityOf(entry)
  local tokens = type(entry.Device.Tokens) == "table" and entry.Device.Tokens.Parameters
  for _, token in ipairs(type(tokens) == "table" and tokens or {}) do
    if type(token) == "table" and token.Key == "{d}" then
      return token.Value
    end
  end
  return nil
end

local function haIsV1Entry(entry, spec)
  local commands = type(entry) == "table" and type(entry.Commands) == "table" and entry.Commands
  if not commands or #commands == 0 then
    return false
  end
  for _, command in ipairs(commands) do
    local value
    local params = type(command) == "table" and command.Parameters
    for _, param in ipairs(type(params) == "table" and params or {}) do
      if type(param) == "table" and param.Key == "{c}" then
        value = param.Value
        break
      end
    end
    local alias = type(value) == "string" and string.match(value, "^([^:]+):.+$")
    if not alias or (not (spec.aliasToEntity and spec.aliasToEntity[alias]) and
        not string.match(alias, "^[a-z0-9_]+%.[a-z0-9_]+$")) then
      return true
    end
  end
  return false
end

local function copyValue(value, budget)
  if type(value) ~= "table" or value == json.null then
    return value
  end
  if budget then
    budget.n = budget.n + 1
    if budget.n >= 256 then
      budget.n = 0
      keepAlive()
    end
  end
  local out = {}
  for key, item in pairs(value) do
    out[key] = copyValue(item, budget)
  end
  return out
end

local function maxId(value, found)
  if type(value) ~= "table" then
    return found
  end
  for key, item in pairs(value) do
    if key == "Id-" and type(item) == "number" and item > found then
      found = item
    else
      found = maxId(item, found)
    end
  end
  return found
end

-- Every device and command each activity, map and function list names, so
-- a device or command that is still in use is never dropped. A device's
-- own Touch screen is rebuilt with it, so it doesn't count.
local function haReferences(family)
  local refs = {}
  for _, name in ipairs(HA_REFERENCE_RESOURCES) do
    local snapshot, readError = resourceSnapshot(name)
    if not snapshot then
      return nil, readError
    end
    local function visit(value, screenOf)
      if type(value) ~= "table" then
        return
      end
      if deviceScreens.isTouchScreenId(value.ButtonMapIdentifier) and deviceScreens.isLocalTouchScreen(value) then
        screenOf = string.sub(value.ButtonMapIdentifier, #deviceScreens.TOUCH_SCREEN_PREFIX + 1)
      end
      local id = normalizedId(value["DeviceId-"])
      if id and id ~= screenOf then
        local ref = refs[id] or {resources = {}, commands = {}}
        refs[id] = ref
        ref.resources[name] = true
        if type(value.CommandName) == "string" then
          ref.commands[string.lower(value.CommandName)] = true
        end
        if family and family.plugin and type(value.IRCommandName) == "string" then
          ref.commands[string.lower(value.IRCommandName)] = true
        end
      end
      for _, item in pairs(value) do
        visit(item, screenOf)
      end
    end
    visit(snapshot.resource)
  end
  return refs
end

local function haDeviceTable(spec, deviceId, now, family)
  family = family or HA_FAMILY
  return {
    DongleIndex = 0, InterDeviceDelay = 0, HoldInterKeyDelay = 0, DeviceType = family.deviceType,
    RegisterSection = json.null, ContentProfileKey = tonumber(deviceId), DeviceOrder = 0,
    DeviceProfileUri = "", SetupState = 1, DeviceSearchType = -1,
    ["GlobalDeviceVersionId-"] = 0, DeviceTypeDisplayName = family.typeName,
    FriendlyName = json.null, PressMinRepeats = 0, PrivateAddType = 1,
    RegionalCharset = json.null, BTAddress = json.null, DongleRFID = 0,
    ["GlobalLanguageVersionId-"] = 0, ParentDeviceId = json.null, DecodedEdid = json.null,
    DefaultPressMinRepeats = 0, ParentDeviceModel = "", RenewSection = json.null,
    IsMultiCode = false, GroupName = json.null, DefaultInterDeviceDelay = 0,
    ["ParentDevice-"] = 0, DeviceAddedDate = now, AppLaunchConfigs = json.null,
    PictureId = json.null, IsKeyboardAssociated = false, IsScartCableSupported = false,
    Icon = family.icon, ["Id-"] = tonumber(deviceId), IsInterKeyDelayOptimized = false,
    SuggestedDisplay = "DEFAULT", ControlPort = 7, EncodedEdid = json.null,
    InterKeyDelay = 0, DeviceClassification = 0, DeviceCapabilitiesWithPriority = {},
    CopiedDeviceSource = -1, State = 1, HoldInterDeviceDelay = 0, ActivityIds = json.null,
    Characterization = 0, HoldMinRepeats = -1, DefaultInterKeyDelay = 0
  }
end

-- A network TV's inputs once the old device is known: the request's, or the
-- device's current ones (input commands it still has), or HDMI 1-4 for a new
-- TV; then every slot command an input uses joins the command list.
local function androidTvResolveInputs(spec, family, old)
  local feature = old and featureOf(old, "InputFeature")
  if spec.inputs == nil then
    spec.inputs = {}
    if old then
      local base = {}
      for _, command in ipairs(spec.commands) do
        base[string.lower(command.name)] = command.name
      end
      local current = {}
      for _, input in ipairs(feature and type(feature.Inputs) == "table" and feature.Inputs or {}) do
        local action = type(input) == "table" and type(input.Actions) == "table" and input.Actions[1]
        local name = action and action.IRCommandName
        local command = androidTvSlotCommand(name) or (type(name) == "string" and base[string.lower(name)])
        if type(input.InputName) == "string" and command then
          current[#current + 1] = {name = input.InputName, command = command, order = tonumber(input.InputOrder) or 0}
        end
      end
      table.sort(current, function(a, b) return a.order < b.order end)
      for i, input in ipairs(current) do
        spec.inputs[i] = {name = input.name, command = input.command}
      end
    else
      for i, input in ipairs(family.inputs) do
        spec.inputs[i] = {name = input.name, command = input.command}
      end
    end
  end
  if spec.inputDelay == nil and feature then
    spec.inputDelay = tonumber(feature.InputDelay)
  end
  local have = {}
  for _, command in ipairs(spec.commands) do
    have[string.lower(command.name)] = true
  end
  for _, input in ipairs(spec.inputs) do
    if not have[string.lower(input.command)] then
      spec.commands[#spec.commands + 1] = {name = input.command, value = input.command}
      have[string.lower(input.command)] = true
    end
  end
end

-- Resolve a webOS TV's inputs and apps once the old device is known: keep
-- existing inputs/apps when omitted from the request so edits never drop
-- commands an activity uses.
local function webosResolveInputsAndApps(spec, family, old)
  local feature = old and featureOf(old, "InputFeature")
  if spec.inputs == nil then
    spec.inputs = {}
    if old then
      local current = {}
      for _, input in ipairs(feature and type(feature.Inputs) == "table" and feature.Inputs or {}) do
        local action = type(input) == "table" and type(input.Actions) == "table" and input.Actions[1]
        local command = webosInputCommand(action and action.IRCommandName)
        if type(input.InputName) == "string" and command then
          current[#current + 1] = {name = input.InputName, command = command, order = tonumber(input.InputOrder) or 0}
        end
      end
      table.sort(current, function(a, b) return a.order < b.order end)
      for i, input in ipairs(current) do
        spec.inputs[i] = {name = input.name, command = input.command}
      end
    else
      for i, input in ipairs(family.inputs) do
        spec.inputs[i] = {name = input.name, command = input.command}
      end
    end
  end
  if spec.inputDelay == nil and feature then
    spec.inputDelay = tonumber(feature.InputDelay)
  end
  if spec.apps == nil and old then
    spec.apps = {}
    for _, command in ipairs(type(old.Commands) == "table" and old.Commands or {}) do
      if type(command) == "table" and type(command.Name) == "string" and string.sub(command.Name, 1, 4) == "App " then
        local val = command.Name
        for _, p in ipairs(type(command.Parameters) == "table" and command.Parameters or {}) do
          if type(p) == "table" and p.Key == "{c}" and type(p.Value) == "string" and p.Value ~= "" then
            val = p.Value
            break
          end
        end
        spec.apps[#spec.apps + 1] = {name = command.Name, value = val}
      end
    end
  end
  local have = {}
  for _, command in ipairs(spec.commands) do
    have[string.lower(command.name)] = true
  end
  for _, input in ipairs(spec.inputs) do
    if not have[string.lower(input.command)] then
      spec.commands[#spec.commands + 1] = {name = input.command, value = input.command}
      have[string.lower(input.command)] = true
    end
  end
  for _, app in ipairs(spec.apps or {}) do
    if not have[string.lower(app.name)] and #spec.commands < HA_MAX_COMMANDS then
      spec.commands[#spec.commands + 1] = {name = app.name, value = app.value}
      have[string.lower(app.name)] = true
    end
  end
end

-- Build one device entry from its spec, keeping the IDs, dates and timing
-- an earlier commit or the device settings editor left on it.
local function haDeviceEntry(spec, old, deviceId, protocolId, nextId, now, family)
  family = family or HA_FAMILY
  local entry = old or {Device = haDeviceTable(spec, deviceId, now, family), DeviceFeatures = {}}
  local device = entry.Device
  device.Name = spec.name
  device.Model = spec.model
  device.Manufacturer = spec.manufacturer
  device.ParentDeviceManufacturer = spec.manufacturer
  device.Transport = 64
  if family.plugin then
    device.Tokens = {Parameters = {
      {Key = "{d}", Value = spec.entity},
      {Key = "{pluginRevision}", Value = spec.revision},
      {Key = "{pluginType}", Value = spec.typeId}
    }}
  elseif family.wol then
    device.Tokens = {
      Parameters = {
        {Key = "{d}", Value = spec.key or spec.entity},
        {Key = "{mac}", Value = spec.mac}
      }
    }
  elseif family.switch2 then
    device.Tokens = {
      Parameters = {
        {Key = "{d}", Value = spec.key or spec.entity},
        {Key = "{s2mac}", Value = spec.switch2Mac},
        {Key = "{cmac}", Value = spec.controllerMac},
        {Key = "{pid}", Value = spec.pid}
      }
    }
  elseif family.webos then
    device.Tokens = {
      Parameters = {
        {Key = "{d}", Value = spec.key or spec.entity},
        {Key = "{host}", Value = spec.host},
        {Key = "{mac}", Value = spec.mac or ""},
        {Key = "{keySlot}", Value = spec.paired and "set" or "unset"}
      }
    }
  else
    device.Tokens = {Parameters = {{Key = "{d}", Value = spec.key or spec.entity}}}
  end
  device.AutoDetectedDevice = {Id = family.tag .. deviceId}
  local previous, previousByValue = {}, {}
  for _, command in ipairs(type(entry.Commands) == "table" and entry.Commands or {}) do
    if type(command) == "table" and type(command.Name) == "string" then
      previous[string.lower(command.Name)] = command
      if family.plugin then
        for _, param in ipairs(type(command.Parameters) == "table" and command.Parameters or {}) do
          if param.Key == "{c}" then previousByValue[param.Value] = command end
        end
      end
    end
  end
  entry.Commands = {}
  for i, command in ipairs(spec.commands) do
    local before = previous[string.lower(command.name)]
    if family.plugin then before = previousByValue[command.value] or before end
    before = before or {}
    entry.Commands[i] = {
      -- Raw must be present: the engine string.subs Raw unless it is null.
      Raw = json.null,
      ["Id-"] = before["Id-"] or nextId(),
      KeyCode = "",
      DateTaught = before.DateTaught or now,
      FunctionId = json.null,
      Parameters = {{Key = "{c}", Value = command.value}},
      Name = command.name,
      FunctionGroupId = 0,
      TransportType = 64,
      ProtocolId = protocolId,
      CommandTypeId = "",
      IsLearned = false
    }
    if family.plugin then
      entry.Commands[i].Parameters[2] = {Key = "{pluginMode}", Value = command.mode}
    end
  end
  if type(entry.DeviceFeatures) ~= "table" then
    entry.DeviceFeatures = {}
  end
  local power = powerFeatureOf(entry)
  power.PowerTypeId = spec.power.type
  power.PowerOnActions = pressActions(spec.power.on)
  power.PowerOffActions = pressActions(spec.power.off)
  power.PowerToggleActions = pressActions(spec.power.toggle)
  if not old then
    power.PowerOnDelay = 0
    power.DefaultPowerOnDelay = 0
    power.IsPowerAlwaysOn = false
    power.IsPoweredOnBetweenActivities = false
  end
  local inputFeature = featureOf(entry, "InputFeature")
  applyInputs(entry, power, {
    type = #spec.inputs > 0 and "discrete" or "none",
    delay = spec.inputDelay or inputFeature and tonumber(inputFeature.InputDelay) or 0,
    list = spec.inputs
  })
  return entry
end

local function haProtocol(protocolId, webhook, family)
  family = family or HA_FAMILY
  return {
    Attributes = {}, IsPadded = false, IsFullSequence = false, Rating = json.null,
    NumberOfLinkedLanguage = 0, Status = json.null, IsPublic = false, HoldDelay = json.null,
    PressMinimumRepeats = 0, SendingType = 0, Name = family.protocolName,
    ControlSection = {
      Url = webhook,
      Method = "POST",
      -- The engine JSON-decodes Header after filling placeholders.
      Header = '{"Content-Type":"application/json"}',
      Body = family.protocolBody or '{"device":"{d}","command":"{c}"}',
      Timeout = family.protocolTimeout or "2"
    },
    Flags = {},
    -- Loaded as an IR protocol: the engine divides by the carrier and walks
    -- both segment lists, so none of them may be missing.
    __type = "IrProtocol", CarrierFrequency = 38000, ["Id-"] = protocolId,
    KeyCode = json.null, HoldMinimumRepeats = json.null, RelatedProtocols = {},
    IRSegments = {}, CodeSegments = {}
  }
end

-- Make the hub's Home Assistant (or Android TV) devices match the requested
-- set: add, update and remove the devices this writer owns for that family,
-- and keep one protocol that points at the webhook. Other devices, including
-- the other family's, are never touched.
local function commitHaDevices(request, family)
  family = family or HA_FAMILY
  if not blockerActive() then
    return {
      ok = false,
      localOnly = true,
      error = configReady.blockerOff
    }
  end
  local set, setError = haSetFrom(request.set, family)
  if not set then
    return {ok = false, localOnly = true, error = setError}
  end
  if family == HA_FAMILY and #set.devices > 0 then
    log.notice("codexactivity: Home Assistant webhook target is " ..
      HA_FAMILY.callLog.origin(set.webhook) .. " (hub commands for Home Assistant devices post there)")
  end
  if resources.isAnySyncInProgress() then
    return {
      ok = false,
      localOnly = true,
      error = "a Harmony sync is in progress; try again when it finishes"
    }
  end
  local oldDevices, deviceReadError = resourceSnapshot("DeviceList")
  local oldText = readFile(DEVICE_LIST_FILE)
  local oldProtocols, protocolReadError = resourceSnapshot("ProtocolList")
  if not oldDevices or not oldText or not oldProtocols then
    return {
      ok = false,
      localOnly = true,
      error = deviceReadError or protocolReadError or "could not read the local DeviceList"
    }
  end
  local copied, deviceList = pcall(json.decode, oldText)
  keepAlive()
  if not copied or type(deviceList) ~= "table" or
      type(deviceList.DevicesWithFeatures) ~= "table" or
      type(oldProtocols.resource.Protocols) ~= "table" then
    return {ok = false, localOnly = true, error = "could not copy the local DeviceList"}
  end
  local refs, refError = haReferences(family)
  keepAlive()
  if not refs then
    return {ok = false, localOnly = true, error = refError}
  end
  local oldMaps, mapReadError = resourceSnapshot("MapList")
  local activities, activityReadError = resourceSnapshot("ActivityList")
  local functions, functionReadError = resourceSnapshot("FunctionList")
  if not oldMaps or not activities or not functions or
      type(oldMaps.resource.ButtonMaps) ~= "table" then
    return {
      ok = false,
      localOnly = true,
      error = mapReadError or activityReadError or functionReadError or
        "MapList.ButtonMaps must be an array"
    }
  end

  local owned, ownedByEntity, ownedOrder, kept, otherNames = {}, {}, {}, {}, {}
  for _, entry in ipairs(deviceList.DevicesWithFeatures) do
    local device = type(entry) == "table" and entry.Device or {}
    local entity = isHaDevice(entry, family) and haEntityOf(entry) or nil
    if entity then
      if family.plugin and entity ~= set.devices[1].entity and type(device.Name) == "string" then
        otherNames[string.lower(device.Name)] = true
      end
      if not ownedByEntity[entity] then
        ownedOrder[#ownedOrder + 1] = entity
      end
      owned[entity] = entry
      ownedByEntity[entity] = entry
    else
      kept[#kept + 1] = entry
      if type(device.Name) == "string" then
        otherNames[string.lower(device.Name)] = true
      end
    end
  end
  local counter = math.max(
    maxId(deviceList, 0), maxId(oldProtocols.resource, 0), HA_MIN_ID
  )
  local function nextId()
    counter = counter + 1
    return counter
  end
  local protocolList = {}
  for key, value in pairs(oldProtocols.resource) do
    protocolList[key] = value
  end
  protocolList.Protocols = {}
  -- The family's protocol keeps its place, so a commit for one family never
  -- reorders (and so never re-saves) a list that holds another's too.
  local protocolId, protocolSlot, oldProtocol
  for _, protocol in ipairs(oldProtocols.resource.Protocols) do
    if isHaProtocol(protocol, family) then
      if not protocolId then
        protocolId = protocol["Id-"]
        oldProtocol = protocol
        protocolSlot = #protocolList.Protocols + 1
        protocolList.Protocols[protocolSlot] = false
      end
    else
      protocolList.Protocols[#protocolList.Protocols + 1] = protocol
    end
  end
  if #set.devices > 0 then
    protocolId = protocolId or nextId()
    protocolSlot = protocolSlot or #protocolList.Protocols + 1
    protocolList.Protocols[protocolSlot] = haProtocol(protocolId, set.webhook, family)
  end

  local now = "/Date(" .. tostring(os.time() or 0) .. "000+0000)/"
  local result = {added = {}, updated = {}, removed = {}, unchanged = {}, retained = {}, devices = {}}
  local wanted, screens, gone = {}, {}, {}
  local referenceChanged, referenceBefore = {}, {}
  for _, spec in ipairs(set.devices) do
    if otherNames[string.lower(spec.name)] then
      return {
        ok = false,
        localOnly = true,
        error = "another device is already named " .. spec.name
      }
    end
    local key = spec.key or spec.entity
    -- Exact key match first; otherwise the first old device whose {d}
    -- equals an entity of the spec (v1 migration, in spec order).
    local old = owned[key]
    if family.plugin and (HA_FAMILY.plugins.token(old, "{pluginRevision}") ~= spec.expectedRevision or
        (old and HA_FAMILY.plugins.token(old, "{pluginType}") ~= spec.typeId)) then
      return {ok = false, localOnly = true, error = "plugin settings changed; reload and try again"}
    end
    local migratedFrom
    if old and spec.key and haIsV1Entry(old, spec) then
      migratedFrom = haEntityOf(old)
    elseif not old then
      for _, item in ipairs(spec.entities) do
        if ownedByEntity[item.entity] and ownedByEntity[item.entity] ~= true then
          old = ownedByEntity[item.entity]
          migratedFrom = item.entity
          break
        end
      end
    end
    local absorbedOwns = {}
    if old then
      for entity, entry in pairs(ownedByEntity) do
        if entry ~= old and entry ~= true then
          for _, item in ipairs(spec.entities) do
            if item.entity == entity then
              absorbedOwns[#absorbedOwns + 1] = {entity = entity, entry = entry}
              break
            end
          end
        end
      end
    end
    local deviceId
    if old and family.plugin then
      deviceId = normalizedId(old.Device["Id-"])
      local ref = refs[deviceId]
      local renames, renameError = HA_FAMILY.plugins.keepCommandLabels(spec, old, ref)
      if not renames then return {ok = false, localOnly = true, error = renameError} end
      if next(renames) then
        for _, name in ipairs({"ActivityList", "FunctionList"}) do
          local snapshot = name == "ActivityList" and activities or functions
          if HA_FAMILY.plugins.renameReferences(snapshot.resource, deviceId, renames, false) then
            referenceBefore[name] = copyValue(snapshot.resource)
            referenceChanged[name] = HA_FAMILY.plugins.renameReferences(
              snapshot.resource, deviceId, renames, true)
          end
        end
        local screen = deviceScreens.touchScreenOf(oldMaps.resource.ButtonMaps, deviceId)
        local mapChanged = HA_FAMILY.plugins.renameReferences(oldMaps.resource, deviceId, renames, false)
        local screenChanged = screen and HA_FAMILY.plugins.renameScreen(screen, renames, false) or false
        if mapChanged or screenChanged then
          referenceBefore.MapList = copyValue(oldMaps.resource)
          referenceChanged.MapList = HA_FAMILY.plugins.renameReferences(
            oldMaps.resource, deviceId, renames, true)
          if screen and HA_FAMILY.plugins.renameScreen(screen, renames, true) then
            referenceChanged.MapList = true
          end
        end
        if ref and ref.commands then
          local updated = {}
          for name in pairs(ref.commands) do updated[string.lower(renames[name] or name)] = true end
          ref.commands = updated
        end
      end
    end
    if family.slotInputs then
      androidTvResolveInputs(spec, family, old)
    elseif family.webos then
      webosResolveInputsAndApps(spec, family, old)
    elseif family.sonos then
      HA_FAMILY.sonosResolveFavs(spec, old)
    elseif old and family.plugin and not HA_FAMILY.plugins.keepCommandLabels(spec, old) then
      return {ok = false, localOnly = true, error = "an existing command label belongs to another plugin command"}
    elseif family.roku then
      HA_FAMILY.rokuResolveApps(spec, old)
    elseif family == HA_FAMILY.denonavr then
      HA_FAMILY.denonResolveInputs(spec, old)
    elseif family == HA_FAMILY.denonheos then
      HA_FAMILY.denonResolveFavourites(spec, old)
    end
    if old then
      -- {d} may differ from the spec key after migration; the entry
      -- writer updates it, so match the old device by key from here on.
      deviceId = deviceId or normalizedId(old.Device["Id-"])
      local ref = refs[deviceId]
      local oldByLower, oldByValue
      if family.retainUsedCommands then
        oldByLower = {}
        oldByValue = {}
        for _, command in ipairs(type(old.Commands) == "table" and old.Commands or {}) do
          if type(command) == "table" and type(command.Name) == "string" then
            local value
            for _, param in ipairs(type(command.Parameters) == "table" and command.Parameters or {}) do
              if type(param) == "table" and param.Key == "{c}" and type(param.Value) == "string" then
                value = param.Value
                break
              end
            end
            local entry = {name = command.Name, value = value or command.Name}
            local lower = string.lower(command.Name)
            oldByLower[lower] = entry
            if not oldByValue[entry.value] or (ref and ref.commands and ref.commands[lower]) then
              oldByValue[entry.value] = entry
            end
          end
        end
        -- Reserve referenced name->value ownership before accepting incoming
        -- names so deleting one side of a collision can never redirect an
        -- existing button to a different script token.
        local reservedLower = {}
        for lower in pairs(ref and ref.commands or {}) do
          local keptOld = oldByLower[lower]
          if keptOld then
            reservedLower[lower] = keptOld
          end
        end
        local takenLower = {}
        for lower in pairs(reservedLower) do
          takenLower[lower] = true
        end
        local rewritten = {}
        for _, command in ipairs(spec.commands) do
          local desiredName = command.name
          local desiredLower = string.lower(desiredName)
          local res = reservedLower[desiredLower]
          if res and res.value ~= command.value then
            local prior = oldByValue[command.value]
            local priorLower = prior and string.lower(prior.name) or nil
            if prior and (not takenLower[priorLower] or
                (reservedLower[priorLower] and reservedLower[priorLower].value == command.value)) then
              desiredName = prior.name
            else
              local base = string.sub(desiredName:gsub(" %d+$", ""), 1, 44):gsub("%s+$", "")
              local n = 2
              while true do
                local cand = base .. " " .. tostring(n)
                local candLower = string.lower(cand)
                if not takenLower[candLower] or
                    (reservedLower[candLower] and reservedLower[candLower].value == command.value) then
                  desiredName = cand
                  break
                end
                n = n + 1
              end
            end
            desiredLower = string.lower(desiredName)
          end
          takenLower[desiredLower] = true
          rewritten[#rewritten + 1] = {name = desiredName, value = command.value}
        end
        spec.commands = rewritten
      end
      local usedCommands = {}
      for name in pairs(ref and ref.commands or {}) do
        usedCommands[#usedCommands + 1] = name
      end
      table.sort(usedCommands)
      for _, name in ipairs(usedCommands) do
        local stillThere = false
        for _, command in ipairs(spec.commands) do
          if string.lower(command.name) == name then
            stillThere = true
            break
          end
        end
        if not stillThere then
          local keptOld = oldByLower and oldByLower[name] or nil
          if keptOld and #spec.commands < HA_MAX_COMMANDS then
            spec.commands[#spec.commands + 1] = {name = keptOld.name, value = keptOld.value}
            result.retainedCommands = result.retainedCommands or {}
            result.retainedCommands[#result.retainedCommands + 1] = {
              entity = key,
              device = spec.name,
              deviceId = deviceId,
              command = keptOld.name,
              value = keptOld.value
            }
          else
            return {
              ok = false,
              localOnly = true,
              error = spec.name .. ": an activity, button or sequence still uses command " .. name
            }
          end
        end
      end
      local problems = inputsInUse(deviceId, {list = spec.inputs})
      if #problems > 0 then
        return {
          ok = false,
          localOnly = true,
          error = spec.name .. ": activities still use inputs this change removes: " ..
            table.concat(problems, "; ")
        }
      end
    else
      -- One counter for devices, commands and the protocol keeps every new
      -- ID above all existing ones. A deleted device leaves its channel list
      -- behind, so a number that still has one is passed over.
      local taken
      repeat
        deviceId = tostring(nextId())
        local name = "CD_" .. deviceId .. ".json"
        local list, _, code = io.open("/data/resources/" .. name, "rb")
        taken = list ~= nil
        if list then
          list:close()
        elseif code ~= 2 then -- not ENOENT: it may be there, so look for its name
          local looked, problem = pcall(function()
            for entry in require("lfs").dir("/data/resources") do taken = taken or entry == name end
          end)
          if not looked then
            return {
              ok = false,
              localOnly = true,
              error = "could not check which device numbers are free: " .. tostring(problem)
            }
          end
        end
      until not taken
    end
    local oldEntity = old and haEntityOf(old) or nil
    local before = old and copyValue(old) or nil
    local entry = haDeviceEntry(spec, old, deviceId, protocolId, nextId, now, family)
    wanted[key] = true
    for _, item in ipairs(spec.entities) do
      wanted[item.entity] = true
    end
    kept[#kept + 1] = entry
    screens[#screens + 1] = {deviceId = deviceId, entry = entry}
    local bucket = not old and result.added or
      (sameValue(before, entry) and result.unchanged or result.updated)
    bucket[#bucket + 1] = spec.name
    local record = {
      key = key,
      deviceId = deviceId,
      name = spec.name
    }
    if spec.key then
      record.entities = {}
      for _, item in ipairs(spec.entities) do
        record.entities[#record.entities + 1] = {alias = item.alias, entity = item.entity}
      end
    else
      record.entity = spec.entity
    end
    if migratedFrom then
      record.migratedFrom = migratedFrom
    end
    result.devices[#result.devices + 1] = record
    -- Absorbed old devices: retain when referenced, else drop with screens.
    for _, absorbed in ipairs(absorbedOwns) do
      local absorbedId = normalizedId(absorbed.entry.Device["Id-"])
      local ref = refs[absorbedId]
      if ref then
        local where = {}
        for name in pairs(ref.resources) do
          where[#where + 1] = name
        end
        table.sort(where)
        kept[#kept + 1] = absorbed.entry
        ownedByEntity[absorbed.entity] = true
        result.retained[#result.retained + 1] = {
          name = tostring(absorbed.entry.Device.Name),
          deviceId = absorbedId,
          usedBy = where
        }
      else
        result.removed[#result.removed + 1] = tostring(absorbed.entry.Device.Name)
        gone[#gone + 1] = absorbedId
        owned[absorbed.entity] = nil
        ownedByEntity[absorbed.entity] = true
      end
    end
    if old then
      owned[key] = true
      if oldEntity then
        ownedByEntity[oldEntity] = true
      end
    end
  end
  for _, entity in ipairs(ownedOrder) do
    local entry = ownedByEntity[entity]
    if entry and entry ~= true and not wanted[entity] then
      if family.plugin then
        kept[#kept + 1] = entry
      else
      local deviceId = normalizedId(entry.Device["Id-"])
      local ref = refs[deviceId]
      if ref then
        local where = {}
        for name in pairs(ref.resources) do
          where[#where + 1] = name
        end
        table.sort(where)
        if family.retainReferenced then
          kept[#kept + 1] = entry
          ownedByEntity[entity] = true
          result.retained[#result.retained + 1] = {
            name = tostring(entry.Device.Name),
            deviceId = deviceId,
            usedBy = where
          }
        else
          return {
            ok = false,
            localOnly = true,
            error = tostring(entry.Device.Name) .. " is still used by " ..
              table.concat(where, ", ") .. "; remove it from its activities and buttons first"
          }
        end
      else
        result.removed[#result.removed + 1] = tostring(entry.Device.Name)
        gone[#gone + 1] = deviceId
      end
      end
    end
  end
  if #set.devices == 0 and protocolSlot then
    if #result.retained > 0 and oldProtocol then
      protocolList.Protocols[protocolSlot] = oldProtocol
    else
      table.remove(protocolList.Protocols, protocolSlot)
    end
  end
  deviceList.DevicesWithFeatures = kept

  -- Create or update the managed device's screen from its commands. A
  -- removed device's own screen goes with it.
  local buttonMaps = oldMaps.resource.ButtonMaps
  for _, deviceId in ipairs(gone) do
    local old = deviceScreens.touchScreenOf(buttonMaps, deviceId)
    if old and deviceScreens.isLocalTouchScreen(old) then
      buttonMaps = deviceScreens.withTouchScreen(buttonMaps, deviceId, nil)
    end
  end
  local template = deviceScreens.touchScreenTemplate(buttonMaps)
  local paired = #screens > 0 and deviceScreens.pairedRfDevices() or nil
  -- All screen skins share 16417. On a fresh hub there is no Logitech
  -- surface to copy; the remote and engine both look the map up by name.
  local hasScreen = paired and deviceScreens.hasPairedScreen(paired) or (not paired and template ~= nil)
  local alloc = deviceScreens.identityAllocator(
    activities.resource, oldMaps.resource, functions.resource, deviceList
  )
  for _, screen in ipairs(screens) do
    local old = deviceScreens.touchScreenOf(buttonMaps, screen.deviceId)
    if (not old and hasScreen) or (old and deviceScreens.isLocalTouchScreen(old)) then
      local map, mapError = deviceScreens.touchScreenMap(screen.entry, old, template, alloc, true)
      if not map then
        return {ok = false, localOnly = true, error = mapError}
      end
      if old then map.MelodiousAutoDeviceMap = old.MelodiousAutoDeviceMap end
      buttonMaps = deviceScreens.withTouchScreen(buttonMaps, screen.deviceId, map)
    end
  end
  local mapList = {}
  for key, value in pairs(oldMaps.resource) do
    mapList[key] = value
  end
  mapList.ButtonMaps = buttonMaps

  local devicesChanged = #result.added > 0 or #result.updated > 0 or #result.removed > 0
  local protocolsChanged = not sameValue(oldProtocols.resource, protocolList)
  local activitiesChanged = referenceChanged.ActivityList == true
  local functionsChanged = referenceChanged.FunctionList == true
  local mapsChanged = referenceChanged.MapList == true or
    not sameValue(oldMaps.resource.ButtonMaps, buttonMaps)
  result.ok = true
  result.localOnly = true
  if family == HA_FAMILY then result.webhook = set.webhook end
  result.screensChanged = mapsChanged
  result.changed = devicesChanged or protocolsChanged or activitiesChanged or functionsChanged or mapsChanged
  if activitiesChanged or functionsChanged or mapsChanged then
    local valid, validationError = validateGraph(
      activities.resource, mapList, functions.resource, deviceList,
      referenceBefore.MapList or oldMaps.resource
    )
    keepAlive()
    if not valid then
      return {ok = false, localOnly = true, error = validationError}
    end
  end
  local autoPlan, oldAutoFile
  if family == HA_FAMILY and set.automation ~= nil then
    local autoError
    autoPlan, autoError = HA_FAMILY.automation.planCommit(
      set.automation, oldMaps.resource, activities.resource
    )
    keepAlive()
    if not autoPlan then
      return {ok = false, localOnly = true, error = autoError}
    end
    result.automation = autoPlan.result
    result.changed = result.changed or autoPlan.configChanged or
      autoPlan.desiredChanged or autoPlan.shouldRemoveConfig
    oldAutoFile = readFile(HA_FAMILY.automation.CONFIG_FILE)
  end
  if request.dryRun == true or not result.changed then
    result.dryRun = request.dryRun == true
    return result
  end

  local resourceChanged = devicesChanged or protocolsChanged or activitiesChanged or functionsChanged or mapsChanged
  local encoded, text
  if devicesChanged then
    encoded, text = pcall(encodeDeviceList, deviceList)
    keepAlive()
    if not encoded then
      return {ok = false, localOnly = true, error = "could not encode DeviceList: " .. tostring(text)}
    end
  end
  local function restore()
    local protocolsOk = not protocolsChanged or saveResource(
      "ProtocolList", oldProtocols.resource, oldProtocols.etag, oldProtocols.hetag
    )
    local activitiesOk = not activitiesChanged or saveResource(
      "ActivityList", referenceBefore.ActivityList, activities.etag, activities.hetag
    )
    local functionsOk = not functionsChanged or saveResource(
      "FunctionList", referenceBefore.FunctionList, functions.etag, functions.hetag
    )
    local devicesOk = not devicesChanged or
      saveDeviceListText(oldText, oldDevices.resource, oldDevices.etag, oldDevices.hetag)
    local mapsOk = not mapsChanged or saveResource(
      "MapList", referenceBefore.MapList or oldMaps.resource, oldMaps.etag, oldMaps.hetag
    )
    local autoOk = true
    if autoPlan and autoPlan.configChanged then
      if autoPlan.oldConfig then
        autoOk = saveResource(
          "AutomationConfig", autoPlan.oldConfig.resource,
          autoPlan.oldConfig.etag, autoPlan.oldConfig.hetag, autoPlan.oldConfigText
        )
      else
        os.remove(HA_FAMILY.automation.RESOURCE_DIR .. HA_FAMILY.automation.AUTOMATION_FILE)
      end
    end
    local autoFileOk = true
    if autoPlan and (autoPlan.desiredChanged or autoPlan.shouldRemoveConfig) then
      if oldAutoFile ~= nil then
        autoFileOk = writeFileAtomic(HA_FAMILY.automation.CONFIG_FILE, oldAutoFile)
      else
        os.remove(HA_FAMILY.automation.CONFIG_FILE)
      end
    end
    return protocolsOk and activitiesOk and functionsOk and devicesOk and mapsOk and autoOk and autoFileOk
  end
  -- Save only what changed: each new etag makes the Touch pull that list.
  -- The protocol goes first, so the engine never loads a device without it,
  -- and the screens last, after the devices and references they name.
  local saved, saveError = true, nil
  if protocolsChanged then
    saved, saveError = saveResource("ProtocolList", protocolList, localEtag(), localHetag())
  end
  if saved and activitiesChanged then
    saved, saveError = saveResource("ActivityList", activities.resource, localEtag(), localHetag())
  end
  if saved and functionsChanged then
    saved, saveError = saveResource("FunctionList", functions.resource, localEtag(), localHetag())
  end
  if saved and devicesChanged then
    tokenCounter = tokenCounter + 1
    saved, saveError = saveDeviceListText(text, deviceList, localEtag(), localHetag())
  end
  if saved and mapsChanged then
    tokenCounter = tokenCounter + 1
    saved, saveError = saveResource("MapList", mapList, localEtag(), localHetag())
  end
  if saved and autoPlan and autoPlan.configChanged then
    tokenCounter = tokenCounter + 1
    saved, saveError = saveResource("AutomationConfig", autoPlan.nextConfig, localEtag(), localHetag())
  end
  if saved and autoPlan and autoPlan.desiredChanged then
    saved, saveError = writeFileAtomic(HA_FAMILY.automation.CONFIG_FILE, autoPlan.desiredJson)
  elseif saved and autoPlan and autoPlan.shouldRemoveConfig then
    os.remove(HA_FAMILY.automation.CONFIG_FILE)
  end
  if not saved then
    local restored = restore()
    return {ok = false, localOnly = true, rolledBack = restored and true or false, error = saveError}
  end
  local reload = {}
  if devicesChanged or protocolsChanged then
    reload[#reload + 1] = "DeviceList"
    reload[#reload + 1] = "ProtocolList"
  end
  if activitiesChanged then reload[#reload + 1] = "ActivityList" end
  if functionsChanged then reload[#reload + 1] = "FunctionList" end
  if mapsChanged then reload[#reload + 1] = "MapList" end
  if autoPlan and autoPlan.configChanged then reload[#reload + 1] = "AutomationConfig" end
  if #reload > 0 then
    local sent, reloaded = pcall(engineReload.send, "config_new", reload)
    if not sent or reloaded ~= true then
      local restored = restore()
      pcall(engineReload.send, "config_new", reload)
      return {
        ok = false,
        localOnly = true,
        rolledBack = restored and true or false,
        error = "Harmony engine rejected the " .. family.label .. " device reload"
      }
    end
    result.reloaded = true
    result.activityEngineReady = publishLocalRevision()
    result.configVersion = digest.configVersion
  else
    result.reloaded = false
    result.activityEngineReady = true
    result.configVersion = digest.configVersion
  end
  if autoPlan and autoPlan.shouldNudge then
    pcall(HA_FAMILY.automation.nudgeInit)
  end
  if autoPlan then
    HA_FAMILY.automation.noteCommitted(autoPlan)
  end
  if resourceChanged and #result.added > 0 and not paired and not hasScreen then
    local flag = io.open(PAIRED_DEVICE_MAP_FLAG, "a")
    if flag then flag:close() end
  end
  return result
end

-- Automatic repair for missing paired-remote maps (#250, #86): 2.1.0 and
-- older omitted 16417Activity<id>, and the engine drops presses without
-- <EquadID>Activity<id>. Runs at boot and after every install (FLAG_FILE)
-- with the editors' rules (#146, #149); never edits an existing map.
local remoteMapRepair = {
  TOUCH_EQUAD = "16417",
  NO_SCREEN_REMOTES = {"16414", "16422", "16423"},
  KEY_REMOTES = {"16417", "16414", "16422", "16423"},
  NO_SCREEN_SET = {["16414"] = true, ["16422"] = true, ["16423"] = true},
  KEY_REMOTE_SET = {["16417"] = true, ["16414"] = true, ["16422"] = true, ["16423"] = true},
  TOUCH_HARD_KEYS = {
    Blue = true, ChannelDown = true, ChannelUp = true, DVR = true,
    DirectionDown = true, DirectionLeft = true, DirectionRight = true,
    DirectionUp = true, Exit = true, FastForward = true, Green = true,
    Guide = true, Info = true, Menu = true, Pause = true, Play = true,
    PrevChannel = true, Record = true, Red = true, Rewind = true,
    Select = true, Stop = true, VolumeDown = true, VolumeMute = true,
    VolumeUp = true, Yellow = true
  },
  SMART_CONTROL_HARD_KEYS = {
    Blue = true, ChannelDown = true, ChannelUp = true,
    DirectionDown = true, DirectionLeft = true, DirectionRight = true,
    DirectionUp = true, Dvr = true, Exit = true, FastForward = true,
    Green = true, Guide = true, Info = true, Menu = true,
    Number0 = true, Number1 = true, Number2 = true, Number3 = true,
    Number4 = true, Number5 = true, Number6 = true, Number7 = true,
    Number8 = true, Number9 = true, NumberEnter = true, NumberPlus = true,
    Pause = true, Play = true, PrevChannel = true, Record = true,
    Red = true, Rewind = true, Select = true, Stop = true,
    VolumeDown = true, VolumeMute = true, VolumeUp = true, Yellow = true
  },
  FLAG_FILE = "/data/codex/repair_remote_maps",
  RESOURCE_DIR = "/data/resources/",
  BACKUP_DIR = "/data/codex/resource-backups",
  BACKUP_FILES = {
    "DeviceList.json",
    "FunctionList.json",
    "ProtocolList.json",
    "ActivityList.json",
    "MapList.json",
    "AutomationConfig.json"
  },
  INIT_LOG = "/var/volatile/codex-init.log",
  INIT_LOG_MAX_BYTES = 32768,
  MAX_BOOT_RETRIES = 30,
  RETRY_COOLDOWN_TICKS = 4, -- ~2 s at 500 ms per worker pass
  bootChecked = false,
  flagExhausted = false,
  retryCount = 0,
  cooldownTicks = 0,
  reloadCooldown = 0
}

function remoteMapRepair.isPresent(v)
  return v ~= nil and v ~= json.null
end

function remoteMapRepair.harmonyDate()
  return string.format("/Date(%d000+0000)/", math.floor(tonumber(os.time()) or 0))
end

function remoteMapRepair.isCommandAction(action)
  return type(action) == "table" and action ~= json.null and
    type(action.__type) == "string" and
    string.find(action.__type, "ButtonCommandAction", 1, true) ~= nil and
    type(action.CommandName) == "string" and action.CommandName ~= ""
end

function remoteMapRepair.isSequenceAction(action)
  return type(action) == "table" and action ~= json.null and
    type(action.__type) == "string" and
    string.find(action.__type, "ButtonSequenceAction", 1, true) ~= nil and
    action.SequenceId ~= nil and action.SequenceId ~= json.null
end

-- The sequence `action` runs, in `map`'s own Sequences, or nil. The engine
-- resolves a ButtonSequenceAction in the button's own map only (#369).
function remoteMapRepair.sequenceFor(map, action)
  if not remoteMapRepair.isSequenceAction(action) or type(map) ~= "table" or type(map.Sequences) ~= "table" then
    return nil
  end
  for _, sequence in ipairs(map.Sequences) do
    if type(sequence) == "table" and tostring(sequence.SequenceId) == tostring(action.SequenceId) then
      return sequence
    end
  end
  return nil
end

function remoteMapRepair.keyOn(targetRemote, sourceRemote, buttonKey)
  if type(buttonKey) ~= "string" or buttonKey == "" then
    return ""
  end
  if remoteMapRepair.NO_SCREEN_SET[targetRemote] and
      remoteMapRepair.NO_SCREEN_SET[sourceRemote] then
    return buttonKey
  end
  if targetRemote == remoteMapRepair.TOUCH_EQUAD then
    local spelled = buttonKey == "Dvr" and "DVR" or buttonKey
    return remoteMapRepair.TOUCH_HARD_KEYS[spelled] and spelled or ""
  end
  local spelled = buttonKey == "DVR" and "Dvr" or buttonKey
  return remoteMapRepair.SMART_CONTROL_HARD_KEYS[spelled] and spelled or ""
end

function remoteMapRepair.surfaceField(map, dashed, plain)
  if remoteMapRepair.isPresent(map[dashed]) then
    return map[dashed]
  end
  if remoteMapRepair.isPresent(map[plain]) then
    return map[plain]
  end
  return json.null
end

function remoteMapRepair.hasSurface(map)
  return type(map) == "table" and (
    remoteMapRepair.isPresent(map["SurfaceId-"]) or
    remoteMapRepair.isPresent(map.SurfaceId) or
    remoteMapRepair.isPresent(map["ButtonMapSurfaceId-"]) or
    remoteMapRepair.isPresent(map.ButtonMapSurfaceId)
  )
end

-- Surface ids for a new map of `remote`, matching wizard-model.js surfaceTemplate:
-- own ActivityButtonMap -> own Root -> any own map; a screen remote (16417)
-- never borrows Smart Control/Companion surface ids (stays null if none exist).
function remoteMapRepair.surfaceTemplate(buttonMaps, remote)
  local prefix = tostring(remote or "")
  local actPrefix = prefix .. "Activity"
  local rootId = prefix .. "Root"
  local ownAct, ownRoot, ownAny
  local anyAct, anyRoot, anyMap
  for i, map in ipairs(buttonMaps) do
    if i % 16 == 0 then
      keepAlive()
    end
    if remoteMapRepair.hasSurface(map) then
      local id = type(map.ButtonMapIdentifier) == "string" and map.ButtonMapIdentifier or ""
      local mapType = type(map.__type) == "string" and map.__type or ""
      local isAct = string.find(mapType, "ActivityButtonMap", 1, true) ~= nil
      if prefix ~= "" then
        if not ownAct and isAct and string.sub(id, 1, #actPrefix) == actPrefix then
          ownAct = map
        elseif not ownRoot and id == rootId then
          ownRoot = map
        elseif not ownAny and string.sub(id, 1, #prefix) == prefix then
          ownAny = map
        end
      end
      if not anyAct and isAct then
        anyAct = map
      elseif not anyRoot and string.sub(id, -4) == "Root" then
        anyRoot = map
      elseif not anyMap then
        anyMap = map
      end
    end
  end
  local source = ownAct or ownRoot or ownAny
  if not source and prefix ~= remoteMapRepair.TOUCH_EQUAD then
    source = anyAct or anyRoot or anyMap
  end
  if not source then
    return {
      ["ButtonMapSurfaceId-"] = json.null,
      ["RemoteId-"] = json.null,
      ["SurfaceId-"] = json.null
    }
  end
  return {
    ["ButtonMapSurfaceId-"] = remoteMapRepair.surfaceField(source, "ButtonMapSurfaceId-", "ButtonMapSurfaceId"),
    ["RemoteId-"] = remoteMapRepair.surfaceField(source, "RemoteId-", "RemoteId"),
    ["SurfaceId-"] = remoteMapRepair.surfaceField(source, "SurfaceId-", "SurfaceId")
  }
end

-- Mirror hard command buttons from one source activity map to `targetRemote`,
-- matching wizard-model.js mirrorHardButtons and remotes-model.js borrowedKeys.
function remoteMapRepair.actionDeviceValid(action, deviceIds)
  if not deviceIds then
    return true
  end
  local devId = normalizedId(action["DeviceId-"])
  return devId ~= nil and deviceIds[devId] == true
end

-- Mirrors command buttons, and sequence buttons (#369) with the sequences
-- they run. Returns buttons, sequences, err.
function remoteMapRepair.mirrorHardButtons(sourceMap, targetRemote, sourceRemote, alloc, budget, deviceIds)
  local buttons = {}
  local sequences = {}
  local seenSequences = {}
  local seen = {}
  local sourceButtons = type(sourceMap) == "table" and
    type(sourceMap.Buttons) == "table" and sourceMap.Buttons or {}
  local function keepAction(action)
    if remoteMapRepair.isCommandAction(action) then
      return remoteMapRepair.actionDeviceValid(action, deviceIds)
    end
    return remoteMapRepair.sequenceFor(sourceMap, action) ~= nil
  end
  local function carrySequence(action)
    local sequence = remoteMapRepair.sequenceFor(sourceMap, action)
    if sequence and not seenSequences[tostring(sequence.SequenceId)] then
      seenSequences[tostring(sequence.SequenceId)] = true
      sequences[#sequences + 1] = copyValue(sequence, budget)
    end
  end
  for _, button in ipairs(sourceButtons) do
    budget.n = budget.n + 1
    if budget.n >= 64 then
      budget.n = 0
      keepAlive()
    end
    if type(button) == "table" and button.__type == "HardRemoteButton" and
        keepAction(button.ButtonAction) then
      local key = remoteMapRepair.keyOn(targetRemote, sourceRemote, button.ButtonKey)
      if key ~= "" and not seen[key] then
        seen[key] = true
        local id = alloc.buttonId()
        if not id then
          return nil, nil, "no free button IDs are left"
        end
        local fgType = (
          targetRemote ~= remoteMapRepair.TOUCH_EQUAD and
          string.match(key, "^Number%d$") ~= nil
        ) and 2 or 0
        local keepLong = keepAction(button.ButtonLongPressAction)
        local keepDouble = keepAction(button.ButtonDoublePressAction)
        carrySequence(button.ButtonAction)
        if keepLong then carrySequence(button.ButtonLongPressAction) end
        if keepDouble then carrySequence(button.ButtonDoublePressAction) end
        buttons[#buttons + 1] = {
          ButtonId = id,
          __type = "HardRemoteButton",
          ButtonAction = copyValue(button.ButtonAction, budget),
          ButtonDoublePressAction = keepDouble and
            copyValue(button.ButtonDoublePressAction, budget) or json.null,
          FunctionGroupType = fgType,
          ButtonState = 1,
          ButtonKey = key,
          ButtonLongPressAction = keepLong and
            copyValue(button.ButtonLongPressAction, budget) or json.null
        }
      end
    end
  end
  return buttons, sequences
end

function remoteMapRepair.borrowedKeys(mapsById, targetRemote, activityId, alloc, budget, deviceIds)
  local others = {"16414", "16422", "16423", "16417"}
  for _, other in ipairs(others) do
    if other ~= targetRemote then
      local source = mapsById[other .. "Activity" .. activityId]
      if source then
        local buttons, sequences, err = remoteMapRepair.mirrorHardButtons(
          source, targetRemote, other, alloc, budget, deviceIds
        )
        if not buttons then
          return nil, nil, err
        end
        if #buttons > 0 then
          return buttons, sequences
        end
      end
    end
  end
  return {}, {}
end

function remoteMapRepair.normalizeRemotes(rawRemotes)
  local paired = {}
  if type(rawRemotes) == "table" then
    for _, item in ipairs(rawRemotes) do
      local eq
      if type(item) == "table" then
        local slot = tonumber(item.DeviceIndex or item.slot)
        local rawEq = item.EquadID or item.equadId
        if rawEq ~= nil and (slot == nil or slot > 0) then
          eq = tostring(rawEq)
        end
      elseif item ~= nil then
        eq = tostring(item)
      end
      if eq and eq ~= "" and eq ~= "0" and remoteMapRepair.KEY_REMOTE_SET[eq] then
        paired[eq] = true
      end
    end
  end
  local ordered = {}
  for _, eq in ipairs(remoteMapRepair.KEY_REMOTES) do
    if paired[eq] then
      ordered[#ordered + 1] = eq
    end
  end
  return ordered
end

function remoteMapRepair.queryPairedRemotes()
  local devices, err = deviceScreens.pairedRfDevices()
  return devices and remoteMapRepair.normalizeRemotes(devices), err
end

function remoteMapRepair.sortedActivities(activityList)
  local list = {}
  local raw = type(activityList) == "table" and
    type(activityList.Activities) == "table" and activityList.Activities or {}
  for idx, act in ipairs(raw) do
    if type(act) == "table" then
      local id = normalizedId(act["Id-"])
      if id and id ~= "-1" then
        list[#list + 1] = {
          idx = idx,
          order = tonumber(act.ActivityOrder) or 0,
          id = id,
          activity = act
        }
      end
    end
  end
  table.sort(list, function(a, b)
    if a.order ~= b.order then
      return a.order < b.order
    end
    return a.idx < b.idx
  end)
  return list
end

function remoteMapRepair.planMaps(activityList, mapList, deviceList, pairedRemotes, options)
  local mapsById, indexById = {}, {}
  local buttonMaps = type(mapList) == "table" and
    type(mapList.ButtonMaps) == "table" and mapList.ButtonMaps or {}
  for i, map in ipairs(buttonMaps) do
    if i % 16 == 0 then
      keepAlive()
    end
    if type(map) == "table" and type(map.ButtonMapIdentifier) == "string" and
        map.ButtonMapIdentifier ~= "" then
      mapsById[map.ButtonMapIdentifier] = map
      indexById[map.ButtonMapIdentifier] = indexById[map.ButtonMapIdentifier] or i
    end
  end
  local activities = not options.deviceOnly and remoteMapRepair.sortedActivities(activityList) or {}
  local planned = {}
  local seenDevices = {}
  for _, remote in ipairs(pairedRemotes) do
    for _, entry in ipairs(activities) do
      local identifier = remote .. "Activity" .. entry.id
      if not mapsById[identifier] then
        planned[#planned + 1] = {
          remote = remote,
          activityId = entry.id,
          identifier = identifier
        }
      end
    end
    if remote == remoteMapRepair.TOUCH_EQUAD then
      for i, entry in ipairs(deviceList.DevicesWithFeatures) do
        if i % 16 == 0 then keepAlive() end
        local device = type(entry) == "table" and entry.Device
        local id = type(device) == "table" and normalizedId(device["Id-"])
        if id and not seenDevices[id] then
          seenDevices[id] = true
          local identifier = deviceScreens.TOUCH_SCREEN_PREFIX .. id
          local old = mapsById[identifier]
          if not old or (options.refreshDevices and deviceScreens.isLocalTouchScreen(old) and old.MelodiousAutoDeviceMap == true) then
            planned[#planned + 1] = {
              identifier = identifier, device = entry, old = old, index = indexById[identifier],
              -- The remote takes the first match, including an unprefixed
              -- legacy map; the hub only accepts the prefixed one.
              before = not old and indexById["Device" .. id]
            }
          end
        end
      end
    end
  end
  return planned, mapsById
end

function remoteMapRepair.buildRepairedMapList(
  activityList,
  mapList,
  functionList,
  deviceList,
  planned,
  mapsById
)
  local oldButtonMaps = type(mapList) == "table" and
    type(mapList.ButtonMaps) == "table" and mapList.ButtonMaps or {}
  local deviceIds = deviceIdsFrom(deviceList)
  local alloc = deviceScreens.identityAllocator(activityList, mapList, functionList, deviceList)
  keepAlive()
  local nextMapList = {}
  for key, value in pairs(mapList) do
    nextMapList[key] = value
  end
  local nextButtonMaps = {}
  for i, map in ipairs(oldButtonMaps) do
    if i % 32 == 0 then
      keepAlive()
    end
    nextButtonMaps[i] = map
  end
  nextMapList.ButtonMaps = nextButtonMaps

  local surfaces = {}
  local created = {}
  local changedMaps, replaced, insertions = {}, {}, {}
  local budget = {n = 0}
  local modified = remoteMapRepair.harmonyDate()
  local deviceSurface = deviceScreens.touchScreenTemplate(oldButtonMaps)
  for _, item in ipairs(planned) do
    keepAlive()
    local made, err
    if item.device then
      made, err = deviceScreens.touchScreenMap(item.device, item.old, deviceSurface, alloc, true)
      if made then made.MelodiousAutoDeviceMap = true end
    else
      local mapId = alloc.mapId()
      if not mapId then return nil, nil, nil, nil, "no free map IDs are left" end
      local buttons, borrowedSequences
      buttons, borrowedSequences, err = remoteMapRepair.borrowedKeys(
        mapsById, item.remote, item.activityId, alloc, budget, deviceIds
      )
      if buttons then
        local surf = surfaces[item.remote] or remoteMapRepair.surfaceTemplate(oldButtonMaps, item.remote)
        surfaces[item.remote] = surf
        made = {
          ["ButtonMapId-"] = mapId,
          ["ActivityId-"] = tonumber(item.activityId),
          Buttons = buttons,
          ["ButtonMapSurfaceId-"] = surf["ButtonMapSurfaceId-"],
          __type = "ActivityButtonMap",
          ["RemoteId-"] = surf["RemoteId-"],
          ButtonMapIdentifier = item.identifier,
          DateModified = modified,
          Sequences = borrowedSequences or {},
          ["SurfaceId-"] = surf["SurfaceId-"]
        }
      end
    end
    if not made then return nil, nil, nil, nil, err end
    if not sameValue(item.old, made) then
      if item.before then
        insertions[#insertions + 1] = {index = item.before, map = made}
      else
        nextButtonMaps[item.index or #nextButtonMaps + 1] = made
      end
      changedMaps[#changedMaps + 1] = made
      if item.old then
        replaced[item.old] = true
      else
        created[#created + 1] = item.identifier
      end
    end
  end
  table.sort(insertions, function(a, b) return a.index > b.index end)
  for _, insertion in ipairs(insertions) do
    table.insert(nextButtonMaps, insertion.index, insertion.map)
  end
  keepAlive()
  return nextMapList, created, changedMaps, replaced
end

-- Validate every newly created map against the same invariants validateGraph
-- enforces, without letting unrelated pre-existing Logitech quirks in
-- untouched activities/maps block automatic repair.
function remoteMapRepair.validateChangedMaps(changedMaps, activityList, deviceList, oldMapList, replaced)
  local deviceIds = deviceIdsFrom(deviceList)
  if not deviceIds then
    return nil, "DeviceList.DevicesWithFeatures must be an array"
  end
  local activityIds = {}
  for _, act in ipairs(type(activityList) == "table" and type(activityList.Activities) == "table" and activityList.Activities or {}) do
    local id = type(act) == "table" and normalizedId(act["Id-"]) or nil
    if id and id ~= "-1" then
      activityIds[id] = true
    end
  end
  local usedIds, usedMapIds, usedButtonIds = {}, {}, {}
  for i, m in ipairs(type(oldMapList) == "table" and type(oldMapList.ButtonMaps) == "table" and oldMapList.ButtonMaps or {}) do
    if i % 16 == 0 then
      keepAlive()
    end
    if type(m) == "table" and not replaced[m] then
      if type(m.ButtonMapIdentifier) == "string" and m.ButtonMapIdentifier ~= "" then
        usedIds[m.ButtonMapIdentifier] = true
      end
      local mid = tonumber(m["ButtonMapId-"])
      if mid and mid > 0 then
        usedMapIds[mid] = true
      end
      if type(m.Buttons) == "table" then
        for _, b in ipairs(m.Buttons) do
          local bid = type(b) == "table" and tonumber(b.ButtonId) or nil
          if bid and bid > 0 then
            usedButtonIds[bid] = true
          end
        end
      end
    end
  end
  local budget = 0
  for _, m in ipairs(changedMaps) do
    keepAlive()
    local label = tostring(m.ButtonMapIdentifier or "unknown")
    if type(m.ButtonMapIdentifier) ~= "string" or m.ButtonMapIdentifier == "" or usedIds[m.ButtonMapIdentifier] then
      return nil, "created map " .. label .. " has a missing or duplicate ButtonMapIdentifier"
    end
    usedIds[m.ButtonMapIdentifier] = true
    local mid = tonumber(m["ButtonMapId-"])
    if not mid or mid <= 0 or usedMapIds[mid] then
      return nil, "created map " .. label .. " has an invalid or duplicate ButtonMapId-"
    end
    usedMapIds[mid] = true
    local deviceMap = m.__type == "DeviceButtonMap"
    local refOk, refErr
    if deviceMap then
      refOk, refErr = validateDeviceReference(deviceIds, m["DeviceId-"], "MapList")
    else
      refOk, refErr = validateActivityReference(activityIds, m["ActivityId-"], "MapList")
    end
    if not refOk then return nil, refErr end
    if type(m.Buttons) ~= "table" or (not deviceMap and
        (m.__type ~= "ActivityButtonMap" or type(m.Sequences) ~= "table")) then
      return nil, "created map " .. label .. " has an invalid shape"
    end
    local slots = {}
    for _, b in ipairs(m.Buttons) do
      budget = budget + 1
      if budget % 64 == 0 then keepAlive() end
      if type(b) ~= "table" then return nil, "invalid button in " .. label end
      if deviceMap and b.__type == "SoftRemoteButton" then
        local menu = b.MenuItem
        local high = b.FunctionGroupType == 2 and math.huge or #m.Buttons - 1
        local slot = type(menu) == "table" and wholeNumber(menu.IndexInMenu, 0, high)
        local slotKey = (b.FunctionGroupType == 2 and "pad:" or "soft:") .. tostring(slot)
        if not slot or slots[slotKey] or menu.MenuName ~= "Device." .. tostring(m["DeviceId-"]) then
          return nil, "invalid soft button slot in " .. label
        end
        slots[slotKey] = true
      elseif b.__type ~= "HardRemoteButton" or type(b.ButtonKey) ~= "string" or b.ButtonKey == "" then
        return nil, "invalid hard button in " .. label
      end
      local bid = tonumber(b.ButtonId)
      if not bid or bid <= 0 or usedButtonIds[bid] or b.ButtonState ~= 1 then
        return nil, "created map " .. label .. " has an invalid ButtonId or ButtonState"
      end
      usedButtonIds[bid] = true
      for _, field in ipairs({"ButtonAction", "ButtonLongPressAction", "ButtonDoublePressAction"}) do
        local action = b[field]
        if type(action) == "table" and action ~= json.null then
          local devOk, devErr = validateDeviceReference(deviceIds, action["DeviceId-"], "MapList " .. field)
          if not devOk then
            return nil, devErr
          end
        end
      end
    end
  end
  keepAlive()
  return true
end

function remoteMapRepair.backupResources(mapText)
  local lfsOk, lfs = pcall(require, "lfs")
  if not lfsOk then return nil end
  lfs.mkdir(remoteMapRepair.BACKUP_DIR)
  local stamp, backupPath
  local now = os.time()
  -- A C writer may have just made a backup in this same second. Keep both.
  for offset = 0, 5 do
    stamp = os.date("%Y%m%d_%H%M%S", now + offset)
    local path = remoteMapRepair.BACKUP_DIR .. "/" .. stamp
    if lfs.mkdir(path) then
      backupPath = path
      break
    end
  end
  if not backupPath then return nil end
  local copied = {}
  for _, name in ipairs(remoteMapRepair.BACKUP_FILES) do
    keepAlive()
    local data = name == "MapList.json" and mapText or readFile(remoteMapRepair.RESOURCE_DIR .. name)
    if data ~= nil then
      local path = backupPath .. "/" .. name
      local out = io.open(path, "wb")
      local written, closed
      if out then
        copied[#copied + 1] = path
        written = out:write(data)
        closed = out:close()
      end
      if not written or not closed then
        for _, file in ipairs(copied) do os.remove(file) end
        lfs.rmdir(backupPath)
        return nil
      end
    end
  end
  -- Match the C writer's retention, after the new backup is complete.
  local dirs = {}
  local okDir, iter, state = pcall(lfs.dir, remoteMapRepair.BACKUP_DIR)
  if okDir and iter then
    for entry in iter, state do
      if string.match(entry, "^%d%d%d%d%d%d%d%d_%d%d%d%d%d%d$") and entry ~= stamp then
        dirs[#dirs + 1] = entry
      end
    end
  end
  table.sort(dirs)
  for i = 1, #dirs - 4 do
    keepAlive()
    local oldDir = remoteMapRepair.BACKUP_DIR .. "/" .. dirs[i]
    local okSub, subIter, subState = pcall(lfs.dir, oldDir)
    if okSub and subIter then
      for name in subIter, subState do
        if name ~= "." and name ~= ".." then os.remove(oldDir .. "/" .. name) end
      end
    end
    pcall(lfs.rmdir, oldDir)
  end
  return backupPath
end

function remoteMapRepair.appendInitLog(message)
  -- RAM, capped, one rotation: on 6.18 every /cache write lands on mtd4, and
  -- an uncapped log there eventually fills the partition the hub boots from.
  local path = remoteMapRepair.INIT_LOG
  local lfsOk, lfs = pcall(require, "lfs")
  if lfsOk and type(lfs) == "table" and lfs.attributes then
    local size = lfs.attributes(path, "size")
    if size and size > remoteMapRepair.INIT_LOG_MAX_BYTES then
      os.remove(path .. ".1")
      os.rename(path, path .. ".1")
    end
  end
  local f = io.open(path, "a")
  if not f then
    return
  end
  local stamp = os.date and os.date("%Y-%m-%d %H:%M:%S") or tostring(os.time() or 0)
  pcall(function()
    f:write(stamp .. " " .. message .. "\n")
    f:close()
  end)
end

function remoteMapRepair.run(request, options)
  options = options or {}
  if not blockerActive() then
    return {
      ok = false,
      localOnly = true,
      deferred = true,
      error = configReady.blockerOff
    }
  end
  if resources.isAnySyncInProgress() then
    return {
      ok = false,
      localOnly = true,
      deferred = true,
      error = "a Harmony sync is in progress; deferring remote map repair"
    }
  end
  local pairedRemotes, rfErr
  if type(request) == "table" and type(request.remotes) == "table" then
    pairedRemotes = remoteMapRepair.normalizeRemotes(request.remotes)
  else
    pairedRemotes, rfErr = remoteMapRepair.queryPairedRemotes()
    if not pairedRemotes then
      return {
        ok = false,
        localOnly = true,
        deferred = true,
        error = rfErr
      }
    end
  end
  local screenPaired = false
  for _, remote in ipairs(pairedRemotes) do
    if remote == remoteMapRepair.TOUCH_EQUAD then screenPaired = true end
  end
  if #pairedRemotes == 0 or (options.deviceOnly and not screenPaired) then
    return {ok = true, localOnly = true, repaired = 0, created = {}, noOp = true}
  end

  local mapPath = remoteMapRepair.RESOURCE_DIR .. "MapList.json"
  local mapText, deviceText = readFile(mapPath), readFile(DEVICE_LIST_FILE)
  local oldActivities, actErr = resourceSnapshot("ActivityList")
  if not oldActivities then
    return {ok = false, localOnly = true, error = actErr}
  end
  local oldMaps, mapErr = resourceSnapshot("MapList")
  if not oldMaps or type(oldMaps.resource.ButtonMaps) ~= "table" then
    return {ok = false, localOnly = true, error = mapErr or "invalid MapList"}
  end
  local oldDevices, devErr = resourceSnapshot("DeviceList")
  if not oldDevices or type(oldDevices.resource.DevicesWithFeatures) ~= "table" then
    return {ok = false, localOnly = true, error = devErr or "invalid DeviceList"}
  end

  local planned, mapsById = remoteMapRepair.planMaps(
    oldActivities.resource, oldMaps.resource, oldDevices.resource, pairedRemotes, options
  )
  local nextMapList, created, changedMaps, replaced, buildErr
  if #planned > 0 then
    local oldFunctions = resourceSnapshot("FunctionList")
    nextMapList, created, changedMaps, replaced, buildErr = remoteMapRepair.buildRepairedMapList(
      oldActivities.resource, oldMaps.resource, oldFunctions and oldFunctions.resource,
      oldDevices.resource, planned, mapsById
    )
    if not nextMapList then
      return {ok = false, localOnly = true, error = buildErr}
    end
  end
  if not changedMaps or #changedMaps == 0 then
    return {
      ok = true, localOnly = true, repaired = 0, created = {}, noOp = true,
      checkedRemotes = pairedRemotes, screenPaired = screenPaired
    }
  end

  local valid, validationError = remoteMapRepair.validateChangedMaps(
    changedMaps, oldActivities.resource, oldDevices.resource, oldMaps.resource, replaced
  )
  keepAlive()
  if not valid then
    return {ok = false, localOnly = true, error = validationError}
  end

  if type(request) == "table" and request.dryRun == true then
    return {
      ok = true,
      localOnly = true,
      dryRun = true,
      repaired = #created,
      created = created,
      checkedRemotes = pairedRemotes
    }
  end

  if not system.isMessageRegistered("config_new") then
    return {
      ok = false,
      localOnly = true,
      deferred = true,
      error = "Harmony activity engine reload handler is unavailable"
    }
  end

  local function stillCurrent()
    return not resources.isAnySyncInProgress() and blockerActive() and
      readFile(mapPath) == mapText and readFile(DEVICE_LIST_FILE) == deviceText
  end
  local backupDir = mapText and stillCurrent() and remoteMapRepair.backupResources(mapText)
  if not backupDir then
    return {
      ok = false, localOnly = true, deferred = not stillCurrent(),
      error = "could not back up current resources before repairing remote maps"
    }
  end
  local mapEtag = localEtag()
  local mapHetag = localHetag()
  local saved, saveErr, stale = saveResource("MapList", nextMapList, mapEtag, mapHetag, nil, stillCurrent)
  if not saved then
    if stale then return {ok = false, localOnly = true, deferred = true, error = saveErr} end
    local restored = saveResource("MapList", oldMaps.resource, oldMaps.etag, oldMaps.hetag, mapText)
    return {
      ok = false,
      localOnly = true,
      rolledBack = restored and true or false,
      error = saveErr
    }
  end

  local reloadArg = needFullEngineLoad and "all" or {"MapList"}
  local sent, reloaded = pcall(engineReload.send, "config_new", reloadArg)
  if not sent or reloaded ~= true then
    local restored = saveResource("MapList", oldMaps.resource, oldMaps.etag, oldMaps.hetag, mapText)
    pcall(engineReload.send, "config_new", {"MapList"})
    return {
      ok = false,
      localOnly = true,
      rolledBack = restored and true or false,
      error = "Harmony engine rejected the remote map reload"
    }
  end
  if reloadArg == "all" then
    needFullEngineLoad = false
  end

  local engineReady = not options.refreshDevices and publishLocalRevision()
  local summary = "codexactivity: saved " .. #changedMaps .. " remote maps (" ..
    #created .. " created) [backup: " .. backupDir .. "]"
  if #created > 0 then summary = summary .. ": " .. table.concat(created, ", ") end
  log.notice(summary)
  remoteMapRepair.appendInitLog(summary)
  return {
    ok = true,
    localOnly = true,
    repaired = #created,
    created = created,
    checkedRemotes = pairedRemotes,
    screenPaired = screenPaired,
    backupDir = backupDir,
    reloaded = true,
    activityEngineReady = engineReady,
    configVersion = digest.configVersion,
    mapEtag = mapEtag
  }
end

function remoteMapRepair.checkAuto()
  local flagPresent = readFile(remoteMapRepair.FLAG_FILE) ~= nil
  if not flagPresent then
    remoteMapRepair.flagExhausted = false
  end
  local needRun = (not remoteMapRepair.bootChecked) or
    (flagPresent and not remoteMapRepair.flagExhausted)
  if not needRun then
    return
  end
  if remoteMapRepair.cooldownTicks > 0 then
    remoteMapRepair.cooldownTicks = remoteMapRepair.cooldownTicks - 1
    return
  end
  if not blockerActive() or resources.isAnySyncInProgress() or
      not system.isMessageRegistered("config_new") then
    return
  end
  local res = remoteMapRepair.run(nil)
  if res and res.deferred then
    remoteMapRepair.retryCount = remoteMapRepair.retryCount + 1
    remoteMapRepair.cooldownTicks = remoteMapRepair.RETRY_COOLDOWN_TICKS
    if remoteMapRepair.retryCount >= remoteMapRepair.MAX_BOOT_RETRIES then
      log.notice(
        "codexactivity: deferred remote map repair exhausted retries:",
        tostring(res.error or "unknown")
      )
      remoteMapRepair.bootChecked = true
      if flagPresent then
        remoteMapRepair.flagExhausted = true
      end
    end
    return
  end
  if flagPresent then
    os.remove(remoteMapRepair.FLAG_FILE)
  end
  remoteMapRepair.bootChecked = true
  remoteMapRepair.flagExhausted = false
  remoteMapRepair.retryCount = 0
  remoteMapRepair.cooldownTicks = 0
  if not (res and res.ok) then
    log.notice(
      "codexactivity: automatic remote map repair failed:",
      tostring(res and res.error or "unknown")
    )
  end
end

-- Both the pairing endpoint and a remote pulling its MapList can signal a
-- pairing. IR writes reach the same builder via the resource reload flag.
-- Keep these live checks separate from the boot/install activity repair.
function remoteMapRepair.checkDeviceMaps(refreshDevices)
  if readFile(PAIRED_DEVICE_MAP_FLAG) ~= nil then
    os.remove(PAIRED_DEVICE_MAP_FLAG)
    remoteMapRepair.deviceCheckPending = true
  end
  if refreshDevices then
    remoteMapRepair.deviceCheckPending = true
    remoteMapRepair.deviceRefreshPending = true
    remoteMapRepair.deviceCheckAttempts = 0
    remoteMapRepair.deviceCheckCooldown = 0
  end
  if not remoteMapRepair.deviceCheckPending or not blockerActive() or
      resources.isAnySyncInProgress() or not system.isMessageRegistered("config_new") then
    return false
  end
  local ticks = remoteMapRepair.deviceCheckCooldown or 0
  if ticks > 0 then
    remoteMapRepair.deviceCheckCooldown = ticks - 1
    return false
  end
  local refresh = remoteMapRepair.deviceRefreshPending
  local res = remoteMapRepair.run(nil, {deviceOnly = true, refreshDevices = refresh})
  if not res.ok then
    local attempts = (remoteMapRepair.deviceCheckAttempts or 0) + 1
    remoteMapRepair.deviceCheckAttempts = attempts
    if attempts < remoteMapRepair.MAX_BOOT_RETRIES then
      remoteMapRepair.deviceCheckCooldown = remoteMapRepair.RETRY_COOLDOWN_TICKS
      return false
    end
    log.notice("codexactivity: device map repair failed:", tostring(res.error))
  end
  remoteMapRepair.deviceCheckPending = false
  remoteMapRepair.deviceRefreshPending = false
  remoteMapRepair.deviceCheckAttempts = 0
  if res.ok and refresh and res.screenPaired then
    -- The C writer replaces DeviceList on disk without changing its index.
    -- Publish both resource revisions together, after the map is loaded.
    if type(resources.updateIndexInfo) == "function" then
      local ok, err = pcall(resources.updateIndexInfo, "DeviceList", {etag = localEtag(), hetag = localHetag()})
      if not ok then log.warning("codexactivity: could not refresh DeviceList etag:", tostring(err)) end
    end
    publishLocalRevision()
    return true
  end
  return false
end


local function processRequest(raw)
  local ok, request = pcall(json.decode, raw)
  keepAlive()
  if not ok or type(request) ~= "table" then
    -- Answer with the id when it can be read, so codex_webui stops waiting.
    return {
      ok = false,
      localOnly = true,
      id = type(raw) == "string" and string.match(raw, '^%s*{%s*"id"%s*:%s*"([^"]*)"') or "",
      error = "invalid local request JSON"
    }
  end
  local response
  if request.op == "CommitActivityResources" then
    response = commitActivityResources(request)
  elseif request.op == "CommitDeviceSettings" then
    response = commitDeviceSettings(request)
  elseif request.op == "CommitHaDevices" then
    response = commitHaDevices(request, HA_FAMILY)
  elseif request.op == "CommitAndroidTvDevices" then
    response = commitHaDevices(request, ANDROIDTV_FAMILY)
  elseif request.op == "CommitSwitch2Devices" then
    response = commitHaDevices(request, SWITCH2_FAMILY)
  elseif request.op == "CommitXboxDevices" then
    response = commitHaDevices(request, HA_FAMILY.xbox)
  elseif request.op == "CommitWolDevices" then
    response = commitHaDevices(request, WOL_FAMILY)
  elseif request.op == "CommitWebOsDevices" then
    response = commitHaDevices(request, WEBOS_FAMILY)
  elseif request.op == "CommitRokuDevices" then
    response = commitHaDevices(request, HA_FAMILY.roku)
  elseif request.op == "CommitFireTvDevices" then
    response = commitHaDevices(request, HA_FAMILY.firetv)
  elseif request.op == "CommitSonosDevices" then
    response = commitHaDevices(request, HA_FAMILY.sonos)
  elseif request.op == "CommitEnigma2Devices" then
    response = commitHaDevices(request, HA_FAMILY.enigma2)
  elseif request.op == "CommitDenonDevices" then
    response = commitHaDevices(request, HA_FAMILY.denonavr)
  elseif request.op == "CommitHeosDevices" then
    response = commitHaDevices(request, HA_FAMILY.denonheos)
  elseif request.op == "CommitSonyDevices" then
    response = commitHaDevices(request, HA_FAMILY.sony)
  elseif request.op == "CommitPluginDevices" then
    local family = HA_FAMILY.plugins.family(request.set)
    response = family and commitHaDevices(request, family) or
      {ok = false, localOnly = true, error = "invalid plugin ID"}
  elseif request.op == "CommitBtDevices" then
    response = commitHaDevices(request, BT_FAMILY)
  elseif request.op == "CommitBleDevices" then
    response = commitHaDevices(request, HA_FAMILY.ble)
  elseif request.op == "CommitDeviceScreen" then
    response = deviceScreens.commit(request)
  elseif request.op == "CommitRemoteBackground" then
    response = remoteImages.commitBackground(request)
  elseif request.op == "RemoteImages" then
    response = remoteImages.status(request)
  elseif request.op == "CommitRemoteImages" then
    response = remoteImages.commit(request)
  elseif request.op == "CommitActivityIcon" then
    response = remoteImages.commitIcon(request)
  elseif request.op == "Favorites" then
    response = remoteImages.favorites(request)
  elseif request.op == "CommitFavorites" then
    response = remoteImages.commitFavorites(request)
  elseif request.op == "RepairRemoteActivityMaps" then
    response = remoteMapRepair.run(request)
  elseif request.op == "ListAutomationDevices" then
    response = remoteMapRepair.automationDevices.list()
  elseif request.op == "CommitRemoveAutomationDevice" then
    response = remoteMapRepair.automationDevices.remove(request)
  elseif request.op == "CommitRestoreAutomationDevice" then
    response = remoteMapRepair.automationDevices.restore(request)
  elseif request.op == "SetTrackedState" then
    response = remoteMapRepair.trackedState.set(request)
  elseif request.op == "TrackedState" then
    response = {ok = true, localOnly = true,
      trackedInputs = remoteMapRepair.trackedState.status()}
  elseif request.op == "Status" then
    response = statusResponse()
    response.trackedInputs = remoteMapRepair.trackedState.status()
  elseif request.op == "SimulateGesture" then
    -- Read-only P18 helper for editors and tests (no writes, no publish).
    local sim = deviceScreens.simulateGestureLookup(request.mapList or {ButtonMaps = {}}, request.activityId, request.gestureKey)
    response = {ok = true, localOnly = true, simulation = sim}
  elseif request.op == "GestureWarnings" then
    local warnings = deviceScreens.gestureWarningsForActivity(request.mapList or {ButtonMaps = {}}, request.activityId)
    response = {ok = true, localOnly = true, warnings = warnings}
  else
    response = {ok = false, localOnly = true, error = "unknown local operation"}
  end
  response.id = tostring(request.id or "")
  return response
end

-- Reload what codex_webui changed on disk. The flag stays put while the engine
-- isn't listening yet or a stock sync owns the resources, so the next pass
-- picks it up.
local function reloadRequestedResources()
  local data = readFile(RESOURCE_RELOAD_FLAG)
  local pending = remoteMapRepair.reloadPending
  if not data and not pending and not needFullEngineLoad then
    return
  end
  if not system.isMessageRegistered("config_new") or
      resources.isAnySyncInProgress() then
    return
  end
  if data then
    os.remove(RESOURCE_RELOAD_FLAG)
    pending = (pending or "") .. "\n" .. data
    remoteMapRepair.reloadPending = pending
  end
  if remoteMapRepair.reloadCooldown > 0 then
    remoteMapRepair.reloadCooldown = remoteMapRepair.reloadCooldown - 1
    return
  end
  local names, seen = {}, {}
  local reloadAll = needFullEngineLoad
  if pending then
    for name in string.gmatch(pending, "[%w]+") do
      if name == "all" then
        reloadAll = true
      end
      if RELOADABLE_RESOURCES[name] and not seen[name] then
        table.insert(names, name)
        seen[name] = true
      end
    end
  end
  if reloadAll then
    if needFullEngineLoad then
      -- A blank hub has no harmonyengine account yet: only "all" runs
      -- loadAll() and initializes it.
      names = "all"
    else
      -- A restore asked for "all" on a hub the engine already loaded. Named
      -- reloads bring every resource level without one long loadAll() block.
      names = {"DeviceList", "FunctionList", "ProtocolList", "ActivityList", "MapList", "AutomationConfig"}
    end
  elseif #names == 0 then
    names = {"DeviceList", "ProtocolList"}
  end
  local ok, result = pcall(engineReload.send, "config_new", names)
  if not ok or result ~= true then
    -- log.warning writes a ~275 KB crash log on this engine and this path can
    -- retry every cooldown window while DeviceList reload stays queued.
    if remoteMapRepair.reloadFailSuppressed == nil then
      log.notice("codexactivity: requested resource reload failed:", tostring(result))
      remoteMapRepair.reloadFailSuppressed = 0
    else
      remoteMapRepair.reloadFailSuppressed = remoteMapRepair.reloadFailSuppressed + 1
    end
    -- Retry rather than consuming a device-write notification on a transient
    -- engine failure. Compact the queue to at most one entry per resource.
    remoteMapRepair.reloadPending = nil
    if seen.DeviceList then
      remoteMapRepair.reloadPending = reloadAll and "DeviceList\nall" or table.concat(names, "\n")
      remoteMapRepair.reloadCooldown = remoteMapRepair.RETRY_COOLDOWN_TICKS
    end
    return
  end
  if remoteMapRepair.reloadFailSuppressed ~= nil then
    log.notice(
      "codexactivity: requested resource reload recovered (suppressed",
      remoteMapRepair.reloadFailSuppressed,
      "repeated failures)"
    )
    remoteMapRepair.reloadFailSuppressed = nil
  end
  remoteMapRepair.reloadPending = nil
  local wasFullLoad = names == "all"
  if wasFullLoad then
    needFullEngineLoad = false
  end
  if not wasFullLoad then
    pcall(configReady.publish, true)
  end
  if not seen.DeviceList or not remoteMapRepair.checkDeviceMaps(true) then
    publishLocalRevision()
  end
  if not wasFullLoad then
    pcall(configReady.publish, true)
  end
  log.notice("codexactivity: reloaded resources requested by codex_webui")
end

-- A hub that was never set up has none of the base resources, and
-- codex_webui answers /api/activity-config with 503 until all of them exist.
-- These are the lists with nothing in them, in the stock reader's own keys
-- (userconfigreader.lua). They are saved as text: json.encode can't tell an
-- empty array from an empty object.
local BASE_RESOURCE_DIR = "/data/resources/"
local EMPTY_BASE_RESOURCES = {
  {name = "ProtocolList", key = "Protocols", text = '{"Protocols":[]}'},
  {name = "DeviceList", key = "DevicesWithFeatures", text = '{"DevicesWithFeatures":[]}'},
  {name = "ActivityList", key = "Activities", text = '{"Activities":[]}'},
  {name = "FunctionList", key = "FunctionMaps", text = '{"FunctionMaps":[]}'},
  {name = "MapList", key = "ButtonMaps", text = '{"ButtonMaps":[]}'}
}
-- Empty base resource seed constants; configReady itself is declared earlier so
-- helpers across the module can attach methods without extra top-level locals.

-- "absent": no file and no index entry. "empty": the list with nothing in
-- it. "kept": anything else, which marks a hub that has been set up.
local function baseResourceState(entry)
  local status, _, resource = resources.getResource(entry.name)
  if tostring(status or "") == "200" then
    local list = type(resource) == "table" and resource[entry.key] or nil
    if type(list) == "table" and next(list) == nil then
      return "empty"
    end
    return "kept"
  end
  if readFile(BASE_RESOURCE_DIR .. entry.name .. ".json") ~= nil or
      resources.getHubEtag(entry.name) ~= nil then
    return "kept"
  end
  return "absent"
end

-- Give a blank hub its empty base resources, through the resource manager so
-- each gets its index entry. Nothing is written unless every base resource is
-- absent or empty, so a hub with any setup at all is left exactly as it is;
-- a resource that exists is never rewritten. Only in local mode, like every
-- other write here; it waits out a stock sync and runs once per boot.
local function seedBlankHub()
  if configReady.blankHubChecked then
    return
  end
  if not blockerActive() or resources.isAnySyncInProgress() then
    return
  end
  configReady.blankHubChecked = true
  local absent = {}
  for _, entry in ipairs(EMPTY_BASE_RESOURCES) do
    local state = baseResourceState(entry)
    if state == "kept" then
      return
    end
    if state == "absent" then
      table.insert(absent, entry)
    end
  end
  if #absent == 0 then
    return
  end
  needFullEngineLoad = true
  local names = {}
  for _, entry in ipairs(absent) do
    local etag = localEtag()
    tokenCounter = tokenCounter + 1
    local ok, detail = resources.saveResource(
      "application/json", etag, entry.text, entry.name, nil, localHetag()
    )
    if not ok or baseResourceState(entry) ~= "empty" then
      log.warning("codexactivity: could not create an empty", entry.name,
        tostring(detail or "verification failed"))
      return "failed"
    end
    table.insert(names, entry.name)
  end
  -- Only config_new "all" reaches harmonyengine's loadAll(). Named resource
  -- reloads silently succeed without initializing account on a blank hub.
  local flag = io.open(RESOURCE_RELOAD_FLAG, "w")
  if flag then
    flag:write("all\n")
    flag:close()
  end
  log.notice("codexactivity: blank hub; created empty", table.concat(names, ", "))
end

-- Original Logitech layouts can keep FunctionMaps inside MapList. Copy that
-- array to the separate resource the offline writers require, reading MapList
-- in chunks and leaving its bytes untouched.
function configReady.deriveFunctionList()
  if configReady.functionListChecked then
    return
  end
  if not blockerActive() or resources.isAnySyncInProgress() then
    return
  end
  configReady.functionListChecked = true
  local entry = {name = "FunctionList", key = "FunctionMaps"}
  if baseResourceState(entry) ~= "absent" then
    return
  end
  local file = io.open(BASE_RESOURCE_DIR .. "MapList.json", "rb")
  if not file then
    return
  end
  local outPath = BASE_RESOURCE_DIR .. "FunctionList.json.codex-new"
  local outFile = io.open(outPath, "wb")
  if not outFile then
    file:close()
    return
  end

  local key = "FunctionMaps"
  local chunk = file:read(4096)
  local depth, arrayDepth = 0, 0
  local started, inString, escaped = false, false, false
  local stringDepth, token, tokenOk = 0, "", true
  local candidate, colon = false, false
  local copying, done, failed = false, false, false

  while chunk and not done and not failed do
    local pos = 1
    local copyStart = copying and 1 or nil
    while pos <= #chunk and not done and not failed do
      local byte = strByte(chunk, pos)
      local space = byte == 32 or byte == 9 or byte == 10 or byte == 13
      if copying then
        if inString then
          if escaped then
            escaped = false
          elseif byte == 92 then
            escaped = true
          elseif byte == 34 then
            inString = false
          end
        elseif byte == 34 then
          inString = true
        elseif byte == 91 then
          arrayDepth = arrayDepth + 1
        elseif byte == 93 then
          arrayDepth = arrayDepth - 1
          if arrayDepth == 0 then
            done = true
          end
        end
      elseif inString then
        if byte == 34 and not escaped then
          inString = false
          candidate = stringDepth == 1 and tokenOk and token == key
          token = ""
        else
          if stringDepth == 1 and tokenOk then
            token = token .. string.sub(chunk, pos, pos)
            if #token > #key then
              tokenOk = false
              token = ""
            end
          end
          if escaped then
            escaped = false
          elseif byte == 92 then
            escaped = true
          end
        end
      else
        local process = false
        if colon then
          if space then
            -- Wait for the array value.
          elseif byte == 91 then
            copying = true
            arrayDepth = 1
            inString = false
            escaped = false
            colon = false
            candidate = false
            copyStart = pos + 1
            if not outFile:write('{"' .. key .. '":[') then
              failed = true
            end
          else
            failed = true
          end
        elseif candidate then
          if space then
            -- Wait for the colon.
          elseif byte == 58 then
            colon = true
            candidate = false
          else
            candidate = false
            process = true
          end
        else
          process = true
        end
        if process then
          candidate = false
          if not started then
            if space then
              -- Wait for the root object.
            elseif byte == 123 then
              started = true
              depth = 1
            else
              failed = true
            end
          elseif byte == 34 then
            inString = true
            escaped = false
            stringDepth = depth
            token = ""
            tokenOk = true
          elseif byte == 123 or byte == 91 then
            depth = depth + 1
          elseif byte == 125 or byte == 93 then
            depth = depth - 1
            if depth <= 0 then
              failed = true
            end
          end
        end
      end
      pos = pos + 1
    end
    if copying and not failed and copyStart and pos > copyStart then
      if not outFile:write(string.sub(chunk, copyStart, pos - 1)) then
        failed = true
      end
    end
    if not done and not failed then
      chunk = file:read(4096)
    end
  end
  file:close()
  if done and not failed and not outFile:write("}") then
    failed = true
  end
  local closed = outFile:close()
  if not done or failed or not closed then
    os.remove(outPath)
    return
  end
  if not os.rename(outPath, BASE_RESOURCE_DIR .. "FunctionList.json") then
    os.remove(outPath)
    return
  end

  local etag = localEtag()
  tokenCounter = tokenCounter + 1
  local ok, detail = resources.saveResource(
    "application/json", etag, nil, "FunctionList", nil, localHetag()
  )
  if not ok then
    os.remove(BASE_RESOURCE_DIR .. "FunctionList.json")
    log.warning("codexactivity: could not derive FunctionList from MapList",
      tostring(detail or "save failed"))
    return
  end
  log.notice("codexactivity: derived FunctionList from MapList FunctionMaps")
end

-- /import may write only with the engine, stock sync, blank-hub check and
-- reload clear; earlier files lack index entries and the engine boots without
-- an account. The RAM answer carries this boot's uptime heartbeat; missing or
-- stale means not ready, so a stopped worker blocks imports (handle_import_bundle).
function configReady.state()
  if not system.isMessageRegistered("config_new") then
    return false, "engine-starting"
  end
  if resources.isAnySyncInProgress() then
    return false, "resource-sync"
  end
  if configReady.seedFailed then
    return false, "store-setup-failed"
  end
  if blockerActive() and not configReady.blankHubChecked then
    return false, "blank-hub-check"
  end
  if needFullEngineLoad or engineReload.behind or engineReload.busy() then
    -- The engine is inside a reload: this one, or one it was given up on.
    -- A reload given up on that has not come back within the limit is not
    -- coming back: say so, not "try again".
    if engineReload.stuck() then
      return false, "reload-stuck"
    end
    return false, "reload-pending"
  end
  if readFile(RESOURCE_RELOAD_FLAG) then
    return false, "reload-pending"
  end
  return true, "ready"
end

-- In LAN-only mode the stock automation task may miss its initialization
-- event. Start the retained Hue gateway once the engine is ready.
function configReady.initializeHue()
  if configReady.hueChecked or not blockerActive() or not configReady.state() or
      not system.isMessageRegistered("init_plugin") then
    return
  end
  local status, _, config = resources.getResource("AutomationConfig")
  if tostring(status) ~= "200" or type(config) ~= "table" then
    configReady.hueChecked = true
    return
  end
  local gateways = type(config.gateways) == "table" and config.gateways or {}
  for _, gateway in pairs(gateways) do
    if type(gateway) == "table" and gateway.type == "hue" and gateway.status == "ok" then
      local automation = require("tasks.automation.apihandler.automation")
      if not automation.isPluginInitialized("hue") then
        if system.broadcastMessage("init_plugin", "hue") == false then
          error("init_plugin broadcast failed")
        end
      end
      break
    end
  end
  configReady.hueChecked = true
end

-- Replaced with a rename alone, never removed first: codex_webui reads a
-- missing file as a stopped plugin.
function configReady.publish(force)
  local ready, reason = configReady.state()
  local localMode = blockerActive()
  local state = (ready and "1:" or "0:") .. reason .. (localMode and ":local" or ":cloud")
  configReady.passes = configReady.passes + 1
  if not force and state == configReady.written and configReady.passes < configReady.refreshPasses then
    return
  end
  configReady.passes = 0
  local uptime = (readFile("/proc/uptime") or ""):match("^(%d+)")
  local encoded = json.encode({
    ready = ready, reason = reason, localMode = localMode, uptime = tonumber(uptime) or 0
  })
  local temporary = configReady.file .. ".new"
  local f = io.open(temporary, "wb")
  if not f then
    return
  end
  local wrote = f:write(encoded, "\n")
  f:close()
  if wrote and os.rename(temporary, configReady.file) then
    configReady.written = state
    configReady.beatAt = nowMillis()
  else
    os.remove(temporary)
  end
end

function configReady.clear()
  os.remove(configReady.file)
  configReady.written = nil
end

-- The operations that change nothing: answered even while the engine is
-- still inside a reload.
configReady.readOnlyOps = {
  ListAutomationDevices = true, Status = true, TrackedState = true,
  RemoteImages = true, Favorites = true, SimulateGesture = true,
  GestureWarnings = true
}

-- Take the waiting request, if there is one. The rename is the pickup:
-- codex_webui gives a request that nobody picked up back to its caller with a
-- "try again" by unlinking the file, and exactly one of the two can win.
-- (Read first, then remove, let both win: the caller was told nothing had
-- happened while the change went ahead.)
function configReady.takeRequest()
  local taken = REQUEST_FILE .. ".taken"
  if not os.rename(REQUEST_FILE, taken) then
    return nil
  end
  local raw = readFile(taken)
  os.remove(taken)
  return raw
end

-- While the engine is inside a reload the worker gave up on, a change could
-- only be saved and rolled straight back. Say so before touching the flash.
function configReady.refusedWhileReloading(raw)
  if not engineReload.busy() or type(raw) ~= "string" then
    return nil
  end
  local head = #raw > 1024 and string.sub(raw, 1, 1024) or raw
  local op = string.match(head, '"op"%s*:%s*"([^"\\]*)"')
  local id = string.match(head, '"id"%s*:%s*"([^"\\]*)"')
  if not op and #raw <= 65536 then
    local ok, request = pcall(json.decode, raw)
    if not ok or type(request) ~= "table" then
      return nil
    end
    op = request.op
    id = request.id
  elseif not op then
    op = ""
  end
  if configReady.readOnlyOps[op] then
    return nil
  end
  -- Until the limit (waitMs + stuckMs from the start of the reload) "try
  -- again in a minute" is true. After it the answer is the final one, and
  -- it stays the final one: "try again" would be said for ever otherwise
  -- (measured in the 32 MB virtual hub: still said after ten minutes).
  local why, error = engineReload.refusal()
  local response = {
    ok = false,
    localOnly = true,
    id = tostring(id or ""),
    error = error
  }
  if why == "restart" then
    response.restartNeeded = true
  else
    response.busy = true
  end
  return response
end

local function workerLoop()
  -- A request already waiting is answered, not thrown away: its caller in
  -- codex_webui is still holding the writer lock for it, and used to wait out
  -- its whole two minutes for an answer that could never come (every boot,
  -- for whichever app asked first).
  os.remove(RESPONSE_FILE)
  configReady.workerTask = coroutine.running()
  local loopErrors = {}
  local function reportLoopStep(key, label, ok, err)
    if not ok then
      if loopErrors[key] == nil then
        log.notice(label, tostring(err))
        loopErrors[key] = 0
      else
        loopErrors[key] = loopErrors[key] + 1
      end
    elseif loopErrors[key] ~= nil then
      log.notice(label .. " recovered (suppressed", loopErrors[key], "repeated failures)")
      loopErrors[key] = nil
    end
  end
  while not stopRequested and not melodiousOff(true) do
    local seeded, seedError = pcall(seedBlankHub)
    reportLoopStep("seedBlankHub", "codexactivity blank hub setup failed:", seeded, seedError)
    -- Once the check has started it never runs again this boot, so a failure
    -- keeps imports refused instead of reporting a half-made store as ready.
    if seedError == "failed" or (not seeded and configReady.blankHubChecked) then
      configReady.seedFailed = true
    end
    if not configReady.seedFailed then
      local derived, deriveError = pcall(configReady.deriveFunctionList)
      reportLoopStep("deriveFunctionList", "codexactivity FunctionList derivation failed:", derived, deriveError)
    end
    local published, publishError = pcall(configReady.publish)
    reportLoopStep("configReady", "codexactivity readiness report failed:", published, publishError)
    -- MapList's new revision lets the next pass remove the old AutomationConfig
    -- binding, so the assignment wins and a clear cannot resurrect it. During an
    -- engine reload, repairs would save, be refused reload and roll back each pass;
    -- wait, but keep answering requests.
    local engineBusy = engineReload.busy()
    if engineReload.caughtUp() then
      needFullEngineLoad = true
      log.notice("codexactivity: the engine is back from its reload; asking it for a full load")
    end
    if not engineBusy then
      do local ok, err = pcall(HA_FAMILY.oneAction.checkAuto); reportLoopStep("haOneActionAuto", "codexactivity HA repair:", ok, err) end
      local cleaned, cleanError = pcall(remoteMapRepair.homeControlAutomation.checkAuto)
      reportLoopStep("homeControlAuto", "codexactivity home-control AutomationConfig repair failed:", cleaned, cleanError)
      local repaired, repairError = pcall(remoteMapRepair.checkAuto)
      reportLoopStep("remoteMapAuto", "codexactivity remote map repair failed:", repaired, repairError)
    end
    local raw = configReady.takeRequest()
    if raw then
      local ok, response = true, configReady.refusedWhileReloading(raw)
      if not response then
        ok, response = pcall(processRequest, raw)
      end
      raw = nil
      if not ok then
        response = {
          ok = false,
          localOnly = true,
          error = "offline activity writer failed: " .. tostring(response)
        }
      end
      local encodedOk, encoded = pcall(json.encode, response)
      response = nil
      reportLoopStep("responseEncode", "codexactivity response encode failed:", encodedOk, encoded)
      if encodedOk then
        local wrote, writeError = writeFileAtomic(RESPONSE_FILE, encoded)
        encoded = nil
        reportLoopStep("responseWrite", "codexactivity response failed:", wrote, writeError)
      end
      engineReload.gc()
    end
    if not engineReload.busy() then
      local heldOk, heldErr = pcall(remoteMapRepair.activitySteps.bootReload)
      reportLoopStep("heldBootReload", "codexactivity held-step boot reload failed:", heldOk, heldErr)
      local reloaded, reloadError = pcall(reloadRequestedResources)
      reportLoopStep("resourceReload", "codexactivity resource reload failed:", reloaded, reloadError)
      local hueOk, hueError = pcall(configReady.initializeHue)
      reportLoopStep("hueInit", "codexactivity Hue initialization failed:", hueOk, hueError)
      local haAutoInitOk, haAutoInitError = pcall(HA_FAMILY.automation.initialize)
      reportLoopStep("haAutoInit", "codexactivity HA automation initialization failed:", haAutoInitOk, haAutoInitError)
      -- After the Hue plugin's re-discovery has had its pass: a bridge that
      -- still reports a removed light puts it straight back into
      -- AutomationConfig and LIGHTS, and this sweep removes it again (#504).
      -- With no ignored devices recorded it is one small file read.
      local sweptIgnored, sweepError = pcall(remoteMapRepair.automationDevices.checkIgnored)
      reportLoopStep("hueIgnored", "codexactivity ignored home-control device sweep failed:", sweptIgnored, sweepError)
      local repairedHaAuto, haAutoRepairError = pcall(HA_FAMILY.automation.checkRepair)
      reportLoopStep("haAutoRepair", "codexactivity HA automation repair failed:", repairedHaAuto, haAutoRepairError)
      local checked, checkError = pcall(remoteMapRepair.checkDeviceMaps)
      reportLoopStep("deviceMaps", "codexactivity device map check failed:", checked, checkError)
    end
    melodiousOff("end")
    system.sleep(configReady.pollIntervalMs)
  end
  -- A stopped worker answers no reloads: imports must not read it as ready.
  melodiousOff("end")
  configReady.workerTask = nil
  configReady.clear()
  workerTask = nil
end

-- Home-control keys and root/activity maps: docs/HOME_CONTROL_BUTTONS.md.
local HOME_EQUAD = "16422"
local HOME_ROOT_MAP = HOME_EQUAD .. "Root"
local MAP_LIST_FILE = "/data/resources/MapList.json"
local HOME_KEYS = {"Ha1", "Ha2", "Ha3", "Ha4"}
-- + and - adjust the last pressed home key when it has <key>Up/<key>Down,
-- else they send HcUp/HcDown.
local FIXED_ROCKER_PREFIX = "Hc"
-- Home-control remotes by EquadID; screens use 16417 names, Touch has none.
-- swallowNothing answers unused keys here because screens wait for sequences;
-- ownRocker answers an actionless rocker that remains in the root map.
local HOME_REMOTES = {
  ["16422"] = {
    keys = {Ha1 = true, Ha2 = true, Ha3 = true, Ha4 = true},
    rockers = {RockerUp = "Up", RockerDown = "Down"},
    swallowNothing = true,
  },
  -- The other Companion equad: the stock AutomationConfig pass treats it
  -- exactly like the 16422 (userconfigreader guinessEquadId), with the same
  -- Ha1-Ha4 and rocker key names.
  ["16423"] = {
    keys = {Ha1 = true, Ha2 = true, Ha3 = true, Ha4 = true},
    rockers = {RockerUp = "Up", RockerDown = "Down"},
    swallowNothing = true,
  },
  ["16417"] = {
    keys = {HomeControl1 = true, HomeControl2 = true, HomeControl3 = true, HomeControl4 = true},
    rockers = {HomeControlPlus = "Up", HomeControlMinus = "Down"},
    ownRocker = true,
  },
}

-- The engine's account, as it hands it to the AutomationConfig pass on
-- every config load: the same object its session serves, which this
-- plugin may not require (tools/activity_offline_guard.sh). Until the
-- first load after this plugin starts, keys are left to the engine.
local engineAccount = nil
-- The home key pressed last, per EquadID.
-- Later phase: hal_remotes now stamps params.codexRfid and params.codexSlot
-- onto forwarded requests, so routeHomeControlKey / lastHomeKey can key by
-- RFID (with slot) for per-remote rocker memory and alias-map routing.
local lastHomeKey = {}
-- The key each rocker was renamed to at its press (false: left as it is),
-- so its holds and release go to the same key.
local rockerAliases = {}

local function requestResourceReload(name)
  local pending = readFile(RESOURCE_RELOAD_FLAG) or ""
  -- One name per line; writeFileAtomic ends the file with a newline.
  return writeFileAtomic(RESOURCE_RELOAD_FLAG, pending .. "\n" .. name)
end

local function rootButtons(account, rootMapId)
  local root = type(account) == "table" and type(account.buttonMaps) == "table" and
    account.buttonMaps[rootMapId or HOME_ROOT_MAP] or nil
  return root and type(root.buttons) == "table" and root.buttons or nil
end

-- A key AutomationConfig binds (a Logitech home-control device) keeps the
-- engine's own handling.
local function isAutomationBinding(button)
  local first = type(button.actions) == "table" and button.actions[1] or nil
  return type(first) == "table" and type(first.parameters) == "table" and
    first.parameters.haDeviceId ~= nil
end

-- The AutomationConfig pass removes Ha1-Ha4 from either Companion root and
-- rebuilds them from AutomationConfig. Restore MapList's keys so a Melodious
-- assignment wins (#301/#468); unassigned keys keep their stock binding.
-- Remember the account for the key hook below.
local function keepRootHomeKeys(original)
  return function(jsonData, account)
    if type(account) == "table" then
      engineAccount = account
    end
    local roots = {HOME_ROOT_MAP, "16423Root"}
    local kept = {}
    for _, rootMapId in ipairs(roots) do
      local before = rootButtons(account, rootMapId)
      if before then
        local keptHere = {}
        for _, key in ipairs(HOME_KEYS) do
          if type(before[key]) == "table" and not isAutomationBinding(before[key]) then
            keptHere[key] = before[key]
          end
        end
        kept[rootMapId] = keptHere
      end
    end
    local result = original(jsonData, account)
    for _, rootMapId in ipairs(roots) do
      local after = rootButtons(account, rootMapId)
      local keptHere = kept[rootMapId]
      if after and keptHere then
        local restored = {}
        for _, key in ipairs(HOME_KEYS) do
          -- before was captured pre-wipe, so keptHere holds the MapList assignment
          -- (or nil). Replace any AutomationConfig rebuild with that user assignment.
          if keptHere[key] and after[key] ~= keptHere[key] then
            after[key] = keptHere[key]
            restored[#restored + 1] = key
          end
        end
        if #restored > 0 then
          log.notice("codexactivity: kept home-control keys", table.concat(restored, " "))
        end
      end
    end
    return result
  end
end

local function installRootHomeKeysHook()
  local ok, reader = pcall(require, "tasks.harmonyengine.loader.userconfigreader")
  if not ok or type(reader) ~= "table" or reader.codexHomeKeysHook or
      type(reader.getAutomationConfiguration) ~= "function" then
    return false
  end
  reader.getAutomationConfiguration = keepRootHomeKeys(reader.getAutomationConfiguration)
  reader.codexHomeKeysHook = true
  return true
end

-- The maps the engine looks a remote's key up in, in its order: the
-- running activity's map, then the root map.
local function homeControlMaps(equad)
  equad = equad or HOME_EQUAD
  local account = engineAccount
  if type(account) ~= "table" or type(account.buttonMaps) ~= "table" then
    return {}
  end
  local maps = {}
  local activityId = account.currentActivityId
  if activityId ~= nil and tostring(activityId) ~= "-1" then
    maps[#maps + 1] = account.buttonMaps[equad .. "Activity" .. tostring(activityId)]
  end
  maps[#maps + 1] = account.buttonMaps[equad .. "Root"]
  return maps -- a missing activity map adds no entry, so the list has no gap
end

local function resolveButton(maps, key)
  for _, map in ipairs(maps) do
    if type(map.buttons) == "table" and map.buttons[key] ~= nil then
      return map.buttons[key]
    end
  end
  return nil
end

-- "Nothing" in an activity is a sequence of one zero delay: the engine
-- drops a key without actions and would fall back to the root map.
local function doesNothing(button)
  local actions = type(button) == "table" and button.actions or nil
  if type(actions) ~= "table" or #actions == 0 then
    return false
  end
  for _, action in ipairs(actions) do
    if action.name ~= "SendDelay" then
      return false
    end
  end
  return true
end

local function hasLongPress(button)
  return type(button.longActions) == "table" and #button.longActions > 0
end

local function rockerAlias(maps, equad, suffix)
  local last = lastHomeKey[equad]
  if last and resolveButton(maps, last .. suffix) then
    return last .. suffix
  end
  if resolveButton(maps, FIXED_ROCKER_PREFIX .. suffix) then
    return FIXED_ROCKER_PREFIX .. suffix
  end
  return false
end

-- The engine re-sends a key on every hold (about every 220 ms) unless the
-- key has a long-press action, which would flip a toggle several times.
-- A home key fires once per press; its holds are answered here.
local function homeKeyAnswer(cmd, verb, params, maps, equad, remote)
  local key = params.buttonKey
  if verb == "press" then
    lastHomeKey[equad] = key
  end
  local button = resolveButton(maps, key)
  if button == nil then
    return nil
  end
  if doesNothing(button) then
    if remote.swallowNothing or verb == "hold" then
      return connect.createResponse(cmd, "200", "OK", nil)
    end
    return nil
  end
  if verb == "hold" and not hasLongPress(button) and not isAutomationBinding(button) then
    return connect.createResponse(cmd, "200", "OK", nil)
  end
  return nil
end

-- The engine hands every key named "Rocker" to its home-automation
-- manager before the button maps are read, so a rocker with an action in
-- the maps is renamed to that plain key first. The answer for a rocker
-- handled here, or nil to let the engine handle it.
local function renameRocker(cmd, verb, params, maps, equad, remote)
  local rocker = params.buttonKey
  local slot = equad .. rocker
  local alias = rockerAliases[slot]
  if verb == "press" or alias == nil then
    alias = rockerAlias(maps, equad, remote.rockers[rocker])
    rockerAliases[slot] = alias
  end
  if verb == "release" then
    rockerAliases[slot] = nil
  end
  if alias then
    params.buttonKey = alias
    return nil
  end
  if remote.ownRocker then
    local own = resolveButton(maps, rocker)
    if own ~= nil and doesNothing(own) then
      return connect.createResponse(cmd, "200", "OK", nil)
    end
  end
  return nil
end

-- The answer for a key handled here, or nil to let the engine handle it.
local function routeHomeControlKey(cmd, verb, params)
  if type(params) ~= "table" then
    return nil
  end
  local equad = tostring(params.equadId)
  local remote = HOME_REMOTES[equad]
  if not remote then
    return nil
  end
  local key = params.buttonKey
  if remote.keys[key] then
    return homeKeyAnswer(cmd, verb, params, homeControlMaps(equad), equad, remote)
  end
  if remote.rockers[key] then
    return renameRocker(cmd, verb, params, homeControlMaps(equad), equad, remote)
  end
  return nil
end

-- A failure here must never cost the remote its keys: the engine then
-- handles the key as it would without this plugin.
local function homeControlCommand(original)
  return function(cmd, verb, params)
    local ok, answer = pcall(routeHomeControlKey, cmd, verb, params)
    if not ok then
      log.error("codexactivity: home-control key failed:", tostring(answer))
    elseif answer ~= nil then
      return answer
    end
    return original(cmd, verb, params)
  end
end

local function installButtonCommandHook()
  local ok, handler = pcall(require, "tasks.harmonyengine.apihandler.activity")
  if not ok or type(handler) ~= "table" or handler.codexHomeControlHook or
      type(handler.processButtonCommand) ~= "function" then
    return false
  end
  handler.processButtonCommand = homeControlCommand(handler.processButtonCommand)
  handler.codexHomeControlHook = true
  return true
end

-- Whether the hub's MapList gives a Companion root map (16422 or 16423)
-- home keys.
local function hasRootHomeKeys()
  local text = readFile(MAP_LIST_FILE) or ""
  local hasRoot = text:find(HOME_ROOT_MAP, 1, true) ~= nil or
    text:find("16423Root", 1, true) ~= nil
  return hasRoot and text:find('"ButtonKey"%s*:%s*"Ha[1-4]"') ~= nil
end

-- Action tiles (#310, @HGBaum's hook; docs/REMOTE_IMAGES.md): run the favorite's
-- device command as one press/release and leave the tuner alone; other numbers tune normally.

-- Use the requested device, else the activity's channel-changing device; nil until the account is known.
function remoteImages.favoriteActions.tuner(params)
  if params.deviceId ~= nil then
    return tostring(params.deviceId)
  end
  local account = engineAccount
  if type(account) ~= "table" or type(account.activities) ~= "table" then
    return nil
  end
  local activity = account.activities[tostring(account.currentActivityId)]
  local roles = type(activity) == "table" and activity.roles or nil
  local deviceId = type(roles) == "table" and (roles.ControlsRokuActivityRole or
    roles.ControlsSonosActivityRole or roles.ControlsAppActivityRole or
    roles.ControlsSpeakerActivityRole or roles.ChannelChangingActivityRole) or nil
  return deviceId ~= nil and tostring(deviceId) or nil
end

-- Whether the engine has the action's device and command loaded. Unknown
-- (no account yet) counts as yes: the engine then answers for itself.
function remoteImages.favoriteActions.loaded(action)
  local account = engineAccount
  if type(account) ~= "table" or type(account.devices) ~= "table" then
    return true
  end
  local device = account.devices[action.deviceId]
  if type(device) ~= "table" then
    return false
  end
  if type(device.commands) == "table" then
    local name = string.lower(action.command)
    return device.commands[name] ~= nil or
      (device.isIpIRSupported and device.commands["64" .. name] ~= nil)
  end
  return true
end

-- The answer for a favorite handled here, or nil to tune as usual.
function remoteImages.favoriteActions.route(handler, cmd, params)
  if type(params) ~= "table" or params.channel == nil then
    return nil
  end
  local channel = tostring(params.channel)
  local tuner = remoteImages.favoriteActions.tuner(params)
  local action
  if tuner then
    action = remoteImages.favoriteActions.inList(tuner, channel)
  else
    action = remoteImages.favoriteActions.inAnyList(channel)
  end
  if not action then
    return nil
  end
  if not remoteImages.favoriteActions.loaded(action) then
    log.notice("codexactivity: favorite " .. channel .. " names " .. action.command ..
      " on device " .. action.deviceId .. ", which the hub doesn't have; tuning instead")
    return nil
  end
  log.notice("codexactivity: favorite " .. channel .. " runs " .. action.command ..
    " on device " .. action.deviceId)
  local answer = handler.processHoldAction("harmony.engine?holdaction", "holdaction", {
    status = "pressrelease",
    count = 1,
    clientId = params.clientId,
    action = json.encode({type = "IRCommand", deviceId = action.deviceId, command = action.command})
  })
  local data = type(answer) == "table" and answer.data or nil
  if type(data) ~= "table" or tostring(data.errorCode) ~= "200" then
    error("the engine did not take the command (" ..
      tostring(type(data) == "table" and data.errorString or "no answer") .. ")")
  end
  return connect.createResponse(cmd, "200", "OK", nil)
end

-- A failure here must never cost the remote its favorites: the engine then
-- tunes as it would without this plugin.
function remoteImages.favoriteActions.install()
  local ok, handler = pcall(require, "tasks.harmonyengine.apihandler.activity")
  if not ok or type(handler) ~= "table" or handler.codexFavoriteActionHook or
      type(handler.processChangeChannel) ~= "function" or
      type(handler.processHoldAction) ~= "function" then
    return false
  end
  local original = handler.processChangeChannel
  handler.processChangeChannel = function(cmd, verb, params)
    local routed, answer = pcall(remoteImages.favoriteActions.route, handler, cmd, params)
    if not routed then
      -- Warnings and errors write crash logs on the hub.
      log.notice("codexactivity: favorite action failed, tuning instead:", tostring(answer))
    elseif answer ~= nil then
      return answer
    end
    return original(cmd, verb, params)
  end
  handler.codexFavoriteActionHook = true
  return true
end

-- The engine loaded MapList before this plugin started, so the root keys
-- are already gone: one MapList reload brings them back.
local function installHomeControlHooks()
  local keysOk, keysInstalled = pcall(installRootHomeKeysHook)
  if not keysOk then
    log.error("codexactivity: home-control key hook failed:", tostring(keysInstalled))
  elseif keysInstalled then
    log.notice("codexactivity: home-control key hook installed")
    if hasRootHomeKeys() then
      local requested, requestError = requestResourceReload("MapList")
      if not requested then
        log.warning("codexactivity: MapList reload request failed:", tostring(requestError))
      end
    end
  end
  local commandOk, commandInstalled = pcall(installButtonCommandHook)
  if not commandOk then
    log.error("codexactivity: home-control command hook failed:", tostring(commandInstalled))
  elseif commandInstalled then
    log.notice("codexactivity: home-control command hook installed")
  end
end

-- Leftover Logitech/Hue bindings (#301): an old AutomationConfig entry
-- overrides the MapList assignment. This deletes the conflicting entries
-- (backup first, that button only, then a targeted reload). A key with only
-- an AutomationConfig binding is never touched.
remoteMapRepair.homeControlAutomation = {
  RESOURCE_DIR = "/data/resources/",
  MAP_LIST_FILE = "MapList.json",
  AUTOMATION_FILE = "AutomationConfig.json",
  MAX_BOOT_RETRIES = 30,
  RETRY_COOLDOWN_TICKS = 4, -- ~2 s at 500 ms per worker pass
  bootChecked = false,
  flagExhausted = false,
  retryCount = 0,
  cooldownTicks = 0,
  -- The "maps" keys and the home-control key they bind
  -- (tasks/automation/core/hacodes.lua haKeys).
  KEY_MAP = {
    HOME_CONTROL_0 = "Ha1",
    HOME_CONTROL_1 = "Ha2",
    HOME_CONTROL_2 = "Ha3",
    HOME_CONTROL_3 = "Ha4",
  },
  OWNED_TYPES = {
    ButtonCommandAction = true,
    ButtonActivityAction = true,
    ButtonSequenceAction = true,
  },
}

function remoteMapRepair.homeControlAutomation.cloneJson(value, seen)
  if type(value) ~= "table" then
    return value
  end
  seen = seen or {}
  if seen[value] then
    return seen[value]
  end
  local copy = {}
  seen[value] = copy
  setmetatable(copy, getmetatable(value))
  for key, item in pairs(value) do
    copy[key] = remoteMapRepair.homeControlAutomation.cloneJson(item, seen)
  end
  return copy
end

function remoteMapRepair.homeControlAutomation.actionType(action)
  if type(action) == "table" and type(action.__type) == "string" then
    for owned in pairs(remoteMapRepair.homeControlAutomation.OWNED_TYPES) do
      if string.find(action.__type, owned, 1, true) then
        return owned
      end
    end
  end
  return ""
end

function remoteMapRepair.homeControlAutomation.nothingSequence(sequence)
  if type(sequence) ~= "table" or sequence.Name ~= "Nothing" then
    return false
  end
  local steps = sequence.Actions
  if type(steps) ~= "table" or #steps ~= 1 then
    return false
  end
  local step = steps[1]
  return type(step) == "table" and type(step.__type) == "string" and
    string.find(step.__type, "ButtonDelayAction", 1, true) ~= nil and
    step.Duration == 0 and step.Order == 1
end

-- An owned press (long press absent/owned) in any Companion map conflicts with
-- AutomationConfig (#468). A lone owned long press counts; "Nothing" does not.
function remoteMapRepair.homeControlAutomation.melodiousKeys(mapList)
  local assigned = {}
  if type(mapList) ~= "table" or type(mapList.ButtonMaps) ~= "table" then
    return assigned
  end
  local harness = remoteMapRepair.homeControlAutomation
  for _, map in ipairs(mapList.ButtonMaps) do
    local identifier = type(map) == "table" and map.ButtonMapIdentifier or nil
    local equad = type(identifier) == "string" and identifier:sub(1, 5) or nil
    local companionMap = (equad == "16422" or equad == "16423") and
      (identifier:sub(6) == "Root" or identifier:sub(6, 13) == "Activity")
    if companionMap and type(map.Buttons) == "table" then
      local sequences = type(map.Sequences) == "table" and map.Sequences or {}
      for _, button in ipairs(map.Buttons) do
        if type(button) == "table" and button.__type == "HardRemoteButton" then
          local key = button.ButtonKey
          local home = false
          for _, homeKey in ipairs(HOME_KEYS) do
            if key == homeKey then home = true break end
          end
          if home and assigned[key] == nil then
            local press, long = button.ButtonAction, button.ButtonLongPressAction
            local pressAbsent = press == nil or press == json.null
            local longAbsent = long == nil or long == json.null
            local longOwned = longAbsent or harness.actionType(long) ~= ""
            -- The action the engine will run for a press: the press, or the
            -- lone long press it promotes when the press is absent.
            local effective = nil
            if not pressAbsent and harness.actionType(press) ~= "" then
              effective = press
            elseif pressAbsent and not longAbsent and harness.actionType(long) ~= "" then
              effective = long
            end
            if effective ~= nil and longOwned then
              local nothing = false
              if harness.actionType(effective) == "ButtonSequenceAction" and
                  effective.SequenceId ~= nil and effective.SequenceId ~= json.null then
                for _, sequence in ipairs(sequences) do
                  if type(sequence) == "table" and
                      tostring(sequence.SequenceId) == tostring(effective.SequenceId) and
                      harness.nothingSequence(sequence) then
                    nothing = true
                    break
                  end
                end
              end
              if not nothing then
                assigned[key] = true
              end
            end
          end
        end
      end
    end
  end
  return assigned
end

-- Conflicts are {gatewayId, bmapKey, key} for every gateway binding an assigned
-- key. Shape mirrors stock: maps[gatewayId].buttons[HOME_CONTROL_n].press.
function remoteMapRepair.homeControlAutomation.conflicts(automationConfig, assigned)
  local conflicts = {}
  if type(automationConfig) ~= "table" or type(automationConfig.maps) ~= "table" then
    return conflicts
  end
  for gatewayId, gateway in pairs(automationConfig.maps) do
    local buttons = type(gateway) == "table" and gateway.buttons or nil
    if type(buttons) == "table" then
      for bmapKey in pairs(buttons) do
        local key = remoteMapRepair.homeControlAutomation.KEY_MAP[bmapKey]
        if key and assigned[key] then
          conflicts[#conflicts + 1] = {gatewayId = gatewayId, bmapKey = bmapKey, key = key}
        end
        keepAlive()
      end
    end
  end
  return conflicts
end

function remoteMapRepair.homeControlAutomation.run()
  if not blockerActive() then
    return {ok = false, localOnly = true, deferred = true,
      error = configReady.blockerOff}
  end
  if resources.isAnySyncInProgress() then
    return {ok = false, localOnly = true, deferred = true,
      error = "a Harmony sync is in progress; deferring home-control AutomationConfig repair"}
  end
  local mapPath = remoteMapRepair.homeControlAutomation.RESOURCE_DIR .. remoteMapRepair.homeControlAutomation.MAP_LIST_FILE
  local acPath = remoteMapRepair.homeControlAutomation.RESOURCE_DIR .. remoteMapRepair.homeControlAutomation.AUTOMATION_FILE
  local mapText, acText = readFile(mapPath), readFile(acPath)
  local oldMaps, mapErr = resourceSnapshot("MapList")
  if not oldMaps then return {ok = false, localOnly = true, error = mapErr} end
  local oldConfig, configErr = resourceSnapshot("AutomationConfig")
  if not oldConfig then
    -- A hub without AutomationConfig cannot hold a leftover binding, so there
    -- is nothing to conflict with (a blank hub seeds one later). Stay silent
    -- rather than warn on every boot.
    if readFile(acPath) == nil then
      return {ok = true, localOnly = true, removed = {}, noOp = true}
    end
    return {ok = false, localOnly = true, error = configErr}
  end
  local assigned = remoteMapRepair.homeControlAutomation.melodiousKeys(oldMaps.resource)
  local conflicts = remoteMapRepair.homeControlAutomation.conflicts(oldConfig.resource, assigned)
  if #conflicts == 0 then
    return {ok = true, localOnly = true, removed = {}, noOp = true}
  end
  if not system.isMessageRegistered("config_new") then
    return {ok = false, localOnly = true, deferred = true,
      error = "Harmony activity engine reload handler is unavailable"}
  end
  local function stillCurrent()
    return not resources.isAnySyncInProgress() and blockerActive() and
      readFile(mapPath) == mapText and readFile(acPath) == acText
  end
  local backupDir = mapText and stillCurrent() and
    remoteMapRepair.backupResources(mapText)
  if not backupDir then
    return {ok = false, localOnly = true, deferred = not stillCurrent(),
      error = "could not back up current resources before clearing leftover home-control bindings"}
  end
  local nextConfig = remoteMapRepair.homeControlAutomation.cloneJson(oldConfig.resource)
  local removed = {}
  for _, conflict in ipairs(conflicts) do
    local gateway = nextConfig.maps and nextConfig.maps[conflict.gatewayId] or nil
    local buttons = gateway and gateway.buttons or nil
    if type(buttons) == "table" and buttons[conflict.bmapKey] ~= nil then
      buttons[conflict.bmapKey] = nil
      removed[#removed + 1] = conflict.key
    end
    keepAlive()
  end
  local conflictsRemoved = {}
  local seenConflict = {}
  for _, key in ipairs(removed) do
    if not seenConflict[key] then
      seenConflict[key] = true
      conflictsRemoved[#conflictsRemoved + 1] = key
    end
  end
  local configEtag, configHetag = localEtag(), localHetag()
  local saved, saveErr, stale = saveResource(
    "AutomationConfig", nextConfig, configEtag, configHetag, nil, stillCurrent)
  if not saved then
    if stale then return {ok = false, localOnly = true, deferred = true, error = saveErr} end
    local restored = saveResource("AutomationConfig", oldConfig.resource,
      oldConfig.etag, oldConfig.hetag, acText)
    return {ok = false, localOnly = true, rolledBack = restored and true or false, error = saveErr}
  end
  local sent, reloaded = pcall(engineReload.send, "config_new", {"AutomationConfig"})
  if not sent or reloaded ~= true then
    local restored = saveResource("AutomationConfig", oldConfig.resource,
      oldConfig.etag, oldConfig.hetag, acText)
    pcall(engineReload.send, "config_new", {"AutomationConfig"})
    return {ok = false, localOnly = true, rolledBack = restored and true or false,
      error = "Harmony engine rejected the AutomationConfig reload"}
  end
  local summary = "codexactivity: removed leftover AutomationConfig home-control binding(s) " ..
    table.concat(conflictsRemoved, ", ") .. " [backup: " .. backupDir .. "]"
  log.notice(summary)
  remoteMapRepair.appendInitLog(summary)
  return {ok = true, localOnly = true, removed = conflictsRemoved, backupDir = backupDir,
    reloaded = true, configEtag = configEtag}
end

function remoteMapRepair.homeControlAutomation.checkAuto()
  local flagPresent = readFile(remoteMapRepair.FLAG_FILE) ~= nil
  if not flagPresent then
    remoteMapRepair.homeControlAutomation.flagExhausted = false
  end
  -- Every Melodious save of home-control buttons lands as a new config
  -- revision, so an assignment or clear is cleaned up from the very next
  -- worker pass after its save (the runtime hook already resolves presses
  -- between the save and this cleanup).
  local version = digest.configVersion
  local harness = remoteMapRepair.homeControlAutomation
  local needRun = (not harness.bootChecked) or
    (flagPresent and not harness.flagExhausted) or
    (harness.lastConfigVersion ~= version)
  if not needRun then
    return
  end
  if harness.cooldownTicks > 0 then
    harness.cooldownTicks = harness.cooldownTicks - 1
    return
  end
  if not blockerActive() or resources.isAnySyncInProgress() or
      not system.isMessageRegistered("config_new") then
    return
  end
  local res = harness.run()
  if res and res.deferred then
    harness.retryCount = harness.retryCount + 1
    harness.cooldownTicks = harness.RETRY_COOLDOWN_TICKS
    if harness.retryCount >= harness.MAX_BOOT_RETRIES then
      log.warning(
        "codexactivity: deferred home-control AutomationConfig repair exhausted retries:",
        tostring(res.error or "unknown")
      )
      harness.bootChecked = true
      harness.lastConfigVersion = version
      if flagPresent then
        harness.flagExhausted = true
      end
    end
    return
  end
  harness.bootChecked = true
  harness.lastConfigVersion = version
  harness.flagExhausted = false
  harness.retryCount = 0
  harness.cooldownTicks = 0
  if not (res and res.ok) then
    log.warning(
      "codexactivity: automatic home-control AutomationConfig repair failed:",
      tostring(res and res.error or "unknown")
    )
  end
end

-- Removing home-control devices from AutomationConfig.json (#352); docs/API.md
-- lists the references cleared. Stock removeDevice() is not used: its map
-- cleanup looks one level too shallow (events[event].press.targetId) and
-- clears aC[skinId] instead of aC.maps[skinId], so it removes nothing.
-- The Hue plugin re-adds lamps at start (#504), so remove() persists an ignore
-- list that checkIgnored sweeps; restore() clears it. Removing the last device
-- on a bridge removes the bridge entry.
remoteMapRepair.automationDevices = {
  RESOURCE_DIR = "/data/resources/",
  AUTOMATION_FILE = "AutomationConfig.json",
  MAP_LIST_FILE = "MapList.json",
  -- Every device a removal recorded, with the snapshot restore() needs to
  -- put it back. Persisted beside the other local codex state in /data/codex.
  IGNORED_FILE = "/data/codex/home-control-ignored.json",
  -- tasks/automation/core/common.lua groupName, for the auto group a
  -- restored device lands in when its old groups are gone.
  GROUP_NAMES = {
    lamp = "LIGHTS",
    plug = "PLUGS",
    thermostat = "THERMOSTATS",
    alarm = "ALARMS",
    lock = "LOCKS",
    sensor = "SENSORS",
    covering = "BLINDS",
    waterheater = "WATER HEATERS",
    extScene = "SCENES",
    keypad = "KEYPADS"
  },
  BUTTON_FIELDS = {
    "ButtonAction",
    "ButtonLongPressAction",
    "ButtonDoublePressAction"
  },
  -- tasks/automation/core/hacodes.lua haKeys
  KEY_MAP = {
    HOME_CONTROL_0 = "Ha1",
    HOME_CONTROL_1 = "Ha2",
    HOME_CONTROL_2 = "Ha3",
    HOME_CONTROL_3 = "Ha4"
  },
  -- remotes-model.js REMOTE_MODELS, in the words a person would use
  REMOTE_NAMES = {
    ["16414"] = "the Smart Control",
    ["16417"] = "the Elite",
    ["16420"] = "the keyboard",
    ["16422"] = "the Companion",
    ["16423"] = "the Companion"
  },
  -- removeDevice() keeps these two even when empty
  KEPT_GROUPS = {["all-lamps-group"] = true, ["all-plugs-group"] = true}
}

function remoteMapRepair.automationDevices.sameId(left, right)
  if left == nil or right == nil then
    return false
  end
  if left == json.null or right == json.null then
    return false
  end
  if type(left) == "table" or type(right) == "table" then
    return false
  end
  return tostring(left) == tostring(right)
end

function remoteMapRepair.automationDevices.remoteName(key)
  local text = tostring(key or "")
  return remoteMapRepair.automationDevices.REMOTE_NAMES[text] or
    ("remote " .. (text ~= "" and text or "unknown"))
end

function remoteMapRepair.automationDevices.groupName(group, groupId)
  if type(group) == "table" and type(group.name) == "string" and group.name ~= "" then
    return "the " .. group.name .. " group"
  end
  return "group " .. tostring(groupId or "unknown")
end

function remoteMapRepair.automationDevices.activityName(activityList, activityId)
  if type(activityList) == "table" and type(activityList.Activities) == "table" then
    for _, activity in ipairs(activityList.Activities) do
      if type(activity) == "table" and
          remoteMapRepair.automationDevices.sameId(activity["Id-"], activityId) then
        if type(activity.Name) == "string" and activity.Name ~= "" then
          return activity.Name
        end
        if type(activity.ActivityDisplayName) == "string" and
            activity.ActivityDisplayName ~= "" then
          return activity.ActivityDisplayName
        end
      end
    end
  end
  return "activity " .. tostring(activityId or "unknown")
end

-- What a start/end step does to the device, in words.
function remoteMapRepair.automationDevices.verb(state)
  if type(state) ~= "table" then
    return "sets"
  end
  if state.on == true then
    return "turns on"
  end
  if state.on == false then
    return "turns off"
  end
  if state.locked == true then
    return "locks"
  end
  if state.locked == false then
    return "unlocks"
  end
  if state.brightness ~= nil then
    return "sets the brightness of"
  end
  return "sets"
end

-- One AutomationConfig "maps" binding for this device, or nil.
function remoteMapRepair.automationDevices.mapTarget(events, id, groupIds)
  if type(events) ~= "table" then
    return nil
  end
  local harness = remoteMapRepair.automationDevices
  local function hit(target)
    if type(target) ~= "table" then
      return false
    end
    if harness.sameId(target.targetId, id) then
      return true
    end
    return target.targetType == "group" and groupIds[tostring(target.targetId or "")] == true
  end
  if hit(events) then
    return events
  end
  for _, target in pairs(events) do
    if hit(target) then
      return target
    end
  end
  return nil
end

-- A MapList button action that names this device or one of its groups.
function remoteMapRepair.automationDevices.actionNames(action, id, groupIds)
  if type(action) ~= "table" then
    return false
  end
  local actionType = type(action.__type) == "string" and action.__type or ""
  if not string.find(actionType, "ButtonHomeControlAction", 1, true) and
      not string.find(actionType, "ButtonProgramAction", 1, true) then
    return false
  end
  local harness = remoteMapRepair.automationDevices
  if harness.sameId(action.DeviceId, id) or harness.sameId(action.GroupId, id) or
      harness.sameId(action.ProgramId, id) or harness.sameId(action.SubDeviceId, id) then
    return true
  end
  for id2 in pairs(groupIds) do
    if harness.sameId(action.GroupId, id2) then
      return true
    end
  end
  if type(action.Targets) == "table" then
    for _, target in pairs(action.Targets) do
      if type(target) == "table" and
          (harness.sameId(target.DeviceId, id) or
           harness.sameId(target.GroupId, id) or
           harness.sameId(target.Id, id)) then
        return true
      end
      if type(target) == "table" and type(target.GroupId) ~= "nil" then
        for id2 in pairs(groupIds) do
          if harness.sameId(target.GroupId, id2) then
            return true
          end
        end
      end
    end
  end
  return false
end

-- A trigger that watches this device (removeDeviceTriggers' two shapes).
function remoteMapRepair.automationDevices.triggerNames(trigger, id)
  if type(trigger) ~= "table" then
    return false
  end
  local harness = remoteMapRepair.automationDevices
  if type(trigger.state) == "table" and harness.sameId(trigger.state.deviceId, id) then
    return true
  end
  local timer = type(trigger.timer) == "table" and trigger.timer or nil
  local when = type(timer) == "table" and timer.when or nil
  local state = type(when) == "table" and when.state or nil
  return type(state) == "table" and harness.sameId(state.deviceId, id)
end

-- Everything that references the device, as {kind, label} pairs in a stable
-- order, plus the ids the removal has to clear with it. Read-only.
function remoteMapRepair.automationDevices.plan(config, mapList, activityList, id)
  local harness = remoteMapRepair.automationDevices
  local plan = {
    id = id,
    references = {},
    groups = {},
    programs = {},
    maps = {},
    buttons = {},
    gatewayId = nil,
    gatewayName = nil,
    gatewayType = nil,
    gatewayLastDevice = false
  }
  if type(config) ~= "table" or type(config.devices) ~= "table" then
    return plan
  end
  local device = config.devices[id]
  if type(device) ~= "table" then
    return plan
  end
  plan.name = type(device.name) == "string" and device.name or id
  plan.type = type(device.type) == "string" and device.type or ""
  plan.manufacturer = type(device.manufacturer) == "string" and device.manufacturer or ""
  plan.model = type(device.model) == "string" and device.model or ""
  local function add(kind, label)
    plan.references[#plan.references + 1] = {kind = kind, label = label}
  end

  -- Groups the device sits in. An emptied group goes with it, and every
  -- binding to that group goes too.
  local groupIds = {}
  if type(config.groups) == "table" then
    for groupId, group in pairs(config.groups) do
      if type(group) == "table" then
        local listed = false
        for _, field in ipairs({"deviceIds", "sceneIds"}) do
          local list = type(group[field]) == "table" and group[field] or nil
          if list then
            for _, member in ipairs(list) do
              if harness.sameId(member, id) then
                listed = true
              end
            end
          end
        end
        if listed then
          plan.groups[#plan.groups + 1] = groupId
          add("group", harness.groupName(group, groupId))
          local left = 0
          for _, field in ipairs({"deviceIds", "sceneIds"}) do
            local list = type(group[field]) == "table" and group[field] or nil
            if list then
              for _, member in ipairs(list) do
                if not harness.sameId(member, id) then
                  left = left + 1
                end
              end
            end
          end
          if left == 0 and not harness.KEPT_GROUPS[tostring(groupId)] then
            groupIds[tostring(groupId)] = true
          end
        end
      end
      keepAlive()
    end
  end
  -- removeDevice() drops LIGHTS and PLUGS together once both are empty.
  if type(config.groups) == "table" then
    local lamps = config.groups["all-lamps-group"]
    local plugs = config.groups["all-plugs-group"]
    local function empty(group)
      if type(group) ~= "table" then
        return false
      end
      for _, field in ipairs({"deviceIds", "sceneIds"}) do
        local list = type(group[field]) == "table" and group[field] or nil
        if list then
          for _, member in ipairs(list) do
            if not harness.sameId(member, id) then
              return false
            end
          end
        end
      end
      return true
    end
    if lamps and plugs and empty(lamps) and empty(plugs) then
      groupIds["all-lamps-group"] = true
      groupIds["all-plugs-group"] = true
    end
  end
  plan.removedGroups = groupIds

  -- AutomationConfig "maps": the Ha1-Ha4 bindings.
  if type(config.maps) == "table" then
    for skinId, entry in pairs(config.maps) do
      local buttons = type(entry) == "table" and entry.buttons or nil
      if type(buttons) == "table" then
        for bmapKey, events in pairs(buttons) do
          local target = harness.mapTarget(events, id, groupIds)
          if target then
            plan.maps[#plan.maps + 1] = {
              skinId = skinId,
              bmapKey = bmapKey,
              key = harness.KEY_MAP[bmapKey] or tostring(bmapKey)
            }
            add("maps", (harness.KEY_MAP[bmapKey] or tostring(bmapKey)) ..
              " on " .. harness.remoteName(skinId))
          end
          keepAlive()
        end
      end
    end
  end

  -- Activity start and end steps, triggers and program device lists.
  if type(config.programs) == "table" then
    for programId, program in pairs(config.programs) do
      if type(program) == "table" then
        local rules = type(program["start-end-1"]) == "table" and
          program["start-end-1"] or nil
        local activity = harness.activityName(activityList, program.activityId or programId)
        if rules then
          for _, ruleId in ipairs({"start", "end"}) do
            local rule = type(rules[ruleId]) == "table" and rules[ruleId] or nil
            if rule then
              if type(rule[id]) == "table" then
                plan.programs[#plan.programs + 1] = {
                  programId = programId, ruleId = ruleId, deviceId = id
                }
                add("activity", "the " .. activity .. " " .. ruleId ..
                  " step that " .. harness.verb(rule[id]) .. " " .. plan.name)
              end
              if type(rule.triggers) == "table" then
                for _, trigger in ipairs(rule.triggers) do
                  if harness.triggerNames(trigger, id) then
                    plan.programs[#plan.programs + 1] = {
                      programId = programId, ruleId = ruleId, trigger = true
                    }
                    add("trigger", "the " .. activity .. " " .. ruleId ..
                      " trigger that watches " .. plan.name)
                    break
                  end
                end
              end
            end
          end
          if type(rules.triggers) == "table" then
            for _, trigger in ipairs(rules.triggers) do
              if harness.triggerNames(trigger, id) then
                plan.programs[#plan.programs + 1] = {
                  programId = programId, ruleId = "triggers", trigger = true
                }
                add("trigger", "the " .. activity .. " trigger that watches " .. plan.name)
                break
              end
            end
          end
        end
        if type(program.devices) == "table" then
          for _, member in ipairs(program.devices) do
            if harness.sameId(member, id) then
              plan.programs[#plan.programs + 1] = {
                programId = programId, ruleId = "devices"
              }
              break
            end
          end
        end
      end
      keepAlive()
    end
  end

  -- MapList home-control and program buttons.
  if type(mapList) == "table" and type(mapList.ButtonMaps) == "table" then
    for _, map in ipairs(mapList.ButtonMaps) do
      if type(map) == "table" and type(map.Buttons) == "table" then
        local remote = harness.remoteName(
          string.match(tostring(map.ButtonMapIdentifier or ""), "^(%d+)")
        )
        for _, button in ipairs(map.Buttons) do
          if type(button) == "table" then
            for _, field in ipairs(harness.BUTTON_FIELDS) do
              if harness.actionNames(button[field], id, groupIds) then
                plan.buttons[#plan.buttons + 1] = {
                  mapId = map.ButtonMapIdentifier,
                  buttonKey = button.ButtonKey,
                  field = field
                }
                add("button", tostring(button.ButtonKey or "a button") ..
                  " on " .. remote)
              end
            end
          end
          keepAlive()
        end
      end
    end
  end

  -- The bridge or account entry goes when nothing is left on it.
  local gatewayId = type(device.gatewayId) == "string" and device.gatewayId or nil
  if gatewayId and type(config.gateways) == "table" and config.gateways[gatewayId] then
    local gateway = config.gateways[gatewayId]
    plan.gatewayId = gatewayId
    plan.gatewayName = type(gateway.name) == "string" and gateway.name or gatewayId
    plan.gatewayType = type(gateway.type) == "string" and gateway.type or ""
    local left = 0
    for otherId, other in pairs(config.devices) do
      if otherId ~= id and type(other) == "table" and other.gatewayId == gatewayId then
        left = left + 1
      end
    end
    plan.gatewayLastDevice = left == 0
    if plan.gatewayLastDevice then
      add("gateway", "the " .. plan.gatewayName .. " bridge, which has no other device")
    end
  end
  -- The "also clears" line has to read the same way every time, so the
  -- references get a fixed order rather than Lua's pairs() order.
  local order = {
    maps = 1, button = 2, activity = 3, trigger = 4, group = 5, gateway = 6
  }
  table.sort(plan.references, function(left, right)
    local leftRank = order[left.kind] or 99
    local rightRank = order[right.kind] or 99
    if leftRank ~= rightRank then
      return leftRank < rightRank
    end
    return tostring(left.label) < tostring(right.label)
  end)
  return plan
end

-- Scan all devices together for list(); one plan() per device held the writer
-- lock for over two minutes on Hub 1 (#352). Return the same sorted reference
-- pairs as plan(), so confirmation and single-device removal agree.
function remoteMapRepair.automationDevices.plans(config, mapList, activityList)
  local harness = remoteMapRepair.automationDevices
  local plans = {}
  if type(config) ~= "table" or type(config.devices) ~= "table" then
    return plans
  end
  local function addRef(id, kind, label)
    local refs = plans[id].references
    refs[#refs + 1] = {kind = kind, label = label}
  end
  local function memberId(member)
    if type(member) == "string" or type(member) == "number" then
      return tostring(member)
    end
    return nil
  end
  for rawId, device in pairs(config.devices) do
    if type(device) == "table" then
      local id = tostring(rawId)
      plans[id] = {
        id = id,
        references = {},
        name = type(device.name) == "string" and device.name or id,
        type = type(device.type) == "string" and device.type or "",
        manufacturer = type(device.manufacturer) == "string" and device.manufacturer or "",
        model = type(device.model) == "string" and device.model or "",
        gatewayId = nil,
        gatewayName = nil,
        gatewayLastDevice = false
      }
    end
  end

  -- Groups: who sits where, and who empties a group by leaving it.
  local emptiedGroups = {}
  local groupMembers = {}
  if type(config.groups) == "table" then
    for rawGroupId, group in pairs(config.groups) do
      local groupId = tostring(rawGroupId)
      if type(group) == "table" then
        local distinct, unmatchable, total = {}, false, 0
        for _, field in ipairs({"deviceIds", "sceneIds"}) do
          local list = type(group[field]) == "table" and group[field] or nil
          if list then
            for _, member in ipairs(list) do
              total = total + 1
              local mid = memberId(member)
              if mid then
                distinct[mid] = (distinct[mid] or 0) + 1
              else
                unmatchable = true
              end
            end
          end
        end
        groupMembers[groupId] = {distinct = distinct, unmatchable = unmatchable, total = total}
        for mid in pairs(distinct) do
          if plans[mid] then
            addRef(mid, "group", harness.groupName(group, rawGroupId))
          end
        end
        local sole, soleCount = nil, 0
        for mid in pairs(distinct) do
          sole, soleCount = mid, soleCount + 1
        end
        if soleCount == 1 and not unmatchable and
            not harness.KEPT_GROUPS[groupId] and plans[sole] then
          emptiedGroups[sole] = emptiedGroups[sole] or {}
          emptiedGroups[sole][groupId] = true
        end
      end
      keepAlive()
    end
    -- removeDevice() drops LIGHTS and PLUGS together once both are empty.
    local function emptyFor(groupId, id)
      local info = groupMembers[groupId]
      if not info or info.unmatchable then
        return false
      end
      for mid in pairs(info.distinct) do
        if mid ~= id then
          return false
        end
      end
      return true
    end
    if type(config.groups["all-lamps-group"]) == "table" and
        type(config.groups["all-plugs-group"]) == "table" then
      for id in pairs(plans) do
        if emptyFor("all-lamps-group", id) and emptyFor("all-plugs-group", id) then
          emptiedGroups[id] = emptiedGroups[id] or {}
          emptiedGroups[id]["all-lamps-group"] = true
          emptiedGroups[id]["all-plugs-group"] = true
        end
      end
    end
  end
  local emptiedByGroup = {}
  for id, groups in pairs(emptiedGroups) do
    for groupId in pairs(groups) do
      emptiedByGroup[groupId] = emptiedByGroup[groupId] or {}
      emptiedByGroup[groupId][id] = true
    end
  end
  local function addGroupHits(hits, groupId)
    local devices = emptiedByGroup[groupId]
    if devices then
      for id in pairs(devices) do
        hits[id] = true
      end
    end
  end

  -- AutomationConfig "maps": the Ha1-Ha4 bindings.
  if type(config.maps) == "table" then
    for skinId, entry in pairs(config.maps) do
      local buttons = type(entry) == "table" and entry.buttons or nil
      if type(buttons) == "table" then
        for bmapKey, events in pairs(buttons) do
          if type(events) == "table" then
            local hits, groupTargets = {}, {}
            local function visit(target)
              if type(target) ~= "table" then
                return
              end
              local tid = memberId(target.targetId)
              if tid then
                hits[tid] = true
                if target.targetType == "group" then
                  groupTargets[tostring(target.targetId)] = true
                end
              end
            end
            visit(events)
            for _, target in pairs(events) do
              visit(target)
            end
            for groupId in pairs(groupTargets) do
              addGroupHits(hits, groupId)
            end
            local label = (harness.KEY_MAP[bmapKey] or tostring(bmapKey)) ..
              " on " .. harness.remoteName(skinId)
            for id in pairs(hits) do
              if plans[id] then
                addRef(id, "maps", label)
              end
            end
          end
          keepAlive()
        end
      end
    end
  end

  -- Activity names, once: plan() rescanned the activity list per program.
  local activityNames = {}
  if type(activityList) == "table" and type(activityList.Activities) == "table" then
    for _, activity in ipairs(activityList.Activities) do
      if type(activity) == "table" then
        local key = memberId(activity["Id-"])
        if key and activityNames[key] == nil then
          if type(activity.Name) == "string" and activity.Name ~= "" then
            activityNames[key] = activity.Name
          elseif type(activity.ActivityDisplayName) == "string" and
              activity.ActivityDisplayName ~= "" then
            activityNames[key] = activity.ActivityDisplayName
          end
        end
      end
    end
  end

  -- Activity start and end steps and triggers. A program's own device
  -- list adds no alsoClears label in plan(), so it is not collected here.
  if type(config.programs) == "table" then
    for programId, program in pairs(config.programs) do
      if type(program) == "table" then
        local rules = type(program["start-end-1"]) == "table" and
          program["start-end-1"] or nil
        if rules then
          local activityId = program.activityId or programId
          local activity = activityNames[tostring(activityId)] or
            ("activity " .. tostring(activityId or "unknown"))
          local function addTriggers(triggers, labelFor)
            if type(triggers) ~= "table" then
              return
            end
            local added = {}
            for _, trigger in ipairs(triggers) do
              if type(trigger) == "table" then
                local named = {}
                local state = type(trigger.state) == "table" and trigger.state or nil
                if state then
                  local namedId = memberId(state.deviceId)
                  if namedId then named[namedId] = true end
                end
                local timer = type(trigger.timer) == "table" and trigger.timer or nil
                local when = timer and type(timer.when) == "table" and timer.when or nil
                local timerState = when and type(when.state) == "table" and when.state or nil
                if timerState then
                  local namedId = memberId(timerState.deviceId)
                  if namedId then named[namedId] = true end
                end
                for id in pairs(named) do
                  if plans[id] and not added[id] then
                    added[id] = true
                    addRef(id, "trigger", labelFor(activity, plans[id].name))
                  end
                end
              end
            end
          end
          for _, ruleId in ipairs({"start", "end"}) do
            local rule = type(rules[ruleId]) == "table" and rules[ruleId] or nil
            if rule then
              for key, step in pairs(rule) do
                if key ~= "triggers" and key ~= "when" and type(step) == "table" then
                  local id = tostring(key)
                  if plans[id] then
                    addRef(id, "activity", "the " .. activity .. " " .. ruleId ..
                      " step that " .. harness.verb(step) .. " " .. plans[id].name)
                  end
                end
              end
              addTriggers(rule.triggers, function(name, deviceName)
                return "the " .. name .. " " .. ruleId ..
                  " trigger that watches " .. deviceName
              end)
            end
          end
          addTriggers(rules.triggers, function(name, deviceName)
            return "the " .. name .. " trigger that watches " .. deviceName
          end)
        end
      end
      keepAlive()
    end
  end

  -- MapList home-control and program buttons.
  if type(mapList) == "table" and type(mapList.ButtonMaps) == "table" then
    for _, map in ipairs(mapList.ButtonMaps) do
      if type(map) == "table" and type(map.Buttons) == "table" then
        local remote = harness.remoteName(
          string.match(tostring(map.ButtonMapIdentifier or ""), "^(%d+)")
        )
        for _, button in ipairs(map.Buttons) do
          if type(button) == "table" then
            for _, field in ipairs(harness.BUTTON_FIELDS) do
              local action = button[field]
              if type(action) == "table" then
                local actionType = type(action.__type) == "string" and action.__type or ""
                if string.find(actionType, "ButtonHomeControlAction", 1, true) or
                    string.find(actionType, "ButtonProgramAction", 1, true) then
                  local hits, groupRefs = {}, {}
                  local function collect(value)
                    local refId = memberId(value)
                    if refId then
                      hits[refId] = true
                    end
                  end
                  collect(action.DeviceId)
                  collect(action.GroupId)
                  collect(action.ProgramId)
                  collect(action.SubDeviceId)
                  local groupId = memberId(action.GroupId)
                  if groupId then groupRefs[groupId] = true end
                  if type(action.Targets) == "table" then
                    for _, target in ipairs(action.Targets) do
                      if type(target) == "table" then
                        collect(target.DeviceId)
                        collect(target.GroupId)
                        collect(target.Id)
                        local targetGroup = memberId(target.GroupId)
                        if targetGroup then groupRefs[targetGroup] = true end
                      end
                    end
                  end
                  for gid in pairs(groupRefs) do
                    addGroupHits(hits, gid)
                  end
                  local label = tostring(button.ButtonKey or "a button") ..
                    " on " .. remote
                  for id in pairs(hits) do
                    if plans[id] then
                      addRef(id, "button", label)
                    end
                  end
                end
              end
            end
          end
          keepAlive()
        end
      end
    end
  end

  -- The bridge or account entry goes when nothing is left on it.
  local gatewayCounts = {}
  for id, plan in pairs(plans) do
    local device = config.devices[id]
    local gatewayId = type(device) == "table" and
      type(device.gatewayId) == "string" and device.gatewayId or nil
    if gatewayId then
      gatewayCounts[gatewayId] = (gatewayCounts[gatewayId] or 0) + 1
    end
  end
  for id, plan in pairs(plans) do
    local device = config.devices[id]
    local gatewayId = type(device) == "table" and
      type(device.gatewayId) == "string" and device.gatewayId or nil
    if gatewayId and type(config.gateways) == "table" and
        type(config.gateways[gatewayId]) == "table" then
      local gateway = config.gateways[gatewayId]
      plan.gatewayId = gatewayId
      plan.gatewayName = type(gateway.name) == "string" and gateway.name or gatewayId
      plan.gatewayLastDevice = gatewayCounts[gatewayId] == 1
      if plan.gatewayLastDevice then
        addRef(id, "gateway",
          "the " .. plan.gatewayName .. " bridge, which has no other device")
      end
    end
  end

  local order = {
    maps = 1, button = 2, activity = 3, trigger = 4, group = 5, gateway = 6
  }
  for _, plan in pairs(plans) do
    table.sort(plan.references, function(left, right)
      local leftRank = order[left.kind] or 99
      local rightRank = order[right.kind] or 99
      if leftRank ~= rightRank then
        return leftRank < rightRank
      end
      return tostring(left.label) < tostring(right.label)
    end)
  end
  return plans
end

-- Clear one device and every reference the plan found. Mutates the copies it
-- is handed; the caller snapshots and restores.
function remoteMapRepair.automationDevices.apply(config, mapList, id)
  local harness = remoteMapRepair.automationDevices
  local removed = {groups = {}, maps = {}, buttons = {}, programs = {}}
  local device = type(config.devices) == "table" and config.devices[id] or nil
  if type(device) ~= "table" then
    return removed
  end
  local gatewayId = type(device.gatewayId) == "string" and device.gatewayId or nil

  -- Groups: drop the device, then any group it emptied.
  if type(config.groups) == "table" then
    for groupId, group in pairs(config.groups) do
      if type(group) == "table" then
        for _, field in ipairs({"deviceIds", "sceneIds"}) do
          local list = type(group[field]) == "table" and group[field] or nil
          if list then
            for index = #list, 1, -1 do
              if harness.sameId(list[index], id) then
                table.remove(list, index)
              end
            end
          end
        end
      end
      keepAlive()
    end
    local emptied = {}
    for groupId, group in pairs(config.groups) do
      local left = 0
      if type(group) == "table" then
        for _, field in ipairs({"deviceIds", "sceneIds"}) do
          local list = type(group[field]) == "table" and group[field] or nil
          if list then
            left = left + #list
          end
        end
      end
      if left == 0 and not harness.KEPT_GROUPS[tostring(groupId)] then
        emptied[#emptied + 1] = groupId
      end
    end
    local lamps = config.groups["all-lamps-group"]
    local plugs = config.groups["all-plugs-group"]
    local function count(group)
      local total = 0
      if type(group) == "table" then
        for _, field in ipairs({"deviceIds", "sceneIds"}) do
          local list = type(group[field]) == "table" and group[field] or nil
          if list then
            total = total + #list
          end
        end
      end
      return total
    end
    if lamps and plugs and count(lamps) == 0 and count(plugs) == 0 then
      emptied[#emptied + 1] = "all-lamps-group"
      emptied[#emptied + 1] = "all-plugs-group"
    end
    local goneGroups = {}
    for _, groupId in ipairs(emptied) do
      if config.groups[groupId] ~= nil then
        config.groups[groupId] = nil
        goneGroups[tostring(groupId)] = true
        removed.groups[#removed.groups + 1] = groupId
      end
    end
    removed.goneGroups = goneGroups
  else
    removed.goneGroups = {}
  end

  -- AutomationConfig "maps": the events that name the device or a gone group.
  if type(config.maps) == "table" then
    for skinId, entry in pairs(config.maps) do
      local buttons = type(entry) == "table" and entry.buttons or nil
      if type(buttons) == "table" then
        for bmapKey, events in pairs(buttons) do
          if harness.mapTarget(events, id, removed.goneGroups) then
            buttons[bmapKey] = nil
            removed.maps[#removed.maps + 1] =
              harness.KEY_MAP[bmapKey] or tostring(bmapKey)
          end
          keepAlive()
        end
        if next(buttons) == nil then
          config.maps[skinId] = nil
        end
      end
    end
  end

  -- Activity start and end steps, triggers and program device lists.
  local function stripRule(rule)
    if type(rule) ~= "table" then
      return
    end
    if type(rule.triggers) == "table" then
      for index = #rule.triggers, 1, -1 do
        if harness.triggerNames(rule.triggers[index], id) then
          table.remove(rule.triggers, index)
        end
      end
      if next(rule.triggers) == nil then
        rule.triggers = nil
      end
    end
    rule[id] = nil
    local hasSetState = false
    for key in pairs(rule) do
      if key ~= "when" then
        hasSetState = true
        break
      end
    end
    return next(rule) == nil or not hasSetState
  end
  if type(config.programs) == "table" then
    for programId, program in pairs(config.programs) do
      if type(program) == "table" then
        local rules = type(program["start-end-1"]) == "table" and
          program["start-end-1"] or nil
        if rules then
          for _, ruleId in ipairs({"start", "end"}) do
            if rules[ruleId] ~= nil and stripRule(rules[ruleId]) then
              rules[ruleId] = nil
            end
          end
          if type(rules.triggers) == "table" then
            for index = #rules.triggers, 1, -1 do
              if harness.triggerNames(rules.triggers[index], id) then
                table.remove(rules.triggers, index)
              end
            end
            if next(rules.triggers) == nil then
              rules.triggers = nil
            end
          end
          if next(rules) == nil then
            config.programs[programId] = nil
            removed.programs[#removed.programs + 1] = programId
          end
        end
        if type(program.devices) == "table" then
          for index = #program.devices, 1, -1 do
            if harness.sameId(program.devices[index], id) then
              table.remove(program.devices, index)
            end
          end
          if next(program.devices) == nil then
            program.devices = nil
          end
        end
      end
      keepAlive()
    end
  end

  -- An extScene's own program and scene.
  if device.type == "extScene" then
    if type(config.scenes2) == "table" then
      config.scenes2[id] = nil
    end
    if type(config.programs) == "table" then
      config.programs[id] = nil
    end
  end

  -- MapList home-control and program buttons.
  if type(mapList) == "table" and type(mapList.ButtonMaps) == "table" then
    for _, map in ipairs(mapList.ButtonMaps) do
      if type(map) == "table" and type(map.Buttons) == "table" then
        for _, button in ipairs(map.Buttons) do
          if type(button) == "table" then
            for _, field in ipairs(harness.BUTTON_FIELDS) do
              if harness.actionNames(button[field], id, removed.goneGroups) then
                button[field] = json.null
                removed.buttons[#removed.buttons + 1] =
                  tostring(button.ButtonKey or "?") .. "." .. field
              end
            end
          end
          keepAlive()
        end
      end
    end
  end

  -- The entry, then the bridge or account when nothing is left on it.
  config.devices[id] = nil
  if gatewayId and type(config.gateways) == "table" and config.gateways[gatewayId] then
    local left = 0
    for _, other in pairs(config.devices) do
      if type(other) == "table" and other.gatewayId == gatewayId then
        left = left + 1
      end
    end
    if left == 0 then
      config.gateways[gatewayId] = nil
      removed.gateway = gatewayId
    end
  end
  return removed
end

-- The ignore list (#504): the devices removals recorded, keyed by id. The
-- parsed file is cached by its raw text so the worker loop's sweep can ask
-- every pass without re-decoding it; writers clear the cache after saving.
-- A missing or unreadable file reads as an empty list (and says so once per
-- distinct bad text), so a corrupt record can never wedge the sweep.
function remoteMapRepair.automationDevices.loadIgnored()
  local harness = remoteMapRepair.automationDevices
  local raw = readFile(harness.IGNORED_FILE)
  if raw == nil then
    harness.ignoredRaw = nil
    harness.ignoredCache = nil
    return {}
  end
  if harness.ignoredRaw == raw and harness.ignoredCache ~= nil then
    return harness.ignoredCache
  end
  harness.ignoredRaw = raw
  local ok, decoded = pcall(json.decode, raw)
  local devices = ok and type(decoded) == "table" and
    type(decoded.devices) == "table" and decoded.devices or nil
  if not devices then
    log.notice("codexactivity: home-control ignore list " ..
      harness.IGNORED_FILE .. " is unreadable; treating it as empty")
    devices = {}
  end
  harness.ignoredCache = devices
  return devices
end

function remoteMapRepair.automationDevices.saveIgnored(ignored)
  local harness = remoteMapRepair.automationDevices
  local ok, encoded = pcall(json.encode, {version = 1, devices = ignored})
  if not ok or type(encoded) ~= "string" then
    return nil, "could not encode the home-control ignore list"
  end
  local written, writeError = writeFileAtomic(harness.IGNORED_FILE, encoded)
  if not written then
    return nil, tostring(writeError or "could not write the home-control ignore list")
  end
  harness.ignoredRaw = nil
  harness.ignoredCache = nil
  return true
end

-- What restore() needs to put this device back exactly as it was: the device
-- entry itself, its bridge entry, the groups it sat in (with the list each
-- used), and an extScene's own scene and program.
function remoteMapRepair.automationDevices.ignoreEntry(config, id)
  local harness = remoteMapRepair.automationDevices
  local clone = remoteMapRepair.homeControlAutomation.cloneJson
  local device = config.devices[id]
  local entry = {
    name = type(device.name) == "string" and device.name or id,
    type = type(device.type) == "string" and device.type or "",
    manufacturer = type(device.manufacturer) == "string" and device.manufacturer or "",
    model = type(device.model) == "string" and device.model or "",
    gatewayId = type(device.gatewayId) == "string" and device.gatewayId or nil,
    device = clone(device),
    groups = {}
  }
  if entry.gatewayId and type(config.gateways) == "table" and
      type(config.gateways[entry.gatewayId]) == "table" then
    entry.gateway = clone(config.gateways[entry.gatewayId])
    entry.gatewayName = type(entry.gateway.name) == "string" and
      entry.gateway.name or entry.gatewayId
  end
  if type(config.groups) == "table" then
    for groupId, group in pairs(config.groups) do
      if type(group) == "table" then
        for _, field in ipairs({"deviceIds", "sceneIds"}) do
          local list = type(group[field]) == "table" and group[field] or nil
          if list then
            for _, member in ipairs(list) do
              if harness.sameId(member, id) then
                entry.groups[#entry.groups + 1] = {id = tostring(groupId), field = field}
                break
              end
            end
          end
        end
      end
    end
  end
  if device.type == "extScene" then
    if type(config.scenes2) == "table" and type(config.scenes2[id]) == "table" then
      entry.scenes2 = clone(config.scenes2[id])
    end
    if type(config.programs) == "table" and type(config.programs[id]) == "table" then
      entry.program = clone(config.programs[id])
    end
  end
  return entry
end

-- One ignored device as list() reports it: present in the list so it can be
-- added back, but absent from AutomationConfig, so it has no alsoClears.
function remoteMapRepair.automationDevices.ignoredListEntry(id, entry)
  if type(entry) ~= "table" then
    entry = {}
  end
  return {
    id = id,
    name = type(entry.name) == "string" and entry.name or id,
    type = type(entry.type) == "string" and entry.type or "",
    manufacturer = type(entry.manufacturer) == "string" and entry.manufacturer or "",
    model = type(entry.model) == "string" and entry.model or "",
    gatewayId = entry.gatewayId,
    gatewayName = entry.gatewayName,
    gatewayLastDevice = false,
    alsoClears = {},
    ignored = true
  }
end

-- The auto group stock common.lua addDevice would seat this device in,
-- creating it (and its LIGHTS/PLUGS companion) when it no longer exists.
-- Used only when none of the groups recorded at removal time survives.
function remoteMapRepair.automationDevices.addToAutoGroup(config, device, id)
  local harness = remoteMapRepair.automationDevices
  if type(device) ~= "table" or type(device.type) ~= "string" then
    return
  end
  if type(config.groups) ~= "table" then
    config.groups = {}
  end
  local groupType = device.type
  if string.find(groupType, "sensor$") then
    groupType = "sensor"
  end
  if groupType == "multi" then
    -- A multidevice's group comes from its plugin (Hue passes "lamp"); with
    -- no recorded group left there is nothing sound to guess here.
    return
  end
  if groupType == "lamp" and type(device.capabilities) == "table" and
      not device.capabilities.dimLevel then
    groupType = "plug"
  end
  local foundGroup
  for _, group in pairs(config.groups) do
    if type(group) == "table" and group.auto and group.all and
        group.groupType == groupType then
      foundGroup = group
      break
    end
  end
  if not foundGroup then
    local uid = "all-" .. groupType .. "s-group"
    config.groups[uid] = {
      name = harness.GROUP_NAMES[groupType] or "PLACEHOLDER",
      type = groupType,
      groupType = groupType,
      all = true,
      auto = true,
      deviceIds = {},
      sceneIds = {}
    }
    foundGroup = config.groups[uid]
    if uid == "all-lamps-group" and type(config.groups["all-plugs-group"]) ~= "table" then
      config.groups["all-plugs-group"] = {
        name = "PLUGS", type = "lamp", groupType = "plug",
        all = true, auto = true, deviceIds = {}, sceneIds = {}
      }
    elseif uid == "all-plugs-group" and type(config.groups["all-lamps-group"]) ~= "table" then
      config.groups["all-lamps-group"] = {
        name = "LIGHTS", type = "lamp", groupType = "lamp",
        all = true, auto = true, deviceIds = {}, sceneIds = {}
      }
    end
  end
  if type(foundGroup.deviceIds) ~= "table" then
    foundGroup.deviceIds = {}
  end
  for _, member in ipairs(foundGroup.deviceIds) do
    if harness.sameId(member, id) then
      return
    end
  end
  table.insert(foundGroup.deviceIds, id)
end

-- The devices the Logitech app added, each with what a removal would clear.
-- Read-only: nothing is written, so the apps can show the list and the
-- confirm sheet before anything changes.
function remoteMapRepair.automationDevices.list()
  local harness = remoteMapRepair.automationDevices
  local config, configError = resourceSnapshot("AutomationConfig")
  if not config then
    if readFile(harness.RESOURCE_DIR .. harness.AUTOMATION_FILE) == nil then
      local absent, absentIds = {}, {}
      for ignoredId in pairs(harness.loadIgnored()) do
        absentIds[#absentIds + 1] = tostring(ignoredId)
      end
      table.sort(absentIds)
      local ignored = harness.loadIgnored()
      for _, ignoredId in ipairs(absentIds) do
        absent[#absent + 1] = harness.ignoredListEntry(ignoredId, ignored[ignoredId])
      end
      return {ok = true, localOnly = true, devices = absent}
    end
    return {ok = false, localOnly = true, error = configError}
  end
  local maps = resourceSnapshot("MapList")
  local activities = resourceSnapshot("ActivityList")
  -- One pass for every device (#352): planning per device rescanned the
  -- whole MapList and program list once per device, which on Hub 1 ran
  -- past the web UI's wait while holding the writer lock.
  local plans = harness.plans(
    config.resource, maps and maps.resource or nil,
    activities and activities.resource or nil)
  local devices = {}
  local ids = {}
  for id in pairs(type(config.resource.devices) == "table" and
      config.resource.devices or {}) do
    ids[#ids + 1] = tostring(id)
  end
  table.sort(ids)
  for _, id in ipairs(ids) do
    local rawDevice = type(config.resource.devices) == "table" and config.resource.devices[id] or nil
    if type(rawDevice) == "table" and rawDevice.gatewayId == HA_FAMILY.automation.GATEWAY_ID then
      -- Melodious-owned HA automation entries are managed by the integration,
      -- not the one-by-one Logitech home-control remove list.
    else
      local plan = plans[id]
      if not plan then
        plan = harness.plan(
          config.resource, maps and maps.resource or nil,
          activities and activities.resource or nil, id)
      end
      local labels = {}
      for _, reference in ipairs(plan.references) do
        labels[#labels + 1] = reference.label
      end
      local entry = {
        id = id,
        name = plan.name,
        type = plan.type,
        manufacturer = plan.manufacturer,
        model = plan.model,
        gatewayId = plan.gatewayId,
        gatewayName = plan.gatewayName,
        gatewayLastDevice = plan.gatewayLastDevice,
        alsoClears = labels
      }
      devices[#devices + 1] = entry
      keepAlive()
    end
  end
  -- Ignored devices (#504) stay listed so they can be added back: ones the
  -- bridge has just re-added are flagged in place, and ones still absent
  -- from the config are appended from the ignore list itself.
  local ignored = harness.loadIgnored()
  local listed = {}
  for _, entry in ipairs(devices) do
    listed[entry.id] = true
    if ignored[entry.id] ~= nil then
      entry.ignored = true
    end
  end
  local absentIds = {}
  for ignoredId in pairs(ignored) do
    if not listed[tostring(ignoredId)] then
      absentIds[#absentIds + 1] = tostring(ignoredId)
    end
  end
  table.sort(absentIds)
  for _, ignoredId in ipairs(absentIds) do
    devices[#devices + 1] = harness.ignoredListEntry(ignoredId, ignored[ignoredId])
  end
  return {ok = true, localOnly = true, devices = devices}
end

-- Remove one home-control device and every reference to it.
function remoteMapRepair.automationDevices.remove(request)
  local harness = remoteMapRepair.automationDevices
  if not blockerActive() then
    return {
      ok = false,
      localOnly = true,
      error = configReady.blockerOff
    }
  end
  local id = type(request) == "table" and request.deviceId or nil
  if type(id) ~= "string" or id == "" then
    return {ok = false, localOnly = true, error = "deviceId is required"}
  end
  local configPath = harness.RESOURCE_DIR .. harness.AUTOMATION_FILE
  local mapPath = harness.RESOURCE_DIR .. harness.MAP_LIST_FILE
  local configText, mapText = readFile(configPath), readFile(mapPath)
  local oldConfig, configError = resourceSnapshot("AutomationConfig")
  if not oldConfig then
    if configText == nil then
      return {ok = true, localOnly = true, noOp = true, removed = {}, references = {}}
    end
    return {ok = false, localOnly = true, error = configError}
  end
  if type(oldConfig.resource.devices) ~= "table" or
      type(oldConfig.resource.devices[id]) ~= "table" then
    -- An unknown id changes nothing at all: no backup, no save, no reload.
    return {ok = true, localOnly = true, noOp = true, removed = {}, references = {}}
  end
  if oldConfig.resource.devices[id].gatewayId == HA_FAMILY.automation.GATEWAY_ID then
    return {
      ok = false,
      localOnly = true,
      error = "This Home Assistant device is managed by the Home Assistant integration; untick it there instead"
    }
  end
  if resources.isAnySyncInProgress() then
    return {
      ok = false,
      localOnly = true,
      error = "a Harmony sync is in progress; try again when it finishes"
    }
  end
  local oldMaps, mapError = resourceSnapshot("MapList")
  if not oldMaps then
    return {ok = false, localOnly = true, error = mapError}
  end
  local activities = resourceSnapshot("ActivityList")
  local plan = harness.plan(
    oldConfig.resource, oldMaps.resource,
    activities and activities.resource or nil, id)
  local labels = {}
  for _, reference in ipairs(plan.references) do
    labels[#labels + 1] = reference.label
  end
  if request.dryRun == true then
    return {
      ok = true, localOnly = true, dryRun = true,
      deviceId = id, name = plan.name, alsoClears = labels,
      gatewayLastDevice = plan.gatewayLastDevice
    }
  end
  if not system.isMessageRegistered("config_new") then
    return {
      ok = false,
      localOnly = true,
      error = "Harmony activity engine reload handler is unavailable"
    }
  end
  local function stillCurrent()
    return not resources.isAnySyncInProgress() and blockerActive()
  end
  -- Each save guards the file it is about to write, so the second save is not
  -- refused for the first one's own change.
  local function configCurrent()
    return stillCurrent() and readFile(configPath) == configText
  end
  local function mapCurrent()
    return stillCurrent() and readFile(mapPath) == mapText
  end
  local backupDir = configText and stillCurrent() and
    remoteMapRepair.backupResources(mapText)
  if not backupDir then
    return {
      ok = false,
      localOnly = true,
      deferred = not stillCurrent(),
      error = "could not back up current resources before removing the home-control device"
    }
  end
  -- Record the removal on the ignore list before any resource is saved
  -- (#504), so a bridge that still reports this device cannot re-add it at
  -- the next plugin start. The previous list text is put back on every
  -- rollback path below, so a failed removal records nothing.
  local previousIgnoredRaw = readFile(harness.IGNORED_FILE)
  local ignored = {}
  for ignoredId, entry in pairs(harness.loadIgnored()) do
    ignored[ignoredId] = entry
  end
  ignored[id] = harness.ignoreEntry(oldConfig.resource, id)
  local ignoredOk, ignoredError = harness.saveIgnored(ignored)
  if not ignoredOk then
    return {
      ok = false,
      localOnly = true,
      error = "could not record the removal so it would stick across a restart: " ..
        tostring(ignoredError)
    }
  end
  local function restoreIgnored()
    if previousIgnoredRaw == nil then
      os.remove(harness.IGNORED_FILE)
    else
      writeFileAtomic(harness.IGNORED_FILE, previousIgnoredRaw)
    end
    harness.ignoredRaw = nil
    harness.ignoredCache = nil
  end

  local previousConfigVersion = tonumber(digest.configVersion) or 0
  local nextConfig = remoteMapRepair.homeControlAutomation.cloneJson(oldConfig.resource)
  local nextMaps = remoteMapRepair.homeControlAutomation.cloneJson(oldMaps.resource)
  local removed = harness.apply(nextConfig, nextMaps, id)
  local mapsChanged = not sameValue(oldMaps.resource, nextMaps)

  local function restore()
    local configOk = saveResource(
      "AutomationConfig", oldConfig.resource, oldConfig.etag, oldConfig.hetag, configText)
    local mapsOk = not mapsChanged or saveResource(
      "MapList", oldMaps.resource, oldMaps.etag, oldMaps.hetag, mapText)
    pcall(engineReload.send, "config_new", {"AutomationConfig", "MapList"})
    restoreIgnored()
    digest.configVersion = previousConfigVersion
    pcall(function()
      digest:saveStateDigest()
      notifyLocalClients()
    end)
    return configOk and mapsOk
  end

  local configEtag, configHetag = localEtag(), localHetag()
  local saved, saveError, stale = saveResource(
    "AutomationConfig", nextConfig, configEtag, configHetag, nil, configCurrent)
  if saved and mapsChanged then
    tokenCounter = tokenCounter + 1
    saved, saveError, stale = saveResource(
      "MapList", nextMaps, localEtag(), localHetag(), nil, mapCurrent)
  end
  if not saved then
    if stale then
      restoreIgnored()
      return {ok = false, localOnly = true, deferred = true, error = saveError}
    end
    local restored = restore()
    return {
      ok = false,
      localOnly = true,
      rolledBack = restored and true or false,
      error = saveError
    }
  end
  local sent, reloaded = pcall(
    engineReload.send, "config_new", {"AutomationConfig", "MapList"})
  if not sent or reloaded ~= true then
    local restored = restore()
    return {
      ok = false,
      localOnly = true,
      rolledBack = restored and true or false,
      error = "Harmony engine rejected the home-control device reload"
    }
  end
  local engineReady = publishLocalRevision()
  log.notice("codexactivity: removed home-control device " .. tostring(plan.name) ..
    " (" .. id .. ")" ..
    (#labels > 0 and ("; also cleared " .. table.concat(labels, ", ")) or "") ..
    (removed.gateway and ("; removed bridge " .. tostring(removed.gateway)) or "") ..
    " [backup: " .. backupDir .. "]")
  return {
    ok = true,
    localOnly = true,
    reloaded = true,
    ignored = true,
    deviceId = id,
    name = plan.name,
    removed = removed,
    references = plan.references,
    alsoClears = labels,
    gatewayRemoved = removed.gateway,
    activityEngineReady = engineReady,
    backupDir = backupDir,
    configVersion = digest.configVersion
  }
end

-- Restore a removed device (#504): clear its ignore record and restore the
-- removal snapshot with bridge/group seats, without waiting for rediscovery.
-- An already-readded device keeps its place. Do not recreate cleared button
-- or activity references; those were the user's assignments, not the device's.
function remoteMapRepair.automationDevices.restore(request)
  local harness = remoteMapRepair.automationDevices
  local clone = remoteMapRepair.homeControlAutomation.cloneJson
  if not blockerActive() then
    return {
      ok = false,
      localOnly = true,
      error = configReady.blockerOff
    }
  end
  local id = type(request) == "table" and request.deviceId or nil
  if type(id) ~= "string" or id == "" then
    return {ok = false, localOnly = true, error = "deviceId is required"}
  end
  local ignoredLoaded = harness.loadIgnored()
  local entry = ignoredLoaded[id]
  if type(entry) ~= "table" then
    return {
      ok = true, localOnly = true, noOp = true, restored = false,
      deviceId = id, removed = {}, references = {}, alsoClears = {}
    }
  end
  local name = type(entry.name) == "string" and entry.name or id
  local configPath = harness.RESOURCE_DIR .. harness.AUTOMATION_FILE
  local mapPath = harness.RESOURCE_DIR .. harness.MAP_LIST_FILE
  local configText, mapText = readFile(configPath), readFile(mapPath)
  local oldConfig, configError = resourceSnapshot("AutomationConfig")
  if not oldConfig and configText ~= nil then
    return {ok = false, localOnly = true, error = configError}
  end

  local previousIgnoredRaw = readFile(harness.IGNORED_FILE)
  local ignored = {}
  for ignoredId, kept in pairs(ignoredLoaded) do
    if tostring(ignoredId) ~= id then
      ignored[ignoredId] = kept
    end
  end
  -- The record is the only thing that keeps the bridge plugin from re-adding
  -- the device, so it must survive every failure below. It is cleared only
  -- after the device is back in AutomationConfig (restoreIgnored puts it
  -- back if the write itself fails).
  local function restoreIgnored()
    if previousIgnoredRaw == nil then
      os.remove(harness.IGNORED_FILE)
    else
      writeFileAtomic(harness.IGNORED_FILE, previousIgnoredRaw)
    end
    harness.ignoredRaw = nil
    harness.ignoredCache = nil
  end
  local function clearIgnored()
    local cleared, clearError = harness.saveIgnored(ignored)
    if not cleared then
      restoreIgnored()
      return false, "could not clear the recorded removal: " .. tostring(clearError)
    end
    return true
  end

  if not oldConfig then
    -- No AutomationConfig to put the device into; clearing the record is
    -- the whole restore, and the next discovery recreates the rest.
    local cleared, clearError = clearIgnored()
    if not cleared then
      return {ok = false, localOnly = true, error = clearError}
    end
    return {
      ok = true, localOnly = true, restored = true, reloaded = false,
      deviceId = id, name = name, removed = {}, references = {}, alsoClears = {}
    }
  end
  if resources.isAnySyncInProgress() then
    return {
      ok = false,
      localOnly = true,
      deferred = true,
      error = "a Harmony sync is in progress; try again when it finishes"
    }
  end
  local devicePresent = type(oldConfig.resource.devices) == "table" and
    type(oldConfig.resource.devices[id]) == "table"
  local snapshot = type(entry.device) == "table" and entry.device or nil
  local changed = not devicePresent and snapshot ~= nil
  local nextConfig = clone(oldConfig.resource)
  if changed then
    -- Build the whole restored config first: an error in here (a bad
    -- snapshot, a group that cannot be recreated) must not cost the ignore
    -- record, so the record is still cleared only after the save below.
    local built, buildError = pcall(function()
      if type(nextConfig.devices) ~= "table" then
        nextConfig.devices = {}
      end
      local device = clone(snapshot)
      nextConfig.devices[id] = device
      -- The bridge entry goes back too when the removal took the last device
      -- on it, so the plugin finds its gateway again at the next start.
      local gatewayId = type(device.gatewayId) == "string" and device.gatewayId or
        (type(entry.gatewayId) == "string" and entry.gatewayId or nil)
      if gatewayId and type(entry.gateway) == "table" then
        if type(nextConfig.gateways) ~= "table" then
          nextConfig.gateways = {}
        end
        if type(nextConfig.gateways[gatewayId]) ~= "table" then
          nextConfig.gateways[gatewayId] = clone(entry.gateway)
        end
      end
      if device.type == "extScene" then
        if type(nextConfig.scenes2) ~= "table" then
          nextConfig.scenes2 = {}
        end
        if type(entry.scenes2) == "table" then
          nextConfig.scenes2[id] = clone(entry.scenes2)
        else
          nextConfig.scenes2[id] = {name = name, type = "external"}
        end
        if type(nextConfig.programs) ~= "table" then
          nextConfig.programs = {}
        end
        if type(entry.program) == "table" then
          nextConfig.programs[id] = clone(entry.program)
        else
          nextConfig.programs[id] = {
            activityId = id,
            disabled = false,
            devices = {id},
            ["start-end-1"] = {
              start = {[id] = {on = true}},
              ["end"] = {[id] = {on = false}},
              triggers = {}
            }
          }
        end
      end
      -- Its recorded group seats first, in the lists they were taken from;
      -- a group that no longer exists falls back to the stock auto group.
      local seated = false
      if type(entry.groups) == "table" and type(nextConfig.groups) == "table" then
        for _, seat in ipairs(entry.groups) do
          if type(seat) == "table" and
              (seat.field == "deviceIds" or seat.field == "sceneIds") then
            local group = nextConfig.groups[tostring(seat.id or "")]
            if type(group) == "table" then
              if type(group[seat.field]) ~= "table" then
                group[seat.field] = {}
              end
              local listed = false
              for _, member in ipairs(group[seat.field]) do
                if harness.sameId(member, id) then
                  listed = true
                  break
                end
              end
              if not listed then
                table.insert(group[seat.field], id)
              end
              seated = true
            end
          end
        end
      end
      if not seated then
        harness.addToAutoGroup(nextConfig, device, id)
      end
    end)
    if not built then
      return {
        ok = false,
        localOnly = true,
        error = "could not restore the device into the home-control configuration: " ..
          tostring(buildError)
      }
    end
  end
  if not changed then
    return {
      ok = true, localOnly = true, restored = true, reloaded = false,
      deviceId = id, name = name, removed = {}, references = {}, alsoClears = {}
    }
  end
  if not system.isMessageRegistered("config_new") then
    restoreIgnored()
    return {
      ok = false,
      localOnly = true,
      error = "Harmony activity engine reload handler is unavailable"
    }
  end
  local function stillCurrent()
    return not resources.isAnySyncInProgress() and blockerActive()
  end
  local function configCurrent()
    return stillCurrent() and readFile(configPath) == configText
  end
  local backupDir = configText and stillCurrent() and
    remoteMapRepair.backupResources(mapText)
  if not backupDir then
    restoreIgnored()
    return {
      ok = false,
      localOnly = true,
      deferred = not stillCurrent(),
      error = "could not back up current resources before restoring the home-control device"
    }
  end
  local previousConfigVersion = tonumber(digest.configVersion) or 0
  local function restoreResources()
    local configOk = saveResource(
      "AutomationConfig", oldConfig.resource, oldConfig.etag, oldConfig.hetag, configText)
    pcall(engineReload.send, "config_new", {"AutomationConfig", "MapList"})
    restoreIgnored()
    digest.configVersion = previousConfigVersion
    pcall(function()
      digest:saveStateDigest()
      notifyLocalClients()
    end)
    return configOk
  end
  local saved, saveError, stale = saveResource(
    "AutomationConfig", nextConfig, localEtag(), localHetag(), nil, configCurrent)
  if not saved then
    if stale then
      return {ok = false, localOnly = true, deferred = true, error = saveError}
    end
    local restored = restoreResources()
    return {
      ok = false,
      localOnly = true,
      rolledBack = restored and true or false,
      error = saveError
    }
  end
  -- The device is in AutomationConfig now, so the record that kept the
  -- bridge plugin from re-adding it can go. If that write fails, put the
  -- config back too: a record left behind would sweep the restored device
  -- out again on the next pass.
  local cleared, clearError = clearIgnored()
  if not cleared then
    local restored = restoreResources()
    return {
      ok = false,
      localOnly = true,
      rolledBack = restored and true or false,
      error = clearError
    }
  end
  local sent, reloaded = pcall(
    engineReload.send, "config_new", {"AutomationConfig", "MapList"})
  if not sent or reloaded ~= true then
    local restored = restoreResources()
    return {
      ok = false,
      localOnly = true,
      rolledBack = restored and true or false,
      error = "Harmony engine rejected the home-control device reload"
    }
  end
  local engineReady = publishLocalRevision()
  log.notice("codexactivity: restored home-control device " .. tostring(name) ..
    " (" .. id .. ") [backup: " .. backupDir .. "]")
  return {
    ok = true,
    localOnly = true,
    restored = true,
    reloaded = true,
    deviceId = id,
    name = name,
    removed = {},
    references = {},
    alsoClears = {},
    activityEngineReady = engineReady,
    backupDir = backupDir,
    configVersion = digest.configVersion
  }
end

-- Keep removed devices removed (#504): an ignored device back in
-- AutomationConfig is cleared again from the worker loop. The bridge entry
-- stays even when the swept device was its last. Returns nil when there was
-- nothing to sweep.
function remoteMapRepair.automationDevices.checkIgnored()
  local harness = remoteMapRepair.automationDevices
  if (harness.sweepCooldownTicks or 0) > 0 then
    harness.sweepCooldownTicks = harness.sweepCooldownTicks - 1
    return nil
  end
  if not blockerActive() then
    return nil
  end
  local ignored = harness.loadIgnored()
  if next(ignored) == nil then
    return nil
  end
  if resources.isAnySyncInProgress() or
      not system.isMessageRegistered("config_new") then
    return nil
  end
  local configPath = harness.RESOURCE_DIR .. harness.AUTOMATION_FILE
  local mapPath = harness.RESOURCE_DIR .. harness.MAP_LIST_FILE
  local configText, mapText = readFile(configPath), readFile(mapPath)
  local oldConfig = resourceSnapshot("AutomationConfig")
  if not oldConfig or type(oldConfig.resource.devices) ~= "table" then
    return nil
  end
  local present = {}
  for id in pairs(ignored) do
    local dev = oldConfig.resource.devices[id]
    if type(dev) == "table" and dev.gatewayId ~= HA_FAMILY.automation.GATEWAY_ID then
      present[#present + 1] = tostring(id)
    end
  end
  if #present == 0 then
    return nil
  end
  -- A queued writer request goes first (#549): the sweep below backs up both
  -- resources, saves them and reloads the engine, and a bridge that re-adds
  -- the device after every reload would otherwise keep this pass busy while
  -- request children wait out their 120 s and the hub answers "hub busy".
  if readFile(REQUEST_FILE) ~= nil then
    return nil
  end
  table.sort(present)
  local function stillCurrent()
    return not resources.isAnySyncInProgress() and blockerActive()
  end
  local function configCurrent()
    return stillCurrent() and readFile(configPath) == configText
  end
  local function mapCurrent()
    return stillCurrent() and readFile(mapPath) == mapText
  end
  local function defer(error)
    harness.sweepCooldownTicks = 40
    log.notice("codexactivity: ignored home-control device sweep deferred: " ..
      tostring(error))
    return {ok = false, localOnly = true, deferred = true, error = error}
  end
  -- If the files already changed under us (a bridge discovery is mid-write),
  -- do not spend a backup on a save that can only go stale; the deferred
  -- retry starts from a stable read instead (#549).
  if not configCurrent() then
    return defer("home-control configuration changed before the ignored-device sweep could start")
  end
  local backupDir = configText and stillCurrent() and
    remoteMapRepair.backupResources(mapText)
  if not backupDir then
    return defer("could not back up current resources before sweeping ignored home-control devices")
  end
  local previousConfigVersion = tonumber(digest.configVersion) or 0
  local clone = remoteMapRepair.homeControlAutomation.cloneJson
  local nextConfig = clone(oldConfig.resource)
  local oldMaps = resourceSnapshot("MapList")
  local nextMaps = oldMaps and clone(oldMaps.resource) or nil
  local swept = {}
  for _, id in ipairs(present) do
    if type(nextConfig.devices) == "table" and
        type(nextConfig.devices[id]) == "table" then
      local gatewayId = type(nextConfig.devices[id].gatewayId) == "string" and
        nextConfig.devices[id].gatewayId or nil
      local gatewayCopy = gatewayId and type(nextConfig.gateways) == "table" and
        type(nextConfig.gateways[gatewayId]) == "table" and
        clone(nextConfig.gateways[gatewayId]) or nil
      local removed = harness.apply(nextConfig, nextMaps, id)
      if removed.gateway and gatewayCopy and type(nextConfig.gateways) == "table" then
        nextConfig.gateways[gatewayId] = gatewayCopy
      end
      swept[#swept + 1] = id
    end
    keepAlive()
  end
  local mapsChanged = nextMaps ~= nil and not sameValue(oldMaps.resource, nextMaps)
  local function restore()
    local configOk = saveResource(
      "AutomationConfig", oldConfig.resource, oldConfig.etag, oldConfig.hetag, configText)
    local mapsOk = not mapsChanged or saveResource(
      "MapList", oldMaps.resource, oldMaps.etag, oldMaps.hetag, mapText)
    pcall(engineReload.send, "config_new", {"AutomationConfig", "MapList"})
    digest.configVersion = previousConfigVersion
    pcall(function()
      digest:saveStateDigest()
      notifyLocalClients()
    end)
    return configOk and mapsOk
  end
  local function fail(error, rolledBack)
    harness.sweepCooldownTicks = 40
    log.notice("codexactivity: ignored home-control device sweep failed: " ..
      tostring(error))
    return {
      ok = false, localOnly = true, rolledBack = rolledBack and true or false,
      error = error
    }
  end
  local saved, saveError, stale = saveResource(
    "AutomationConfig", nextConfig, localEtag(), localHetag(), nil, configCurrent)
  if not saved then
    if stale then
      return defer(saveError)
    end
    return fail(saveError, restore())
  end
  if mapsChanged then
    tokenCounter = tokenCounter + 1
    saved, saveError, stale = saveResource(
      "MapList", nextMaps, localEtag(), localHetag(), nil, mapCurrent)
    if not saved then
      if stale then
        return defer(saveError)
      end
      return fail(saveError, restore())
    end
  end
  local sent, reloaded = pcall(
    engineReload.send, "config_new", {"AutomationConfig", "MapList"})
  if not sent or reloaded ~= true then
    return fail("Harmony engine rejected the home-control device reload", restore())
  end
  local engineReady = publishLocalRevision()
  log.notice("codexactivity: kept removed home-control device(s) " ..
    table.concat(swept, ", ") ..
    " out after a bridge re-discovery [backup: " .. backupDir .. "]")
  -- Cool down after a successful sweep too (#549): if the bridge plugin
  -- re-adds the device on every refresh, sweeping on the next pass would
  -- repeat the backup + saves + engine reload indefinitely and starve the
  -- writer requests this loop exists to answer. ~2 min still catches a
  -- re-discovery promptly; 40 ticks (20 s) cover the failure paths above.
  harness.sweepCooldownTicks = 240
  return {
    ok = true,
    localOnly = true,
    removed = swept,
    reloaded = true,
    activityEngineReady = engineReady,
    backupDir = backupDir,
    configVersion = digest.configVersion
  }
end

-- Home Assistant entities projected into AutomationConfig.json under one
-- Melodious-owned gateway (haautomation). Stored on HA_FAMILY (no new local)
-- so haSetFrom and commitHaDevices can call it before remoteMapRepair.
HA_FAMILY.automation = {
  GATEWAY_ID = "melodious-ha",
  GATEWAY_TYPE = "haautomation",
  GATEWAY_NAME = "Home Assistant",
  CONFIG_FILE = "/data/codex/ha-automation.json",
  RESOURCE_DIR = "/data/resources/",
  AUTOMATION_FILE = "AutomationConfig.json",
  MAX_ENTITIES = 128,
  -- Generic domain -> stock automation mapping. Follow-up domains (cover,
  -- binary_sensor, sensor, scene, script, climate, lock) slot in here.
  DOMAINS = {
    light = {type = "lamp", defaultClass = "bulb", allowDim = true},
    switch = {type = "lamp", defaultClass = "plug", allowDim = false},
    input_boolean = {type = "lamp", defaultClass = "plug", allowDim = false},
  },
  TYPES = {lamp = true},
  CLASSES = {bulb = true, plug = true},
  RETAIN_REF_KINDS = {maps = true, button = true, activity = true, trigger = true},
  initChecked = false,
  repairCooldownTicks = 0,
  lastConfigRaw = nil,
  lastAutoRaw = nil,
}

function HA_FAMILY.automation.udnFor(entity)
  local h = 5381
  for i = 1, #entity do
    h = (h * 131 + string.byte(entity, i)) % 4294967296
  end
  return string.format("melha-%08x", h)
end

function HA_FAMILY.automation.validate(rawList, webhook)
  local auto = HA_FAMILY.automation
  local items = haList(rawList)
  if not items or #items > auto.MAX_ENTITIES then
    return nil, "automation must be a list of at most " .. auto.MAX_ENTITIES .. " entities"
  end
  local cleanWebhook = haWebhook(webhook)
  if #items > 0 and not cleanWebhook then
    return nil, "webhook must be a plain http:// URL the hub can reach"
  end
  local devices, seenEntity, seenUdn = {}, {}, {}
  for i, raw in ipairs(items) do
    if type(raw) ~= "table" then
      return nil, "automation entry " .. i .. " must be an object"
    end
    local entity = haValue(raw.entity, 128)
    if not entity or not string.match(entity, "^[a-z0-9_]+%.[a-z0-9_]+$") then
      return nil, "automation entry " .. i .. " needs an entity ID such as light.kitchen"
    end
    if seenEntity[entity] then
      return nil, "automation entity " .. entity .. " is listed twice"
    end
    local domain = string.match(entity, "^([a-z0-9_]+)%.")
    local mapping = domain and auto.DOMAINS[domain] or nil
    if not mapping then
      return nil, entity .. ": domain " .. tostring(domain or "") .. " is not supported for remote home controls"
    end
    local name = haLabel(raw.name, 64)
    if not name then
      return nil, entity .. ": name must be 1-64 characters without quotes or backslashes"
    end
    local devType = raw.type == nil and mapping.type or tostring(raw.type)
    if not auto.TYPES[devType] or devType ~= mapping.type then
      return nil, entity .. ": type " .. devType .. " is not valid for " .. domain
    end
    local devClass = raw.class == nil and mapping.defaultClass or tostring(raw.class)
    if not auto.CLASSES[devClass] then
      return nil, entity .. ": class " .. devClass .. " is not in the supported vocabulary"
    end
    local dimLevel = false
    if raw.dimLevel ~= nil then
      if type(raw.dimLevel) ~= "boolean" then
        return nil, entity .. ": dimLevel must be a boolean"
      end
      if raw.dimLevel and not mapping.allowDim then
        return nil, entity .. ": dimLevel is not supported for " .. domain
      end
      dimLevel = raw.dimLevel
    end
    local model = (raw.model == nil or raw.model == json.null) and domain or haLabel(raw.model, 64)
    if not model then
      return nil, entity .. ": model must be 1-64 characters without quotes or backslashes"
    end
    local udn = auto.udnFor(entity)
    if seenUdn[udn] then
      return nil, entity .. ": identifier collided with " .. seenUdn[udn]
    end
    seenEntity[entity] = true
    seenUdn[udn] = entity
    devices[#devices + 1] = {
      udn = udn,
      entity = entity,
      domain = domain,
      name = name,
      type = devType,
      class = devClass,
      dimLevel = dimLevel,
      model = model,
    }
  end
  table.sort(devices, function(a, b) return a.entity < b.entity end)
  return {webhook = cleanWebhook, devices = devices}
end

function HA_FAMILY.automation.deviceEntry(spec, ts)
  return {
    type = spec.type,
    gatewayId = HA_FAMILY.automation.GATEWAY_ID,
    name = spec.name,
    manufacturer = HA_MANUFACTURER,
    model = spec.model,
    gatewayDeviceId = spec.entity,
    capabilities = {
      class = spec.class,
      dimUpDown = false,
      dimLevel = spec.dimLevel,
      temp = false,
      hueSat = false,
      xy = false,
      battery = false,
      edit = 0,
    },
    ts = ts,
  }
end

function HA_FAMILY.automation.sameDevice(a, b)
  if type(a) ~= "table" or type(b) ~= "table" then
    return false
  end
  local ac = copyValue(a)
  local bc = copyValue(b)
  ac.ts = nil
  bc.ts = nil
  return sameValue(ac, bc)
end

function HA_FAMILY.automation.groupIdFor(device)
  if type(device) ~= "table" then return nil end
  if device.type == "lamp" then
    if type(device.capabilities) == "table" and device.capabilities.dimLevel == true then
      return "all-lamps-group"
    end
    return "all-plugs-group"
  end
  return nil
end

function HA_FAMILY.automation.ensureSeat(config, device, udn)
  local wantedGroup = HA_FAMILY.automation.groupIdFor(device)
  local changed = false
  if type(config.groups) == "table" then
    for _, gid in ipairs({"all-lamps-group", "all-plugs-group"}) do
      if gid ~= wantedGroup then
        local grp = config.groups[gid]
        if type(grp) == "table" and type(grp.deviceIds) == "table" then
          for idx = #grp.deviceIds, 1, -1 do
            if remoteMapRepair.automationDevices.sameId(grp.deviceIds[idx], udn) then
              table.remove(grp.deviceIds, idx)
              changed = true
            end
          end
        end
      end
    end
  end
  local already = false
  if wantedGroup and type(config.groups) == "table" and type(config.groups[wantedGroup]) == "table" then
    local list = config.groups[wantedGroup].deviceIds
    if type(list) == "table" then
      for _, member in ipairs(list) do
        if remoteMapRepair.automationDevices.sameId(member, udn) then
          already = true
          break
        end
      end
    end
  end
  if not already then
    remoteMapRepair.automationDevices.addToAutoGroup(config, device, udn)
    changed = true
  end
  return changed
end

function HA_FAMILY.automation.prepare(specSet, oldConfigResource, mapList, activityList, existingConfigFile)
  local auto = HA_FAMILY.automation
  local clone = remoteMapRepair.homeControlAutomation.cloneJson
  local result = {
    gatewayId = auto.GATEWAY_ID,
    changed = false,
    count = #specSet.devices,
    added = {},
    updated = {},
    removed = {},
    retained = {},
    unchanged = 0,
  }
  local oldRaw = type(existingConfigFile) == "string" and existingConfigFile or nil
  local oldDecoded
  if oldRaw then
    local ok, parsed = pcall(json.decode, oldRaw)
    if ok and type(parsed) == "table" then
      oldDecoded = parsed
    end
  end
  local nextConfig
  if type(oldConfigResource) == "table" then
    nextConfig = clone(oldConfigResource)
  elseif #specSet.devices > 0 then
    nextConfig = {
      gateways = {}, devices = {}, groups = {}, maps = {},
      programs = {}, scenes = {}, scenes2 = {}, unknownDevices = {},
    }
  else
    return {
      result = result,
      nextConfig = nil,
      configChanged = false,
      desiredJson = nil,
      desiredChanged = false,
      shouldRemoveConfig = oldRaw ~= nil,
      shouldNudge = false,
    }
  end
  if type(nextConfig.gateways) ~= "table" then nextConfig.gateways = {} end
  if type(nextConfig.devices) ~= "table" then nextConfig.devices = {} end
  if type(nextConfig.groups) ~= "table" then nextConfig.groups = {} end
  local now = math.floor(tonumber(os.time()) or 0)
  local wanted = {}
  local desiredDevices = {}
  local gatewayChanged = false
  local seatChanged = false
  local desiredGw = {
    id = auto.GATEWAY_ID,
    udn = auto.GATEWAY_ID,
    type = auto.GATEWAY_TYPE,
    name = auto.GATEWAY_NAME,
    status = "ok",
  }
  if #specSet.devices > 0 and not sameValue(nextConfig.gateways[auto.GATEWAY_ID], desiredGw) then
    nextConfig.gateways[auto.GATEWAY_ID] = desiredGw
    gatewayChanged = true
  end
  for _, spec in ipairs(specSet.devices) do
    local existing = nextConfig.devices[spec.udn]
    if existing ~= nil and (type(existing) ~= "table" or existing.gatewayId ~= auto.GATEWAY_ID) then
      return nil, spec.entity .. ": AutomationConfig ID " .. spec.udn .. " belongs to another gateway"
    end
    local entry = auto.deviceEntry(spec, type(existing) == "table" and existing.ts or now)
    if existing == nil then
      nextConfig.devices[spec.udn] = entry
      auto.ensureSeat(nextConfig, entry, spec.udn)
      result.added[#result.added + 1] = spec.name
      seatChanged = true
    elseif auto.sameDevice(existing, entry) then
      if auto.ensureSeat(nextConfig, existing, spec.udn) then
        seatChanged = true
      end
      result.unchanged = result.unchanged + 1
    else
      entry.ts = now
      nextConfig.devices[spec.udn] = entry
      if auto.ensureSeat(nextConfig, entry, spec.udn) then
        seatChanged = true
      end
      result.updated[#result.updated + 1] = spec.name
    end
    wanted[spec.udn] = true
    desiredDevices[#desiredDevices + 1] = {
      entity = spec.entity,
      name = spec.name,
      type = spec.type,
      class = spec.class,
      dimLevel = spec.dimLevel,
      model = spec.model,
    }
    keepAlive()
  end
  local ownedIds = {}
  for id, dev in pairs(nextConfig.devices) do
    if type(dev) == "table" and dev.gatewayId == auto.GATEWAY_ID and not wanted[tostring(id)] then
      ownedIds[#ownedIds + 1] = tostring(id)
    end
  end
  table.sort(ownedIds)
  for _, id in ipairs(ownedIds) do
    local dev = nextConfig.devices[id]
    local plan = remoteMapRepair.automationDevices.plan(nextConfig, mapList, activityList, id)
    local usedBy = {}
    for _, ref in ipairs(plan.references) do
      if auto.RETAIN_REF_KINDS[ref.kind] then
        usedBy[#usedBy + 1] = ref.label
      end
    end
    if #usedBy > 0 then
      if not sameValue(nextConfig.gateways[auto.GATEWAY_ID], desiredGw) then
        nextConfig.gateways[auto.GATEWAY_ID] = desiredGw
        gatewayChanged = true
      end
      if auto.ensureSeat(nextConfig, dev, id) then
        seatChanged = true
      end
      result.retained[#result.retained + 1] = {
        id = id,
        entity = type(dev.gatewayDeviceId) == "string" and dev.gatewayDeviceId or id,
        name = plan.name,
        usedBy = usedBy,
      }
      desiredDevices[#desiredDevices + 1] = {
        entity = type(dev.gatewayDeviceId) == "string" and dev.gatewayDeviceId or id,
        name = plan.name,
        type = type(dev.type) == "string" and dev.type or "lamp",
        class = type(dev.capabilities) == "table" and dev.capabilities.class or "plug",
        dimLevel = type(dev.capabilities) == "table" and dev.capabilities.dimLevel == true or false,
        model = type(dev.model) == "string" and dev.model or "light",
      }
    else
      remoteMapRepair.automationDevices.apply(nextConfig, nil, id)
      result.removed[#result.removed + 1] = plan.name
    end
    keepAlive()
  end
  table.sort(desiredDevices, function(a, b) return a.entity < b.entity end)
  local remaining = 0
  for _, dev in pairs(nextConfig.devices) do
    if type(dev) == "table" and dev.gatewayId == auto.GATEWAY_ID then
      remaining = remaining + 1
    end
  end
  if remaining == 0 and nextConfig.gateways[auto.GATEWAY_ID] ~= nil then
    nextConfig.gateways[auto.GATEWAY_ID] = nil
    gatewayChanged = true
  end
  result.count = remaining
  local configChanged = #result.added > 0 or #result.updated > 0 or
    #result.removed > 0 or gatewayChanged or seatChanged
  local webhook = specSet.webhook
  if not webhook and oldDecoded and type(oldDecoded.webhook) == "string" then
    webhook = haWebhook(oldDecoded.webhook)
  end
  local desiredObj, desiredJson, desiredChanged, shouldRemoveConfig
  if remaining > 0 then
    desiredObj = {version = 1, webhook = webhook, devices = desiredDevices}
    local sameFile = type(oldDecoded) == "table" and
      oldDecoded.version == 1 and
      oldDecoded.webhook == webhook and
      sameValue(oldDecoded.devices, desiredDevices)
    if not sameFile then
      local ok, enc = pcall(json.encode, desiredObj)
      if not ok then
        return nil, "could not encode Home Assistant automation config: " .. tostring(enc)
      end
      desiredJson = enc
      desiredChanged = true
    else
      desiredChanged = false
    end
    shouldRemoveConfig = false
  else
    desiredChanged = false
    shouldRemoveConfig = oldRaw ~= nil
  end
  result.changed = configChanged or desiredChanged or shouldRemoveConfig
  return {
    result = result,
    nextConfig = nextConfig,
    configChanged = configChanged,
    desiredJson = desiredJson,
    desiredChanged = desiredChanged,
    shouldRemoveConfig = shouldRemoveConfig,
    shouldNudge = remaining > 0,
  }
end

function HA_FAMILY.automation.planCommit(specSet, mapList, activityList)
  local auto = HA_FAMILY.automation
  local configPath = auto.RESOURCE_DIR .. auto.AUTOMATION_FILE
  local oldConfigText = readFile(configPath)
  local oldConfig, configError = resourceSnapshot("AutomationConfig")
  if not oldConfig and oldConfigText ~= nil then
    return nil, configError or "could not read AutomationConfig"
  end
  local plan, err = auto.prepare(
    specSet, oldConfig and oldConfig.resource or nil, mapList, activityList,
    readFile(auto.CONFIG_FILE)
  )
  if not plan then
    return nil, err
  end
  plan.oldConfig = oldConfig
  plan.oldConfigText = oldConfigText
  return plan
end

function HA_FAMILY.automation.noteCommitted(plan)
  local auto = HA_FAMILY.automation
  if plan and plan.desiredChanged then
    auto.lastConfigRaw = plan.desiredJson
  elseif plan and plan.shouldRemoveConfig then
    auto.lastConfigRaw = nil
  end
  auto.lastAutoRaw = nil
  auto.initChecked = false
end

function HA_FAMILY.automation.nudgeInit()
  if not blockerActive() or not system.isMessageRegistered("init_plugin") then
    return false
  end
  local status, _, config = resources.getResource("AutomationConfig")
  if tostring(status) ~= "200" or type(config) ~= "table" then
    return false
  end
  local gateways = type(config.gateways) == "table" and config.gateways or {}
  local gw = gateways[HA_FAMILY.automation.GATEWAY_ID]
  if type(gw) == "table" and gw.type == HA_FAMILY.automation.GATEWAY_TYPE and gw.status == "ok" then
    local automation = require("tasks.automation.apihandler.automation")
    if not automation.isPluginInitialized(HA_FAMILY.automation.GATEWAY_TYPE) then
      if system.broadcastMessage("init_plugin", HA_FAMILY.automation.GATEWAY_TYPE) == false then
        error("init_plugin broadcast failed")
      end
    end
    return true
  end
  return false
end

function HA_FAMILY.automation.initialize()
  local auto = HA_FAMILY.automation
  if auto.initChecked or not blockerActive() or not configReady.state() or
      not system.isMessageRegistered("init_plugin") then
    return
  end
  auto.nudgeInit()
  auto.initChecked = true
end

-- Recover Melodious-owned entries if a stock Hue whole-file PUT dropped them
-- (§5.2 risk 1). Steady-state passes only compare raw text.
function HA_FAMILY.automation.checkRepair()
  local auto = HA_FAMILY.automation
  if (auto.repairCooldownTicks or 0) > 0 then
    auto.repairCooldownTicks = auto.repairCooldownTicks - 1
    return nil
  end
  if not blockerActive() or resources.isAnySyncInProgress() or
      not system.isMessageRegistered("config_new") or readFile(REQUEST_FILE) ~= nil then
    return nil
  end
  local cfgRaw = readFile(auto.CONFIG_FILE)
  if type(cfgRaw) ~= "string" then
    auto.lastConfigRaw = nil
    auto.lastAutoRaw = nil
    return nil
  end
  local autoPath = auto.RESOURCE_DIR .. auto.AUTOMATION_FILE
  local autoRaw = readFile(autoPath)
  if cfgRaw == auto.lastConfigRaw and autoRaw == auto.lastAutoRaw then
    return nil
  end
  local okCfg, cfg = pcall(json.decode, cfgRaw)
  if not okCfg or type(cfg) ~= "table" or type(cfg.devices) ~= "table" or #cfg.devices == 0 then
    auto.lastConfigRaw = cfgRaw
    auto.lastAutoRaw = autoRaw
    return nil
  end
  local missing = false
  local okAuto, curAuto = false, nil
  if type(autoRaw) == "string" then
    okAuto, curAuto = pcall(json.decode, autoRaw)
  end
  if not okAuto or type(curAuto) ~= "table" or type(curAuto.gateways) ~= "table" or
      type(curAuto.gateways[auto.GATEWAY_ID]) ~= "table" or type(curAuto.devices) ~= "table" then
    missing = true
  else
    for _, item in ipairs(cfg.devices) do
      local udn = type(item) == "table" and type(item.entity) == "string" and auto.udnFor(item.entity) or nil
      if udn and type(curAuto.devices[udn]) ~= "table" then
        missing = true
        break
      end
    end
  end
  if not missing then
    auto.lastConfigRaw = cfgRaw
    auto.lastAutoRaw = autoRaw
    return nil
  end
  local specSet, valErr = auto.validate(cfg.devices, cfg.webhook)
  if not specSet then
    auto.repairCooldownTicks = 40
    log.notice("codexactivity: HA automation repair skipped invalid config:", tostring(valErr))
    return nil
  end
  local oldConfig = resourceSnapshot("AutomationConfig")
  if oldConfig == nil and autoRaw ~= nil then
    auto.repairCooldownTicks = 40
    return nil
  end
  local oldMaps = resourceSnapshot("MapList")
  local activities = resourceSnapshot("ActivityList")
  local plan, planErr = auto.prepare(
    specSet, oldConfig and oldConfig.resource or nil,
    oldMaps and oldMaps.resource or nil,
    activities and activities.resource or nil, cfgRaw
  )
  if not plan or not plan.configChanged then
    auto.lastConfigRaw = cfgRaw
    auto.lastAutoRaw = autoRaw
    return nil
  end
  local mapText = readFile(auto.RESOURCE_DIR .. "MapList.json")
  if not (readFile(autoPath) == autoRaw and mapText and remoteMapRepair.backupResources(mapText)) then
    auto.repairCooldownTicks = 40
    return nil
  end
  local function stillCurrent()
    return not resources.isAnySyncInProgress() and blockerActive() and readFile(autoPath) == autoRaw
  end
  local saved, saveErr = saveResource(
    "AutomationConfig", plan.nextConfig, localEtag(), localHetag(), nil, stillCurrent
  )
  if not saved then
    auto.repairCooldownTicks = 40
    log.notice("codexactivity: HA automation repair save deferred:", tostring(saveErr))
    return nil
  end
  local sent, reloaded = pcall(engineReload.send, "config_new", {"AutomationConfig"})
  if not sent or reloaded ~= true then
    if oldConfig then
      saveResource("AutomationConfig", oldConfig.resource, oldConfig.etag, oldConfig.hetag, autoRaw)
    end
    pcall(engineReload.send, "config_new", {"AutomationConfig"})
    auto.repairCooldownTicks = 40
    log.notice("codexactivity: HA automation repair reload failed")
    return nil
  end
  publishLocalRevision()
  auto.lastConfigRaw = cfgRaw
  auto.lastAutoRaw = readFile(autoPath)
  pcall(auto.nudgeInit)
  log.notice("codexactivity: restored Melodious HA automation entries after external AutomationConfig write")
  return {ok = true, localOnly = true, restored = true}
end

-- Activity start steps (#294). The patches below install once per engine
-- run, are no-ops without the engine modules, and fall back to stock on any
-- failure.
--
-- fireCommandsList: stock drops every later step when one returns
-- 503/500/507. The wrap runs each remaining step, logs it, and returns the
-- first such code after all ran. The button-press path calls through.
--
-- getCommands: logs a step that queues nothing, and an activity delay zeroed
-- by the dummy-activity flag. A state step (SetValue, ForceValue, SetChannel)
-- that queues nothing is logged as "no change": on stop the engine asks for
-- Power=Off a second time after the leave pass.
--
-- startActivity: logs each error callback and the result, since the engine's
-- own lines miss the Logs panel's filter.
--
-- Every line here is log.notice on purpose: on this engine log.warning and
-- log.error also send SIGUSR2, which writes a crash log to flash and blocks
-- the engine (works/log.lua dolog), so a warning per step stalled the stop
-- sequence by about half a second per device (#294).
remoteMapRepair.activitySteps = {}

-- Activity start/stop outcomes for MQTT (#291): the newest records in RAM as
-- JSON (one record per line) for codexmqtt. "Sent" means handed to the engine,
-- not that a device obeyed. Hand-build JSON because json.encode uses hash-order
-- keys and cannot distinguish an empty list from an empty object.
remoteMapRepair.activitySteps.outcome = {
  file = "/var/volatile/codex-activity-outcome.json",
  keep = 8,
  maxFailed = 16,
  repeatSeconds = 2,
}

function remoteMapRepair.activitySteps.outcome.enc(value)
  if value == nil then
    return "null"
  end
  return json.encode(value)
end

-- Error text can echo a request URL, and a Home Assistant webhook URL holds
-- a secret: drop any URL, control characters and excess length.
function remoteMapRepair.activitySteps.outcome.clean(text)
  if text == nil then
    return nil
  end
  text = tostring(text):gsub("%a[%w+.%-]*://[^%s]*", "<url>"):gsub("%c+", " ")
  return string.sub(text, 1, 120)
end

-- The records kept so far, read back once per run so the sequence carries on
-- after a plugin restart that left the file in place.
function remoteMapRepair.activitySteps.outcome.load()
  local outcome = remoteMapRepair.activitySteps.outcome
  outcome.lines = {}
  outcome.seq = 0
  local data = readFile(outcome.file)
  if type(data) ~= "string" then
    return
  end
  for line in string.gmatch(data, "[^\n]+") do
    local record = string.match(line, '^({"seq":%d+,.*}),?$')
    local seq = record and tonumber(string.match(record, '^{"seq":(%d+),'))
    if seq then
      outcome.lines[#outcome.lines + 1] = record
      if seq > outcome.seq then
        outcome.seq = seq
      end
    end
  end
  while #outcome.lines > outcome.keep do
    table.remove(outcome.lines, 1)
  end
end

-- build(seq, ts) returns the record text. Returns true once it is on disk.
function remoteMapRepair.activitySteps.outcome.append(build)
  local outcome = remoteMapRepair.activitySteps.outcome
  if outcome.lines == nil then
    outcome.load()
  end
  local seq = outcome.seq + 1
  local ts = math.floor(tonumber(os.time()) or 0)
  local record = build(string.format("%.0f", seq), string.format("%.0f", ts))
  outcome.seq = seq
  outcome.lines[#outcome.lines + 1] = record
  while #outcome.lines > outcome.keep do
    table.remove(outcome.lines, 1)
  end
  local text = '{"seq":' .. string.format("%.0f", seq) .. ',"records":[\n' ..
    table.concat(outcome.lines, ",\n") .. "\n]}\n"
  -- Write beside the file and rename over it: the reader sees the old file
  -- or the new one, never half of one.
  local temporary = outcome.file .. ".new"
  local f = io.open(temporary, "wb")
  if not f then
    return nil, "could not open outcome file"
  end
  local wrote = f:write(text)
  local closed = f:close()
  if not wrote or not closed then
    os.remove(temporary)
    return nil, "could not write outcome file"
  end
  if not os.rename(temporary, outcome.file) then
    os.remove(outcome.file)
    if not os.rename(temporary, outcome.file) then
      os.remove(temporary)
      return nil, "could not publish outcome file"
    end
  end
  return true
end

-- A step that failed during the run now in progress. A no-op outside a start
-- or stop (button presses, Home Assistant pushes).
function remoteMapRepair.activitySteps.outcome.noteFailed(deviceId, device, command, code)
  local run = remoteMapRepair.activitySteps.run
  if run == nil then
    return
  end
  run.count = run.count + 1
  if #run.failed < remoteMapRepair.activitySteps.outcome.maxFailed then
    local label = type(device) == "table" and device.label or nil
    run.failed[#run.failed + 1] = { deviceId = deviceId, device = label, command = command, code = code }
  end
end

-- Notes a failed send during a start, then passes the engine's results
-- through untouched, however many it returned.
function remoteMapRepair.activitySteps.outcome.noteSend(deviceId, device, command, result, err, ...)
  if err == 503 or err == 500 or err == "503" or err == "500" then
    remoteMapRepair.activitySteps.outcome.noteFailed(deviceId, device, command, tonumber(err))
  end
  return result, err, ...
end

-- The activity's name, when the engine's account has been seen.
function remoteMapRepair.activitySteps.outcome.activityName(activityId)
  if tostring(activityId) == "-1" then
    return "PowerOff"
  end
  local account = engineAccount
  local activity = type(account) == "table" and type(account.activities) == "table" and
    account.activities[tostring(activityId)] or nil
  if type(activity) == "table" and type(activity.label) == "string" and activity.label ~= "" then
    return activity.label
  end
  return nil
end

-- Called when a start or stop ends (the engine's finished callback, or the
-- last error when the engine gave up before one). ok means the engine ended
-- with 200 and no step failed: a stop that carried on past a failed power-off
-- still ends 200, so the failed steps decide.
function remoteMapRepair.activitySteps.outcome.finish(run, code, text)
  local outcome = remoteMapRepair.activitySteps.outcome
  local codeNumber = tonumber(code)
  local ok = codeNumber == 200 and run.count == 0
  local failed = {}
  for i, step in ipairs(run.failed) do
    failed[i] = '{"deviceId":' .. outcome.enc(step.deviceId) .. ',"device":' .. outcome.enc(step.device) ..
      ',"command":' .. outcome.enc(step.command) .. ',"code":' .. outcome.enc(step.code) .. "}"
  end
  return outcome.append(function(seq, ts)
    return '{"seq":' .. seq .. ',"ts":' .. ts .. ',"type":"activity","what":' .. outcome.enc(run.what) ..
      ',"activityId":' .. outcome.enc(run.activityId) ..
      ',"activity":' .. outcome.enc(outcome.activityName(run.activityId)) ..
      ',"ok":' .. tostring(ok) ..
      ',"errorCode":' .. outcome.enc(codeNumber or code) ..
      ',"error":' .. outcome.enc(outcome.clean(text)) ..
      ',"failedSteps":' .. string.format("%.0f", run.count) ..
      ',"failed":[' .. table.concat(failed, ",") .. "]}"
  end)
end

-- A failed or discarded call to Home Assistant (HA_FAMILY.callLog.sink).
-- The same failure repeated inside a couple of seconds, as a held button
-- produces, is recorded once.
function remoteMapRepair.activitySteps.outcome.haFailed(info)
  local outcome = remoteMapRepair.activitySteps.outcome
  local key = tostring(info.deviceId) .. "\n" .. tostring(info.command) .. "\n" .. tostring(info.code)
  local now = tonumber(os.time()) or 0
  if outcome.lastHaKey == key and outcome.lastHaAt ~= nil and now - outcome.lastHaAt < outcome.repeatSeconds then
    return true
  end
  outcome.lastHaKey = key
  outcome.lastHaAt = now
  return outcome.append(function(seq, ts)
    return '{"seq":' .. seq .. ',"ts":' .. ts .. ',"type":"ha_call_failed"' ..
      ',"device":' .. outcome.enc(info.device) .. ',"deviceId":' .. outcome.enc(info.deviceId) ..
      ',"command":' .. outcome.enc(info.command) .. ',"origin":' .. outcome.enc(info.origin) ..
      ',"code":' .. outcome.enc(info.code) .. "}"
  end)
end

function remoteMapRepair.activitySteps.isStateStep(name)
  return name == "SetValue" or name == "ForceValue" or name == "SetChannel"
end

-- Held activity and sequence steps (#248): Duration in ms on a step. The
-- stock reader honours it only on a device's IRPressAction, so these wraps
-- copy it onto activity and sequence actions. The engine blocks for the
-- whole hold, so it is capped at 5 s. Notice-level logging only, as above.
remoteMapRepair.activitySteps.holdMaxMs = 5000

function remoteMapRepair.activitySteps.holdDuration(value)
  if type(value) ~= "number" or value ~= value or value <= 0 then
    return nil
  end
  if value > remoteMapRepair.activitySteps.holdMaxMs then
    return remoteMapRepair.activitySteps.holdMaxMs
  end
  return value
end

function remoteMapRepair.activitySteps.activityAction(original)
  return function(jaction)
    local action = original(jaction)
    if type(action) == "table" and type(action.parameters) == "table" and
        action.name == "SendCommand" and type(jaction) == "table" and
        string.find(tostring(jaction.__type or ""), "CommandActivityAction", 1, true) then
      local hold = remoteMapRepair.activitySteps.holdDuration(jaction.Duration)
      if hold ~= nil then
        action.parameters.Duration = hold
      end
    end
    return action
  end
end

function remoteMapRepair.activitySteps.sequenceActions(original)
  return function(jactions)
    local actions = original(jactions)
    if type(actions) == "table" and type(jactions) == "table" then
      -- Stock keeps one action per Order and sorts by it; line the parsed
      -- actions back up with their source steps the same way. Any mismatch
      -- leaves the stock result untouched.
      local byOrder = {}
      local orders = {}
      for _, jaction in ipairs(jactions) do
        if type(jaction) == "table" and type(jaction.Order) == "number" and
            byOrder[jaction.Order] == nil then
          byOrder[jaction.Order] = jaction
          orders[#orders + 1] = jaction.Order
        elseif type(jaction) == "table" and type(jaction.Order) == "number" then
          byOrder[jaction.Order] = jaction
        end
      end
      table.sort(orders)
      if #orders == #actions then
        for i, order in ipairs(orders) do
          local jaction = byOrder[order]
          local action = actions[i]
          if type(action) == "table" and type(action.parameters) == "table" and
              action.name == "SendCommand" and
              string.find(tostring(jaction.__type or ""), "ButtonCommandAction", 1, true) then
            local hold = remoteMapRepair.activitySteps.holdDuration(jaction.Duration)
            if hold ~= nil then
              action.parameters.Duration = hold
            end
          end
        end
      end
    end
    return actions
  end
end

-- Held steps parsed before these wrappers were installed lack Duration, and
-- an ActivityList-only reload leaves them tapping. Once per boot, reload
-- ActivityList and MapList so the wrapped reader reparses them; copying
-- Duration instead needs the account learned from that very reload.
function remoteMapRepair.activitySteps.bootReload()
  local steps = remoteMapRepair.activitySteps
  if steps.bootChecked then
    return
  end
  local aStatus, _, activities = resources.getResource("ActivityList")
  local mStatus, _, maps = resources.getResource("MapList")
  if tostring(aStatus or "") ~= "200" or tostring(mStatus or "") ~= "200" then
    return
  end
  steps.bootChecked = true
  local function hasHold(actions, typeName)
    if type(actions) ~= "table" then
      return false
    end
    for _, jaction in ipairs(actions) do
      if type(jaction) == "table" and
          string.find(tostring(jaction.__type or ""), typeName, 1, true) and
          steps.holdDuration(jaction.Duration) ~= nil then
        return true
      end
    end
    return false
  end
  local held = false
  if type(activities) == "table" and type(activities.Activities) == "table" then
    for _, activity in ipairs(activities.Activities) do
      if type(activity) == "table" and
          (hasHold(activity.EnterActions, "CommandActivityAction") or
           hasHold(activity.LeaveActions, "CommandActivityAction")) then
        held = true
        break
      end
    end
  end
  if not held and type(maps) == "table" and type(maps.ButtonMaps) == "table" then
    for _, map in ipairs(maps.ButtonMaps) do
      if type(map) == "table" and type(map.Sequences) == "table" then
        for _, sequence in ipairs(map.Sequences) do
          if type(sequence) == "table" and hasHold(sequence.Actions, "ButtonCommandAction") then
            held = true
            break
          end
        end
      end
      if held then
        break
      end
    end
  end
  if held then
    local asked = requestResourceReload("ActivityList")
    asked = requestResourceReload("MapList") and asked
    if asked then
      log.notice("codexactivity: reloading activities and maps once for held steps loaded before this plugin started")
    else
      steps.bootChecked = nil
    end
  end
end

function remoteMapRepair.activitySteps.stepLabel(command)
  local kind = "command"
  local name, deviceId
  if type(command) == "table" then
    if command.delay ~= nil and (command.deviceId == nil or command.deviceId == "") then
      kind = "delay"
    end
    name = command.name
    deviceId = command.deviceId
  end
  if type(name) ~= "string" or name == "" then
    name = kind
  end
  return kind, tostring(name), tostring(deviceId or "-")
end

function remoteMapRepair.activitySteps.fireCommands(original)
  return function(commandsList, devices, params, protocols, args)
    if type(original) ~= "function" or type(commandsList) ~= "table" then
      return original(commandsList, devices, params, protocols, args)
    end
    -- #464: stock's leave and sequence passes call fireCommandsList with no
    -- protocols, so ipmanager drops network-device commands (IR and
    -- Bluetooth never read it). Use the account's protocols captured at
    -- config load, else the last table a caller handed us.
    if protocols ~= nil then
      remoteMapRepair.activitySteps.lastProtocols = protocols
    elseif type(engineAccount) == "table" and type(engineAccount.protocols) == "table" then
      protocols = engineAccount.protocols
    else
      protocols = remoteMapRepair.activitySteps.lastProtocols
    end
    if params ~= nil then
      -- Button-press path: stock fires one command and returns. Pass the
      -- whole list through untouched, logging only the outcome.
      local kind, name, deviceId = remoteMapRepair.activitySteps.stepLabel(commandsList[1])
      log.notice("codexactivity: activity step started: step 1/" ..
        tostring(#commandsList) .. " " .. kind .. " name=" .. name .. " device=" .. deviceId)
      local result, err, errStr, failingDeviceId = original(commandsList, devices, params, protocols, args)
      if err ~= nil and err ~= 200 and err ~= "200" then
        log.notice("codexactivity: activity step failed: " .. kind .. " name=" .. name ..
          " device=" .. deviceId .. " err=" .. tostring(err) .. " (" .. tostring(errStr) .. ")")
      else
        log.notice("codexactivity: activity step sent: " .. kind .. " name=" .. name .. " device=" .. deviceId)
      end
      return result, err, errStr, failingDeviceId
    end
    -- Activity path: run the original once per step so a 503/500/507 from
    -- one step cannot silently drop the remaining ones.
    local steps = {}
    for i = 1, #commandsList do
      steps[i] = commandsList[i]
    end
    local firstResult, firstErr, firstErrStr, firstDeviceId
    local total = #steps
    for i = 1, total do
      local command = steps[i]
      local kind, name, deviceId = remoteMapRepair.activitySteps.stepLabel(command)
      log.notice("codexactivity: activity step started: step " ..
        tostring(i) .. "/" .. tostring(total) .. " " .. kind .. " name=" .. name .. " device=" .. deviceId)
      if kind == "delay" and type(command) == "table" and command.delay ~= nil then
        log.notice("codexactivity: activity step sleeping " .. tostring(command.delay) .. " ms")
      end
      -- Re-raise like stock if the call itself errors: the caller sees what it
      -- would have seen without Melodious, and the log above names the step.
      local called, result, err, errStr, failingDeviceId = pcall(
        original, {command}, devices, nil, protocols, args)
      if not called then
        error(result)
      end
      if err == 503 or err == 500 or err == 507 then
        log.notice("codexactivity: activity step failed: step " .. tostring(i) .. "/" ..
          tostring(total) .. " " .. kind .. " name=" .. name .. " device=" .. deviceId ..
          " err=" .. tostring(err) .. " (" .. tostring(errStr) .. "); continuing")
        if kind == "command" then
          remoteMapRepair.activitySteps.outcome.noteFailed(deviceId, type(devices) == "table" and devices[deviceId] or nil, name, tonumber(err))
        end
        if firstErr == nil then
          firstResult, firstErr, firstErrStr, firstDeviceId = result, err, errStr, failingDeviceId
        end
      elseif err ~= nil and err ~= 200 and err ~= "200" then
        log.notice("codexactivity: activity step failed: step " .. tostring(i) .. "/" ..
          tostring(total) .. " " .. kind .. " name=" .. name .. " device=" .. deviceId ..
          " err=" .. tostring(err) .. " (" .. tostring(errStr) .. ")")
        if kind == "command" then
          remoteMapRepair.activitySteps.outcome.noteFailed(deviceId, type(devices) == "table" and devices[deviceId] or nil, name, tonumber(err))
        end
      else
        log.notice("codexactivity: activity step sent: step " .. tostring(i) .. "/" ..
          tostring(total) .. " " .. kind .. " name=" .. name .. " device=" .. deviceId)
      end
    end
    local stop = remoteMapRepair.activitySteps.stopping
    if firstErr ~= nil and stop ~= nil then
      -- A stop's leave steps (Bluetooth power-offs, disconnects): stock
      -- abandons the whole stop on 503/500 ("Error in firing leave
      -- commands"); the failure is logged above and the stop carries on.
      stop.failed = (stop.failed or 0) + 1
      return true, 200, "OK"
    end
    if firstErr ~= nil then
      return firstResult, firstErr, firstErrStr, firstDeviceId
    end
    return true, 200, "OK"
  end
end

-- Why a state step (power, input, channel) built no command, for the log
-- line (#552: a script device on manual power ran nothing and said nothing
-- useful). Reads the engine's own device the way stock getStateCommands does.
function remoteMapRepair.activitySteps.whyNoCommand(name, parameters, device, priorState)
  local value = tostring(parameters.Value or "-")
  if name == "SetValue" and priorState ~= nil and priorState == parameters.Value then
    return "already " .. value
  end
  local stateId = parameters.State
  local properties = type(device.properties) == "table" and device.properties or {}
  if name == "SetValue" and stateId == "Power" then
    -- Stock returns before it reads any power action when ManualPower is set
    -- (a device with no power type) or, for Off, when the device is always on.
    if properties.ManualPower == "true" then
      return "skipped: the device's power is manual, so the hub sends none of its power commands"
    end
    if properties.AlwaysOn == "true" and parameters.Value == "Off" then
      return "skipped: the device is set to stay on"
    end
  end
  if name == "SetValue" and type(device.states) == "table" then
    local state = device.states[stateId]
    if type(state) ~= "table" then
      return "skipped: the device has no " .. tostring(stateId or "-") .. " setting"
    end
    if type(state.values) == "table" and parameters.Value ~= nil then
      local known = false
      for _, candidate in ipairs(state.values) do
        if candidate == parameters.Value then
          known = true
          break
        end
      end
      if not known then
        return "skipped: the device has no " .. value .. " value for " .. tostring(stateId or "-")
      end
    end
    return "skipped: the device has no command set for " .. tostring(stateId or "-") .. " " .. value
  end
  return "nothing to send"
end

function remoteMapRepair.activitySteps.getCommands(originalGetCommands)
  return function(self, device, list, stateDelay, helpStage)
    local name = type(self) == "table" and self.name or nil
    if name == "SendDelay" and type(self) == "table" and type(self.parameters) == "table" then
      local configured = tonumber(self.parameters.DelayValue)
      if configured ~= nil and configured > 0 then
        local ok, dummy = pcall(function() return digest.isDummyActivitySet() end)
        if ok and dummy == true then
          log.notice("codexactivity: activity delay step zeroed by dummy activity: " ..
            tostring(configured) .. " ms")
        end
      end
    end
    local parameters = type(self) == "table" and type(self.parameters) == "table" and self.parameters or {}
    local priorState
    if name == "SetValue" and type(device) == "table" and type(device.states) == "table" and
        parameters.State ~= nil and type(device.states[parameters.State]) == "table" then
      priorState = device.states[parameters.State].currentDiscreteState
    end
    local before = type(list) == "table" and #list or nil
    local result = originalGetCommands(self, device, list, stateDelay, helpStage)
    if type(list) == "table" and before ~= nil and #list == before and name ~= nil and name ~= "SendDelay" then
      local deviceId = parameters.DeviceId
      if device ~= nil and remoteMapRepair.activitySteps.isStateStep(name) then
        local why = remoteMapRepair.activitySteps.whyNoCommand(name, parameters, device, priorState)
        log.notice("codexactivity: activity step no change: " .. tostring(name) ..
          " " .. tostring(parameters.State or "-") .. "=" .. tostring(parameters.Value or "-") ..
          " device=" .. tostring(deviceId) .. " (" .. why .. ")")
      else
        log.notice("codexactivity: activity step skipped: " .. tostring(name) ..
          " device=" .. tostring(deviceId) .. " (device or command not found)")
      end
    end
    return result
  end
end

-- Parse "activityId=..:errorCode=..:errorString=..:deviceId=.." (the engine's
-- startActivity callback bodies) into a table.
function remoteMapRepair.activitySteps.parseBody(body)
  local fields = {}
  if type(body) ~= "string" then
    return fields
  end
  for key, value in body:gmatch("(%a+)=([^:]*)") do
    fields[key] = value
  end
  return fields
end

function remoteMapRepair.activitySteps.startActivity(original)
  return function(params, clientId, callback)
    if type(params) ~= "table" then
      return original(params, clientId, callback)
    end
    local requested = params.activityId
    local what = requested == "-1" and "stop" or "start"
    if params.verb == "helpdiscretes" then
      what = "help"
    end
    local passThrough = type(callback) == "function" and params.noResponse ~= true
    -- What this start or stop saw fail, for the outcome record (#291). Help
    -- runs and calls with no activity id get none.
    local run
    if requested ~= nil and what ~= "help" then
      run = { what = what, activityId = tostring(requested), failed = {}, count = 0 }
    end
    local function record(code, text)
      run.recorded = true
      local called, wrote, why = pcall(remoteMapRepair.activitySteps.outcome.finish, run, code, text)
      if not called or not wrote then
        -- Never let the record break the activity: log and carry on.
        log.notice("codexactivity: activity outcome not recorded: " .. tostring(called and why or wrote))
      end
    end
    local function logged(cbClientId, cmd, errorCode, errorString, body, ...)
      local fields = remoteMapRepair.activitySteps.parseBody(body)
      local code = errorCode or fields.errorCode
      local text = errorString or fields.errorString
      if type(cmd) == "string" and cmd:find("Finished", 1, true) then
        local stop = remoteMapRepair.activitySteps.stopping
        log.notice("codexactivity: activity " .. what .. " finished: activity=" .. tostring(requested) ..
          " now=" .. tostring(fields.activityId or "-") .. " errorCode=" .. tostring(code or "-") ..
          " (" .. tostring(text or "-") .. ")" ..
          (fields.deviceId and (" device=" .. fields.deviceId) or "") ..
          ((stop and (stop.failed or 0) > 0) and (" failedSteps=" .. tostring(stop.failed)) or ""))
        if run ~= nil and not run.recorded then
          record(code, text)
        end
      elseif code ~= nil and tostring(code) ~= "200" and tostring(code) ~= "100" then
        log.notice("codexactivity: activity " .. what .. " step error: activity=" .. tostring(requested) ..
          " errorCode=" .. tostring(code) .. " (" .. tostring(text or "-") .. ")" ..
          (fields.deviceId and (" device=" .. fields.deviceId) or ""))
        if run ~= nil then
          run.lastError = { code = code, text = text }
        end
      end
      if passThrough then
        return callback(cbClientId, cmd, errorCode, errorString, body, ...)
      end
    end
    if requested ~= nil and params.verb ~= "helpdiscretes" then
      log.notice("codexactivity: activity " .. what .. " requested: activity=" .. tostring(requested))
    end
    -- Reset on every call, so a stop that raised cannot leave the flag set.
    remoteMapRepair.activitySteps.stopping = nil
    remoteMapRepair.activitySteps.run = run
    if what == "stop" then
      remoteMapRepair.activitySteps.stopping = { failed = 0 }
    end
    local a, b, c, d = original(params, clientId, logged)
    remoteMapRepair.activitySteps.stopping = nil
    remoteMapRepair.activitySteps.run = nil
    -- The engine can end without a finished callback (no account, activity
    -- not found): the start did not happen, so say so with the error it gave.
    if run ~= nil and not run.recorded and run.lastError ~= nil then
      record(run.lastError.code, run.lastError.text)
    end
    return a, b, c, d
  end
end

-- Stop power-offs use startActivity's own loop, which returns on the first
-- 503/500 and leaves later devices on. Log and continue; every stop send is
-- named. Only this loop passes args.deviceId, modifier "fire" and no key latency.
function remoteMapRepair.activitySteps.sendCommand(original)
  return function(self, command, modifier, keyLatency, ipProtocol, args)
    local stop = remoteMapRepair.activitySteps.stopping
    local run = remoteMapRepair.activitySteps.run
    if run == nil or modifier ~= "fire" or keyLatency ~= nil or type(args) ~= "table" or args.deviceId == nil then
      return original(self, command, modifier, keyLatency, ipProtocol, args)
    end
    local name = type(command) == "table" and tostring(command.name or "-") or "-"
    local deviceId = tostring(type(self) == "table" and self.id or args.deviceId)
    if stop == nil then
      -- A start's own send loop (power-on and input steps): stock behaviour,
      -- the first 503/500 ends the start. Only note which step failed, and
      -- hand back exactly what the engine returned.
      return remoteMapRepair.activitySteps.outcome.noteSend(deviceId, self, name,
        original(self, command, modifier, keyLatency, ipProtocol, args))
    end
    local result, err, errStr, failingDeviceId = original(self, command, modifier, keyLatency, ipProtocol, args)
    if err == 503 or err == 500 or err == "503" or err == "500" then
      remoteMapRepair.activitySteps.outcome.noteFailed(deviceId, self, name, tonumber(err))
      stop.failed = (stop.failed or 0) + 1
      log.notice("codexactivity: activity stop step failed: command name=" .. name .. " device=" .. deviceId ..
        " err=" .. tostring(err) .. " (" .. tostring(errStr) .. "); continuing")
      return true, 200, "OK", failingDeviceId
    end
    log.notice("codexactivity: activity stop step sent: command name=" .. name .. " device=" .. deviceId)
    return result, err, errStr, failingDeviceId
  end
end

function remoteMapRepair.activitySteps.install()
  -- A failed hub-to-Home-Assistant call lands in the same outcome file.
  HA_FAMILY.callLog.sink = remoteMapRepair.activitySteps.outcome.haFailed
  local handlerOk, handler = pcall(require, "tasks.harmonyengine.apihandler.activity")
  if handlerOk and type(handler) == "table" and not handler.codexStepHook and
      type(handler.fireCommandsList) == "function" then
    handler.fireCommandsList = remoteMapRepair.activitySteps.fireCommands(handler.fireCommandsList)
    handler.codexStepHook = true
  end
  if handlerOk and type(handler) == "table" and not handler.codexOutcomeHook and
      type(handler.startActivity) == "function" then
    handler.startActivity = remoteMapRepair.activitySteps.startActivity(handler.startActivity)
    handler.codexOutcomeHook = true
  end
  local deviceOk, deviceClass = pcall(require, "tasks.harmonyengine.model.device")
  if deviceOk and type(deviceClass) == "table" and not deviceClass.codexStopHook and
      type(deviceClass.sendCommand) == "function" then
    deviceClass.sendCommand = remoteMapRepair.activitySteps.sendCommand(deviceClass.sendCommand)
    deviceClass.codexStopHook = true
  end
  local actionOk, actionClass = pcall(require, "tasks.harmonyengine.model.action")
  if actionOk and type(actionClass) == "table" and not actionClass.codexStepHook and
      type(actionClass.getCommands) == "function" then
    actionClass.getCommands = remoteMapRepair.activitySteps.getCommands(actionClass.getCommands)
    actionClass.codexStepHook = true
  end
  local readerOk, reader = pcall(require, "tasks.harmonyengine.loader.userconfigreader")
  if readerOk and type(reader) == "table" and not reader.codexHoldHook then
    local held = false
    if type(reader.getActivityAction) == "function" then
      reader.getActivityAction = remoteMapRepair.activitySteps.activityAction(reader.getActivityAction)
      held = true
    end
    if type(reader.getSequenceActions) == "function" then
      reader.getSequenceActions = remoteMapRepair.activitySteps.sequenceActions(reader.getSequenceActions)
      held = true
    end
    if held then
      reader.codexHoldHook = true
      log.notice("codexactivity: held activity and sequence steps installed")
    end
  end
  return (handlerOk and handler.codexStepHook == true) or
    (actionOk and actionClass.codexStepHook == true) or
    (readerOk and type(reader) == "table" and reader.codexHoldHook == true)
end

-- One-time repair + SetValue hook for HA one-action devices (runs after load).
;(function(oa)
  local function tab(v) return type(v) == "table" end
  local function usable() return blockerActive() and not resources.isAnySyncInProgress() end
  local function fail(e, rb, def) return {ok = false, localOnly = true, error = e, rolledBack = rb, deferred = def} end
  local function noOp() return {ok = true, localOnly = true, noOp = true, repaired = {}} end
  local function pv(ps, k)
    if tab(ps) then for _, p in ipairs(ps) do if tab(p) and p.Key == k and type(p.Value) == "string" then return p.Value end end end
  end
  local function match(ent, val, name, untyped)
    local al, act
    if type(val) == "string" then al, act = val:match("^([^:]+):(.+)$") end
    if al then
      if al:match("^[a-z0-9_]+%.[a-z0-9_]+$") then ent, val = al, act
      else return untyped and oa.actions[act] and name or nil end
    elseif untyped and ent == nil then return oa.actions[val] and name or nil end
    local d = type(ent) == "string" and ent:match("^([a-z0-9_]+)%.")
    if d and oa.domains[d] == val then return name end
  end
  oa.paramValue, oa.matchValue = pv, match
  function oa.entryCommand(e)
    local cs = isHaDevice(e, HA_FAMILY) and e.Commands
    local c = tab(cs) and #cs == 1 and cs[1]
    local v = tab(c) and type(c.Name) == "string" and c.Name ~= "" and pv(c.Parameters, "{c}")
    return v and match(haEntityOf(e), v, c.Name, false) or nil
  end
  function oa.repair()
    if not usable() then return fail("deferred", nil, true) end
    local old = readFile(DEVICE_LIST_FILE)
    if old == nil then return noOp() end
    local snap, rErr = resourceSnapshot("DeviceList")
    if not snap then return fail(rErr or "read failed") end
    local ok, dl = pcall(json.decode, old); keepAlive()
    if not ok or not tab(dl) or not tab(dl.DevicesWithFeatures) then return fail("decode failed") end
    local rep = {}
    for i, e in ipairs(dl.DevicesWithFeatures) do
      if i % 16 == 0 then keepAlive() end
      local act = oa.entryCommand(e)
      local ex = act and tab(e.DeviceFeatures) and featureOf(e, "PowerFeature") or nil
      if act and (not ex or ex.PowerTypeId == 0 or ex.PowerTypeId == 3) then
        local f = powerFeatureOf(e)
        f.PowerTypeId, f.PowerOnActions, f.PowerOffActions, f.PowerToggleActions = 1, pressActions(act), pressActions(nil), pressActions(nil)
        if f.PowerOnDelay == nil then
          f.PowerOnDelay, f.DefaultPowerOnDelay, f.IsPowerAlwaysOn, f.IsPoweredOnBetweenActivities = 0, 0, false, false
        end
        rep[#rep + 1] = tostring(e.Device and (e.Device.Name or e.Device["Id-"]) or "?")
      end
    end
    if #rep == 0 then return noOp() end
    if not system.isMessageRegistered("config_new") then return fail("no config_new", nil, true) end
    local encOk, txt = pcall(encodeDeviceList, dl); keepAlive()
    if not encOk then return fail("encode: " .. tostring(txt)) end
    local function same() return usable() and readFile(DEVICE_LIST_FILE) == old end
    tokenCounter = tokenCounter + 1
    local etag, hetag = localEtag(), localHetag()
    local saved, sErr, stale = saveDeviceListText(txt, dl, etag, hetag, same)
    local function rb() return saveDeviceListText(old, snap.resource, snap.etag, snap.hetag) and true or false end
    if not saved then return stale and fail(sErr, nil, true) or fail(sErr, rb()) end
    local arg = needFullEngineLoad and "all" or {"DeviceList"}
    local sent, rel = pcall(engineReload.send, "config_new", arg)
    if not sent or rel ~= true then
      local r = rb(); pcall(engineReload.send, "config_new", {"DeviceList"}); return fail("reload rejected", r)
    end
    if arg == "all" then needFullEngineLoad = false end
    local ready = publishLocalRevision()
    local sum = "codexactivity: repaired Power On on " .. #rep .. " HA device(s): " .. table.concat(rep, ", ")
    log.notice(sum); remoteMapRepair.appendInitLog(sum)
    return {ok = true, localOnly = true, repaired = rep, reloaded = true, activityEngineReady = ready, configVersion = digest.configVersion, deviceEtag = etag}
  end
  function oa.checkAuto()
    if oa.bootChecked then return end
    if oa.cooldownTicks > 0 then oa.cooldownTicks = oa.cooldownTicks - 1; return end
    if not usable() or not system.isMessageRegistered("config_new") then return end
    local res = oa.repair()
    if res and res.deferred then
      oa.retryCount, oa.cooldownTicks = oa.retryCount + 1, remoteMapRepair.RETRY_COOLDOWN_TICKS
      if oa.retryCount >= remoteMapRepair.MAX_BOOT_RETRIES then
        log.notice("codexactivity: HA repair exhausted:", tostring(res.error or "")); oa.bootChecked = true
      end
      return
    end
    oa.bootChecked, oa.retryCount, oa.cooldownTicks = true, 0, 0
    if not (res and res.ok) then log.notice("codexactivity: HA repair error:", tostring(res and res.error or "")) end
  end
  function oa.isLoadedDevice(dev)
    local pr = tab(dev) and tab(dev.properties) and dev.properties
    if not pr or type(pr.uId) ~= "string" or pr.uId:sub(1, #HA_FAMILY.tag) ~= HA_FAMILY.tag or pr.ManualPower == "true" or pr.AlwaysOn == "true" then return false end
    local p = tab(dev.states) and dev.states.Power
    local ca = tab(p) and p.powerType == 1 and p.type == 1 and tab(p.changeActions) and p.changeActions
    local onL = ca and tab(ca.On) and #ca.On == 1 and (not tab(ca.Off) or #ca.Off == 0) and (not tab(p.nextActions) or #p.nextActions == 0) and tab(dev.commands) and ca.On[1]
    if not onL then return false end
    local k, cmd = next(dev.commands)
    if k == nil or next(dev.commands, k) ~= nil or not tab(cmd) or not tab(onL) or onL.name ~= "SendCommand" or not tab(onL.parameters) or onL.parameters.Command ~= cmd.name then return false end
    local val = pv(cmd.parameters, "{c}")
    return val == nil or match(pv(tab(dev.tokens) and dev.tokens.Parameters or nil, "{d}"), val, true, true) == true
  end
  function oa.ensureRepeatOn(dev)
    if not oa.isLoadedDevice(dev) then return false end
    local p = dev.states.Power
    if not tab(p.setActions) then p.setActions = {} end
    if p.setActions.On == nil then p.setActions.On = p.changeActions.On end
    return true
  end
  function oa.install()
    local function hook(m, fn, wrap)
      local ok, mod = pcall(require, m)
      if ok and tab(mod) and not mod.codexOneActionHook and type(mod[fn]) == "function" then mod[fn], mod.codexOneActionHook = wrap(mod[fn]), true; return true end
    end
    local r = hook("tasks.harmonyengine.loader.userconfigreader", "getDevicesConfiguration", function(o)
      return function(j) local ds = o(j); if tab(ds) then for _, d in pairs(ds) do oa.ensureRepeatOn(d) end end; return ds end
    end)
    local d = hook("tasks.harmonyengine.model.device", "getStateCommands", function(o)
      return function(s, id, v, l, h) if id == "Power" and v == "On" then oa.ensureRepeatOn(s) end; return o(s, id, v, l, h) end
    end)
    return (r or d) == true
  end
end)(HA_FAMILY.oneAction)

-- #307: persist each device's Input across reboots; engine memory alone makes
-- a stepping TV send the wrong number of steps after restart. Restore before
-- state commands; clients can correct it without sending. Keeping everything
-- on remoteMapRepair.trackedState adds no main-chunk local.
remoteMapRepair.trackedState = {
  file = "/data/codex/device-state.json",
  maxBytes = 65536, -- a bigger file is not ours; it is ignored
  maxNameLength = 64, -- longest input name accepted from a client
  stateId = "Input",
  -- state.TYPE.RELATIVE in tasks/harmonyengine/model/state.lua.
  relative = 2,
  -- {deviceId: {Input: value}} as the hub believes it now, and as the file
  -- last held it. A write happens only when the two differ.
  tracked = {},
  saved = {},
  loaded = false,
  -- Inside a restore: no second restore and no write.
  applying = false,
  -- Device ids whose saved input has been applied (or deliberately set) since
  -- this boot. A config reload builds new device objects; the ids keep their
  -- live values (main.lua updateDeviceStates), so they are not restored again.
  restored = {},
  -- The devices table the engine last built (loader/userconfigreader.lua).
  devices = nil,
}

-- Transport bit 64: the command goes over the network (model/device.lua).
function remoteMapRepair.trackedState.hasIp(transport)
  if type(transport) ~= "number" then
    return false
  end
  if bit then
    return bit.band(transport, 64) == 64
  end
  return math.floor(transport / 64) % 2 == 1
end

-- A device that reports its own state is left alone: an IP device (transport
-- 64, or a command that goes over the network) and a Home Assistant device
-- know what they are really on, and a remembered belief would fight that.
function remoteMapRepair.trackedState.isNetwork(device)
  local ts = remoteMapRepair.trackedState
  if type(device) ~= "table" then
    return true
  end
  if ts.hasIp(device.transport) then
    return true
  end
  if type(device.commands) == "table" then
    for _, command in pairs(device.commands) do
      if type(command) == "table" and ts.hasIp(command.transport) then
        return true
      end
    end
  end
  return string.find(string.lower(tostring(device.manufacturer or "")), "home assistant", 1, true) ~= nil
end

function remoteMapRepair.trackedState.inputStateOf(device)
  local ts = remoteMapRepair.trackedState
  if type(device) ~= "table" or type(device.states) ~= "table" then
    return nil
  end
  return device.states[ts.stateId]
end

-- What the engine believes the device is on: a relative state keeps an index
-- into its values, a discrete one the value itself (model/state.lua).
function remoteMapRepair.trackedState.valueOf(device)
  local ts = remoteMapRepair.trackedState
  local state = ts.inputStateOf(device)
  if type(state) ~= "table" then
    return nil
  end
  if state.type == ts.relative then
    local index = state.currentRelativeState
    if type(index) == "number" and type(state.values) == "table" then
      local value = state.values[index]
      if type(value) == "string" then
        return value
      end
    end
    return nil
  end
  local value = state.currentDiscreteState
  if type(value) == "string" and value ~= "" then
    return value
  end
  return nil
end

function remoteMapRepair.trackedState.listsValue(state, value)
  if type(state) ~= "table" or type(state.values) ~= "table" then
    return false
  end
  for _, item in ipairs(state.values) do
    if item == value then
      return true
    end
  end
  return false
end

function remoteMapRepair.trackedState.copy(source)
  local ts = remoteMapRepair.trackedState
  local out = {}
  for id, entry in pairs(type(source) == "table" and source or {}) do
    if type(id) == "string" and type(entry) == "table" and type(entry[ts.stateId]) == "string" then
      out[id] = {[ts.stateId] = entry[ts.stateId]}
    end
  end
  return out
end

function remoteMapRepair.trackedState.trackedValue(id)
  local entry = remoteMapRepair.trackedState.tracked[tostring(id)]
  return type(entry) == "table" and entry[remoteMapRepair.trackedState.stateId] or nil
end

-- The file, once per boot. A missing file is nothing saved yet; a corrupt or
-- oversized one is ignored with a notice and today's defaults stand.
function remoteMapRepair.trackedState.load()
  local ts = remoteMapRepair.trackedState
  if ts.loaded then
    return ts.saved
  end
  ts.loaded = true
  local raw = readFile(ts.file)
  if raw == nil then
    ts.saved = {}
    ts.tracked = {}
    return ts.saved
  end
  if #raw > ts.maxBytes then
    log.notice("codexactivity: ignoring an oversized device state file")
    ts.saved = {}
    ts.tracked = {}
    return ts.saved
  end
  local ok, decoded = pcall(json.decode, raw)
  if not ok or type(decoded) ~= "table" then
    log.notice("codexactivity: ignoring an unreadable device state file")
    ts.saved = {}
    ts.tracked = {}
    return ts.saved
  end
  ts.saved = ts.copy(decoded)
  ts.tracked = ts.copy(ts.saved)
  return ts.saved
end

-- Forget the devices the hub no longer has, so a removed device or a device
-- that started reporting its own state does not stay in the file for ever.
function remoteMapRepair.trackedState.prune()
  local ts = remoteMapRepair.trackedState
  local devices = ts.liveDevices()
  if not devices or next(devices) == nil then
    -- An empty table is a not-yet-loaded account, not a hub with no
    -- devices: pruning against it would forget every saved input.
    return
  end
  for id in pairs(ts.tracked) do
    local device = devices[id]
    if type(device) ~= "table" or ts.isNetwork(device) then
      ts.tracked[id] = nil
    end
  end
end

-- Write the snapshot only when it differs from what the file holds, so an
-- activity start that leaves every input alone costs no flash write.
function remoteMapRepair.trackedState.persist()
  local ts = remoteMapRepair.trackedState
  if ts.applying then
    return false
  end
  ts.prune()
  if sameValue(ts.tracked, ts.saved) then
    return false
  end
  local encodedOk, encoded = pcall(json.encode, ts.tracked)
  if not encodedOk or type(encoded) ~= "string" then
    log.notice("codexactivity: could not encode the device state:", tostring(encoded))
    return false
  end
  local wrote, writeError = writeFileAtomic(ts.file, encoded)
  if not wrote then
    log.notice("codexactivity: could not save the device state:", tostring(writeError))
    return false
  end
  ts.saved = ts.copy(ts.tracked)
  local count = 0
  for _ in pairs(ts.saved) do
    count = count + 1
  end
  log.notice("codexactivity: saved the tracked input of " .. count .. " device(s)")
  return true
end

-- Note what a device is believed to be on after the engine changed it.
function remoteMapRepair.trackedState.remember(device)
  local ts = remoteMapRepair.trackedState
  if ts.applying or ts.isNetwork(device) then
    return false
  end
  local id = tostring(device.id or "")
  if id == "" or type(ts.inputStateOf(device)) ~= "table" then
    return false
  end
  ts.load()
  local value = ts.valueOf(device)
  if ts.trackedValue(id) == value then
    return false
  end
  if value == nil then
    ts.tracked[id] = nil
  else
    ts.tracked[id] = {[ts.stateId] = value}
  end
  return ts.persist()
end

-- Put a device on the input the file remembers. forceState validates the value
-- against the device's live input list (model/device.lua) and sends nothing, so
-- an unknown device, an unknown state and an input that no longer exists are
-- dropped here instead of reaching the engine.
function remoteMapRepair.trackedState.applySaved(device, mark)
  local ts = remoteMapRepair.trackedState
  if ts.applying or type(device) ~= "table" then
    return false
  end
  local id = tostring(device.id or "")
  if id == "" then
    return false
  end
  ts.load()
  if mark then
    ts.restored[id] = true
  end
  local value = ts.trackedValue(id)
  if value == nil then
    return false
  end
  if ts.isNetwork(device) then
    ts.tracked[id] = nil
    return false
  end
  local state = ts.inputStateOf(device)
  if not ts.listsValue(state, value) then
    log.notice("codexactivity: device " .. id .. " no longer has the input " .. value)
    ts.tracked[id] = nil
    return false
  end
  ts.applying = true
  local ok, err = pcall(function() device:forceState(ts.stateId, value) end)
  ts.applying = false
  if not ok then
    log.notice("codexactivity: could not restore the input of device " .. id .. ":", tostring(err))
    ts.tracked[id] = nil
    return false
  end
  if ts.valueOf(device) ~= value then
    ts.tracked[id] = nil
    return false
  end
  return true
end

function remoteMapRepair.trackedState.liveDevices()
  local ts = remoteMapRepair.trackedState
  if type(engineAccount) == "table" and type(engineAccount.devices) == "table" then
    return engineAccount.devices
  end
  if type(ts.devices) == "table" then
    return ts.devices
  end
  return nil
end

-- The Input state of every device the hub tracks, as the engine now holds it.
-- A device not restored yet gets its saved input first, so the answer is what
-- the next activity start will use.
function remoteMapRepair.trackedState.status()
  local ts = remoteMapRepair.trackedState
  ts.load()
  local out = {}
  local devices = ts.liveDevices()
  if not devices or next(devices) == nil then
    -- No device table has been handed over yet: on the usual boot order
    -- the engine loads its devices before this plugin starts, so neither
    -- capture fires until the next config reload. The file's entries are
    -- the belief restored into each device before its first state command,
    -- so they are the answer until then (#307).
    for id, entry in pairs(ts.tracked) do
      out[id] = entry[ts.stateId]
    end
    return out
  end
  for id, device in pairs(devices) do
    if type(device) == "table" and not ts.isNetwork(device) and
        type(ts.inputStateOf(device)) == "table" then
      local key = tostring(id)
      if not ts.restored[key] then
        ts.applySaved(device, true)
      end
      out[key] = ts.valueOf(device) or json.null
    end
  end
  return out
end

-- SetTrackedState: tell the hub what a device is really on. No infrared, no
-- Bluetooth, no network: the engine's belief is set and saved, nothing else.
function remoteMapRepair.trackedState.set(request)
  local ts = remoteMapRepair.trackedState
  local id = normalizedId(request.deviceId)
  if not id then
    return {ok = false, localOnly = true, error = "deviceId must be a device ID"}
  end
  if request.state ~= ts.stateId then
    return {ok = false, localOnly = true, error = "only the Input state can be set"}
  end
  local value = request.value
  if type(value) ~= "string" or value == "" or #value > ts.maxNameLength then
    return {ok = false, localOnly = true, error = "value must be the name of an input"}
  end
  local devices = ts.liveDevices()
  if not devices or next(devices) == nil then
    -- No live device yet: save the correction only, restore it before the first
    -- state command and drop an invalid input; leave restored false until then.
    ts.load()
    ts.tracked[id] = {[ts.stateId] = value}
    ts.persist()
    log.notice("codexactivity: device " .. id .. " is now tracked on " .. value ..
      " (saved for the next activity start, nothing sent)")
    return {
      ok = true,
      localOnly = true,
      deviceId = id,
      state = ts.stateId,
      value = value,
      sent = false
    }
  end
  local device = devices[id]
  if type(device) ~= "table" then
    return {ok = false, localOnly = true, error = "the hub has no device " .. id}
  end
  if ts.isNetwork(device) then
    return {ok = false, localOnly = true, error = "device " .. id .. " reports its own state"}
  end
  local state = ts.inputStateOf(device)
  if type(state) ~= "table" then
    return {ok = false, localOnly = true, error = "device " .. id .. " has no inputs"}
  end
  if not ts.listsValue(state, value) then
    return {ok = false, localOnly = true, error = "device " .. id .. " has no input called " .. value}
  end
  ts.load()
  ts.restored[id] = true
  local ok, err = pcall(function() device:forceState(ts.stateId, value) end)
  if not ok then
    return {ok = false, localOnly = true, error = "the hub could not set that input: " .. tostring(err)}
  end
  if ts.valueOf(device) ~= value then
    return {ok = false, localOnly = true, error = "the hub refused that input"}
  end
  ts.remember(device)
  log.notice("codexactivity: device " .. id .. " is now tracked on " .. value .. " (nothing sent)")
  return {
    ok = true,
    localOnly = true,
    deviceId = id,
    state = ts.stateId,
    value = value,
    sent = false
  }
end

-- Restore before the engine reads the belief: the first time a device is asked
-- for its state commands this boot, the saved input is put back.
function remoteMapRepair.trackedState.wrapStateCommands(original)
  return function(self, stateId, value, list, helpStage)
    local ts = remoteMapRepair.trackedState
    if type(self) == "table" and not ts.applying then
      local id = tostring(self.id or "")
      if id ~= "" and not ts.restored[id] and type(ts.inputStateOf(self)) == "table" then
        ts.applySaved(self, true)
      end
    end
    local a, b, c, d = original(self, stateId, value, list, helpStage)
    ts.remember(self)
    return a, b, c, d
  end
end

-- A deliberate set (an activity's power-on reset, or SetTrackedState) wins over
-- the file; what it leaves behind is saved.
function remoteMapRepair.trackedState.wrapForceState(original)
  return function(self, stateId, value)
    local ts = remoteMapRepair.trackedState
    if type(self) == "table" and not ts.applying and stateId == ts.stateId then
      local id = tostring(self.id or "")
      if id ~= "" then
        ts.restored[id] = true
      end
    end
    local result = original(self, stateId, value)
    ts.remember(self)
    return result
  end
end

-- A fresh configuration load: hand back the devices with the saved inputs on.
-- On a reload the engine copies the live values onto the new objects right
-- after this returns (main.lua updateDeviceStates), so a running hub keeps
-- what it believes.
function remoteMapRepair.trackedState.wrapDevicesConfiguration(original)
  return function(jsonData)
    local devices = original(jsonData)
    local ts = remoteMapRepair.trackedState
    if type(devices) == "table" then
      ts.devices = devices
      ts.load()
      for _, device in pairs(devices) do
        if type(device) == "table" then
          ts.applySaved(device, false)
        end
      end
    end
    return devices
  end
end

function remoteMapRepair.trackedState.install()
  local ts = remoteMapRepair.trackedState
  local installed = false
  local deviceOk, deviceClass = pcall(require, "tasks.harmonyengine.model.device")
  if deviceOk and type(deviceClass) == "table" and not deviceClass.codexTrackedStateHook then
    if type(deviceClass.getStateCommands) == "function" then
      deviceClass.getStateCommands = ts.wrapStateCommands(deviceClass.getStateCommands)
      installed = true
    end
    if type(deviceClass.forceState) == "function" then
      deviceClass.forceState = ts.wrapForceState(deviceClass.forceState)
      installed = true
    end
    if installed then
      deviceClass.codexTrackedStateHook = true
    end
  end
  local readerOk, reader = pcall(require, "tasks.harmonyengine.loader.userconfigreader")
  if readerOk and type(reader) == "table" and not reader.codexTrackedStateHook and
      type(reader.getDevicesConfiguration) == "function" then
    reader.getDevicesConfiguration = ts.wrapDevicesConfiguration(reader.getDevicesConfiguration)
    reader.codexTrackedStateHook = true
    installed = true
  end
  return installed
end

local function start()
  if melodiousOff() then
    return false
  end
  stopRequested = false
  installHomeControlHooks()
  -- Before the call logging, which wraps what this installs.
  local ipSendOk, ipSendInstalled = pcall(HA_FAMILY.ipSend.install)
  if not ipSendOk then
    log.notice("codexactivity: network device send path failed:", tostring(ipSendInstalled))
  elseif ipSendInstalled then
    log.notice("codexactivity: network device send path installed for this firmware")
  end
  local haLogOk, haLogInstalled = pcall(HA_FAMILY.callLog.install)
  if not haLogOk then
    -- Warnings and errors write crash logs on the hub.
    log.notice("codexactivity: Home Assistant call logging failed:", tostring(haLogInstalled))
  elseif haLogInstalled then
    log.notice("codexactivity: Home Assistant call logging installed")
  end
  local stepsOk, stepsInstalled = pcall(remoteMapRepair.activitySteps.install)
  if not stepsOk then
    log.error("codexactivity: activity step logging failed:", tostring(stepsInstalled))
  elseif stepsInstalled then
    log.notice("codexactivity: activity step logging installed")
  end
  local oaOk, oaInst = pcall(HA_FAMILY.oneAction.install)
  if not oaOk then log.notice("codexactivity: HA repeat hook failed:", tostring(oaInst))
  elseif oaInst then log.notice("codexactivity: HA repeat hook installed") end
  local trackedOk, trackedInstalled = pcall(remoteMapRepair.trackedState.install)
  if not trackedOk then
    log.notice("codexactivity: tracked input hooks failed:", tostring(trackedInstalled))
  elseif trackedInstalled then
    log.notice("codexactivity: tracked input hooks installed")
  end
  local favoriteOk, favoriteInstalled = pcall(remoteImages.favoriteActions.install)
  if not favoriteOk then
    log.notice("codexactivity: favorite action hook failed:", tostring(favoriteInstalled))
  elseif favoriteInstalled then
    log.notice("codexactivity: favorite action hook installed")
  end
  if not workerTask then
    workerTask = system.addTask("codexactivity", workerLoop)
  end
  return workerTask ~= nil
end

function discover(self)
  if melodiousOff() then
    return {}
  end
  start()
  return {
    ["codex-activity"] = {
      id = "codex-activity",
      type = "codexactivity",
      name = "Codex Offline Activity Writer"
    }
  }
end

function pair(self, gatewayId, gateway)
  return start()
end

function monitor(self)
  if melodiousOff() then
    return
  end
  start()
  while not stopRequested and not melodiousOff() do
    system.sleep(60000)
  end
end

function status(self)
  return statusResponse()
end

function reportHaCallFailed(info)
  if type(info) ~= "table" then
    return false
  end
  return remoteMapRepair.activitySteps.outcome.haFailed(info)
end

function exit(self)
  stopRequested = true
  return true
end
