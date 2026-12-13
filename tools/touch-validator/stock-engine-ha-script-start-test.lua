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

local TV, SCRIPT, PROTOCOL, HA_LIGHT, V2_SCRIPT = 10, 39000007, 39000001, 39000008, 39000009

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

-- A normal two-action HA device (both On and Off): switching between activities
-- that both include it must NOT re-send Power On when it is already On.
local function haLightDevice()
  return {
    Device = { ["Id-"] = HA_LIGHT, Name = "Porch Light", Transport = 64, DeviceType = 44,
      Manufacturer = "Home Assistant", Model = "Home Assistant entity",
      InterDeviceDelay = 0, InterKeyDelay = 0, ["GlobalDeviceVersionId-"] = 1,
      AutoDetectedDevice = { Id = "melodious-ha-" .. HA_LIGHT },
      Tokens = { Parameters = { { Key = "{d}", Value = "light.porch" } } } },
    Commands = {
      { Name = "Turn On", KeyCode = "", Raw = NULL, TransportType = 64, ProtocolId = PROTOCOL,
        Parameters = { { Key = "{c}", Value = "turn_on" } } },
      { Name = "Turn Off", KeyCode = "", Raw = NULL, TransportType = 64, ProtocolId = PROTOCOL,
        Parameters = { { Key = "{c}", Value = "turn_off" } } },
    },
    DeviceFeatures = { {
      __type = "PowerFeature", PowerTypeId = 1, PowerOnDelay = 0, IsPowerAlwaysOn = false,
      IsPoweredOnBetweenActivities = false,
      PowerOnActions = { { __type = "IRPressAction", IRCommandName = "Turn On", Order = 0,
        Duration = NULL, ActionId = 0 } },
      PowerOffActions = { { __type = "IRPressAction", IRCommandName = "Turn Off", Order = 0,
        Duration = NULL, ActionId = 0 } },
      PowerToggleActions = {},
    } },
  }
end

local function v2ScriptDevice()
  return {
    Device = { ["Id-"] = V2_SCRIPT, Name = "Night Script", Transport = 64, DeviceType = 44,
      Manufacturer = "Home Assistant", Model = "Script",
      InterDeviceDelay = 0, InterKeyDelay = 0, ["GlobalDeviceVersionId-"] = 1,
      AutoDetectedDevice = { Id = "melodious-ha-" .. V2_SCRIPT },
      Tokens = { Parameters = { { Key = "{d}", Value = "script.night" } } } },
    Commands = { { Name = "Run Night", KeyCode = "", Raw = NULL, TransportType = 64, ProtocolId = PROTOCOL,
      Parameters = { { Key = "{c}", Value = "script.night:turn_on" } } } },
    DeviceFeatures = { {
      __type = "PowerFeature", PowerTypeId = 1, PowerOnDelay = 0, IsPowerAlwaysOn = false,
      IsPoweredOnBetweenActivities = false,
      PowerOnActions = { { __type = "IRPressAction", IRCommandName = "Run Night", Order = 0,
        Duration = NULL, ActionId = 0 } },
      PowerOffActions = {}, PowerToggleActions = {},
    } },
  }
end

