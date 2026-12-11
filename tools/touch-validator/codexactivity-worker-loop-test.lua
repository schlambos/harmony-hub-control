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
          (msg == "init_plugin" and hueListener)
      end,
      sendMessage = function(msg)
        if msg == "config_new" then return configNewOk end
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
    return { encode = encodeJson, decode = decodeJson, null = {} }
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
      getResource = function(name)
        local raw = fs["/data/resources/" .. name .. ".json"]
        if not raw then return "404" end
        return "200", '"etag-1"', decodeJson(raw)
      end,
      getHubEtag = function() return "1" end,
      saveResource = function() return true end,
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
          command = function() return { code = 200, data = { Devices = {} } } end,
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
local backupSrc = assert(realOpen(repoRoot .. "/payload/source/webui/routes_backup.c", "rb")):read("*a")
-- The whole-transaction budget lives in the poll loop, which is
-- offline_writer_request_sized(); offline_writer_request() wraps it with the
-- usual reply cap.
local reqBody = engineSrc:match("int offline_writer_request_sized%((.-)\nout:")
local webuiAttempts = reqBody and tonumber(reqBody:match("attempt < (%d+);"))
local webuiStepMs = reqBody and tonumber(reqBody:match("usleep%((%d+) %* 1000%)"))
local webuiWriterBudgetMs = webuiAttempts and webuiStepMs and (webuiAttempts * webuiStepMs)
local configReadyStaleS = tonumber(backupSrc:match("#define%s+CONFIG_READY_STALE_S%s+(%d+)"))
local configReadyModeWaitS = tonumber(backupSrc:match("#define%s+CONFIG_READY_MODE_WAIT_S%s+(%d+)"))

local actSrc = assert(realOpen(repoRoot .. "/payload/activity/codexactivity.lua", "rb")):read("*a")
local barrierMs = tonumber(actSrc:match("local%s+ACTIVITY_ENGINE_BARRIER_MS%s*=%s*(%d+)"))
local cooldownTicks = {}
for t in actSrc:gmatch("RETRY_COOLDOWN_TICKS%s*=%s*(%d+)") do
  cooldownTicks[#cooldownTicks + 1] = tonumber(t)
end

check("read codex_webui.c offline_writer_request budget",
  webuiWriterBudgetMs == 120000 and configReadyStaleS == 150 and configReadyModeWaitS == 30 and barrierMs == 25000,
  string.format("writer=%s stale=%s modeWait=%s barrier=%s",
    tostring(webuiWriterBudgetMs), tostring(configReadyStaleS),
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

io.open = realOpen
os.remove = realRemove
os.rename = realRename

print(string.format("%d/%d checks passed", count - failures, count))
os.exit(failures == 0 and 0 or 1)
