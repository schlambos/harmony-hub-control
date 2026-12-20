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
      attempted[#attempted + 1] = { deviceId = command.deviceId, name = command.name, delay = command.delay, params = params, protocols = protocols }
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
  local actionClass = { getCommands = opts.stockGetCommands or stockGetCommands }
  local deviceClass = { sendCommand = opts.stockSend or function() return true, 200, "OK" end }
  if opts.stockStart then
    handler.startActivity = opts.stockStart(handler)
  end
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
  package.loaded["tasks.harmonyengine.model.device"] = nil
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
  package.preload["tasks.harmonyengine.model.device"] = function() return deviceClass end

  package.path = repoRoot .. "/payload/activity/?.lua;" .. package.path
  local plugin = require("codexactivity")
  local stockFireCommands = handler.fireCommandsList
  local stockGetCommandsRef = actionClass.getCommands
  local stockStartRef = handler.startActivity
  local stockSendRef = deviceClass.sendCommand
  plugin:pair("gateway", {})

  return {
    plugin = plugin,
    logs = logs,
    attempted = attempted,
    handler = handler,
    actionClass = actionClass,
    stockFireCommands = stockFireCommands,
    stockGetCommandsRef = stockGetCommandsRef,
    stockStartRef = stockStartRef,
    stockSendRef = stockSendRef,
    deviceClass = deviceClass,
    reader = reader,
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
  check("a dummy-zeroed delay is logged (and still queued as 0-effect)",
    #list == 1 and #h.logs > 0 and h.logs[#h.logs].level == "notice" and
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
    if entry.text:find("step skipped", 1, true) then warned = true end
  end
  check("a step with no device is logged as skipped", #list == 0 and warned)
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

-- == Stop sequence (#294 follow-up) =========================================
-- Miniature of the stock stop (activityId "-1") in
-- tasks/harmonyengine/apihandler/activity.lua startActivity: the leave pass
-- asks each device of the running activity for Power=Off (SetValue), the
-- PowerOff activity then asks every device again (it is already Off, so
-- nothing more is queued), the leave list goes through fireCommandsList, and
-- the power-offs are sent from startActivity's own loop, which returns at the
-- first 503/500 ("Error in handling callback 1") before updating the current
-- activity.

-- Stock model/device.lua getStateCommands for a discrete Power state.
local function stockStateCommands(self, stateId, value, list)
  local state = self.states[stateId]
  if state == nil then return end
  if state.currentDiscreteState ~= value then
    list[#list + 1] = { name = "power" .. value:lower(), deviceId = self.id }
  end
  state.currentDiscreteState = value
end

-- Stock action getCommands for SetValue (plus SendCommand/SendDelay above).
local function stockGetCommandsWithState(self, device, list, stateDelay, helpStage)
  if self.name == "SetValue" then
    if not device then return end
    stockStateCommands(device, self.parameters.State, self.parameters.Value, list)
    return
  end
  return stockGetCommands(self, device, list, stateDelay, helpStage)
end

local function stopAccount(classes)
  local deviceMeta = { __index = classes.deviceClass }
  local actionMeta = { __index = classes.actionClass }
  local ids = { "54765317", "68403411", "68403367" }
  local account = { currentActivityId = "24481999", devices = {}, activities = {}, protocols = {} }
  local leaveActions, powerActions = {}, {}
  for _, id in ipairs(ids) do
    account.devices[id] = setmetatable({
      id = id,
      transport = 1,
      states = { Power = { currentDiscreteState = "On", currentRelativeState = 0 } },
    }, deviceMeta)
    leaveActions[#leaveActions + 1] = setmetatable(
      { name = "SetValue", parameters = { DeviceId = id, State = "Power", Value = "Off" } }, actionMeta)
    powerActions[#powerActions + 1] = setmetatable(
      { name = "SetValue", parameters = { DeviceId = id, State = "Power", Value = "Off" } }, actionMeta)
  end
  account.activities["24481999"] = { id = "24481999", leaveActions = leaveActions, powerActions = {} }
  account.activities["-1"] = { id = "-1", leaveActions = {}, powerActions = powerActions }
  return account
end

local function makeStockStart(getAccount)
  return function(handler)
    return function(params, clientId, callback)
      if not callback or params.noResponse == true then callback = function() end end
      local account = getAccount()
      local devices = account.devices
      local cmdFinished = "harmony.engine?startActivityFinished"
      local commandsList, leaveCommands = {}, {}
      local leaveActivity = account.activities[account.currentActivityId]
      for _, action in ipairs(leaveActivity and leaveActivity.leaveActions or {}) do
        action:getCommands(devices[action.parameters.DeviceId], commandsList, nil, nil)
      end
      local activity = account.activities[params.activityId]
      for _, action in ipairs(activity.powerActions) do
        local device = devices[action.parameters.DeviceId]
        local state = device and device.states[action.parameters.State]
        if state and (state.currentRelativeState ~= 1 or state.currentDiscreteState ~= "Off") then
          action:getCommands(device, commandsList, nil, nil)
        end
      end
      local ret, err, errStr = handler.fireCommandsList(leaveCommands, devices)
      if err == 503 or err == 500 then
        return callback(nil, cmdFinished, nil, nil, "activityId=" .. account.currentActivityId ..
          ":errorCode=" .. err .. ":errorString=" .. errStr, params.id)
      end
      local total = #commandsList
      for progress = 1, total do
        local command = commandsList[progress]
        local device = devices[command.deviceId]
        ret, err, errStr = device:sendCommand(command, "fire", nil, nil, { deviceId = device.id })
        if progress < total then
          local body = "done=" .. progress .. ":total=" .. total .. ":deviceId=" .. device.id
          if not ret then
            callback(clientId, params.cmd, err, errStr, body, params.id)
            if err == 503 or err == 500 then
              return callback(nil, cmdFinished, nil, nil, "activityId=" .. account.currentActivityId ..
                ":errorCode=" .. err .. ":errorString=" .. errStr .. ":deviceId=" .. device.id, params.id)
            end
          else
            callback(clientId, params.cmd, "100", "Continue", body, params.id)
          end
        end
      end
      callback(clientId, params.cmd, err, errStr, "done=" .. total .. ":total=" .. total, params.id)
      account.currentActivityId = params.activityId
      return callback(nil, cmdFinished, nil, nil,
        "errorCode=200:errorString=OK:activityId=" .. account.currentActivityId, params.id)
    end
  end
end

local function stopSend(sent, failingId)
  return function(self, command, modifier, keyLatency, ipProtocol, args)
    sent[#sent + 1] = self.id
    if self.id == failingId then
      return nil, 503, "IR send failed", self.id
    end
    return true, 200, "OK", self.id
  end
end

local function finishedBody(responses)
  for _, r in ipairs(responses) do
    if r.cmd == "harmony.engine?startActivityFinished" then return r.body end
  end
end

-- Before: stock stop with a failing middle device drops the last one and
-- leaves the old activity current.
 do
  local sent = {}
  local account
  local stockDevice = { sendCommand = stopSend(sent, "68403411") }
  local stockAction = { getCommands = stockGetCommandsWithState }
  account = stopAccount({ deviceClass = stockDevice, actionClass = stockAction })
  local handler = { fireCommandsList = stockFire({}, nil) }
  local start = makeStockStart(function() return account end)(handler)
  local responses = {}
  start({ activityId = "-1", cmd = "harmony.activityengine?runactivity" }, "client",
    function(_, cmd, code, text, body) responses[#responses + 1] = { cmd = cmd, code = code, body = body } end)
  check("stock stop: a failed power-off drops the devices after it",
    #sent == 2 and sent[2] == "68403411", table.concat(sent, ","))
  check("stock stop: the old activity stays current after the failure",
    account.currentActivityId == "24481999" and (finishedBody(responses) or ""):find("errorCode=503", 1, true) ~= nil,
    tostring(account.currentActivityId))
end

-- After: the same stop through the Melodious hooks.
local function runWrappedStop(failingId)
  local sent = {}
  local account
  local h = openHarness({
    stockSend = stopSend(sent, failingId),
    stockStart = makeStockStart(function() return account end),
    stockGetCommands = stockGetCommandsWithState,
  })
  account = stopAccount({ deviceClass = h.deviceClass, actionClass = h.actionClass })
  local responses = {}
  h.handler.startActivity({ activityId = "-1", cmd = "harmony.activityengine?runactivity" }, "client",
    function(_, cmd, code, text, body) responses[#responses + 1] = { cmd = cmd, code = code, body = body } end)
  local warnings, blob = 0, {}
  for _, entry in ipairs(h.logs) do
    if entry.level ~= "notice" then warnings = warnings + 1 end
    blob[#blob + 1] = entry.text
  end
  return { h = h, sent = sent, account = account, responses = responses, warnings = warnings,
    blob = table.concat(blob, "\n") }
end

 do
  local r = runWrappedStop("68403411")
  check("stop: every device still gets its power-off after one fails",
    #r.sent == 3 and r.sent[3] == "68403367", table.concat(r.sent, ","))
  check("stop: the hub ends on PowerOff, not the old activity in error",
    r.account.currentActivityId == "-1" and (finishedBody(r.responses) or ""):find("activityId=-1", 1, true) ~= nil,
    tostring(r.account.currentActivityId))
  check("stop: the failed power-off is logged with its device and error",
    r.blob:find("activity stop step failed: command name=poweroff device=68403411 err=503", 1, true) ~= nil and
    r.blob:find("continuing", 1, true) ~= nil, r.blob)
  check("stop: each power-off sent is logged",
    r.blob:find("activity stop step sent: command name=poweroff device=54765317", 1, true) ~= nil and
    r.blob:find("activity stop step sent: command name=poweroff device=68403367", 1, true) ~= nil)
  check("stop: the outcome is logged under codexactivity",
    r.blob:find("activity stop requested: activity=-1", 1, true) ~= nil and
    r.blob:find("activity stop finished: activity=-1 now=-1 errorCode=200", 1, true) ~= nil and
    r.blob:find("failedSteps=1", 1, true) ~= nil, r.blob)
end

 do
  local r = runWrappedStop(nil)
  check("stop: the second Power=Off pass is logged as no change, not skipped",
    r.blob:find("activity step no change: SetValue Power=Off device=54765317 (already Off)", 1, true) ~= nil and
    r.blob:find("activity step skipped: SetValue", 1, true) == nil, r.blob)
  check("stop: no warning or error lines (each one writes a crash log and stalls the engine)",
    r.warnings == 0, tostring(r.warnings))
  check("stop: a clean stop finishes OK with no failed steps",
    #r.sent == 3 and r.blob:find("failedSteps", 1, true) == nil and
    r.blob:find("activity stop finished: activity=-1 now=-1 errorCode=200", 1, true) ~= nil)
  -- After the stop, sends outside a stop pass through untouched.
  local afterSent = #r.sent
  local device = r.account.devices["68403411"]
  local ok, err = device:sendCommand({ name = "volumeup" }, "fire", nil, nil, { deviceId = device.id })
  check("outside a stop, sends are not logged or altered",
    ok == true and err == 200 and #r.sent == afterSent + 1 and
    r.blob:find("volumeup", 1, true) == nil)
end

 do
  -- A failing send outside a stop keeps its error (button presses, starts).
  local sent = {}
  local h = openHarness({ stockSend = stopSend(sent, "68403411") })
  local device = setmetatable({ id = "68403411" }, { __index = h.deviceClass })
  local ok, err = device:sendCommand({ name = "poweroff" }, "fire", nil, nil, { deviceId = "68403411" })
  check("outside a stop a failed send still reports 503", ok == nil and err == 503, tostring(err))
end

 do
  -- A stop's leave list (Bluetooth power-offs) failing does not abandon the
  -- stop: stock returns "Error in firing leave commands" on 503/500.
  local seen = {}
  local h = openHarness({
    failingName = "run",
    stockStart = function(handler)
      return function(params, clientId, callback)
        seen.result, seen.err = handler.fireCommandsList(steps(), devices)
      end
    end,
  })
  h.handler.startActivity({ activityId = "-1" }, "client", function() end)
  check("stop: a failed leave step is logged and the stop carries on",
    seen.result == true and seen.err == 200 and #h.attempted == 3, tostring(seen.err))
  h.handler.startActivity({ activityId = "24481999" }, "client", function() end)
  check("start: a failed step is still returned as the first failure",
    seen.result == nil and seen.err == 503, tostring(seen.err))
end

 do
  -- A start's failure is still returned (only a stop carries on).
  local h = openHarness({ failingName = "run" })
  local result, err = h.handler.fireCommandsList(steps(), devices, nil, {})
  check("outside a stop fireCommandsList still returns the first failure", result == nil and err == 503)
end

-- == Leave steps (#464) ======================================================
-- Stock startActivity fires the enter list with account.protocols but the
-- leave list without any (apihandler/activity.lua fireCommandsList calls),
-- so a transport-64 device's sendIpCommand gets protocol=nil and ipmanager
-- drops the command ("no matching plugin found") instead of rendering its
-- ControlSection. IR/Bluetooth never read the protocol, so only network
-- devices (Home Assistant, Android TV, webOS, ...) lost their end steps.
-- The wrap must dispatch a protocols-less call with the account's protocols.

 do
  local h = openHarness({})
  local accountProtocols = { ["4242"] = { name = "Melodious Home Assistant" } }
  -- A start-like call hands the wrap the account's protocols.
  h.handler.fireCommandsList(steps(), devices, nil, accountProtocols)
  check("start: the protocols reach the stock send",
    h.attempted[#h.attempted].protocols == accountProtocols)
  -- The leave-like call (the only end step is an HA command) passes none.
  local before = #h.attempted
  h.handler.fireCommandsList({ { deviceId = "93945208", name = "run" } }, devices)
  check("leave: an end step is dispatched with the start's protocols",
    #h.attempted - before == 1 and h.attempted[before + 1].protocols == accountProtocols,
    tostring(h.attempted[before + 1].protocols))
 end

 do
  -- No start has handed protocols over yet: the account captured at config
  -- load supplies them, and a fresh capture beats the cached table.
  local h = openHarness({})
  local cached = { ["1"] = { name = "stale" } }
  local fresh = { ["2"] = { name = "fresh" } }
  h.handler.fireCommandsList(steps(), devices, nil, cached)
  h.reader.getAutomationConfiguration({}, { buttonMaps = {}, protocols = fresh })
  local before = #h.attempted
  h.handler.fireCommandsList({ { deviceId = "93945208", name = "run" } }, devices)
  check("leave: the engine account's protocols win over the cached ones",
    h.attempted[before + 1].protocols == fresh)
 end

 do
  -- Nothing captured anywhere: still fires, with nil as stock handed it.
  local h = openHarness({})
  local result, err = h.handler.fireCommandsList({ { deviceId = "93945208", name = "run" } }, devices)
  check("leave: with no protocols anywhere the step still runs",
    result == true and err == 200 and h.attempted[1].protocols == nil)
 end

print(string.format("%d/%d checks passed", count - failures, count))
os.exit(failures == 0 and 0 or 1)