local function activityJson()
  return { Activities = {
    {
      ["Id-"] = 100, ActivityGroup = 1, Type = 1, Name = "Watch TV", ActivityOrder = 0,
      Roles = {
        { ["DeviceId-"] = TV, __type = "DisplayActivityRole", PowerOnOrder = 1, PowerOffOrder = 1,
          NextDevicePowerOnDelay = 2500 },
        { ["DeviceId-"] = SCRIPT, __type = "KeyboardTextEntryActivityRole", PowerOnOrder = 2, PowerOffOrder = 2,
          NextDevicePowerOnDelay = 1000 },
      },
      EnterActions = {}, LeaveActions = {},
    },
    {
      ["Id-"] = 101, ActivityGroup = 1, Type = 1, Name = "Watch Movie", ActivityOrder = 1,
      Roles = {
        { ["DeviceId-"] = TV, __type = "DisplayActivityRole", PowerOnOrder = 1, PowerOffOrder = 1,
          NextDevicePowerOnDelay = 2500 },
        { ["DeviceId-"] = SCRIPT, __type = "KeyboardTextEntryActivityRole", PowerOnOrder = 2, PowerOffOrder = 2,
          NextDevicePowerOnDelay = 1000 },
      },
      EnterActions = {}, LeaveActions = {},
    },
    {
      ["Id-"] = 102, ActivityGroup = 1, Type = 1, Name = "TV Only", ActivityOrder = 2,
      Roles = {
        { ["DeviceId-"] = TV, __type = "DisplayActivityRole", PowerOnOrder = 1, PowerOffOrder = 1,
          NextDevicePowerOnDelay = 2500 },
      },
      EnterActions = {}, LeaveActions = {},
    },
    {
      ["Id-"] = 103, ActivityGroup = 1, Type = 1, Name = "Watch TV + Light", ActivityOrder = 3,
      Roles = {
        { ["DeviceId-"] = TV, __type = "DisplayActivityRole", PowerOnOrder = 1, PowerOffOrder = 1,
          NextDevicePowerOnDelay = 0 },
        { ["DeviceId-"] = HA_LIGHT, __type = "PlayMediaActivityRole", PowerOnOrder = 2, PowerOffOrder = 2,
          NextDevicePowerOnDelay = 0 },
        { ["DeviceId-"] = SCRIPT, __type = "KeyboardTextEntryActivityRole", PowerOnOrder = 3, PowerOffOrder = 3,
          NextDevicePowerOnDelay = 0 },
      },
      EnterActions = {}, LeaveActions = {},
    },
    {
      ["Id-"] = 104, ActivityGroup = 1, Type = 1, Name = "Movie + Light", ActivityOrder = 4,
      Roles = {
        { ["DeviceId-"] = TV, __type = "DisplayActivityRole", PowerOnOrder = 1, PowerOffOrder = 1,
          NextDevicePowerOnDelay = 0 },
        { ["DeviceId-"] = HA_LIGHT, __type = "PlayMediaActivityRole", PowerOnOrder = 2, PowerOffOrder = 2,
          NextDevicePowerOnDelay = 0 },
        { ["DeviceId-"] = SCRIPT, __type = "KeyboardTextEntryActivityRole", PowerOnOrder = 3, PowerOffOrder = 3,
          NextDevicePowerOnDelay = 0 },
      },
      EnterActions = {}, LeaveActions = {},
    },
    {
      ["Id-"] = 105, ActivityGroup = 1, Type = 1, Name = "Night A", ActivityOrder = 5,
      Roles = {
        { ["DeviceId-"] = V2_SCRIPT, __type = "KeyboardTextEntryActivityRole", PowerOnOrder = 1, PowerOffOrder = 1,
          NextDevicePowerOnDelay = 0 },
      },
      EnterActions = {}, LeaveActions = {},
    },
    {
      ["Id-"] = 106, ActivityGroup = 1, Type = 1, Name = "Night B", ActivityOrder = 6,
      Roles = {
        { ["DeviceId-"] = V2_SCRIPT, __type = "KeyboardTextEntryActivityRole", PowerOnOrder = 1, PowerOffOrder = 1,
          NextDevicePowerOnDelay = 0 },
      },
      EnterActions = {}, LeaveActions = {},
    },
  } }
end

local function makePowerOffActivity(devices)
  local Activity = require("tasks.harmonyengine.model.activity")
  local Action = require("tasks.harmonyengine.model.action")
  local off = Activity()
  off.id = "-1"
  off.type = "PowerOff"
  off.label = "PowerOff"
  for id in pairs(devices) do
    local action = Action()
    action.name = "SetValue"
    action.parameters.DeviceId = id
    action.parameters.State = "Power"
    action.parameters.Value = "Off"
    off.powerActions[#off.powerActions + 1] = action
  end
  return off
end

local function loadAll(scriptPower, getDevicesFn)
  local fn = getDevicesFn or reader.getDevicesConfiguration
  local devices = fn({
    DevicesWithFeatures = { irTv(), scriptDevice(scriptPower), haLightDevice(), v2ScriptDevice() }
  })
  local activities = reader.getActivitiesConfiguration(activityJson())
  activities["-1"] = makePowerOffActivity(devices)
  return devices, activities
end

local function load(scriptPower)
  local devices, activities = loadAll(scriptPower)
  return devices, activities["100"], activities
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

-- Full switch pass matching stock apihandler/activity.lua startActivity:
-- 1) target activity powerActions + nextDelayActions (when target is not "-1")
-- 2) previous activity leaveActions for devices absent from target (and not OnBetweenActivities)
-- 3) PowerOff ("-1") powerActions for devices not already Off.
local function switchPass(fromActivity, toActivity, devices)
  local list = {}
  local isOff = toActivity ~= nil and toActivity.id == "-1"
  if not isOff and toActivity and toActivity.powerActions then
    for _, action in ipairs(toActivity.powerActions) do
      local device = devices[action.parameters.DeviceId]
      if device then
        action:getCommands(device, list, nil, nil)
        local delay = toActivity.nextDelayActions and toActivity.nextDelayActions[device.id]
        if delay then
          delay:getCommands(device, list, nil, nil)
        end
      end
    end
  end
  if fromActivity and fromActivity.leaveActions then
    for _, action in ipairs(fromActivity.leaveActions) do
      local device = devices[action.parameters.DeviceId]
      if device and action.parameters.Value == "Off" then
        local addCommand = true
        if not isOff and toActivity and toActivity.powerActions then
          for _, onAction in ipairs(toActivity.powerActions) do
            if action.parameters.DeviceId == onAction.parameters.DeviceId or
                device.properties.OnBetweenActivities then
              addCommand = false
              break
            end
          end
        end
        if addCommand then
          action:getCommands(device, list, nil, nil)
        end
      end
    end
  end
  if isOff and toActivity and toActivity.powerActions then
    for _, action in ipairs(toActivity.powerActions) do
      local device = devices[action.parameters.DeviceId]
      local state = device and device.states and device.states[action.parameters.State]
      if state and (state.currentRelativeState ~= 1 or state.currentDiscreteState ~= "Off") then
        action:getCommands(device, list, nil, nil)
      end
    end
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

