-- Stock-engine proof for #369:
-- Loads Logitech's stock userconfigreader.lua + activity.lua from re/luaworks/
-- (when present locally; skipped in CI where re/ is untracked) and proves:
-- 1. A Smart Control hard key (HardRemoteButton in 16414Activity100) whose
--    PRESS is a ButtonSequenceAction (EventType 1), with the sequence in its
--    own map, runs that sequence on a tap.
-- 2. The same key shape with a command press and a ButtonSequenceAction
--    hold (EventType 2) fires the command on tap and the sequence on hold.
--
-- Run from repo root:
--   luajit tools/touch-validator/stock-engine-hard-key-sequence-test.lua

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
      ["volumeup"] = { name = "volumeup", protocolId = "p1", code = "cv", deviceId = id, delay = 0, transport = 1 },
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
    { __type = "Harmony.Engine.Configuration.RootButtonMap", ButtonMapIdentifier = "16414Root", Buttons = {}, Sequences = {} },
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
            { __type = "Harmony.Engine.Configuration.ButtonDelayAction", Order = 2, Duration = 1 },
            { __type = "Harmony.Engine.Configuration.ButtonCommandAction", Order = 3, ["DeviceId-"] = 10, CommandName = "VolumeUp" },
          },
        },
      },
      Buttons = {
        {
          __type = "Harmony.Engine.Configuration.HardRemoteButton",
          FunctionGroupType = 0,
          ButtonKey = "Green",
          ButtonAction = { __type = "Harmony.Engine.Configuration.ButtonSequenceAction", EventType = 1, SequenceId = 502 },
          ButtonLongPressAction = { __type = "Harmony.Engine.Configuration.ButtonCommandAction", EventType = 2, ["DeviceId-"] = 10, CommandName = "2" },
        },
        {
          __type = "Harmony.Engine.Configuration.HardRemoteButton",
          FunctionGroupType = 0,
          ButtonKey = "Blue",
          ButtonAction = { __type = "Harmony.Engine.Configuration.ButtonCommandAction", EventType = 1, ["DeviceId-"] = 10, CommandName = "1" },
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
  activities = { ["100"] = {} },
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

-- 1. Green: sequence press runs the whole sequence on a tap.
resetLogs()
nowMs = 1000
sendBtn("press", { equadId = "16414", buttonKey = "Green", functionGroupType = "0" })
nowMs = 1150
sendBtn("release", { equadId = "16414", buttonKey = "Green", functionGroupType = "0" })
assert(#sentCommands == 2, "sequence press must run both steps, got " .. #sentCommands)
assert(sentCommands[1].command == "poweron", "first step must be PowerOn")
assert(sentCommands[2].command == "volumeup", "second step must be VolumeUp")

-- 2. Green hold (>=550ms): the distinct hold command fires, not the sequence again.
resetLogs()
nowMs = 2000
sendBtn("press", { equadId = "16414", buttonKey = "Green", functionGroupType = "0" })
nowMs = 2300
sendBtn("hold", { equadId = "16414", buttonKey = "Green", functionGroupType = "0" })
assert(#sentCommands == 0, "first hold at 300ms must not fire the hold action yet")
nowMs = 2650
sendBtn("hold", { equadId = "16414", buttonKey = "Green", functionGroupType = "0" })
assert(#sentCommands == 1 and sentCommands[1].command == "2", "hold must fire the distinct hold command once")
nowMs = 2750
sendBtn("release", { equadId = "16414", buttonKey = "Green", functionGroupType = "0" })
assert(#sentCommands == 1, "release after hold must not run the sequence press")

-- 3. Blue: command press on tap, sequence on hold.
resetLogs()
nowMs = 3000
sendBtn("press", { equadId = "16414", buttonKey = "Blue", functionGroupType = "0" })
nowMs = 3150
sendBtn("release", { equadId = "16414", buttonKey = "Blue", functionGroupType = "0" })
assert(#sentCommands == 1 and sentCommands[1].command == "1", "tap must fire the press command")

resetLogs()
nowMs = 4000
sendBtn("press", { equadId = "16414", buttonKey = "Blue", functionGroupType = "0" })
nowMs = 4300
sendBtn("hold", { equadId = "16414", buttonKey = "Blue", functionGroupType = "0" })
assert(#sentCommands == 0, "sequence hold at 300ms must wait")
nowMs = 4650
sendBtn("hold", { equadId = "16414", buttonKey = "Blue", functionGroupType = "0" })
assert(#sentCommands == 2 and sentCommands[1].command == "poweron" and sentCommands[2].command == "volumeup", "hold must run the whole sequence")
nowMs = 4750
sendBtn("release", { equadId = "16414", buttonKey = "Blue", functionGroupType = "0" })
assert(#sentCommands == 2, "release after sequence hold must not fire the press command")

print("3/3 stock engine hard-key sequence-press proofs passed")
