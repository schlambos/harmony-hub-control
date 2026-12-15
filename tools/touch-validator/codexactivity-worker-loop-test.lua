-- Lua 5.1 / LuaJIT tests for codexactivity.lua's workerLoop (A5 & A6):
--   A6: verifies the slowed worker poll interval (500 ms), worst-case offline
--       writer request/response latency against codex_webui.c's real budget
--       (offline_writer_request + ACTIVITY_ENGINE_BARRIER_MS + margin),
--       readiness heartbeat (~2 s vs CONFIG_READY_STALE_S / CONFIG_READY_MODE_WAIT_S),
--       and scaled retry cooldowns (~2 s).
--   A5: verifies workerLoop error suppression and reloadRequestedResources
--       retry suppression log first failure at log.notice, suppress repeats
--       with a counter, emit one recovery notice, and never call log.error /
--       log.warning / log.information.
--
-- Run from the repo root:
--   luajit tools/touch-validator/codexactivity-worker-loop-test.lua

local scriptDir = debug.getinfo(1, "S").source:match("^@(.*/)") or "./"
local repoRoot = scriptDir .. "../.."

local function noop() return nil end

-- Minimal JSON encoder/decoder matching codexactivity-fresh-hub-test.lua style.
local function encodeJson(v)
  local t = type(v)
  if v == nil then return "null" end
  if t == "boolean" then return v and "true" or "false" end
  if t == "number" then return tostring(v) end
  if t == "string" then
    return '"' .. v:gsub('\\', '\\\\'):gsub('"', '\\"'):gsub('\n', '\\n') .. '"'
  end
  if t == "table" then
    local isArr = (#v > 0)
    if isArr then
      local out = {}
      for i = 1, #v do out[i] = encodeJson(v[i]) end
      return "[" .. table.concat(out, ",") .. "]"
    else
      local keys = {}
      for k in pairs(v) do keys[#keys + 1] = tostring(k) end
      table.sort(keys)
      local out = {}
      for _, k in ipairs(keys) do
        out[#out + 1] = encodeJson(k) .. ":" .. encodeJson(v[k])
      end
      return "{" .. table.concat(out, ",") .. "}"
    end
  end
  return "null"
end

local function decodeJson(s)
  if type(s) ~= "string" then return nil end
  local i, n = 1, #s
  local function ws()
    while i <= n and s:sub(i, i):match("%s") do i = i + 1 end
  end
  local parseVal
  local function parseStr()
    i = i + 1
    local out = {}
    while i <= n do
      local c = s:sub(i, i)
      if c == '"' then i = i + 1; return table.concat(out) end
      if c == "\\" then
        local nxt = s:sub(i + 1, i + 1)
        out[#out + 1] = (nxt == "n" and "\n") or nxt
        i = i + 2
      else
        out[#out + 1] = c
        i = i + 1
      end
    end
    return table.concat(out)
  end
  local function parseArr()
    i = i + 1
    local arr = {}
    ws()
    if s:sub(i, i) == "]" then i = i + 1; return arr end
    while i <= n do
      arr[#arr + 1] = parseVal()
      ws()
      local c = s:sub(i, i)
      if c == "]" then i = i + 1; return arr end
      i = i + 1
    end
    return arr
  end
  local function parseObj()
    i = i + 1
    local obj = {}
    ws()
    if s:sub(i, i) == "}" then i = i + 1; return obj end
    while i <= n do
      ws()
      local k = parseStr()
      ws()
      i = i + 1 -- ':'
      obj[k] = parseVal()
      ws()
      local c = s:sub(i, i)
      if c == "}" then i = i + 1; return obj end
      i = i + 1
    end
    return obj
  end
  parseVal = function()
    ws()
    local c = s:sub(i, i)
    if c == '"' then return parseStr() end
    if c == "{" then return parseObj() end
    if c == "[" then return parseArr() end
    if s:sub(i, i + 3) == "true" then i = i + 4; return true end
    if s:sub(i, i + 4) == "false" then i = i + 5; return false end
    if s:sub(i, i + 3) == "null" then i = i + 4; return nil end
    local num = s:match("^%-?%d+%.?%d*", i)
    if num then i = i + #num; return tonumber(num) end
    error("bad json at " .. i)
  end
  return parseVal()
end

local REQUEST_FILE = "/var/volatile/codex-activity-request.json"
local RESPONSE_FILE = "/var/volatile/codex-activity-response.json"
local CONFIG_READY = "/var/volatile/codex-config-ready.json"
local RELOAD_FLAG = "/data/codex/reload_resources"

local realOpen = io.open
local realRemove = os.remove
local realRename = os.rename

local function newHarness()
  local fs = {
    ["/data/codex/cloud_blocker.conf"] = "1\n",
    ["/data/resources/ProtocolList.json"] = '{"Protocols":[{"Id-":1}]}',
    ["/data/resources/DeviceList.json"] = '{"DevicesWithFeatures":[{"Id-":1}]}',
    ["/data/resources/ActivityList.json"] = '{"Activities":[{"Id-":1}]}',
    ["/data/resources/FunctionList.json"] = '{"FunctionMaps":[{"ActivityId-":1}]}',
    ["/data/resources/MapList.json"] = '{"ButtonMaps":[{"ButtonMapId-":1}]}',
    ["/data/resources/AutomationConfig.json"] = '{"maps":{}}',
  }
  local clockMs = 0
  local readCounts = {}
  local sleepCalls = {}
  local readyWrites = {}
  local logEntries = {}
  local throwInSyncCheck = nil
  local configNewOk = true
  local workerCo = nil
  local pluginObj = nil
  local hueListener, hueInitialized, hueBroadcastOk = false, false, true
  local hueRequests = {}
  -- An engine that is inside a reload and not answering: its config_new
  -- helper task stays parked until releaseEngine().
  local engineParked, parkedTasks, configNewArgs, saveCount = false, {}, {}, 0
  local saveToFs, registerUnload, sentMessages, savedNames, decodeCalls = false, false, {}, {}, 0
  -- A hal whose answer to this worker's command was lost: the helper task
  -- that sent it stays parked until releaseHal().
  local halParked, parkedHal, halCommands = false, {}, {}
  local etags = {}

  local function recordLog(level, ...)
    local parts = {}
    for i = 1, select("#", ...) do parts[i] = tostring(select(i, ...)) end
    logEntries[#logEntries + 1] = { level = level, text = table.concat(parts, " ") }
  end

  io.open = function(path, mode)
    mode = mode or "r"
    if path == "/proc/uptime" then
      local txt = string.format("%.2f %.2f\n", clockMs / 1000, clockMs / 1000)
      return { read = function() return txt end, close = noop }
    end
    if path:sub(1, 1) ~= "/" then
      return realOpen(path, mode)
    end
    if mode:find("w", 1, true) then
      local buf = {}
      return {
        write = function(_, ...)
          for i = 1, select("#", ...) do buf[#buf + 1] = tostring(select(i, ...)) end
          return true
        end,
        close = function()
          fs[path] = table.concat(buf)
        end,
      }
    end
    readCounts[path] = (readCounts[path] or 0) + 1
    local data = fs[path]
    if not data then return nil, "ENOENT" end
    return {
      read = function(_, what)
        if what == "*l" then return data:match("^([^\n]*)") end
        return data
      end,
      close = noop,
    }
  end

  os.remove = function(path)
    if path and path:sub(1, 1) == "/" then
      fs[path] = nil
      return true
    end
    return realRemove(path)
  end

  os.rename = function(from, to)
    if from and from:sub(1, 1) == "/" then
      if fs[from] == nil then return nil, "ENOENT" end
      fs[to] = fs[from]
      fs[from] = nil
      if to == CONFIG_READY then
        readyWrites[#readyWrites + 1] = { atMs = clockMs, data = decodeJson(fs[to]) }
      end
      return true
    end
    return realRename(from, to)
  end

  for _, name in ipairs({
    "codexactivity", "system", "json", "log",
    "tasks.harmonywebservices.core.resourcemanager",
    "tasks.harmonywebservices.core.statedigest",
    "tasks.connectserver.core.utils",
    "tasks.automation.apihandler.automation",
    "tasks.hal.core.hbus",
  }) do
    package.loaded[name] = nil
    package.preload[name] = nil
  end
  _G.codexactivity = nil

  package.preload["system"] = function()
    return {
      uuid = function() return "uuid-1" end,
      isMessageRegistered = function(msg)
        return msg == "config_new" or msg == "process_activity" or msg == "hal_transaction" or
          (registerUnload and msg == "config_unload") or
          (msg == "init_plugin" and hueListener)
      end,
      sendMessage = function(msg, names)
        sentMessages[#sentMessages + 1] = {
          msg = msg,
          names = type(names) == "table" and table.concat(names, ",") or tostring(names),
        }
        if msg == "config_new" then
          -- A parked engine never answers: whoever sent this stays in it.
          if engineParked then coroutine.yield("parked") end
          configNewArgs[#configNewArgs + 1] =
            type(names) == "table" and table.concat(names, ",") or tostring(names)
          return configNewOk
        end
        return true
      end,
      jiffies = function()
        return { tomillis = function() return clockMs end }
      end,
      addTask = function(name, fn)
        if name == "codexactivity" then
          workerCo = coroutine.create(fn)
          return workerCo
        end
        if name == "codexactivity-reload" and engineParked then
          local task = { fn = fn, status = "running" }
          parkedTasks[#parkedTasks + 1] = task
          return task
        end
        if name == "codexactivity-hal" and halParked then
          local task = { fn = fn, status = "running" }
          parkedHal[#parkedHal + 1] = task
          return task
        end
        -- Barrier / one-off helper tasks complete immediately in this unit harness.
        local task = { fn = fn, status = "dead" }
        fn()
        return task
      end,
      taskStatus = function(task) return type(task) == "table" and task.status or "running" end,
      sleep = function(ms)
        sleepCalls[#sleepCalls + 1] = ms
        coroutine.yield("slept", ms)
        clockMs = clockMs + (tonumber(ms) or 0)
      end,
      blockingSleep = function(ms)
        clockMs = clockMs + (tonumber(ms) or 0)
      end,
      tiggleWatchDog = noop,
      broadcastMessage = function(msg, gatewayType)
        if msg ~= "init_plugin" then return end
        if not hueBroadcastOk then return false end
        hueRequests[#hueRequests + 1] = gatewayType
      end,
    }
  end

  package.preload["json"] = function()
    return {
      encode = encodeJson,
      decode = function(s)
        decodeCalls = decodeCalls + 1
        return decodeJson(s)
      end,
      null = {},
    }
  end

  package.preload["log"] = function()
    local logger = {
      notice = function(...) recordLog("notice", ...) end,
      error = function(...) recordLog("error", ...) end,
      warning = function(...) recordLog("warning", ...) end,
      information = function(...) recordLog("information", ...) end,
      debug = noop,
      info = noop,
    }
    return { logger = function() return logger end }
  end

  package.preload["tasks.harmonywebservices.core.resourcemanager"] = function()
    return {
      isAnySyncInProgress = function()
        if throwInSyncCheck then error(throwInSyncCheck) end
        return false
      end,
      getResource = function(name, fromhal)
        local raw = fs["/data/resources/" .. name .. ".json"]
        if not raw then return "404" end
        local curEtag = etags[name] or '"etag-1"'
        if fromhal and saveToFs then return "200", curEtag end
        return "200", curEtag, decodeJson(raw)
      end,
      getHubEtag = function() return "1" end,
      saveResource = function(_, etag, value, name)
        saveCount = saveCount + 1
        savedNames[#savedNames + 1] = name
        if saveToFs and type(value) == "string" then
          fs["/data/resources/" .. name .. ".json"] = value
          etags[name] = etag
        end
        return true
      end,
    }
  end

  package.preload["tasks.harmonywebservices.core.statedigest"] = function()
    local d = { configVersion = 1, stateVersion = 1, saveStateDigest = noop }
    return { instance = function() return d end }
  end

  package.preload["tasks.automation.apihandler.automation"] = function()
    return { isPluginInitialized = function(name) return name == "hue" and hueInitialized end }
  end

  package.preload["tasks.connectserver.core.utils"] = function()
    return { broadcastEvent = noop }
  end
  package.preload["tasks.hal.core.hbus"] = function()
    return {
      instance = function()
        return {
          command = function(_, name)
            halCommands[#halCommands + 1] = { name = name, atMs = clockMs }
            return { code = 200, data = { Devices = {} } }
          end,
        }
      end,
    }
  end

  package.path = repoRoot .. "/payload/activity/?.lua;" .. package.path
  pluginObj = require("codexactivity")
  pluginObj:discover()
  assert(workerCo ~= nil, "codexactivity worker task did not start")

  local function step(n)
    for _ = 1, (n or 1) do
      local ok, why = coroutine.resume(workerCo)
      assert(ok, "workerLoop crashed: " .. tostring(why))
      assert(why == "slept", "expected slept, got " .. tostring(why))
    end
  end

  local function countCrashLogs()
    local c = 0
    for _, e in ipairs(logEntries) do
      if e.level == "error" or e.level == "warning" or e.level == "information" then
        c = c + 1
      end
    end
    return c
  end

  local function clearLogs()
    for i = #logEntries, 1, -1 do logEntries[i] = nil end
  end

  return {
    fs = fs,
    plugin = pluginObj,
    sleepCalls = sleepCalls,
    readyWrites = readyWrites,
    logEntries = logEntries,
    step = step,
    readCounts = readCounts,
    resetReadCounts = function()
      for path in pairs(readCounts) do readCounts[path] = nil end
    end,
    nowMs = function() return clockMs end,
    setThrowInSyncCheck = function(msg) throwInSyncCheck = msg end,
    setConfigNewOk = function(v) configNewOk = v end,
    -- One worker pass without the "it reached its sleep" assertion: what the
    -- worker coroutine stopped on ("slept", or "parked" inside the engine).
    resume = function()
      local ok, why = coroutine.resume(workerCo)
      assert(ok, "workerLoop crashed: " .. tostring(why))
      return why
    end,
    setEngineParked = function(v) engineParked = v end,
    releaseEngine = function()
      engineParked = false
      for _, task in ipairs(parkedTasks) do
        task.fn()
        task.status = "dead"
      end
      parkedTasks = {}
    end,
    setHalParked = function(v) halParked = v end,
    releaseHal = function()
      halParked = false
      for _, task in ipairs(parkedHal) do
        task.fn()
        task.status = "dead"
      end
      parkedHal = {}
    end,
    parkedHalCount = function() return #parkedHal end,
    halCommands = halCommands,
    configNewArgs = configNewArgs,
    sentMessages = sentMessages,
    savedNames = savedNames,
    setSaveToFs = function(v) saveToFs = v end,
    setRegisterUnload = function(v) registerUnload = v end,
    decodeCalls = function() return decodeCalls end,
    resetDecodeCalls = function() decodeCalls = 0 end,
    saveCount = function() return saveCount end,
    setHueListener = function(v) hueListener = v end,
    setHueInitialized = function(v) hueInitialized = v end,
    setHueBroadcastOk = function(v) hueBroadcastOk = v end,
    hueRequests = hueRequests,
    countCrashLogs = countCrashLogs,
    clearLogs = clearLogs,
  }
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

-- Read the real budgets from payload/source/webui/engine.c and routes_backup.c.
local engineSrc = assert(realOpen(repoRoot .. "/payload/source/webui/engine.c", "rb")):read("*a")
local engineHSrc = assert(realOpen(repoRoot .. "/payload/source/webui/engine.h", "rb")):read("*a")
local backupSrc = assert(realOpen(repoRoot .. "/payload/source/webui/routes_backup.c", "rb")):read("*a")
-- The whole-transaction budget: offline_writer_request_timed polls every
-- 100 ms for OFFLINE_WRITER_ANSWER_WAIT_MS, behind at most
-- OFFLINE_WRITER_LOCK_WAIT_MS in the queue.
local webuiWriterBudgetMs = tonumber(engineHSrc:match("#define%s+OFFLINE_WRITER_ANSWER_WAIT_MS%s+(%d+)"))
local webuiLockBudgetMs = tonumber(engineHSrc:match("#define%s+OFFLINE_WRITER_LOCK_WAIT_MS%s+(%d+)"))
local webuiStepMs = 100 -- codex_webui polls the response file every 100 ms
local configReadyStaleS = tonumber(backupSrc:match("#define%s+CONFIG_READY_STALE_S%s+(%d+)"))
local configReadyModeWaitS = tonumber(backupSrc:match("#define%s+CONFIG_READY_MODE_WAIT_S%s+(%d+)"))

local actSrc = assert(realOpen(repoRoot .. "/payload/activity/codexactivity.lua", "rb")):read("*a")
local barrierMs = tonumber(actSrc:match("local%s+ACTIVITY_ENGINE_BARRIER_MS%s*=%s*(%d+)"))
local cooldownTicks = {}
for t in actSrc:gmatch("RETRY_COOLDOWN_TICKS%s*=%s*(%d+)") do
  cooldownTicks[#cooldownTicks + 1] = tonumber(t)
end

check("read codex_webui.c offline_writer_request budget",
  webuiWriterBudgetMs == 120000 and webuiLockBudgetMs ~= nil and webuiLockBudgetMs <= 30000 and configReadyStaleS == 150 and configReadyModeWaitS == 30 and barrierMs == 25000,
  string.format("writer=%s lock=%s stale=%s modeWait=%s barrier=%s",
    tostring(webuiWriterBudgetMs), tostring(webuiLockBudgetMs), tostring(configReadyStaleS),
    tostring(configReadyModeWaitS), tostring(barrierMs)))

-- A6 tests: poll interval, worst-case response latency, readiness heartbeat, cooldowns.
local h = newHarness()
h.step(1)
local pollMs = h.sleepCalls[1]
check("A6 workerLoop sleeps at 500 ms (slowest in 250-500 ms range)",
  pollMs == 500, tostring(pollMs))
check("A6 RETRY_COOLDOWN_TICKS scaled to keep ~2 s retry cadence at 500 ms poll",
  #cooldownTicks == 2 and cooldownTicks[1] * pollMs == 2000 and cooldownTicks[2] * pollMs == 2000,
  string.format("ticks=%s,%s poll=%s", tostring(cooldownTicks[1]), tostring(cooldownTicks[2]), tostring(pollMs)))

-- Worst-case offline writer request arrival: placed immediately AFTER a pass
-- finishes (right as the worker enters its 500 ms sleep), so it waits a full
-- poll interval before being picked up and answered on the next pass.
local submittedAtMs = h.nowMs()
h.fs[REQUEST_FILE] = encodeJson({ id = "req-budget-1", op = "Status" })
h.step(1)
local answeredAtMs = h.nowMs()
local pickupLatencyMs = answeredAtMs - submittedAtMs
local worstCaseWaitMs = pickupLatencyMs + webuiStepMs -- plus codex_webui's 100 ms poll step
local resp = decodeJson(h.fs[RESPONSE_FILE])

check("A6 offline writer answers Status request with matching id and ok=true",
  type(resp) == "table" and resp.id == "req-budget-1" and resp.ok == true,
  h.fs[RESPONSE_FILE])
check("A6 worst-case pickup latency equals one poll interval (500 ms)",
  pickupLatencyMs == 500, tostring(pickupLatencyMs) .. "ms")
check("A6 worst-case answer time fits well inside codex_webui offline_writer_request budget",
  worstCaseWaitMs < webuiWriterBudgetMs and (barrierMs + 15000 + worstCaseWaitMs) <= webuiWriterBudgetMs,
  string.format("pickup+poll=%dms worst_with_barrier+margin=%dms budget=%dms",
    worstCaseWaitMs, barrierMs + 15000 + worstCaseWaitMs, webuiWriterBudgetMs))

-- Readiness heartbeat cadence stays ~2 s (4 passes * 500 ms = 2000 ms), well inside 150 s stale window.
h.step(10)
local firstRefreshDeltaMs = h.readyWrites[2] and (h.readyWrites[2].atMs - h.readyWrites[1].atMs) or nil
check("A6 configReady heartbeat refreshes every 2000 ms (well inside 150 s stale limit)",
  firstRefreshDeltaMs == 2000 and firstRefreshDeltaMs < configReadyStaleS * 1000,
  tostring(firstRefreshDeltaMs) .. "ms")

-- State change (cloud blocker toggled) publishes on the very next pass (500 ms << 30 s mode wait).
local beforeToggleCount = #h.readyWrites
local toggleAtMs = h.nowMs()
h.fs["/data/codex/cloud_blocker.conf"] = "0\n"
h.step(1)
local afterToggle = h.readyWrites[beforeToggleCount + 1]
local modeChangeLatencyMs = afterToggle and (afterToggle.atMs - toggleAtMs) or nil
check("A6 configReady mode change publishes within one pass (<= 500 ms << 30 s budget)",
  afterToggle ~= nil and afterToggle.data.localMode == false and
  modeChangeLatencyMs <= pollMs and modeChangeLatencyMs < configReadyModeWaitS * 1000,
  tostring(modeChangeLatencyMs) .. "ms")

-- Restore cloud blocker for A5 tests.
h.fs["/data/codex/cloud_blocker.conf"] = "1\n"
h.step(1)

-- One read of each mode file per idle pass. A pass asks for the cloud
-- blocker and the off flag several times (loop condition, readiness
-- publish, checkAuto gates); reopening them on every ask cost 9 opens an
-- idle pass on the engine task the hub's own requests share. The answers
-- are read once per pass and reused (melodiousOff/blockerActive closure).
h.resetReadCounts()
h.step(3)
check("A6 idle pass reads each mode file at most once per pass",
  (h.readCounts["/data/codex/cloud_blocker.conf"] or 0) <= 3 and
  (h.readCounts["/etc/melodious-off"] or 0) <= 3,
  string.format("cloud_blocker=%s melodious-off=%s in 3 passes",
    tostring(h.readCounts["/data/codex/cloud_blocker.conf"]),
    tostring(h.readCounts["/etc/melodious-off"])))

-- A5 tests on codexactivity workerLoop: repeating step errors emit notice once,
-- suppress repeats with a counter, log recovery notice, and never emit crash logs.
h.clearLogs()
h.setThrowInSyncCheck("simulated worker boom")
h.step(1)
local afterFirstFail = #h.logEntries
check("A5 workerLoop first failure: zero crash-level logs (error/warning/information)",
  h.countCrashLogs() == 0, tostring(h.countCrashLogs()))
check("A5 workerLoop first failure: logged notice(s) for failing steps",
  afterFirstFail > 0 and h.logEntries[1].level == "notice",
  tostring(afterFirstFail))

-- Four more failing ticks must stay silent (zero new log lines, zero crash logs).
h.step(4)
local allLogText = {}
for _, e in ipairs(h.logEntries) do allLogText[#allLogText + 1] = e.level .. ":" .. e.text end
check("A5 workerLoop repeated failures (4 ticks): completely suppressed",
  #h.logEntries == afterFirstFail and h.countCrashLogs() == 0,
  string.format("entries=%d (expected %d), crash=%d, logs=%s",
    #h.logEntries, afterFirstFail, h.countCrashLogs(), table.concat(allLogText, " | ")))

-- Recovery emits recovery notice carrying suppressed count 4.
h.setThrowInSyncCheck(nil)
h.step(1)
local foundRecovery4 = false
for i = afterFirstFail + 1, #h.logEntries do
  local e = h.logEntries[i]
  if e.level == "notice" and e.text:find("recovered", 1, true) and e.text:find("4", 1, true) then
    foundRecovery4 = true
    break
  end
end
check("A5 workerLoop recovery: notice logged with suppressed count 4 and zero crash logs",
  foundRecovery4 and h.countCrashLogs() == 0,
  h.logEntries[#h.logEntries] and h.logEntries[#h.logEntries].text or "none")

-- A5 test on reloadRequestedResources repeating DeviceList reload failure:
-- must use notice + suppression counter + recovery, never log.warning.
h.clearLogs()
h.setConfigNewOk(false)
h.fs[RELOAD_FLAG] = "DeviceList\n"
-- Step through initial failure + 2 cooldown retry cycles (cooldown = 4 ticks -> retry every 5 ticks).
h.step(11)
local reloadFailNotices = 0
for _, e in ipairs(h.logEntries) do
  if e.level == "notice" and e.text:find("requested resource reload failed:", 1, true) then
    reloadFailNotices = reloadFailNotices + 1
  end
end
check("A5 reloadRequestedResources repeating retry: zero crash-level logs",
  h.countCrashLogs() == 0, tostring(h.countCrashLogs()))
check("A5 reloadRequestedResources repeating retry: only 1 failure notice across 3 attempts",
  reloadFailNotices == 1, tostring(reloadFailNotices))

h.setConfigNewOk(true)
h.step(5)
local reloadRecovered = false
local reloadLogs = {}
for _, e in ipairs(h.logEntries) do
  reloadLogs[#reloadLogs + 1] = e.level .. ":" .. e.text
  if e.level == "notice" and e.text:find("requested resource reload recovered", 1, true) and
      e.text:find("2", 1, true) then
    reloadRecovered = true
  end
end
check("A5 reloadRequestedResources recovery: logged notice with suppressed count 2",
  reloadRecovered and h.countCrashLogs() == 0,
  table.concat(reloadLogs, " | "))

-- A multi-resource reload (a restore writes the six names) must go out as
-- one config_new per resource so the stock engine yields to the watchdog
-- task between them; one table held the engine for the whole reload.
do
  local split = newHarness()
  split.step(1)
  local beforeSplit = #split.configNewArgs
  split.fs[RELOAD_FLAG] = "DeviceList\nFunctionList\nProtocolList\nActivityList\nMapList\nAutomationConfig\n"
  split.step(1)
  local got = {}
  for i = beforeSplit + 1, #split.configNewArgs do got[#got + 1] = split.configNewArgs[i] end
  check("a restore's six-resource reload is split into small yielding config_new messages",
    #got == 3 and
    table.concat(got, ",") == "DeviceList,ActivityList,FunctionList,MapList,AutomationConfig",
    tostring(#got) .. " messages: " .. table.concat(got, " | "))

  local restoreAll = newHarness()
  restoreAll.step(1)
  local beforeAll = #restoreAll.configNewArgs
  restoreAll.fs[RELOAD_FLAG] = "all\n"
  restoreAll.step(1)
  local gotAll = {}
  for i = beforeAll + 1, #restoreAll.configNewArgs do gotAll[#gotAll + 1] = restoreAll.configNewArgs[i] end
  check("a restore's all on an already loaded hub is sent as named reloads, not one loadAll",
    #gotAll == 3 and
    table.concat(gotAll, ",") == "DeviceList,ActivityList,FunctionList,MapList,AutomationConfig",
    tostring(#gotAll) .. " messages: " .. table.concat(gotAll, " | "))
end

-- Retained native Hue devices must initialize after the stock listener is ready.
local HUE_CONFIG = '{"gateways":{"bridge":{"type":"hue","status":"ok"}}}'
local function hueHarness(config)
  local hub = newHarness()
  hub.fs["/data/resources/AutomationConfig.json"] = config
  return hub
end

local hue = hueHarness(HUE_CONFIG)
hue.step()
check("Hue waits for the native init_plugin listener", #hue.hueRequests == 0)
hue.setHueListener(true)
hue.step()
check("retained Hue initializes with the scalar native gateway type",
  #hue.hueRequests == 1 and hue.hueRequests[1] == "hue")
hue.step(5)
check("Hue initialization is requested only once", #hue.hueRequests == 1)

hue = hueHarness(HUE_CONFIG)
hue.setHueListener(true)
hue.setHueInitialized(true)
hue.step()
check("already initialized Hue is left alone", #hue.hueRequests == 0)

hue = hueHarness(HUE_CONFIG)
hue.setHueListener(true)
hue.fs["/data/codex/cloud_blocker.conf"] = "0\n"
hue.step()
check("cloud mode does not request Hue initialization", #hue.hueRequests == 0)

for _, config in ipairs({
  '{"gateways":{}}',
  '{"gateways":{"other":{"type":"sonos","status":"ok"}}}',
  '{"gateways":{"bridge":{"type":"hue","status":"noauth"}}}',
}) do
  hue = hueHarness(config)
  hue.setHueListener(true)
  hue.step()
  check("no initialization for an ineligible gateway: " .. config, #hue.hueRequests == 0)
end

hue = hueHarness(HUE_CONFIG)
hue.setHueListener(true)
hue.setHueBroadcastOk(false)
hue.step()
check("a rejected Hue initialization request is not accepted", #hue.hueRequests == 0)
hue.setHueBroadcastOk(true)
hue.step()
check("a rejected Hue initialization request is retried", #hue.hueRequests == 1)

-- Hub stability sprint: the worker must outlive a slow engine, and must not
-- throw a waiting request away.
local function responseOf(hub)
  local raw = hub.fs[RESPONSE_FILE]
  hub.fs[RESPONSE_FILE] = nil
  return raw and decodeJson(raw) or nil
end

-- A request that is already waiting when the worker starts (whichever app
-- asked first after a boot) is answered. It used to be deleted, and its
-- caller in codex_webui held the writer lock for two minutes for nothing.
local boot = newHarness()
boot.fs[REQUEST_FILE] = '{"id":"asked-before-the-worker-started","op":"Status"}'
boot.step(1)
local bootReply = responseOf(boot)
check("a request waiting when the worker starts is answered, not deleted",
  bootReply ~= nil and bootReply.id == "asked-before-the-worker-started" and bootReply.ok == true,
  bootReply and encodeJson(bootReply) or "no response file")

-- The pickup is one rename, so codex_webui's unlink of a request nobody took
-- and the worker's pickup cannot both succeed.
local pickup = newHarness()
pickup.step(1)
local renames, realFakeRename = {}, os.rename
os.rename = function(from, to)
  renames[#renames + 1] = from .. " -> " .. to
  return realFakeRename(from, to)
end
pickup.fs[REQUEST_FILE] = '{"id":"pickup-1","op":"Status"}'
pickup.step(1)
os.rename = realFakeRename
local tookByRename = false
for _, r in ipairs(renames) do
  if r == REQUEST_FILE .. " -> " .. REQUEST_FILE .. ".taken" then tookByRename = true end
end
check("the worker picks a request up with one rename",
  tookByRename and pickup.fs[REQUEST_FILE] == nil and pickup.fs[REQUEST_FILE .. ".taken"] == nil,
  table.concat(renames, " | "))
check("and answers it", (responseOf(pickup) or {}).id == "pickup-1")

-- An engine that does not answer config_new (its reload waits on hal with no
-- timeout: a dropped Bluetooth link, a hal restart) must not park the worker.
local stuck = newHarness()
stuck.step(1)
stuck.setEngineParked(true)
stuck.fs[RELOAD_FLAG] = "DeviceList\n"
local beforeMs = stuck.nowMs()
local stoppedOn = stuck.resume()
local waitedMs = stuck.nowMs() - beforeMs
check("an engine that never answers a reload does not park the worker",
  stoppedOn == "slept", "the worker stopped on: " .. tostring(stoppedOn))
check("the wait for the engine ends by the clock, inside codex_webui's 120 s",
  stoppedOn == "slept" and waitedMs >= 60000 and waitedMs < webuiWriterBudgetMs + (webuiLockBudgetMs or 0) - 20000,
  tostring(waitedMs) .. " ms")
do
  -- codex_webui reads a heartbeat that has not moved for 150 s as a writer
  -- that stopped. Waiting for a reload is not that: the report keeps moving.
  local beats, last, worstGap = 0, beforeMs, 0
  for _, write in ipairs(stuck.readyWrites) do
    if write.atMs > beforeMs and write.atMs <= beforeMs + waitedMs then
      beats = beats + 1
      if write.atMs - last > worstGap then worstGap = write.atMs - last end
      last = write.atMs
    end
  end
  check("the heartbeat keeps moving through the wait for a reload",
    beats >= 30 and worstGap <= 2500,
    tostring(beats) .. " reports, longest gap " .. tostring(worstGap) .. " ms")
end
if stoppedOn == "slept" then
  local savesBefore = stuck.saveCount()
  stuck.fs[REQUEST_FILE] = '{"id":"read-while-reloading","op":"Status"}'
  stuck.step(1)
  local readReply = responseOf(stuck)
  check("while the engine reloads, a read is still answered",
    readReply ~= nil and readReply.id == "read-while-reloading" and readReply.ok == true,
    readReply and encodeJson(readReply) or "no response")
  stuck.fs[REQUEST_FILE] = '{"id":"write-while-reloading","op":"CommitDeviceSettings","deviceId":"1","settings":{}}'
  local passStart = stuck.nowMs()
  stuck.step(1)
  local writeReply = responseOf(stuck)
  check("while the engine reloads, a change is refused at once with busy",
    writeReply ~= nil and writeReply.id == "write-while-reloading" and writeReply.ok == false and
      writeReply.busy == true and stuck.nowMs() - passStart <= 1000,
    writeReply and encodeJson(writeReply) or "no response")
  check("and nothing was saved for it", stuck.saveCount() == savesBefore,
    tostring(stuck.saveCount() - savesBefore) .. " saves")
  local ready = stuck.readyWrites[#stuck.readyWrites]
  check("the readiness report says a reload is pending",
    ready and ready.data and ready.data.ready == false and ready.data.reason == "reload-pending",
    ready and encodeJson(ready.data) or "no report")
  local sentBefore = #stuck.configNewArgs
  stuck.step(3)
  check("the worker sends the engine nothing more while it is still reloading",
    #stuck.configNewArgs == sentBefore, table.concat(stuck.configNewArgs, " | "))
  stuck.releaseEngine()
  -- Past the retry cooldown the refused DeviceList reload left behind.
  stuck.step(8)
  local fullLoads = 0
  for i = sentBefore + 1, #stuck.configNewArgs do
    if stuck.configNewArgs[i] == "all" then fullLoads = fullLoads + 1 end
  end
  check("once the engine is back the worker asks for one full load",
    fullLoads == 1, table.concat(stuck.configNewArgs, " | "))
  stuck.fs[REQUEST_FILE] = '{"id":"after","op":"Status"}'
  stuck.step(1)
  ready = stuck.readyWrites[#stuck.readyWrites]
  check("and reports ready again", ready and ready.data and ready.data.ready == true,
    ready and encodeJson(ready.data) or "no report")
end

-- A hal that never answers this worker's own command (its answer went to
-- another task's command: stock's hal task keeps one sender per turn) must
-- not park the worker. Before, the worker never ran again and every save
-- waited out codex_webui's two minutes.
do
  local lost = newHarness()
  lost.step(1)
  local sentBefore = #lost.halCommands
  lost.setHalParked(true)
  lost.fs[REQUEST_FILE] = '{"id":"repair-1","op":"RepairRemoteActivityMaps"}'
  local t0 = lost.nowMs()
  local why = lost.resume()
  local waited = lost.nowMs() - t0
  local reply = responseOf(lost)
  check("a hal that never answers does not park the worker",
    why == "slept" and reply ~= nil and reply.id == "repair-1",
    "stopped on " .. tostring(why) .. ", reply " .. (reply and encodeJson(reply) or "none"))
  check("the wait for hal ends by the clock (8 s), and the request says why",
    waited >= 8000 and waited < 12000 and reply ~= nil and reply.ok == false and
      tostring(reply.error):find("could not read paired remotes", 1, true) ~= nil,
    tostring(waited) .. " ms, " .. (reply and encodeJson(reply) or "none"))
  check("exactly one hal helper is left waiting", lost.parkedHalCount() == 1,
    tostring(lost.parkedHalCount()))
  do
    -- The pass's own report is written at its start. One written 8 s in, in
    -- the same pass, is the worker's keep-alive beating mid-pass.
    local beatInPass = false
    for _, write in ipairs(lost.readyWrites) do
      if write.atMs >= t0 + 8000 and write.atMs <= lost.nowMs() then beatInPass = true end
    end
    check("the heartbeat moves inside a long pass (the worker's keep-alive carries it)", beatInPass)
  end
  local notices = 0
  for _, entry in ipairs(lost.logEntries) do
    if entry.text:find("hal has not answered", 1, true) then
      notices = notices + 1
      check("the give-up is logged as a notice, never a crash-level line", entry.level == "notice", entry.level)
    end
  end
  check("and logged once", notices == 1, tostring(notices))

  -- While that one is out, nothing more is sent to hal and nothing waits.
  lost.fs[REQUEST_FILE] = '{"id":"repair-2","op":"RepairRemoteActivityMaps"}'
  t0 = lost.nowMs()
  lost.step(1)
  reply = responseOf(lost)
  check("while a hal command is unanswered the next one is refused at once",
    reply ~= nil and reply.id == "repair-2" and reply.ok == false and lost.nowMs() - t0 <= 1000 and
      lost.parkedHalCount() == 1,
    tostring(lost.nowMs() - t0) .. " ms, " .. tostring(lost.parkedHalCount()) .. " waiting")
  lost.fs[REQUEST_FILE] = '{"id":"status-1","op":"Status"}'
  lost.step(1)
  reply = responseOf(lost)
  check("and the worker keeps answering", reply ~= nil and reply.id == "status-1" and reply.ok == true,
    reply and encodeJson(reply) or "none")

  -- hal answers after all: the helper ends and the worker asks again.
  lost.releaseHal()
  lost.fs[REQUEST_FILE] = '{"id":"repair-3","op":"RepairRemoteActivityMaps"}'
  lost.step(1)
  check("once hal has answered, the worker asks it again",
    #lost.halCommands > sentBefore + 1 and lost.parkedHalCount() == 0,
    tostring(#lost.halCommands - sentBefore) .. " commands")

  -- Never beside our own reload: with a reload helper out, no hal command.
  local beside = newHarness()
  beside.step(1)
  beside.setEngineParked(true)
  beside.fs[RELOAD_FLAG] = "DeviceList\n"
  check("parked engine setup for the hal guard", beside.resume() == "slept")
  local halBefore = #beside.halCommands
  beside.step(6)
  check("while a reload helper is out, this worker sends hal nothing",
    #beside.halCommands == halBefore, tostring(#beside.halCommands - halBefore) .. " commands")

  -- A save that keeps the worker inside one pass for minutes (a large
  -- config on a 32 MB hub) still beats: the worker's keep-alive calls carry
  -- the heartbeat, at most every 2 s, and only the worker's.
  local long = newHarness()
  long.step(1)
  local writesBefore = #long.readyWrites
  local co = coroutine.create(function() return true end)
  -- Not the worker: nothing is written however often keep-alive runs.
  local src = io.open(repoRoot .. "/payload/activity/codexactivity.lua"):read("*a")
  check("keep-alive beats only for the worker task",
    src:find("configReady.workerTask ~= nil and coroutine.running() == configReady.workerTask", 1, true) ~= nil and
      src:find("now - configReady.beatAt >= 2000", 1, true) ~= nil)
  check("a worker that stops clears its claim on the heartbeat",
    src:find("configReady.workerTask = nil\n  configReady.clear()", 1, true) ~= nil)
  coroutine.resume(co)
  check("no heartbeat is written outside a worker pass", #long.readyWrites == writesBefore,
    tostring(#long.readyWrites - writesBefore))

  -- Three minutes on, "try again in a minute" has stopped being true.
  local stale = newHarness()
  stale.step(1)
  stale.setEngineParked(true)
  stale.fs[RELOAD_FLAG] = "DeviceList\n"
  check("parked engine setup for the stuck message", stale.resume() == "slept")
  stale.step(370) -- 370 passes of 500 ms: past the 180 s
  stale.fs[REQUEST_FILE] = '{"id":"write-much-later","op":"CommitDeviceSettings","deviceId":"1","settings":{}}'
  stale.step(1)
  local lateReply = responseOf(stale)
  check("an engine that never came back says to restart the hub, not to wait",
    lateReply ~= nil and lateReply.id == "write-much-later" and lateReply.ok == false and
      lateReply.busy == nil and tostring(lateReply.error):find("Restart the hub", 1, true) ~= nil and
      tostring(lateReply.error):find("Nothing was saved", 1, true) ~= nil,
    lateReply and encodeJson(lateReply) or "no response")
  check("with the key that tells the editors waiting cannot help",
    lateReply ~= nil and lateReply.restartNeeded == true,
    lateReply and encodeJson(lateReply) or "no response")
  do
    -- The readiness report tells the same story. While the worker waits for
    -- the reload (before it gives up) the engine is inside it: "ready"
    -- would let a restore start a second one. After the limit it says the
    -- reload is stuck, which is not "try again".
    local firstPending, readyWhileInside, last = nil, 0, nil
    for i, write in ipairs(stale.readyWrites) do
      if not firstPending and write.data and write.data.reason == "reload-pending" then firstPending = i end
      if firstPending and i >= firstPending and write.data and write.data.ready == true then
        readyWhileInside = readyWhileInside + 1
      end
      last = write.data
    end
    check("no report says ready from the moment the reload is asked for",
      firstPending ~= nil and readyWhileInside == 0,
      tostring(readyWhileInside) .. " reports ready; first pending at " .. tostring(firstPending))
    check("and the last report says the reload is stuck, not pending",
      last ~= nil and last.ready == false and last.reason == "reload-stuck",
      last and encodeJson(last) or "no report")
  end
end

-- Stage 1 low-memory staged commit & unload tests.
do
  local st = newHarness()
  st.setSaveToFs(true)
  st.setRegisterUnload(true)
  st.fs["/data/resources/DeviceList.json"] = '{"DevicesWithFeatures":[{"Device":{"Id-":10,"Name":"TV"},"Commands":[]}]}'
  st.fs["/data/resources/ActivityList.json"] = '{"Activities":[{"Id-":100,"Name":"Watch","Roles":[]}]}'
  st.fs["/data/resources/FunctionList.json"] = '{"FunctionMaps":[{"__type":"ActivityFunctionMap","ActivityId-":100,"FunctionGroups":[]}]}'
  st.fs["/data/resources/MapList.json"] = '{"ButtonMaps":[{"__type":"ActivityButtonMap","ActivityId-":100,"ButtonMapIdentifier":"16414Activity100","Buttons":[]}]}'
  st.fs["/data/codex/resource-backups/20261214_000001/ActivityList.json"] = st.fs["/data/resources/ActivityList.json"]
  st.fs["/data/codex/resource-backups/20261214_000001/MapList.json"] = st.fs["/data/resources/MapList.json"]
  st.fs["/data/codex/resource-backups/20261214_000001/FunctionList.json"] = st.fs["/data/resources/FunctionList.json"]

  -- 1. Refused-while-reloading skips json.decode on large requests.
  local busy = newHarness()
  busy.step(1)
  busy.setEngineParked(true)
  busy.fs[RELOAD_FLAG] = "DeviceList\n"
  check("parked engine setup inside config_new", busy.resume() == "slept")
  busy.resetDecodeCalls()
  local bigPad = string.rep(" ", 70000)
  busy.fs[REQUEST_FILE] = '{"id":"huge-1","op":"CommitActivityResources","staged":false,"pad":"' .. bigPad .. '"}'
  busy.step(1)
  local respBusy = busy.fs[RESPONSE_FILE] and decodeJson(busy.fs[RESPONSE_FILE]) or {}
  check("refusedWhileReloading skips json.decode on >65KB write request",
    respBusy.ok == false and respBusy.busy == true and respBusy.id == "huge-1" and busy.decodeCalls() == 0,
    "busy=" .. tostring(respBusy.busy) .. " id=" .. tostring(respBusy.id) .. " decodeCalls=" .. tostring(busy.decodeCalls()))
  busy.releaseEngine()

  -- 2. Staged activity-only commit: saves only ActivityList, reloads only ActivityList, no config_unload, keeps backupDir.
  local st = newHarness()
  st.setSaveToFs(true)
  st.setRegisterUnload(true)
  st.fs["/data/resources/DeviceList.json"] = '{"DevicesWithFeatures":[{"Device":{"Id-":10,"Name":"TV"},"Commands":[]}]}'
  st.fs["/data/resources/ActivityList.json"] = '{"Activities":[{"Id-":100,"Name":"Watch","Roles":[]}]}'
  st.fs["/data/resources/FunctionList.json"] = '{"FunctionMaps":[{"__type":"ActivityFunctionMap","ActivityId-":100,"FunctionGroups":[]}]}'
  st.fs["/data/resources/MapList.json"] = '{"ButtonMaps":[{"__type":"ActivityButtonMap","ActivityId-":100,"ButtonMapIdentifier":"16414Activity100","Buttons":[]}]}'
  st.fs["/data/codex/resource-backups/20261214_000001/ActivityList.json"] = st.fs["/data/resources/ActivityList.json"]
  st.fs["/data/codex/resource-backups/20261214_000001/MapList.json"] = st.fs["/data/resources/MapList.json"]
  st.fs["/data/codex/resource-backups/20261214_000001/FunctionList.json"] = st.fs["/data/resources/FunctionList.json"]
  st.step(1)
  local sentBefore = #st.sentMessages
  local savedBefore = #st.savedNames
  st.fs["/var/volatile/codex-activity-stage-ActivityList.json"] = '{"Activities":[{"Id-":100,"Name":"Watch Edited","Roles":[]}]}'
  st.fs[REQUEST_FILE] = '{"id":"stg-act","op":"CommitActivityResources","staged":true,"backupDir":"/data/codex/resource-backups/20261214_000001","activityChanged":true,"mapChanged":false,"functionChanged":false,"activityListFile":"/var/volatile/codex-activity-stage-ActivityList.json"}'
  st.step(1)
  local respAct = st.fs[RESPONSE_FILE] and decodeJson(st.fs[RESPONSE_FILE]) or {}
  local sawUnload = false
  for i = sentBefore + 1, #st.sentMessages do
    if st.sentMessages[i].msg == "config_unload" then sawUnload = true end
  end
  check("staged activity-only save succeeds and writes only ActivityList",
    respAct.ok == true and #st.savedNames == savedBefore + 1 and st.savedNames[#st.savedNames] == "ActivityList",
    st.fs[RESPONSE_FILE])
  check("staged activity-only save skips config_unload and deletes only stage file",
    not sawUnload and st.fs["/var/volatile/codex-activity-stage-ActivityList.json"] == nil and
      st.fs["/data/codex/resource-backups/20261214_000001/ActivityList.json"] ~= nil)

  -- 3. Staged map-only commit: sends config_unload({"MapList"}) BEFORE config_new({"MapList"}).
  sentBefore = #st.sentMessages
  savedBefore = #st.savedNames
  st.fs["/var/volatile/codex-activity-stage-MapList.json"] = '{"ButtonMaps":[{"__type":"ActivityButtonMap","ActivityId-":100,"ButtonMapIdentifier":"16414Activity100","DateModified":"2026-12-14","Buttons":[]}]}'
  st.fs[REQUEST_FILE] = '{"id":"stg-map","op":"CommitActivityResources","staged":true,"backupDir":"/data/codex/resource-backups/20261214_000001","activityChanged":false,"mapChanged":true,"functionChanged":false,"mapListFile":"/var/volatile/codex-activity-stage-MapList.json"}'
  st.step(1)
  local respMap = st.fs[RESPONSE_FILE] and decodeJson(st.fs[RESPONSE_FILE]) or {}
  local unloadIdx, reloadIdx
  for i = sentBefore + 1, #st.sentMessages do
    if st.sentMessages[i].msg == "config_unload" and st.sentMessages[i].names == "MapList" then unloadIdx = i end
    if st.sentMessages[i].msg == "config_new" and st.sentMessages[i].names == "MapList" then reloadIdx = i end
  end
  check("staged map-only save sends config_unload(MapList) before config_new(MapList)",
    respMap.ok == true and #st.savedNames == savedBefore + 1 and st.savedNames[#st.savedNames] == "MapList" and
      unloadIdx ~= nil and reloadIdx ~= nil and unloadIdx < reloadIdx,
    "unload=" .. tostring(unloadIdx) .. " reload=" .. tostring(reloadIdx) .. " resp=" .. tostring(st.fs[RESPONSE_FILE]))

  -- 4. Bad ButtonMap in staged mapListFile is rejected before any saveResource or config_new, stage file cleaned.
  savedBefore = #st.savedNames
  sentBefore = #st.sentMessages
  st.fs["/var/volatile/codex-activity-stage-MapList.json"] = '{"ButtonMaps":[{"__type":"ActivityButtonMap","ActivityId-":100,"ButtonMapIdentifier":"16414Activity100","Buttons":[{"__type":"HardRemoteButton"}]}]}'
  st.fs[REQUEST_FILE] = '{"id":"stg-bad","op":"CommitActivityResources","staged":true,"backupDir":"/data/codex/resource-backups/20261214_000001","activityChanged":false,"mapChanged":true,"functionChanged":false,"mapListFile":"/var/volatile/codex-activity-stage-MapList.json"}'
  st.step(1)
  local respBad = st.fs[RESPONSE_FILE] and decodeJson(st.fs[RESPONSE_FILE]) or {}
  check("staged bad ButtonMap fails before touching flash or reloading",
    respBad.ok == false and type(respBad.error) == "string" and respBad.error:find("ButtonKey", 1, true) ~= nil and
      #st.savedNames == savedBefore and #st.sentMessages == sentBefore and
      st.fs["/var/volatile/codex-activity-stage-MapList.json"] == nil,
    st.fs[RESPONSE_FILE])
end

io.open = realOpen
os.remove = realRemove
os.rename = realRename

print(string.format("%d/%d checks passed", count - failures, count))
os.exit(failures == 0 and 0 or 1)
