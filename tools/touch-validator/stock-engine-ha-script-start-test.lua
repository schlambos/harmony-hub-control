-- Stock-engine proof for #552 (a Home Assistant script in an activity never
-- runs at start):
-- Loads Logitech's stock userconfigreader.lua + model/action.lua + model/device.lua
-- + model/state.lua from re/luaworks/ (when present locally; skipped in CI where
-- re/ is untracked) and runs the power-on pass of stock startActivity
-- (apihandler/activity.lua: for each activity.powerActions action, getCommands,
-- then the role's nextDelayActions delay) on a Watch TV activity whose last
-- power-on is a Home Assistant script device with a 1000 ms delay.
--
-- 1. THE DATA RC3 WROTE: a script device is written with PowerTypeId 0 (the
--    integration sends power null). The stock reader marks it ManualPower and
--    model/device.lua getStateCommands returns before it reads any action, so
--    the script's Power On builds no command, sends nothing, and stock logs
--    nothing about it.
-- 2. WITH THE PATCH: the same data still builds nothing, but codexactivity now
--    logs why (manual power) at notice level.
-- 3. THE DATA THE FIX WRITES: PowerTypeId 1 with the script's one command as
--    PowerOnActions. The script is the last command of the start, after the
--    TV's power-on and its wait, followed by its own 1000 ms wait, and it
--    reaches the Home Assistant send (ipManagerQueue) like a manual press.
--    A stop sends nothing for it and the next start runs it again.
--
-- Run from repo root:
--   luajit tools/touch-validator/stock-engine-ha-script-start-test.lua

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
local noop = function() end

-- The engine's runtime adds table.contains (a value in a table); the stock
-- reader calls it for every activity role.
function table.contains(list, value)
  for _, item in pairs(list) do
    if item == value then return true end
  end
  return false
end
local nowMs = 0
local irCalls, ipCalls, logs = {}, {}, {}

local function makeJiffies(ms)
  return setmetatable({ ms = ms }, {
    __sub = function(a, b)
      return { tomillis = function() return a.ms - b.ms end }
    end,
    __index = { tomillis = function(self) return self.ms end },
  })
end

package.preload["system"] = function()
  return {
    jiffies = function() nowMs = nowMs + 100; return makeJiffies(nowMs) end,
    blockingSleep = function(ms) nowMs = nowMs + (ms or 0) end,
    sleep = noop, tiggleWatchDog = noop, yield = noop,
    addTask = function() return {} end, killTask = noop,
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
  return { null = NULL, encode = function() return "{}" end, decode = function() return {} end }
end

-- Every notice-level line the stock modules and the plugin write.
package.preload["log"] = function()
  local logger = setmetatable({}, { __index = function() return noop end })
  logger.loggly = {}
  logger.notice = function(...)
    local parts = {}
    for i = 1, select("#", ...) do parts[i] = tostring((select(i, ...))) end
    logs[#logs + 1] = table.concat(parts, " ")
  end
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
    getResource = function() return nil, "missing" end,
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
    startIr = noop,
    fireIr = function(command) irCalls[#irCalls + 1] = { name = command.name }; return true, 200, "OK" end,
    cancelIr = noop, sendHeartBeat = noop,
  }
end
package.preload["tasks.harmonyengine.core.bthidmanager"] = function()
  return { instance = function() return {} end }
end
package.preload["tasks.harmonyengine.core.kbdhidmanager"] = function()
  return { instance = function() return { setHidDevice = noop } end }
end
package.preload["tasks.harmonyengine.core.ipmanager"] = function()
  return {
    sendHold = noop,
    ipManagerQueue = function(params) ipCalls[#ipCalls + 1] = params; return true, 200, "OK" end,
    setChannel = noop,
  }
end

local reader = require("tasks.harmonyengine.loader.userconfigreader")

local TV, SCRIPT, PROTOCOL = 10, 39000007, 39000001

local function irTv()
  return {
    Device = { ["Id-"] = TV, Name = "TV", Transport = 1, DeviceType = 1, Manufacturer = "LG", Model = "OLED",
      InterDeviceDelay = 0, InterKeyDelay = 0, ["GlobalDeviceVersionId-"] = 1 },
    Commands = { { Name = "PowerOn", KeyCode = "c1", Raw = NULL, TransportType = 1, ProtocolId = 5 } },
    DeviceFeatures = { {
      __type = "PowerFeature", PowerTypeId = 1, PowerOnDelay = 0, IsPowerAlwaysOn = false,
      IsPoweredOnBetweenActivities = false,
      PowerOnActions = { { __type = "IRPressAction", IRCommandName = "PowerOn", Order = 0, Duration = NULL } },
      PowerOffActions = {}, PowerToggleActions = {},
    } },
  }
end

-- A script device as the writer in codexactivity.lua writes it (CommitHaDevices):
-- TransportType 64 commands with their service in {c}, the entity in {d}, and a
-- PowerFeature. `power` is what the writer put in it.
local function scriptDevice(power)
  return {
    Device = { ["Id-"] = SCRIPT, Name = "Sound Out", Transport = 64, DeviceType = 44, Manufacturer = "Home Assistant",
      Model = "Home Assistant entity", InterDeviceDelay = 0, InterKeyDelay = 0, ["GlobalDeviceVersionId-"] = 1,
      AutoDetectedDevice = { Id = "melodious-ha-" .. SCRIPT },
      Tokens = { Parameters = { { Key = "{d}", Value = "script.sound_out" } } } },
    Commands = { { Name = "Set Sound Out", KeyCode = "", Raw = NULL, TransportType = 64, ProtocolId = PROTOCOL,
      Parameters = { { Key = "{c}", Value = "turn_on" } } } },
    DeviceFeatures = { {
      __type = "PowerFeature", PowerTypeId = power.type, PowerOnDelay = 0, IsPowerAlwaysOn = false,
      IsPoweredOnBetweenActivities = false,
      PowerOnActions = power.on and { { __type = "IRPressAction", IRCommandName = power.on, Order = 0,
        Duration = NULL, ActionId = 0 } } or {},
      PowerOffActions = {}, PowerToggleActions = {},
    } },
  }
end

local function activityJson()
  return { Activities = { {
    ["Id-"] = 100, ActivityGroup = 1, Type = 1, Name = "Watch TV", ActivityOrder = 0,
    Roles = {
      { ["DeviceId-"] = TV, __type = "DisplayActivityRole", PowerOnOrder = 1, PowerOffOrder = 1,
        NextDevicePowerOnDelay = 2500 },
      { ["DeviceId-"] = SCRIPT, __type = "KeyboardTextEntryActivityRole", PowerOnOrder = 2, PowerOffOrder = 2,
        NextDevicePowerOnDelay = 1000 },
    },
    EnterActions = {}, LeaveActions = {},
  } } }
end

local function load(scriptPower)
  local devices = reader.getDevicesConfiguration({ DevicesWithFeatures = { irTv(), scriptDevice(scriptPower) } })
  local activity = reader.getActivitiesConfiguration(activityJson())["100"]
  return devices, activity
end

-- The power-on pass of stock startActivity (apihandler/activity.lua), then each
-- command sent the way its loop sends it: device:sendCommand(command, "fire").
local function startPass(activity, devices)
  local list = {}
  for _, action in ipairs(activity.powerActions) do
    local device = devices[action.parameters.DeviceId]
    action:getCommands(device, list, nil, nil)
    local delay = activity.nextDelayActions[device.id]
    if delay then
      delay:getCommands(device, list, nil, nil)
    end
  end
  return list
end

local function stopPass(activity, devices)
  local list = {}
  for _, action in ipairs(activity.leaveActions) do
    local device = devices[action.parameters.DeviceId]
    action:getCommands(device, list, nil, nil)
  end
  return list
end

local function sendAll(list, devices)
  irCalls, ipCalls = {}, {}
  local protocol = { name = "Melodious Home Assistant" }
  for _, command in ipairs(list) do
    -- A wait is a Command with no name; the stock loop only sleeps for it.
    if command.name ~= "" then
      devices[command.deviceId]:sendCommand(command, "fire", nil, protocol, {})
    end
  end
end

local function shape(list)
  local parts = {}
  for i, command in ipairs(list) do
    if command.name ~= "" then
      parts[i] = command.name .. "@" .. command.deviceId
    else
      parts[i] = "wait" .. tostring(command.delay)
    end
  end
  return table.concat(parts, ",")
end

local function logHas(needle)
  for _, line in ipairs(logs) do
    if line:find(needle, 1, true) then return true end
  end
  return false
end

-- == 1. The data rc3 wrote: stock sends nothing and says nothing ===========

local OLD = { type = 0 }
local FIXED = { type = 1, on = "Set Sound Out" }

do
  local devices, activity = load(OLD)
  local script = devices[tostring(SCRIPT)]
  check("stock reader: a PowerTypeId 0 device is ManualPower", script.properties.ManualPower == "true",
    tostring(script.properties.ManualPower))
  logs = {}
  local list = startPass(activity, devices)
  check("stock start builds the TV power-on and the waits but no command for the script",
    shape(list) == "poweron@10,wait2500,wait1000", shape(list))
  local startLogs = table.concat(logs, " | ")
  sendAll(list, devices)
  check("stock start sends nothing to Home Assistant", #ipCalls == 0 and #irCalls == 1, #ipCalls .. "/" .. #irCalls)
  check("stock logs nothing about the skipped script", not startLogs:find("39000007", 1, true) and
    not startLogs:find("Sound Out", 1, true), startLogs)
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
  local plugin = require("codexactivity")
  plugin:pair("gateway", {})
  check("codexactivity installed its step hook on the stock Action",
    require("tasks.harmonyengine.model.action").codexStepHook == true)
end

-- == 2. With the patch: the skipped step says why ==========================

do
  local devices, activity = load(OLD)
  logs = {}
  startPass(activity, devices)
  check("the skipped script power-on is logged with its device",
    logHas("activity step no change: SetValue Power=On device=39000007"), table.concat(logs, " | "))
  check("the log says why: the device's power is manual",
    logHas("skipped: the device's power is manual"), table.concat(logs, " | "))
  check("the TV's own power-on is not reported as skipped", not logHas("device=10 (skipped"),
    table.concat(logs, " | "))

  -- The other reasons a state step builds nothing are named too.
  local Action = require("tasks.harmonyengine.model.action")
  local script, tv = devices[tostring(SCRIPT)], devices[tostring(TV)]
  local function step(device, state, value)
    local action = Action()
    action.name = "SetValue"
    action.parameters = { DeviceId = device.id, State = state, Value = value }
    logs = {}
    action:getCommands(device, {}, nil, nil)
    return table.concat(logs, " | ")
  end
  check("an input step on a device with no Input setting says so",
    step(script, "Input", "HDMI 1"):find("(skipped: the device has no Input setting)", 1, true) ~= nil)
  local unknown = step(tv, "Power", "Standby")
  check("a value the state does not have is named",
    unknown:find("(skipped: the device has no Standby value for Power)", 1, true) ~= nil, unknown)
  -- The TV above was just turned on; a fresh one starts Off.
  local freshTv = load(OLD)[tostring(TV)]
  local off = step(freshTv, "Power", "Off")
  check("a device already off is not reported as skipped",
    off:find("(already Off)", 1, true) ~= nil, off)
  local noCommand = step(tv, "Power", "Off")
  check("a device with nothing set for a value says so",
    noCommand:find("(skipped: the device has no command set for Power Off)", 1, true) ~= nil, noCommand)
end

-- == 3. The data the fix writes: the script runs, in order, with its wait ==

do
  local devices, activity = load(FIXED)
  local script = devices[tostring(SCRIPT)]
  check("stock reader: the fixed device is not manual power", script.properties.ManualPower == "false",
    tostring(script.properties.ManualPower))
  logs = {}
  local list = startPass(activity, devices)
  check("start order: TV power-on, its 2.5 s wait, the script, its 1 s wait",
    shape(list) == "poweron@10,wait2500,set sound out@39000007,wait1000", shape(list))
  check("the script's wait is the role's NextDevicePowerOnDelay (1000 ms)",
    list[4] and list[4].delay == 1000 and list[2] and list[2].delay == 2500)
  check("no step is reported as skipped or unchanged", not logHas("activity step no change") and
    not logHas("activity step skipped"), table.concat(logs, " | "))
  sendAll(list, devices)
  check("the script reaches the Home Assistant send once, after the TV's IR",
    #ipCalls == 1 and #irCalls == 1, #ipCalls .. "/" .. #irCalls)
  local params = ipCalls[1] or {}
  check("the send is the script's own command: its device, uid, {c} value and protocol",
    params.name == "set sound out" and params.action == "fire" and
      params.uid == "melodious-ha-39000007" and params.device and params.device.id == tostring(SCRIPT) and
      params.parameters and params.parameters[1].Key == "{c}" and params.parameters[1].Value == "turn_on" and
      params.protocol and params.protocol.name == "Melodious Home Assistant",
    params.name)

  -- Already on: a second start while it stays on does not run it again.
  local again = startPass(activity, devices)
  check("a second start with the device still on does not run the script again",
    shape(again) == "wait2500,wait1000", shape(again))

  -- A stop turns it Off with nothing to send, so the next start runs it again.
  local stopped = reader.getActivitiesConfiguration(activityJson())["100"]
  for _, id in ipairs({ TV, SCRIPT }) do
    local action = require("tasks.harmonyengine.model.action")()
    action.name = "SetValue"
    action.parameters = { DeviceId = tostring(id), State = "Power", Value = "Off" }
    stopped.leaveActions[#stopped.leaveActions + 1] = action
  end
  local offList = stopPass(stopped, devices)
  check("the stop sends nothing for the script (Power Off is a no-op)",
    not shape(offList):find("39000007", 1, true), shape(offList))
  local restart = startPass(activity, devices)
  check("the start after a stop runs the script again",
    shape(restart) == "poweron@10,wait2500,set sound out@39000007,wait1000", shape(restart))
end

print(string.format("%d/%d stock-engine HA script start proofs passed", count - failures, count))
os.exit(failures == 0 and 0 or 1)
