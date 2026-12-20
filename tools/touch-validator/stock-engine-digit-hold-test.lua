-- Stock-engine proof for #248:
-- Loads Logitech's stock userconfigreader.lua + activity.lua from re/luaworks/
-- (when present locally; skipped in CI where re/ is untracked) and proves:
-- 1. An ordinary on-screen digit button (SoftRemoteButton, FunctionGroupType 0)
--    inside an activity map (16417Activity100) fires its short digit on tap,
--    starts the target activity on ButtonActivityAction hold (>=550ms), and runs
--    a sequence on ButtonSequenceAction hold (>=550ms).
-- 2. Smart Control / Companion number hard keys (HardRemoteButton Number1/Number2,
--    FunctionGroupType 2) behave identically.
--
-- Run from repo root:
--   luajit tools/touch-validator/stock-engine-digit-hold-test.lua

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
  if dir and fileExists(dir .. "/tasks/harmonyengine/apihandler/activity.lua") then
    reRoot = dir
    break
  end
end

if not reRoot then
  print("SKIP: re/luaworks not present in this checkout")
  os.exit(0)
end

package.path = reRoot .. "/?.lua;" .. package.path

local bit = require("bit")
package.preload["bit"] = function() return bit end

local NULL = setmetatable({}, { __tostring = function() return "null" end })
local nowMs = 1000
local broadcasts = {}
local sentCommands = {}
local callbacks = {}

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

