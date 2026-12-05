-- LuaJIT tests for the #294 activity step logging in
-- payload/activity/codexactivity.lua: fireCommandsList runs each remaining
-- step when one fails with 503/500/507 (stock aborts the list and drops the
-- rest), logging every step (started, delayed, sent, failed and why); the
-- params button-press path passes through untouched; getCommands warns when
-- a step is skipped (device/command missing) and when a configured activity
-- delay is zeroed by the dummy-activity flag.
-- No hub is contacted; engine modules are stubs, so "stock" here is a faithful
-- miniature of tasks/harmonyengine/apihandler/activity.lua fireCommandsList
-- (delay steps sleep, device steps send, 503/500/507 aborts) and of
-- tasks/harmonyengine/model/action.lua getCommands.
-- Run from the repo root:
--   luajit tools/touch-validator/codexactivity-step-logging-test.lua

local scriptDir = debug.getinfo(1, "S").source:match("^@(.*/)") or "./"
local repoRoot = scriptDir .. "../.."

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

-- Stock miniature: iterates the list; a command without a device but with a
-- delay sleeps; a device command sends. 503/500/507 returns immediately
-- (aborting the rest). With params, fires one device command and returns.
local function stockFire(attempted, failingName)
  return function(commandsList, devices, params, protocols, args)
    for i = 1, #commandsList do
      local command = commandsList[i]
      local device = devices[command.deviceId]
      attempted[#attempted + 1] = { deviceId = command.deviceId, name = command.name, delay = command.delay, params = params }
      if device then
        if params then
          return true, 200, "OK", command.deviceId
        end
        if command.name == failingName then
          return nil, 503, "boom", command.deviceId
        end
      elseif not command.delay then
        -- No device and no delay: stock does nothing with it.
      end
    end
    return true, 200, "OK"
  end
end

-- Stock getCommands miniature (model/action.lua): nothing is queued when the
-- device is missing (except SendDelay) or the command is unknown.
local function stockGetCommands(self, device, list, stateDelay, helpStage)
  if not device and self.name ~= "SendDelay" then return end
  if self.name == "SendCommand" then
    local command = device.commands[self.parameters.Command]
    if command then
      list[#list + 1] = { name = self.parameters.Command, deviceId = device.id }
    end
  elseif self.name == "SendDelay" then
    list[#list + 1] = { delay = self.parameters.DelayValue }
  end
end

local function openHarness(opts)
  opts = opts or {}
  local logs = {}
  local function logger()
    return {
      notice = function(...) logs[#logs + 1] = { level = "notice", text = table.concat({ ... }, " ") } end,
      warning = function(...) logs[#logs + 1] = { level = "warning", text = table.concat({ ... }, " ") } end,
      error = function(...) logs[#logs + 1] = { level = "error", text = table.concat({ ... }, " ") } end,
      debug = function() end,
    }
  end
  local attempted = {}
  local handler = {
    fireCommandsList = stockFire(attempted, opts.failingName),
  }
  function handler.processButtonCommand(cmd, verb, params) return { code = "200" } end
  local actionClass = { getCommands = stockGetCommands }
  local digest = { configVersion = 1, stateVersion = 1, isDummyActivitySet = function() return opts.dummy == true end }
  setmetatable(digest, { __index = { saveStateDigest = function() end } })

  package.loaded["system"] = nil
  package.loaded["json"] = nil
  package.loaded["log"] = nil
  package.loaded["tasks.harmonywebservices.core.resourcemanager"] = nil
  package.loaded["tasks.harmonywebservices.core.statedigest"] = nil
  package.loaded["tasks.connectserver.core.utils"] = nil
  package.loaded["tasks.harmonyengine.loader.userconfigreader"] = nil
  package.loaded["tasks.harmonyengine.apihandler.activity"] = nil
  package.loaded["tasks.harmonyengine.model.action"] = nil
  package.loaded["codexactivity"] = nil

  local noop = function() end
  package.preload["system"] = function()
    return {
      jiffies = function() return { tomillis = function() return 1000 end } end,
      tiggleWatchDog = noop, yield = noop, blockingSleep = noop, sleep = noop,
      addTask = function() return {} end,
      taskStatus = function() return "dead" end,
      isMessageRegistered = function() return true end,
      sendMessage = function() return true end,
    }
  end
  package.preload["json"] = function()
    return { null = setmetatable({}, { __tostring = function() return "null" end }), decode = noop, encode = function() return "{}" end }
  end
  package.preload["log"] = function() return { logger = logger } end
  package.preload["tasks.harmonywebservices.core.resourcemanager"] = function()
    return {
      isAnySyncInProgress = function() return false end,
      getResource = function() return nil, "missing" end,
      getHubEtag = function() return nil end,
      saveResource = function() return nil, "unused" end,
    }
  end
  package.preload["tasks.harmonywebservices.core.statedigest"] = function()
    return { instance = function() return digest end }
  end
  package.preload["tasks.connectserver.core.utils"] = function()
    return { broadcastEvent = noop, createResponse = function() return {} end }
  end
  local reader = {}
  function reader.getAutomationConfiguration(jsonData, account) return true end
  package.preload["tasks.harmonyengine.loader.userconfigreader"] = function() return reader end
  package.preload["tasks.harmonyengine.apihandler.activity"] = function() return handler end
  package.preload["tasks.harmonyengine.model.action"] = function() return actionClass end

  package.path = repoRoot .. "/payload/activity/?.lua;" .. package.path
  local plugin = require("codexactivity")
  local stockFireCommands = handler.fireCommandsList
  local stockGetCommandsRef = actionClass.getCommands
  plugin:pair("gateway", {})

  return {
    plugin = plugin,
    logs = logs,
    attempted = attempted,
    handler = handler,
    actionClass = actionClass,
    stockFireCommands = stockFireCommands,
    stockGetCommandsRef = stockGetCommandsRef,
  }
end

local function deviceCommands(... )
  local commands = {}
  for _, name in ipairs({ ... }) do commands[name] = true end
  return commands
end

local devices = {
  ["93945208"] = { id = "93945208", commands = deviceCommands("run") },
  ["80909241"] = { id = "80909241", commands = deviceCommands("home") },
}
local function steps()
  return {
    { delay = 8000, name = "" },
    { deviceId = "93945208", name = "run" },
    { deviceId = "80909241", name = "home" },
  }
end

-- == Stock: one failure drops the rest =====================================

 do
  local h = openHarness({ failingName = "run" })
  local result, err = h.stockFireCommands(steps(), devices, nil, {})
  check("stock returns 503", result == nil and err == 503, tostring(err))
  local ranNames = {}
  for i, a in ipairs(h.attempted) do ranNames[i] = a.delay and "delay" or (a.name or "?") end
  check("stock aborts: the step after the failure never runs",
    #h.attempted == 2 and ranNames[1] == "delay" and ranNames[2] == "run",
    table.concat(ranNames, ","))
end

-- == Wrapped: every step runs, first error returned ========================

 do
  local h = openHarness({ failingName = "run" })
  local result, err = h.handler.fireCommandsList(steps(), devices, nil, {})
  check("the failure is still reported to the caller",
    result == nil and err == 503, tostring(err))
  check("every step ran despite the failure", #h.attempted == 3, tostring(#h.attempted))
  local text = {}
  for _, entry in ipairs(h.logs) do text[#text + 1] = entry.level .. ": " .. entry.text end
  local blob = table.concat(text, "\n")
  check("each step is logged as started",
    blob:find("step 1/3", 1, true) ~= nil and blob:find("activity step started", 1, true) ~= nil)
  check("the delay step is logged with its duration",
    blob:find("sleeping 8000 ms", 1, true) ~= nil)
  check("the failure names the step and the error",
    blob:find("activity step failed", 1, true) ~= nil and blob:find("run", 1, true) ~= nil and
    blob:find("err=503", 1, true) ~= nil and blob:find("continuing", 1, true) ~= nil)
end

 do
  local h = openHarness({})
  local result, err = h.handler.fireCommandsList(steps(), devices, nil, {})
  check("a clean list reports success",
    result == true and err == 200, tostring(err))
end

-- == Params: the button path passes through untouched =======================

 do
  local h = openHarness({})
  local before = #h.attempted
  local result, err = h.handler.fireCommandsList(steps(), devices, { buttonStatus = "fire" }, {})
  -- One passthrough call: stock attempts the delay step, fires the run
  -- command, and returns; the home step is not attempted.
  check("with params stock's one-command return is preserved",
    result == true and err == 200 and #h.attempted - before == 2,
    tostring(#h.attempted - before))
  check("the params object reaches the original unchanged",
    h.attempted[before + 1] ~= nil and h.attempted[before + 1].params ~= nil and
    h.attempted[before + 1].params.buttonStatus == "fire")
end

-- == getCommands: skips and zeroed delays are named ========================

 do
  local h = openHarness({ dummy = true })
  local list = {}
  h.actionClass.getCommands({ name = "SendDelay", parameters = { DelayValue = 8000 } }, nil, list)
  check("a dummy-zeroed delay is warned about (and still queued as 0-effect)",
    #list == 1 and #h.logs > 0 and h.logs[#h.logs].level == "warning" and
    h.logs[#h.logs].text:find("zeroed by dummy activity", 1, true) ~= nil,
    h.logs[#h.logs] and h.logs[#h.logs].text or "no log")
end

 do
  local h = openHarness({ dummy = false })
  local list = {}
  h.actionClass.getCommands({ name = "SendDelay", parameters = { DelayValue = 8000 } }, nil, list)
  local warned = false
  for _, entry in ipairs(h.logs) do
    if entry.text:find("zeroed", 1, true) then warned = true end
  end
  check("a normal delay is not warned about", #list == 1 and not warned)
end

 do
  local h = openHarness({})
  local list = {}
  h.actionClass.getCommands({ name = "SendCommand", parameters = { Command = "run", DeviceId = "93945208" } }, nil, list)
  local warned = false
  for _, entry in ipairs(h.logs) do
    if entry.level == "warning" and entry.text:find("step skipped", 1, true) then warned = true end
  end
  check("a step with no device is warned about", #list == 0 and warned)
  local list2 = {}
  local logCountBefore = #h.logs
  h.actionClass.getCommands({ name = "SendCommand", parameters = { Command = "run", DeviceId = "93945208" } },
    devices["93945208"], list2)
  local warned2 = false
  for i = logCountBefore + 1, #h.logs do
    if h.logs[i].text:find("step skipped", 1, true) then warned2 = true end
  end
  check("a queued step is not warned about", #list2 == 1 and not warned2)
end

-- == The wrap installs once ================================================

 do
  local h = openHarness({})
  check("both wraps installed exactly once",
    h.handler.codexStepHook == true and h.actionClass.codexStepHook == true)
  local wrapped = h.handler.fireCommandsList
  local wrappedGet = h.actionClass.getCommands
  check("the wraps are active", wrapped ~= h.stockFireCommands and wrappedGet ~= h.stockGetCommandsRef)
  h.plugin:pair("gateway", {})
  local again = h.handler.fireCommandsList
  check("a second start does not stack another wrapper",
    again == wrapped and h.actionClass.getCommands == wrappedGet)
end

print(string.format("%d/%d checks passed", count - failures, count))
os.exit(failures == 0 and 0 or 1)