-- == 1b. What pure stock does on activity switches with FIXED data =========

local stockGetDevices = reader.getDevicesConfiguration
local preLoadedDevices, preLoadedActivities = loadAll(FIXED, stockGetDevices)
do
  local devices, activities = loadAll(FIXED, stockGetDevices)
  local actA, actB, actC, off = activities["100"], activities["101"], activities["102"], activities["-1"]
  local script = devices[tostring(SCRIPT)]
  local startA = switchPass(nil, actA, devices)
  check("pure stock: start A runs TV and script",
    shape(startA) == "poweron@10,wait2500,set sound out@39000007,wait1000", shape(startA))
  sendAll(startA, devices)
  check("pure stock: start A sends script once", #ipCalls == 1 and #irCalls == 1)

  -- Case 1 in pure stock: A -> B where both include the same script device.
  -- Stock PowerFeature only populates changeActions.On, and A's leave pass
  -- skips Power=Off because B includes the script, so currentDiscreteState
  -- remains "On" and stock skips the script as already on.
  local switchAB = switchPass(actA, actB, devices)
  sendAll(switchAB, devices)
  check("pure stock A->B (both include script): stock considers it already On and skips it",
    shape(switchAB) == "wait2500,wait1000" and #ipCalls == 0 and
      script.states.Power.currentDiscreteState == "On",
    shape(switchAB))

  -- Case 2 in pure stock: B -> C where C lacks the script.
  local switchBC = switchPass(actB, actC, devices)
  sendAll(switchBC, devices)
  check("pure stock B->C (C lacks script): nothing is sent and state resets to Off",
    shape(switchBC) == "wait2500" and #ipCalls == 0 and #irCalls == 0 and
      script.states.Power.currentDiscreteState == "Off",
    shape(switchBC))

  -- Case 3 in pure stock: start A -> PowerOff -> start B.
  local switchCA = switchPass(actC, actA, devices)
  sendAll(switchCA, devices)
  check("pure stock C->A: script runs after being turned Off in C",
    shape(switchCA) == "wait2500,set sound out@39000007,wait1000" and #ipCalls == 1, shape(switchCA))
  local switchOff = switchPass(actA, off, devices)
  sendAll(switchOff, devices)
  check("pure stock PowerOff: nothing is sent for script",
    shape(switchOff) == "" and #ipCalls == 0 and script.states.Power.currentDiscreteState == "Off",
    shape(switchOff))
  local afterOff = switchPass(off, actB, devices)
  sendAll(afterOff, devices)
  check("pure stock start after PowerOff: script runs",
    shape(afterOff) == "poweron@10,wait2500,set sound out@39000007,wait1000" and #ipCalls == 1,
    shape(afterOff))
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
  local devices, activities = loadAll(FIXED)
  local actA, actB, actC, off = activities["100"], activities["101"], activities["102"], activities["-1"]
  local script = devices[tostring(SCRIPT)]
  local tv = devices[tostring(TV)]
  check("stock reader: the fixed device is not manual power", script.properties.ManualPower == "false",
    tostring(script.properties.ManualPower))
  check("one-action HA device wires stock Power.setActions.On while TV keeps changeActions",
    type(script.states.Power.setActions) == "table" and
      type(script.states.Power.setActions.On) == "table" and
      #script.states.Power.setActions.On == 1 and
      (tv.states.Power.setActions == nil or tv.states.Power.setActions.On == nil))
  logs = {}
  local list = switchPass(nil, actA, devices)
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

  -- Switch case 1: A -> B where both activities include the same script device.
  logs = {}
  local switchAB = switchPass(actA, actB, devices)
  sendAll(switchAB, devices)
  check("switch A->B (both include script): TV stays skipped, script runs again",
    shape(switchAB) == "wait2500,set sound out@39000007,wait1000" and
      #ipCalls == 1 and #irCalls == 0 and
      ipCalls[1].uid == "melodious-ha-39000007" and
      script.states.Power.currentDiscreteState == "On",
    shape(switchAB))
  check("switch A->B logs TV already On, and never skips script",
    logHas("SetValue Power=On device=10 (already On)") and
      not logHas("device=39000007"),
    table.concat(logs, " | "))

  -- Switch case 2: B -> C where C lacks the script.
  logs = {}
  local switchBC = switchPass(actB, actC, devices)
  sendAll(switchBC, devices)
  check("switch B->C (C lacks script): nothing is sent for the script and state resets to Off",
    shape(switchBC) == "wait2500" and #ipCalls == 0 and #irCalls == 0 and
      script.states.Power.currentDiscreteState == "Off",
    shape(switchBC))

  -- Switch case 3: PowerOff, then a start.
  local backToA = switchPass(actC, actA, devices)
  sendAll(backToA, devices)
  check("switch C->A (re-enters script): script runs again",
    shape(backToA) == "wait2500,set sound out@39000007,wait1000" and #ipCalls == 1,
    shape(backToA))
  local offList = switchPass(actA, off, devices)
  sendAll(offList, devices)
  check("PowerOff sends nothing for the script (Power Off is a no-op)",
    not shape(offList):find("39000007", 1, true) and #ipCalls == 0 and
      script.states.Power.currentDiscreteState == "Off",
    shape(offList))
  local restart = switchPass(off, actB, devices)
  sendAll(restart, devices)
  check("the start after PowerOff runs the script again",
    shape(restart) == "poweron@10,wait2500,set sound out@39000007,wait1000" and
      #ipCalls == 1 and #irCalls == 1,
    shape(restart))

  -- Normal two-action HA device (Porch Light) must still be skipped when already On.
  local actLightA, actLightB = activities["103"], activities["104"]
  switchPass(actB, off, devices)
  local startLight = switchPass(off, actLightA, devices)
  sendAll(startLight, devices)
  check("start with two-action HA light + script sends both",
    #ipCalls == 2 and ipCalls[1].name == "turn on" and ipCalls[2].name == "set sound out",
    shape(startLight))
  local switchLightAB = switchPass(actLightA, actLightB, devices)
  sendAll(switchLightAB, devices)
  check("switch A->B with two-action HA light + script: light stays skipped, only script re-runs",
    shape(switchLightAB) == "wait0,wait0,set sound out@39000007,wait0" and
      #ipCalls == 1 and ipCalls[1].name == "set sound out",
    shape(switchLightAB))

  -- Merged (v2) one-action script also runs on every activity switch.
  local actNightA, actNightB = activities["105"], activities["106"]
  local startNight = switchPass(off, actNightA, devices)
  sendAll(startNight, devices)
  check("v2 merged one-action script runs on initial start",
    shape(startNight) == "run night@39000009,wait0" and #ipCalls == 1, shape(startNight))
  local switchNightAB = switchPass(actNightA, actNightB, devices)
  sendAll(switchNightAB, devices)
  check("v2 merged one-action script runs again on A->B switch",
    shape(switchNightAB) == "run night@39000009,wait0" and #ipCalls == 1, shape(switchNightAB))
end

-- == 4. Boot-order: devices loaded before codexactivity starts =============

do
  -- preLoadedDevices was created before plugin:pair("gateway", {}) hooked
  -- userconfigreader, matching real hub boot where loadAll() precedes discover().
  local actA, actB = preLoadedActivities["100"], preLoadedActivities["101"]
  local startA = switchPass(nil, actA, preLoadedDevices)
  sendAll(startA, preLoadedDevices)
  check("boot-order start A runs script",
    shape(startA) == "poweron@10,wait2500,set sound out@39000007,wait1000" and #ipCalls == 1,
    shape(startA))
  local switchAB = switchPass(actA, actB, preLoadedDevices)
  sendAll(switchAB, preLoadedDevices)
  check("boot-order switch A->B runs script via getStateCommands hook",
    shape(switchAB) == "wait2500,set sound out@39000007,wait1000" and #ipCalls == 1,
    shape(switchAB))
end

print(string.format("%d/%d stock-engine HA script start proofs passed", count - failures, count))
os.exit(failures == 0 and 0 or 1)