package.preload["system"] = function()
  return {
    jiffies = function() return makeJiffies(nowMs) end,
    blockingSleep = function() end,
    sleep = function() end,
    addTask = function() return {} end,
    killTask = function() end,
    broadcastMessage = function(msg, params)
      broadcasts[#broadcasts + 1] = {
        msg = msg,
        activityId = params and params.activityId,
        buttonName = params and params.buttonName,
        args = params and params.args,
      }
    end,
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

local queue = {}
package.preload["tasks.eventqueue.core.actionqueue"] = function()
  return {
    pushBack = function(ev) queue[#queue + 1] = ev end,
    clearHoldEvents = function()
      local kept = {}
      for _, ev in ipairs(queue) do
        if ev.name ~= "holdCommand" then kept[#kept + 1] = ev end
      end
      queue = kept
    end,
    isButtonEventPresent = function() return false end,
  }
end
package.preload["tasks.eventqueue.model.event"] = function()
  return function(name, params, clientId, fn, cb)
    return { name = name, params = params, clientId = clientId, fn = fn, cb = cb }
  end
end
package.preload["tasks.eventqueue.core.haactionqueue"] = function()
  return { getQueueSize = function() return 0 end, popAll = function() end }
end
package.preload["tasks.automation.core.hamanager"] = function()
  return { haManagerQueue = function() end, haButtonHandler = function() end }
end
package.preload["tasks.connectserver.core.utils"] = function()
  return {
    createResponse = function(cmd, code, msg) return { cmd = cmd, code = code, msg = msg } end,
    sendResponse = function(clientId, cmd, err, errStr, body, id, opts)
      callbacks[#callbacks + 1] = { clientId = clientId, cmd = cmd, err = err, errStr = errStr, body = body, id = id, opts = opts }
    end,
    broadcastEvent = function() end,
  }
end
package.preload["tasks.connectserver.core.engine"] = function() return {} end
package.preload["tasks.harmonyengine.core.bthidmanager"] = function()
  return { instance = function() return { isConnected = function() return false end } end }
end
package.preload["tasks.harmonyengine.core.kbdhidmanager"] = function()
  return { instance = function() return {} end }
end
package.preload["tasks.harmonyengine.core.ipmanager"] = function()
  return { sendHold = function() end }
end
package.preload["tasks.harmonyengine.core.irmanager"] = function()
  return { sendHeartBeat = function() end }
end
package.preload["tasks.harmonyengine.core.hidcodes"] = function()
  return { keyCodes = {} }
end
package.preload["tasks.harmonywebservices.core.common"] = function() return {} end
package.preload["tasks.harmonywebservices.core.preferencemanager"] = function() return { mode = 3 } end
package.preload["tasks.harmonyengine.apihandler.sleeptimer"] = function() return {} end
package.preload["tasks.crashlog.apihandler.usagelog"] = function()
  return { postDebugEvent = function() end }
end

local currentAccount
local stateDigestInst = {
  stateVersion = 1,
  activityStatus = 2,
  activityId = "100",
  sequence = false,
  isDummyActivitySet = function() return false end,
  saveStateDigest = function() end,
}
package.preload["tasks.harmonywebservices.core.statedigest"] = function()
  return { instance = function() return stateDigestInst end }
end
package.preload["tasks.harmonywebservices.core.session"] = function()
  return {
    getAccount = function() return currentAccount end,
    getCurrentActivityId = function() return currentAccount and currentAccount.currentActivityId or "-1" end,
  }
end

local userconfigreader = require("tasks.harmonyengine.loader.userconfigreader")
local activityHandler = require("tasks.harmonyengine.apihandler.activity")

local function makeDevice(id)
  return {
    id = id,
    manufacturer = "LG",
    transport = 1,
    properties = {},
    commands = {
      ["1"] = { name = "1", protocolId = "p1", code = "c1", deviceId = id, delay = 0, transport = 1 },
      ["2"] = { name = "2", protocolId = "p1", code = "c2", deviceId = id, delay = 0, transport = 1 },
      ["poweron"] = { name = "poweron", protocolId = "p1", code = "cp", deviceId = id, delay = 0, transport = 1 },
    },
    getCommand = function(self, cmdName)
      return self.commands[cmdName]
    end,
    delayRequired = function() return nil end,
    sendCommand = function(self, command, status)
      sentCommands[#sentCommands + 1] = { deviceId = self.id, command = command.name, status = status }
      return true, "200", "OK"
    end,
  }
end

local mapListJson = {
  ButtonMaps = {
    { __type = "Harmony.Engine.Configuration.RootButtonMap", ButtonMapIdentifier = "16417Root", Buttons = {}, Sequences = {} },
    { __type = "Harmony.Engine.Configuration.RootButtonMap", ButtonMapIdentifier = "16414Root", Buttons = {}, Sequences = {} },
    {
      __type = "Harmony.Engine.Configuration.ActivityButtonMap",
      ButtonMapIdentifier = "16417Activity100",
      ["ActivityId-"] = 100,
      Sequences = {
        {
          SequenceId = 501,
          Name = "TurnOnAmp",
          Actions = {
            { __type = "Harmony.Engine.Configuration.ButtonCommandAction", Order = 1, ["DeviceId-"] = 10, CommandName = "PowerOn" },
          },
        },
      },
      Buttons = {
        {
          __type = "Harmony.Engine.Configuration.SoftRemoteButton",
          FunctionGroupType = 0,
          MenuItem = { IndexInMenu = 0, Label = "1" },
          ButtonAction = { __type = "Harmony.Engine.Configuration.ButtonCommandAction", EventType = 0, ["DeviceId-"] = 10, CommandName = "1" },
          ButtonLongPressAction = { __type = "Harmony.Engine.Configuration.ButtonActivityAction", EventType = 2, ["ActivityId-"] = 200 },
        },
        {
          __type = "Harmony.Engine.Configuration.SoftRemoteButton",
          FunctionGroupType = 0,
          MenuItem = { IndexInMenu = 1, Label = "2" },
          ButtonAction = { __type = "Harmony.Engine.Configuration.ButtonCommandAction", EventType = 0, ["DeviceId-"] = 10, CommandName = "2" },
          ButtonLongPressAction = { __type = "Harmony.Engine.Configuration.ButtonSequenceAction", EventType = 2, SequenceId = 501 },
        },
      },
    },
    {
      __type = "Harmony.Engine.Configuration.ActivityButtonMap",
      ButtonMapIdentifier = "16414Activity100",
      ["ActivityId-"] = 100,
      Sequences = {
        {
          SequenceId = 502,
          Name = "AmpSeq",
          Actions = {
            { __type = "Harmony.Engine.Configuration.ButtonCommandAction", Order = 1, ["DeviceId-"] = 10, CommandName = "PowerOn" },
          },
        },
      },
      Buttons = {
        {
          __type = "Harmony.Engine.Configuration.HardRemoteButton",
          FunctionGroupType = 2,
          ButtonKey = "Number1",
          ButtonAction = { __type = "Harmony.Engine.Configuration.ButtonCommandAction", EventType = 1, ["DeviceId-"] = 10, CommandName = "1" },
          ButtonLongPressAction = { __type = "Harmony.Engine.Configuration.ButtonActivityAction", EventType = 2, ["ActivityId-"] = 200 },
        },
        {
          __type = "Harmony.Engine.Configuration.HardRemoteButton",
          FunctionGroupType = 2,
          ButtonKey = "Number2",
          ButtonAction = { __type = "Harmony.Engine.Configuration.ButtonCommandAction", EventType = 1, ["DeviceId-"] = 10, CommandName = "2" },
          ButtonLongPressAction = { __type = "Harmony.Engine.Configuration.ButtonSequenceAction", EventType = 2, SequenceId = 502 },
        },
      },
    },
  },
}

local buttonMaps = userconfigreader.getButtonMaps(mapListJson)
currentAccount = {
  currentActivityId = "100",
  buttonMaps = buttonMaps,
  devices = { ["10"] = makeDevice("10") },
  protocols = { p1 = {} },
  activities = { ["100"] = {}, ["200"] = {} },
}

local function drainQueue()
  while #queue > 0 do
    local ev = table.remove(queue, 1)
    ev.fn(ev.params, ev.clientId, function(cid, cmd, err, errStr, body, id, opts)
      callbacks[#callbacks + 1] = { clientId = cid, cmd = cmd, err = err, errStr = errStr, body = body, id = id, opts = opts }
    end)
  end
end

local function sendBtn(verb, extra)
  local p = { clientId = "c1", equadId = extra.equadId, timestamp = tostring(nowMs), id = "req1" }
  for k, v in pairs(extra) do p[k] = v end
  activityHandler.processButtonCommand("control.button?" .. verb, verb, p)
  drainQueue()
end

local function resetLogs()
  broadcasts = {}
  sentCommands = {}
  callbacks = {}
end

resetLogs()
nowMs = 1000
sendBtn("press", { equadId = "16417", indexInMenu = "0", functionGroupType = "0" })
assert(#sentCommands == 0 and #broadcasts == 0, "press should wait")
nowMs = 1150
sendBtn("release", { equadId = "16417", indexInMenu = "0", functionGroupType = "0" })
assert(#sentCommands == 1 and sentCommands[1].command == "1" and sentCommands[1].status == "fire", "short tap must fire digit 1")
assert(#broadcasts == 0, "short tap must not start activity")

resetLogs()
nowMs = 2000
sendBtn("press", { equadId = "16417", indexInMenu = "0", functionGroupType = "0" })
nowMs = 2300
sendBtn("hold", { equadId = "16417", indexInMenu = "0", functionGroupType = "0" })
assert(#broadcasts == 0, "first hold at 300ms must not trigger yet")
nowMs = 2650
sendBtn("hold", { equadId = "16417", indexInMenu = "0", functionGroupType = "0" })
assert(#broadcasts == 1 and broadcasts[1].msg == "run_activity" and broadcasts[1].activityId == "200", "second hold at 650ms must start activity 200")
nowMs = 2750
sendBtn("release", { equadId = "16417", indexInMenu = "0", functionGroupType = "0" })
assert(#sentCommands == 0, "release after long press must not fire digit 1")

resetLogs()
nowMs = 3000
sendBtn("press", { equadId = "16417", indexInMenu = "1", functionGroupType = "0" })
nowMs = 3150
sendBtn("release", { equadId = "16417", indexInMenu = "1", functionGroupType = "0" })
assert(#sentCommands == 1 and sentCommands[1].command == "2", "short tap must fire digit 2")

resetLogs()
nowMs = 4000
sendBtn("press", { equadId = "16417", indexInMenu = "1", functionGroupType = "0" })
nowMs = 4300
sendBtn("hold", { equadId = "16417", indexInMenu = "1", functionGroupType = "0" })
assert(#sentCommands == 0, "sequence hold at 300ms must wait")
nowMs = 4650
sendBtn("hold", { equadId = "16417", indexInMenu = "1", functionGroupType = "0" })
assert(#sentCommands == 1 and sentCommands[1].command == "poweron" and sentCommands[1].status == "fire", "sequence hold at 650ms must run sequence")
nowMs = 4750
sendBtn("release", { equadId = "16417", indexInMenu = "1", functionGroupType = "0" })
assert(#sentCommands == 1, "release after sequence long must not fire digit 2")

resetLogs()
nowMs = 5000
sendBtn("press", { equadId = "16414", buttonKey = "Number1", functionGroupType = "2" })
nowMs = 5150
sendBtn("release", { equadId = "16414", buttonKey = "Number1", functionGroupType = "2" })
assert(#sentCommands == 1 and sentCommands[1].command == "1", "Number1 short tap must fire digit 1")

resetLogs()
nowMs = 6000
sendBtn("press", { equadId = "16414", buttonKey = "Number1", functionGroupType = "2" })
nowMs = 6300
sendBtn("hold", { equadId = "16414", buttonKey = "Number1", functionGroupType = "2" })
nowMs = 6650
sendBtn("hold", { equadId = "16414", buttonKey = "Number1", functionGroupType = "2" })
assert(#broadcasts == 1 and broadcasts[1].msg == "run_activity" and broadcasts[1].activityId == "200", "Number1 long press must start activity 200")
nowMs = 6750
sendBtn("release", { equadId = "16414", buttonKey = "Number1", functionGroupType = "2" })
assert(#sentCommands == 0, "release after Number1 long must not fire digit 1")

resetLogs()
nowMs = 7000
sendBtn("press", { equadId = "16414", buttonKey = "Number2", functionGroupType = "2" })
nowMs = 7300
sendBtn("hold", { equadId = "16414", buttonKey = "Number2", functionGroupType = "2" })
nowMs = 7650
sendBtn("hold", { equadId = "16414", buttonKey = "Number2", functionGroupType = "2" })
assert(#sentCommands == 1 and sentCommands[1].command == "poweron", "Number2 long press must run sequence")
nowMs = 7750
sendBtn("release", { equadId = "16414", buttonKey = "Number2", functionGroupType = "2" })
assert(#sentCommands == 1, "release after Number2 sequence must not fire digit 2")

print("5/5 stock engine digit-hold proofs passed")
