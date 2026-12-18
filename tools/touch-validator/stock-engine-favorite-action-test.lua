-- Stock-engine proof for action tiles (#310):
-- Loads Logitech's stock apihandler/activity.lua and userconfigreader.lua from
-- re/luaworks/ (when present locally; skipped in CI where re/ is untracked),
-- starts the real payload/activity/codexactivity.lua on them, and proves:
-- 1. The plugin's hook lands on the stock processChangeChannel.
-- 2. A favorite that carries an action runs its device command through the
--    stock processHoldAction and command queue (one press, one release) and
--    the tuner gets nothing.
-- 3. A plain channel is tuned by the stock changeChannel, untouched.
-- 4. When the command can't be run, the stock engine tunes instead.
--
-- Run from repo root:
--   luajit tools/touch-validator/stock-engine-favorite-action-test.lua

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

package.path = scriptDir .. "lib/?.lua;" .. package.path
local H = require("engine_harness")
local NULL, encodeJson, decodeJson = H.NULL, H.encodeJson, H.decodeJson
local check, stats = H.newReporter()


local nowMs = 1000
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

local sleeps = {}
package.preload["system"] = function()
  return {
    jiffies = function() return makeJiffies(nowMs) end,
    -- processHoldAction waits 170 ms between its press and its release.
    blockingSleep = function(ms) sleeps[#sleeps + 1] = ms; nowMs = nowMs + (ms or 0) end,
    sleep = noop,
    tiggleWatchDog = noop, yield = noop,
    addTask = function() return {} end,
    killTask = noop,
    taskStatus = function() return "dead" end,
    isMessageRegistered = function() return true end,
    sendMessage = function() return true end,
    broadcastMessage = noop,
    safeCall = function(f, ...) return pcall(f, ...) end,
    uuid = function() return "00000000-0000-4000-8000-000000000001" end,
    log = { loggly = {} },
    io = io,
  }
end
package.preload["json"] = function()
  return { null = NULL, encode = encodeJson, decode = decodeJson }
end
local notices = {}
package.preload["log"] = function()
  local logger = setmetatable({}, { __index = function() return noop end })
  logger.loggly = {}
  logger.notice = function(...)
    local parts = {}
    for i = 1, select("#", ...) do parts[#parts + 1] = tostring((select(i, ...))) end
    notices[#notices + 1] = table.concat(parts, " ")
  end
  -- A warning or an error writes a crash log on the hub: the hook may log neither.
  logger.warning = function(...) notices[#notices + 1] = "WARNING " .. tostring((...)) end
  logger.error = function(...) notices[#notices + 1] = "ERROR " .. tostring((...)) end
  return { logger = function() return logger end }
end

local queue = {}
package.preload["tasks.eventqueue.core.actionqueue"] = function()
  return {
    pushBack = function(ev) queue[#queue + 1] = ev end,
    clearHoldEvents = noop,
    isButtonEventPresent = function() return false end,
  }
end
package.preload["tasks.eventqueue.model.event"] = function()
  return function(name, params, clientId, fn, cb)
    return { name = name, params = params, clientId = clientId, fn = fn, cb = cb }
  end
end
package.preload["tasks.eventqueue.core.haactionqueue"] = function()
  return { getQueueSize = function() return 0 end, popAll = noop }
end
package.preload["tasks.automation.core.hamanager"] = function()
  return { haManagerQueue = noop, haButtonHandler = noop }
end
local callbacks = {}
package.preload["tasks.connectserver.core.utils"] = function()
  return {
    -- As the stock one builds an answer.
    createResponse = function(cmd, code, msg, body)
      return { data = { cmd = cmd, errorCode = code, errorString = msg, body = body } }
    end,
    sendResponse = function(clientId, cmd, err, errStr, body)
      callbacks[#callbacks + 1] = { via = "send", clientId = clientId, cmd = cmd, err = err, errStr = errStr, body = body }
    end,
    directResponse = function(clientId, cmd, err, errStr, body)
      callbacks[#callbacks + 1] = { via = "direct", clientId = clientId, cmd = cmd, err = err, errStr = errStr, body = body }
    end,
    broadcastEvent = noop,
  }
end
package.preload["tasks.connectserver.core.engine"] = function() return {} end
package.preload["tasks.harmonyengine.core.bthidmanager"] = function()
  return { instance = function() return { isConnected = function() return false end } end }
end
package.preload["tasks.harmonyengine.core.kbdhidmanager"] = function()
  return { instance = function() return {} end }
end
package.preload["tasks.harmonyengine.core.ipmanager"] = function() return { sendHold = noop } end
package.preload["tasks.harmonyengine.core.irmanager"] = function() return { sendHeartBeat = noop } end
package.preload["tasks.harmonyengine.core.hidcodes"] = function() return { keyCodes = {} } end
package.preload["tasks.harmonywebservices.core.common"] = function() return {} end
package.preload["tasks.harmonywebservices.core.preferencemanager"] = function() return { mode = 3 } end
package.preload["tasks.harmonyengine.apihandler.sleeptimer"] = function() return {} end
package.preload["tasks.crashlog.apihandler.usagelog"] = function()
  return { postDebugEvent = noop, postUsageEvent = noop, postAnalyticEvent = noop }
end
package.preload["common.preferences"] = function() return {} end

local currentAccount
local stateDigestInst = {
  stateVersion = 1, configVersion = 1, activityStatus = 2, activityId = "100", sequence = false,
  isDummyActivitySet = function() return false end,
  saveStateDigest = noop,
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

-- The hub's stored resources: the tuner's favorites, one of them a tile.
local stored = {
  CD_10 = { id = "rec-10", services = { ["{svc}"] = { dialPositions = {
    { number = "12", name = "News", station = "s1" },
    { number = "901", name = "Garage", station = "s2", action = { deviceId = "20", command = "Input 2" } },
    { number = "902", name = "Gone", station = "s3", action = { deviceId = "20", command = "Removed" } },
  } } } },
}
package.preload["tasks.harmonywebservices.core.resourcemanager"] = function()
  return {
    isAnySyncInProgress = function() return false end,
    getResource = function(name)
      if not stored[name] then return nil, "indexInfo not available for the resource " .. name end
      return "200", '"etag-' .. name .. '"', decodeJson(encodeJson(stored[name]))
    end,
    getHubEtag = function() return "1" end,
    saveResource = function() return nil, "unused" end,
  }
end
local realOpen = io.open
io.open = function(path, mode)
  if path == "/data/resources/index.json" then
    local text = '{"CD_10":"{\\"type\\":\\"application/json\\"}"}'
    return { read = function() return text end, close = noop }
  end
  if path:find("^/data/") or path:find("^/var/volatile/") or path:find("^/etc/melodious") or path:find("^/tmp/codex") then
    return nil
  end
  return realOpen(path, mode)
end

local reader = require("tasks.harmonyengine.loader.userconfigreader")
local activityHandler = require("tasks.harmonyengine.apihandler.activity")
local stockChange = activityHandler.processChangeChannel
check("the stock handler loaded", type(stockChange) == "function" and
  type(activityHandler.processHoldAction) == "function" and type(activityHandler.changeChannel) == "function")

package.path = repoRoot .. "/payload/activity/?.lua;" .. package.path
local plugin = require("codexactivity")
plugin:pair("gateway", {})
check("codexactivity installed its hook on the stock change-channel handler",
  activityHandler.codexFavoriteActionHook == true and activityHandler.processChangeChannel ~= stockChange)

-- Devices as the stock handler uses them: commands by lower-cased name.
local sent, tunedTo = {}, {}
local function makeDevice(id, commands)
  local device = { id = id, manufacturer = "Test", transport = 1, properties = {}, commands = {} }
  for _, name in ipairs(commands) do
    device.commands[string.lower(name)] = { name = string.lower(name), protocolId = "p1", deviceId = id, transport = 1 }
  end
  function device:getCommand(name) return self.commands[name] end
  function device:delayRequired() return nil end
  function device:sendCommand(command, status)
    sent[#sent + 1] = { deviceId = self.id, command = command.name, status = status }
    return true, "200", "OK"
  end
  function device:setChannel(channel)
    tunedTo[#tunedTo + 1] = { deviceId = self.id, channel = channel }
    return true, "200", "OK"
  end
  return device
end
currentAccount = {
  currentActivityId = "100",
  buttonMaps = {},
  devices = { ["10"] = makeDevice("10", { "1", "2" }), ["20"] = makeDevice("20", { "Input 2", "PowerOn" }) },
  protocols = { p1 = {} },
  activities = { ["100"] = { roles = { ChannelChangingActivityRole = "10" }, activityType = 1 } },
}
-- The engine hands its account to the reader on every config load; the
-- plugin keeps it from there (it may not require the session itself).
pcall(reader.getAutomationConfiguration, {}, currentAccount)

local function drainQueue()
  local names = {}
  while #queue > 0 do
    local ev = table.remove(queue, 1)
    names[#names + 1] = ev.name
    ev.fn(ev.params, ev.clientId, function(cid, cmd, err, errStr, body)
      callbacks[#callbacks + 1] = { via = "event", clientId = cid, cmd = cmd, err = err, errStr = errStr, body = body }
    end)
  end
  return names
end
local function favorite(channel)
  sent, tunedTo, callbacks, notices, sleeps, queue = {}, {}, {}, {}, {}, {}
  nowMs = nowMs + 5000
  local answer = activityHandler.processChangeChannel("harmony.engine?changeChannel", "changechannel",
    { channel = channel, clientId = "elite", id = "req-1", timestamp = nowMs })
  local queued = {}
  for i, ev in ipairs(queue) do queued[i] = ev.name end
  return answer, queued, drainQueue()
end
local function logged(text)
  for _, line in ipairs(notices) do
    if line:find(text, 1, true) then return true end
  end
  return false
end

-- 1. The tile: the command runs, the tuner gets nothing.
local answer, queued = favorite("901")
check("a tile is answered 200 at once", type(answer) == "table" and answer.data.errorCode == "200" and
  answer.data.cmd == "harmony.engine?changeChannel", encodeJson(answer))
check("the stock queue got one press and one release, and no channel change",
  #queued == 2 and queued[1] == "pressCommand" and queued[2] == "cancelCommand", table.concat(queued, ","))
check("the stock engine sent the command to the action's device", #sent >= 1 and sent[1].deviceId == "20" and
  sent[1].command == "input 2" and sent[1].status == "press", encodeJson(sent))
check("the tuner was not asked to tune", #tunedTo == 0, encodeJson(tunedTo))
check("the press was held 170 ms, as a tap from an app is", sleeps[1] == 170, encodeJson(sleeps))
check("it is logged at notice level only", logged("favorite 901 runs Input 2 on device 20") and
  not logged("WARNING") and not logged("ERROR"), table.concat(notices, " | "))

-- 2. A plain channel: the stock handler tunes it.
answer, queued = favorite("12")
check("a plain channel is queued for the stock changeChannel", answer == nil and #queued == 1 and
  queued[1] == "changeChannel", table.concat(queued, ","))
check("the tuner tunes it, and no command goes to the other device", #tunedTo == 1 and
  tunedTo[1].deviceId == "10" and tunedTo[1].channel == "12" and #sent == 0, encodeJson(tunedTo))

-- 3. A number that is no favorite at all.
answer, queued = favorite("5")
check("a number that is no favorite is tuned", #tunedTo == 1 and tunedTo[1].channel == "5" and #sent == 0)

-- 4. A tile whose command the engine no longer has: tune instead.
answer, queued = favorite("902")
check("a tile whose command is gone falls back to tuning", #queued == 1 and queued[1] == "changeChannel" and
  #tunedTo == 1 and tunedTo[1].channel == "902" and #sent == 0, table.concat(queued, ","))
check("and says so at notice level", logged("tuning instead") and not logged("WARNING") and not logged("ERROR"),
  table.concat(notices, " | "))

-- 5. The stock processHoldAction refusing or failing: tune instead.
local stockHold = activityHandler.processHoldAction
activityHandler.processHoldAction = function() error("hold action broke") end
answer, queued = favorite("901")
check("an error in the stock hold action falls back to tuning", #tunedTo == 1 and tunedTo[1].channel == "901" and
  #sent == 0 and logged("favorite action failed, tuning instead") and not logged("ERROR"),
  table.concat(notices, " | "))
activityHandler.processHoldAction = function(cmd)
  return { data = { cmd = cmd, errorCode = "504", errorString = "Insufficient Arguments" } }
end
answer, queued = favorite("901")
check("a refusal from the stock hold action falls back to tuning", #tunedTo == 1 and tunedTo[1].channel == "901")
activityHandler.processHoldAction = stockHold
answer, queued = favorite("901")
check("with the stock hold action back, the tile runs again", #sent >= 1 and sent[1].command == "input 2" and
  #tunedTo == 0, encodeJson(sent))

print(string.format("%d/%d stock engine favorite-action proofs passed", stats.count - stats.failures, stats.count))
os.exit(stats.failures == 0 and 0 or 1)
