-- Stock-engine proof for held activity and sequence steps (#248 part 2):
-- Loads Logitech's stock userconfigreader.lua + model/action.lua +
-- model/device.lua from re/luaworks/ (when present locally; skipped in CI
-- where re/ is untracked) and proves:
-- 1. STOCK ALONE FAILS: a CommandActivityAction or ButtonCommandAction with
--    Duration=1500 is parsed without parameters.Duration (getActivityAction
--    and getSequenceActions never copy it; only getActionItems does, for a
--    device's IRPressAction power/input actions), so the command is sent
--    with fireIr as a plain tap.
-- 2. STOCK + MELODIOUS PATCH HOLDS: with codexactivity's reader wraps
--    installed (real payload/activity/codexactivity.lua, #294 pattern), the
--    same step carries Duration onto the command and stock device.lua holds
--    it: startIr + heartbeats + cancelIr after about 1500 ms for IR, a
--    1500 ms blockingSleep between press and release reports for a
--    Bluetooth keyboard (transport 32), and no hold for transport 64.
-- 3. BOOT GAP: the tables parsed in (1), before install, lack Duration.
--    The fix asks once per boot for an ActivityList+MapList reload when a
--    held step is on disk (and never otherwise); re-parsing through the
--    wrapped reader, as that reload does, makes them hold.
--
-- Run from repo root:
--   luajit tools/touch-validator/stock-engine-held-step-test.lua

local scriptDir = debug.getinfo(1, "S").source:match("^@(.*/)") or "./"
local repoRoot = scriptDir .. "../.."

local function fileExists(path)
  local f = io.open(path, "r")
  if f then f:close() return true end
  return false
end

local candidates = {
  repoRoot .. "/re/luaworks",
  repoRoot .. "/../re/luaworks",
}
local envDir = os.getenv("STOCK_LUAWORKS_DIR")
if envDir and envDir ~= "" then
  table.insert(candidates, 1, envDir)
end
local reRoot
for _, dir in ipairs(candidates) do
  if dir and fileExists(dir .. "/tasks/harmonyengine/model/device.lua") then
    reRoot = dir
    break
  end
end

if not reRoot then
  print("SKIP: re/luaworks not present in this checkout")
  os.exit(0)
end

package.path = reRoot .. "/?.lua;" .. package.path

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

local NULL = setmetatable({}, { __tostring = function() return "null" end })
local nowMs = 0
local irCalls, hidReports, sleeps, ipCalls = {}, {}, {}, {}
local noop = function() end
-- The resources as on disk at boot (what the resource-manager stub serves
-- codexactivity's boot-reload scan) and the reload flag file, faked in
-- section 3. bootActs/bootMaps are section 1's pre-install parses.
local diskActivities, diskMaps, bootActs, bootMaps, plugin
local flagFiles = {}
local RELOAD_FLAG = "/data/codex/reload_resources"

local function makeJiffies(ms)
  return setmetatable({ ms = ms }, {
    __sub = function(a, b)
      return { tomillis = function() return a.ms - b.ms end }
    end,
    __index = {
      tomillis = function(self) return self.ms end,
    },
  })
end

local function resetCalls()
  irCalls, hidReports, sleeps, ipCalls = {}, {}, {}, {}
end

package.preload["system"] = function()
  return {
    -- Each jiffies() reading advances 100 ms, like wall time passing while
    -- the stock IR hold loop polls (its own in-loop sleeps are dead code:
    -- `if not self.model == "Apple TV"` is never true).
    jiffies = function() nowMs = nowMs + 100; return makeJiffies(nowMs) end,
    blockingSleep = function(ms) sleeps[#sleeps + 1] = ms; nowMs = nowMs + (ms or 0) end,
    sleep = noop,
    tiggleWatchDog = noop, yield = noop,
    addTask = function() return {} end,
    killTask = noop,
    taskStatus = function() return "dead" end,
    isMessageRegistered = function() return true end,
    sendMessage = function() return true end,
    broadcastMessage = noop,
    safeCall = function(f, ...) return true, f(...) end,
    log = { loggly = {} },
    io = io,
  }
end

package.preload["json"] = function()
  return {
    null = NULL,
    encode = function() return "{}" end,
    decode = function() return {} end,
  }
end

package.preload["log"] = function()
  local logger = setmetatable({}, { __index = function() return function() end end })
  logger.loggly = {}
  return { logger = function() return logger end }
end

package.preload["tasks.harmonywebservices.core.statedigest"] = function()
  local digest = {
    configVersion = 1, stateVersion = 1,
    isDummyActivitySet = function() return false end,
    saveStateDigest = noop,
  }
  return { instance = function() return digest end }
end
package.preload["tasks.harmonywebservices.core.preferencemanager"] = function() return { mode = 3 } end
package.preload["tasks.harmonywebservices.core.session"] = function() return {} end
package.preload["tasks.harmonywebservices.core.resourcemanager"] = function()
  return {
    isAnySyncInProgress = function() return false end,
    getResource = function(name)
      if name == "ActivityList" and diskActivities then return "200", "etag-a", diskActivities end
      if name == "MapList" and diskMaps then return "200", "etag-m", diskMaps end
      return nil, "missing"
    end,
    getHubEtag = function() return nil end,
    saveResource = function() return nil, "unused" end,
  }
end
package.preload["tasks.connectserver.core.utils"] = function()
  return { broadcastEvent = noop, createResponse = function() return {} end, sendResponse = noop }
end
package.preload["tasks.crashlog.apihandler.usagelog"] = function()
  return { postDebugEvent = noop, postUsageEvent = noop, postAnalyticEvent = noop,
    setUniqueId = noop, getUniqueId = function() return nil end }
end
package.preload["tasks.harmonyengine.core.hidcodes"] = function() return { keyCodes = {} } end
package.preload["common.preferences"] = function() return {} end
package.preload["tasks.harmonyengine.core.irmanager"] = function()
  return {
    startIr = function(command) irCalls[#irCalls + 1] = { fn = "startIr", at = nowMs, name = command.name }; return true, 200, "OK" end,
    fireIr = function(command) irCalls[#irCalls + 1] = { fn = "fireIr", at = nowMs, name = command.name }; return true, 200, "OK" end,
    cancelIr = function() irCalls[#irCalls + 1] = { fn = "cancelIr", at = nowMs }; return true, 200, "OK" end,
    sendHeartBeat = function() irCalls[#irCalls + 1] = { fn = "heartBeat", at = nowMs }; return true end,
  }
end
package.preload["tasks.harmonyengine.core.bthidmanager"] = function()
  return { instance = function()
    return { isConnected = function() return false end, connect = function() return true, 200, "OK" end,
      disconnect = function() return true, 200, "OK" end, sendCommand = function() return true, 200, "OK" end }
  end }
end
package.preload["tasks.harmonyengine.core.kbdhidmanager"] = function()
  return { instance = function()
    return {
      setHidDevice = noop,
      sendHidReport = function(_, addr, dev, transport, code)
        hidReports[#hidReports + 1] = { code = code, at = nowMs }
        return { code = 200, data = { connected = true } }
      end,
    }
  end }
end
package.preload["tasks.harmonyengine.core.ipmanager"] = function()
  return {
    sendHold = noop,
    ipManagerQueue = function(params) ipCalls[#ipCalls + 1] = params; return true, 200, "OK" end,
    setChannel = noop,
  }
end

local reader = require("tasks.harmonyengine.loader.userconfigreader")
local Device = require("tasks.harmonyengine.model.device")

local function activityJson()
  return { Activities = { {
    ["Id-"] = 100, ActivityGroup = 1, Type = 1, Name = "Watch TV", ActivityOrder = 0, Roles = {},
    EnterActions = {
      { __type = "Harmony.Engine.Configuration.CommandActivityAction", ActionOrder = 0, ["DeviceId-"] = 10, CommandName = "1", Duration = 1500 },
      { __type = "Harmony.Engine.Configuration.DelayActivityAction", ActionOrder = 1, Duration = 2 },
      { __type = "Harmony.Engine.Configuration.CommandActivityAction", ActionOrder = 2, ["DeviceId-"] = 10, CommandName = "2", Duration = NULL },
    },
    LeaveActions = {
      { __type = "Harmony.Engine.Configuration.CommandActivityAction", ActionOrder = 0, ["DeviceId-"] = 10, CommandName = "3", Duration = 500 },
    },
  } } }
end

local function mapJson()
  return { ButtonMaps = { {
    __type = "Harmony.Engine.Configuration.ActivityButtonMap",
    ButtonMapIdentifier = "16417Activity100", ["ActivityId-"] = 100,
    Buttons = {},
    Sequences = { { SequenceId = 501, Name = "Open app", Actions = {
      { __type = "Harmony.Engine.Configuration.ButtonCommandAction", Order = 0, ["DeviceId-"] = 10, CommandName = "1", Duration = 1500 },
      { __type = "Harmony.Engine.Configuration.ButtonDelayAction", Order = 1, Duration = 1 },
      { __type = "Harmony.Engine.Configuration.ButtonCommandAction", Order = 2, ["DeviceId-"] = 10, CommandName = "2" },
    } } },
  } } }
end

-- A command source for stock action.lua getCommands (device:getCommand).
local function commandSource(commands)
  return {
    id = "10",
    getCommand = function(_, name) return commands[name] end,
  }
end

local IR_COMMANDS = {
  ["1"] = { name = "1", protocolId = "p1", code = "c1", deviceId = "10", delay = 0, transport = 1 },
  ["2"] = { name = "2", protocolId = "p1", code = "c2", deviceId = "10", delay = 0, transport = 1 },
  ["3"] = { name = "3", protocolId = "p1", code = "c3", deviceId = "10", delay = 0, transport = 1 },
}
local KBD_COMMANDS = {
  ["1"] = { name = "1", protocolId = "p1", code = "()(1A2B3C)()", deviceId = "10", delay = 0, transport = 32 },
}
local IP_COMMANDS = {
  ["1"] = { name = "1", protocolId = "p1", code = "KEY_1", deviceId = "10", delay = 0, transport = 64 },
}

local function commandsFor(action, source)
  local list = {}
  action:getCommands(source, list, nil, nil)
  return list
end

local function newDevice()
  local dev = Device()
  dev.id = "10"
  dev.label = "LG TV"
  dev.model = "TV"
  dev.properties.btAddress = "AA:BB"
  dev.properties.btDevice = "kbd"
  return dev
end

local function irFnNames()
  local names = {}
  for i, c in ipairs(irCalls) do names[i] = c.fn end
  return table.concat(names, ",")
end

-- == 1. Stock alone: the hold is dropped ===================================

do
  diskActivities = activityJson()
  local acts = reader.getActivitiesConfiguration(diskActivities)
  bootActs = acts
  local enter = acts["100"].enterActions
  check("stock parses the held step as SendCommand", enter[1].name == "SendCommand" and enter[1].parameters.Command == "1")
  check("stock DROPS Duration on a CommandActivityAction", enter[1].parameters.Duration == nil,
    tostring(enter[1].parameters.Duration))
  local cmds = commandsFor(enter[1], commandSource(IR_COMMANDS))
  check("stock command has no duration", cmds[1] ~= nil and cmds[1].duration == nil,
    cmds[1] and tostring(cmds[1].duration) or "no command")
  resetCalls()
  newDevice():sendCommand(cmds[1], "fire")
  check("stock sends fireIr only (a tap, no hold)", irFnNames() == "fireIr", irFnNames())

  diskMaps = mapJson()
  local maps = reader.getButtonMaps(diskMaps)
  bootMaps = maps
  local seq = maps["16417Activity100"].sequences["501"]
  check("stock DROPS Duration on a sequence ButtonCommandAction",
    seq.actions[1].parameters.Duration == nil, tostring(seq.actions[1].parameters.Duration))
end

-- == Install the real Melodious patch on the stock modules =================

do
  local handler = {
    fireCommandsList = function() return true, 200, "OK" end,
    startActivity = function() return true end,
    processButtonCommand = function() return { code = "200" } end,
  }
  package.preload["tasks.harmonyengine.apihandler.activity"] = function() return handler end
  package.path = repoRoot .. "/payload/activity/?.lua;" .. package.path
  plugin = require("codexactivity")
  plugin:pair("gateway", {})
  check("codexactivity installed the held-step hook on the stock reader", reader.codexHoldHook == true)
end

-- == 2. Stock + patch: activity and sequence steps hold ====================

do
  local acts = reader.getActivitiesConfiguration(activityJson())
  local activity = acts["100"]
  check("patched reader keeps Duration=1500 on the enter step",
    activity.enterActions[1].parameters.Duration == 1500,
    tostring(activity.enterActions[1].parameters.Duration))
  check("patched reader keeps Duration=500 on the leave step",
    activity.leaveActions[1].parameters.Duration == 500,
    tostring(activity.leaveActions[1].parameters.Duration))
  check("a null Duration stays unset", activity.enterActions[3].parameters.Duration == nil)
  check("a delay step is untouched (DelayValue 2000, no Duration)",
    activity.enterActions[2].name == "SendDelay" and
    activity.enterActions[2].parameters.DelayValue == 2000 and
    activity.enterActions[2].parameters.Duration == nil)

  -- IR: held for about 1500 ms.
  local cmds = commandsFor(activity.enterActions[1], commandSource(IR_COMMANDS))
  check("stock action.lua puts duration 1500 on the command", cmds[1] ~= nil and cmds[1].duration == 1500,
    cmds[1] and tostring(cmds[1].duration) or "no command")
  resetCalls()
  newDevice():sendCommand(cmds[1], "fire")
  local started, cancelled, beats, fired = nil, nil, 0, false
  for _, c in ipairs(irCalls) do
    if c.fn == "startIr" then started = c.at end
    if c.fn == "cancelIr" then cancelled = c.at end
    if c.fn == "heartBeat" then beats = beats + 1 end
    if c.fn == "fireIr" then fired = true end
  end
  check("IR hold: startIr, heartbeats, cancelIr, never fireIr",
    started ~= nil and cancelled ~= nil and beats >= 1 and not fired, irFnNames())
  check("IR hold lasts about 1500 ms", started ~= nil and cancelled ~= nil and
    (cancelled - started) >= 1500 and (cancelled - started) < 2500,
    started and cancelled and tostring(cancelled - started) or "no start/cancel")

  -- Without Duration the same step is a tap.
  local tapCmds = commandsFor(activity.enterActions[3], commandSource(IR_COMMANDS))
  resetCalls()
  newDevice():sendCommand(tapCmds[1], "fire")
  check("no Duration still sends fireIr only", irFnNames() == "fireIr", irFnNames())

  -- Bluetooth keyboard (transport 32): press, sleep 1500, release.
  local kbdCmds = commandsFor(activity.enterActions[1], commandSource(KBD_COMMANDS))
  resetCalls()
  newDevice():sendCommand(kbdCmds[1], "fire")
  check("Bluetooth keyboard hold: press report, 1500 ms sleep, release report",
    #hidReports == 2 and sleeps[1] == 1500 and hidReports[1].code == "1A2B3C" and
    hidReports[2].code == "1A000000",
    (#hidReports > 0 and hidReports[1].code or "none") .. "/" .. tostring(sleeps[1]))

  -- Network (transport 64): ignored, as the editors promise.
  local ipCmds = commandsFor(activity.enterActions[1], commandSource(IP_COMMANDS))
  resetCalls()
  newDevice():sendCommand(ipCmds[1], "fire")
  check("transport 64 ignores Duration (IP queue once, no IR, no hold sleep)",
    #ipCalls == 1 and #irCalls == 0 and #hidReports == 0 and sleeps[1] ~= 1500,
    "ip=" .. #ipCalls .. " ir=" .. irFnNames())

  -- Sequences hold too.
  local maps = reader.getButtonMaps(mapJson())
  local seq = maps["16417Activity100"].sequences["501"]
  check("patched reader keeps Duration=1500 on the sequence step",
    seq.actions[1].parameters.Duration == 1500, tostring(seq.actions[1].parameters.Duration))
  check("sequence step without Duration stays unset", seq.actions[3].parameters.Duration == nil)
  local seqCmds = commandsFor(seq.actions[1], commandSource(IR_COMMANDS))
  resetCalls()
  newDevice():sendCommand(seqCmds[1], "fire")
  local seqHeld = false
  for _, c in ipairs(irCalls) do if c.fn == "startIr" then seqHeld = true end end
  check("sequence held step holds IR (startIr)", seqHeld and seqCmds[1].duration == 1500, irFnNames())
end

-- == 3. Boot gap: parsed before install, holds after the fix =============
-- Section 1's tables are what the engine holds at boot: parsed before the
-- wrappers existed, they carry no Duration. The fix asks the worker for
-- one ActivityList+MapList reload when a held step is on disk; the reload
-- re-parses through the wrapped reader, simulated below. The reload flag
-- file is faked in memory; every other path keeps the real io/os.

do
  local function upvalue(fn, target)
    local i = 1
    while true do
      local name, value = debug.getupvalue(fn, i)
      if name == nil then return nil end
      if name == target then return value end
      i = i + 1
    end
  end
  local startFn = upvalue(plugin.pair, "start")
  local repair = startFn and upvalue(startFn, "remoteMapRepair")
  local steps = repair and repair.activitySteps

  local realOpen, realRename, realRemove = io.open, os.rename, os.remove
  local function isFlagPath(path)
    return type(path) == "string" and string.find(path, "reload_resources", 1, true) ~= nil
  end
  io.open = function(path, mode)
    if not isFlagPath(path) then return realOpen(path, mode) end
    local handle = { path = path, mode = mode or "r", chunks = {} }
    function handle:write(...)
      for _, part in ipairs({ ... }) do self.chunks[#self.chunks + 1] = part end
      return self
    end
    function handle:read()
      return flagFiles[self.path]
    end
    function handle:close()
      if string.find(self.mode, "w", 1, true) then
        flagFiles[self.path] = table.concat(self.chunks)
      end
      return true
    end
    return handle
  end
  os.rename = function(a, b)
    if isFlagPath(a) or isFlagPath(b) then
      flagFiles[b] = flagFiles[a]
      flagFiles[a] = nil
      return true
    end
    return realRename(a, b)
  end
  os.remove = function(path)
    if isFlagPath(path) then
      flagFiles[path] = nil
      return true
    end
    return realRemove(path)
  end

  check("boot-loaded enter step has no Duration (the boot gap)",
    bootActs["100"].enterActions[1].parameters.Duration == nil,
    tostring(bootActs["100"].enterActions[1].parameters.Duration))
  check("codexactivity has the boot reload step", steps ~= nil and steps.bootReload ~= nil)
  if steps and steps.bootReload then
    steps.bootReload()
    local asked = flagFiles[RELOAD_FLAG] or ""
    check("held step on disk asks for one ActivityList+MapList reload",
      string.find(asked, "ActivityList", 1, true) ~= nil and
      string.find(asked, "MapList", 1, true) ~= nil, asked)
    steps.bootReload()
    check("the boot reload is asked once only", flagFiles[RELOAD_FLAG] == asked)

    -- The asked reload, through the wrapped reader, as the engine runs it.
    local activity = reader.getActivitiesConfiguration(diskActivities)["100"]
    check("boot-loaded enter step holds after the fix",
      activity.enterActions[1].parameters.Duration == 1500,
      tostring(activity.enterActions[1].parameters.Duration))
    local cmds = commandsFor(activity.enterActions[1], commandSource(IR_COMMANDS))
    resetCalls()
    newDevice():sendCommand(cmds[1], "fire")
    local heldIr = false
    for _, c in ipairs(irCalls) do if c.fn == "startIr" then heldIr = true end end
    check("boot-loaded enter step sends a held IR command",
      heldIr and cmds[1].duration == 1500, irFnNames())
    local seq = reader.getButtonMaps(diskMaps)["16417Activity100"].sequences["501"]
    check("boot-loaded sequence step holds after the fix",
      seq.actions[1].parameters.Duration == 1500, tostring(seq.actions[1].parameters.Duration))

    -- No held step on disk: nothing is asked.
    steps.bootChecked = false
    flagFiles[RELOAD_FLAG] = nil
    diskActivities = { Activities = { { ["Id-"] = 100, ActivityGroup = 1, Type = 1,
      Name = "Watch TV", ActivityOrder = 0, Roles = {},
      EnterActions = { { __type = "Harmony.Engine.Configuration.CommandActivityAction",
        ActionOrder = 0, ["DeviceId-"] = 10, CommandName = "9", Duration = NULL } },
      LeaveActions = {} } } }
    diskMaps = { ButtonMaps = {} }
    steps.bootReload()
    check("no held step on disk asks for no reload", flagFiles[RELOAD_FLAG] == nil)
  end
end

print(string.format("%d/%d stock-engine held-step proofs passed", count - failures, count))
os.exit(failures == 0 and 0 or 1)
