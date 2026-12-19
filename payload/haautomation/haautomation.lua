module(..., package.seeall)

local json = require("json")
local system = require("system")
local log = require("log").logger("auto.p.haautomation")

local GATEWAY_ID = "melodious-ha"
local GATEWAY_TYPE = "haautomation"
local GATEWAY_NAME = "Home Assistant"

local CONFIG_FILE = "/data/codex/ha-automation.json"
local AUTOMATION_CONFIG_FILE = "/data/resources/AutomationConfig.json"
local STATE_FILE = "/var/volatile/codex-ha-state.json"
local MELODIOUS_OFF_FILE = "/etc/melodious-off"

local POLL_INTERVAL_MS = 500
local CONFIG_REFRESH_MS = 30000
local NOTIFY_MIN_INTERVAL_MS = 500
local STALE_SECONDS = 90
local HTTP_TIMEOUT_SECONDS = 3
local MAX_QUEUE = 64
local MAX_DEVICES = 128

local moduleObj
local stopRequested = false
local monitorRunning = false
local httpWorkerTask = nil

-- RAM-only state; never written to flash.
local stateStore = {}
local pendingNotify = {}
local lastNotifyAt = {}
local hasSnapshot = false
local snapshotStale = false
local lastStateRaw = nil
local lastStateVersion = 0
local lastConfigRaw = nil
local lastConfigSig = nil
local cachedWebhook = nil
local lastAutoSig = nil
local lastAutoCheckedAt = 0
local gatewayDevices = {}
local httpQueue = {}

local function new(self)
  local obj = {}
  setmetatable(obj, self)
  self.__index = self
  return obj
end

function instance(self)
  if not moduleObj then
    moduleObj = new(self)
  end
  return moduleObj
end

local function readFile(path)
  local f = io.open(path, "rb")
  if not f then
    return nil
  end
  local data = f:read("*a")
  f:close()
  return data
end

local function fileSignature(path)
  if type(lfs) == "table" and type(lfs.attributes) == "function" then
    local ok, attrs = pcall(lfs.attributes, path)
    if ok and type(attrs) == "table" then
      return tostring(attrs.modification or "") .. ":" .. tostring(attrs.size or "")
    end
    return ""
  end
  return nil
end

local function melodiousOff()
  local f = io.open(MELODIOUS_OFF_FILE, "r")
  if not f then
    return false
  end
  f:close()
  return true
end

local function nowMillis()
  if type(system.jiffies) == "function" then
    local ok, j = pcall(system.jiffies)
    if ok and j and type(j.tomillis) == "function" then
      local ok2, ms = pcall(j.tomillis, j)
      if ok2 and type(ms) == "number" then
        return ms
      end
    end
  end
  return (tonumber(os.time()) or 0) * 1000
end

local function nowSeconds()
  return math.floor(tonumber(os.time()) or 0)
end

local function clampRound(value, lo, hi)
  local n = tonumber(value)
  if n == nil or n ~= n then
    return nil
  end
  n = math.floor(n + 0.5)
  if n < lo then return lo end
  if n > hi then return hi end
  return n
end

local function validWebhook(url)
  if type(url) ~= "string" or url == "" or #url > 256 then
    return nil
  end
  if string.find(url, "[%c%s\"'\\]") then
    return nil
  end
  if not string.match(url, "^http://[^/?#]+") then
    return nil
  end
  return url
end

local function originOf(url)
  local scheme, host = string.match(type(url) == "string" and url or "", "^(https?://)([^/?#]+)")
  if host and (string.match(host, "^[%w%.%-]+$") or string.match(host, "^[%w%.%-]+:%d+$")) then
    return scheme .. host
  end
  return "unknown target"
end

local function copyState(state)
  if type(state) ~= "table" then
    return {}
  end
  local copy = {}
  for k, v in pairs(state) do
    copy[k] = v
  end
  return copy
end

local function sameState(a, b)
  if a == b then return true end
  if type(a) ~= "table" or type(b) ~= "table" then return false end
  for k, v in pairs(a) do
    if b[k] ~= v then return false end
  end
  for k, v in pairs(b) do
    if a[k] ~= v then return false end
  end
  return true
end

-- Generic per-stock-type state translators. Follow-up domains (covering,
-- thermostat, waterheater, lock, bsensor, asensor, extScene) slot in here.
local STATE_FROM_SNAPSHOT = {
  lamp = function(device, entry)
    if type(entry) ~= "table" or entry.available == false or type(entry.on) ~= "boolean" then
      return {status = 2, statusMsg = "nodev"}
    end
    local out = {on = entry.on, status = 0}
    local caps = type(device.capabilities) == "table" and device.capabilities or nil
    if caps and caps.dimLevel == true then
      if entry.on == false then
        out.brightness = 0
      else
        local b = clampRound(entry.brightness254, 0, 254)
        if b ~= nil then
          out.brightness = b
        end
      end
    end
    return out
  end,
}

local STATE_FILTER = {
  lamp = function(device, state)
    if type(state) ~= "table" then
      return nil
    end
    local out = {}
    local any = false
    if type(state.on) == "boolean" then
      out.on = state.on
      any = true
    end
    local caps = type(device.capabilities) == "table" and device.capabilities or nil
    if caps and caps.dimLevel == true and type(state.brightness) == "number" then
      local b = clampRound(state.brightness, 0, 254)
      if b ~= nil then
        out.brightness = b
        any = true
      end
    end
    return any and out or nil
  end,
}

local function loadWebhookConfig(force)
  local sig = fileSignature(CONFIG_FILE)
  if not force and sig ~= nil and sig == lastConfigSig then
    return cachedWebhook
  end
  lastConfigSig = sig
  local raw = readFile(CONFIG_FILE)
  if raw == lastConfigRaw then
    return cachedWebhook
  end
  lastConfigRaw = raw
  cachedWebhook = nil
  if type(raw) ~= "string" then
    return nil
  end
  local ok, decoded = pcall(json.decode, raw)
  if ok and type(decoded) == "table" then
    cachedWebhook = validWebhook(decoded.webhook)
  end
  return cachedWebhook
end

local function loadGatewayDevices(force)
  local nowMs = nowMillis()
  local sig = fileSignature(AUTOMATION_CONFIG_FILE)
  if not force and sig ~= nil and sig == lastAutoSig and
      nowMs >= lastAutoCheckedAt and (nowMs - lastAutoCheckedAt) < CONFIG_REFRESH_MS then
    return gatewayDevices
  end
  lastAutoSig = sig
  lastAutoCheckedAt = nowMs
  local raw = readFile(AUTOMATION_CONFIG_FILE)
  if type(raw) ~= "string" then
    gatewayDevices = {}
    return gatewayDevices
  end
  local ok, decoded = pcall(json.decode, raw)
  if not ok or type(decoded) ~= "table" or type(decoded.devices) ~= "table" then
    return gatewayDevices
  end
  local nextDevices = {}
  local count = 0
  for udn, dev in pairs(decoded.devices) do
    if type(dev) == "table" and dev.gatewayId == GATEWAY_ID and
        type(dev.gatewayDeviceId) == "string" and dev.gatewayDeviceId ~= "" and
        type(dev.type) == "string" and STATE_FROM_SNAPSHOT[dev.type] ~= nil then
      count = count + 1
      if count > MAX_DEVICES then
        break
      end
      nextDevices[tostring(udn)] = {
        udn = tostring(udn),
        entity = dev.gatewayDeviceId,
        name = type(dev.name) == "string" and dev.name or tostring(udn),
        type = dev.type,
        capabilities = type(dev.capabilities) == "table" and dev.capabilities or {},
      }
    end
  end
  gatewayDevices = nextDevices
  for udn in pairs(stateStore) do
    if not gatewayDevices[udn] then
      stateStore[udn] = nil
      pendingNotify[udn] = nil
      lastNotifyAt[udn] = nil
    end
  end
  return gatewayDevices
end

local function broadcastOne(udn, state)
  local ok, utils = pcall(require, "tasks.connectserver.core.utils")
  if not ok or type(utils) ~= "table" or type(utils.broadcastEvent) ~= "function" then
    return false
  end
  local payload = {}
  payload[udn] = copyState(state)
  local encodedOk, encoded = pcall(json.encode, payload)
  if not encodedOk then
    return false
  end
  pcall(utils.broadcastEvent, "automation.state?notify", encoded, nil, {noHttpResponse = true})
  return true
end

local function queueStateChange(udn, nextState, allowBroadcast)
  local prev = stateStore[udn]
  if sameState(prev, nextState) then
    return false
  end
  stateStore[udn] = nextState
  if allowBroadcast then
    pendingNotify[udn] = true
  end
  return true
end

local function flushNotifies(nowMs)
  for udn in pairs(pendingNotify) do
    local state = stateStore[udn]
    if not state then
      pendingNotify[udn] = nil
    else
      local last = lastNotifyAt[udn]
      if last == nil or nowMs < last or (nowMs - last) >= NOTIFY_MIN_INTERVAL_MS then
        if broadcastOne(udn, state) then
          lastNotifyAt[udn] = nowMs
        end
        pendingNotify[udn] = nil
      end
    end
  end
end

local function applySnapshotMap(automationMap, allowBroadcast)
  for udn, dev in pairs(gatewayDevices) do
    local translate = STATE_FROM_SNAPSHOT[dev.type]
    local nextState = translate and translate(dev, automationMap[dev.entity]) or
      {status = 2, statusMsg = "nodev"}
    queueStateChange(udn, nextState, allowBroadcast)
  end
end

local function markAllStatus(statusMsg, allowBroadcast)
  for udn in pairs(gatewayDevices) do
    queueStateChange(udn, {status = 2, statusMsg = statusMsg}, allowBroadcast)
  end
end

local function pollOnce(forceRefresh)
  loadWebhookConfig(forceRefresh)
  loadGatewayDevices(forceRefresh)
  local nowMs = nowMillis()
  local nowSec = nowSeconds()
  local raw = readFile(STATE_FILE)
  if type(raw) ~= "string" then
    if hasSnapshot and not snapshotStale then
      snapshotStale = true
      markAllStatus("nocon", true)
    end
    flushNotifies(nowMs)
    return
  end
  if forceRefresh or raw ~= lastStateRaw then
    lastStateRaw = raw
    local ok, decoded = pcall(json.decode, raw)
    if ok and type(decoded) == "table" then
      local received = tonumber(decoded.received) or 0
      local version = tonumber(decoded.version) or 0
      local stale = received <= 0 or nowSec < received or (nowSec - received) > STALE_SECONDS
      local first = not hasSnapshot
      hasSnapshot = true
      lastStateVersion = version
      if stale then
        if not snapshotStale or first then
          snapshotStale = true
          markAllStatus("nocon", not first)
        end
      else
        snapshotStale = false
        local autoMap = type(decoded.automation) == "table" and decoded.automation or {}
        applySnapshotMap(autoMap, true)
      end
    end
  elseif hasSnapshot then
    local received = tonumber(string.match(raw, '"received"%s*:%s*(%d+)')) or 0
    local stale = received <= 0 or nowSec < received or (nowSec - received) > STALE_SECONDS
    if stale and not snapshotStale then
      snapshotStale = true
      markAllStatus("nocon", true)
    end
  end
  flushNotifies(nowMs)
end

local function reportFailure(device, command, url, code)
  local origin = originOf(url)
  local status = tonumber(code) or "unknown status"
  log.notice("haautomation: Home Assistant call failed: " ..
    tostring(device and device.name or "unknown device") ..
    " command " .. tostring(command) .. " to " .. origin .. ": " .. tostring(status))
  local ca = package.loaded and package.loaded["codexactivity"]
  if type(ca) == "table" and type(ca.reportHaCallFailed) == "function" then
    pcall(ca.reportHaCallFailed, {
      device = tostring(device and device.name or device and device.udn or "unknown device"),
      deviceId = device and device.udn or nil,
      command = tostring(command),
      origin = origin,
      code = tonumber(code),
    })
  end
end

local function sendWebhook(item)
  local url = loadWebhookConfig(false)
  if not url then
    reportFailure(item.device, "automation-set", nil, 0)
    return false
  end
  local httpOk, http = pcall(require, "socket.http")
  local ltnOk, ltn12 = pcall(require, "ltn12")
  if not httpOk or type(http) ~= "table" or type(http.request) ~= "function" or
      not ltnOk or type(ltn12) ~= "table" then
    reportFailure(item.device, "automation-set", url, 0)
    return false
  end
  local bodyOk, body = pcall(json.encode, {
    device = item.device.entity,
    command = "automation-set",
    state = item.state,
  })
  if not bodyOk or type(body) ~= "string" then
    reportFailure(item.device, "automation-set", url, 0)
    return false
  end
  local resp = {}
  local reqOk, ok, code = pcall(http.request, {
    url = url,
    method = "POST",
    headers = {
      ["Content-Type"] = "application/json",
      ["Content-Length"] = tostring(#body),
    },
    source = ltn12.source.string(body),
    sink = ltn12.sink.table(resp),
    timeout = HTTP_TIMEOUT_SECONDS,
    redirect = false,
  })
  local status = reqOk and tonumber(code) or nil
  if not reqOk or not ok or not status or status < 200 or status >= 300 then
    reportFailure(item.device, "automation-set", url, status or 0)
    return false
  end
  return true
end

local function httpWorker()
  while not stopRequested and not melodiousOff() and #httpQueue > 0 do
    local item = table.remove(httpQueue, 1)
    if item then
      pcall(sendWebhook, item)
    end
  end
  httpWorkerTask = nil
end

local function workerAlive()
  return httpWorkerTask ~= nil and type(system.taskStatus) == "function" and
    system.taskStatus(httpWorkerTask) ~= "dead"
end

local function ensureWorker()
  if not workerAlive() and #httpQueue > 0 and type(system.addTask) == "function" then
    httpWorkerTask = system.addTask("haautomation-http", httpWorker)
  end
end

local function enqueueSet(deviceId, rawState)
  local udn = tostring(deviceId or "")
  local dev = gatewayDevices[udn]
  if not dev then
    loadGatewayDevices(true)
    dev = gatewayDevices[udn]
  end
  if not dev then
    return false
  end
  local filter = STATE_FILTER[dev.type]
  local filtered = filter and filter(dev, rawState) or nil
  if not filtered then
    log.notice("haautomation: ignored unsupported setState for", udn)
    return false
  end
  local url = loadWebhookConfig(false)
  if not url then
    reportFailure(dev, "automation-set", nil, 0)
    return false
  end
  for i = 1, #httpQueue do
    if httpQueue[i].device.udn == udn then
      if filtered.on == false then
        httpQueue[i].state = filtered
      else
        if filtered.on == nil and filtered.brightness and filtered.brightness > 0 and
            httpQueue[i].state.on == false then
          httpQueue[i].state.on = nil
        end
        for k, v in pairs(filtered) do
          httpQueue[i].state[k] = v
        end
      end
      ensureWorker()
      return true
    end
  end
  if #httpQueue >= MAX_QUEUE then
    reportFailure(dev, "automation-set", url, 429)
    return false
  end
  httpQueue[#httpQueue + 1] = {device = dev, state = filtered}
  ensureWorker()
  return true
end

local function stateForDevice(udn)
  local stored = stateStore[udn]
  if stored then
    return copyState(stored)
  end
  if not hasSnapshot then
    return {status = 2, statusMsg = "notrdy"}
  end
  if snapshotStale then
    return {status = 2, statusMsg = "nocon"}
  end
  return {status = 2, statusMsg = "nodev"}
end

function discover(self)
  if melodiousOff() then
    return {}
  end
  if not readFile(CONFIG_FILE) then
    return {}
  end
  return {
    [GATEWAY_ID] = {
      id = GATEWAY_ID,
      udn = GATEWAY_ID,
      type = GATEWAY_TYPE,
      name = GATEWAY_NAME,
    }
  }
end

function pair(self, gatewayId, gateway)
  if melodiousOff() then
    return false
  end
  stopRequested = false
  loadWebhookConfig(true)
  loadGatewayDevices(true)
  return true
end

function monitor(self)
  if melodiousOff() then
    return
  end
  stopRequested = false
  monitorRunning = true
  pollOnce(true)
  while not stopRequested and not melodiousOff() do
    system.sleep(POLL_INTERVAL_MS)
    if not stopRequested and not melodiousOff() then
      local ok, err = pcall(pollOnce, false)
      if not ok then
        log.notice("haautomation: poll failed:", tostring(err))
      end
      if #httpQueue > 0 then
        ensureWorker()
      end
    end
  end
  monitorRunning = false
end

-- Answers strictly from RAM; forceUpdate never triggers an HTTP call to HA.
function getState(self, gatewayId, deviceId, forceUpdate)
  if next(gatewayDevices) == nil then
    loadGatewayDevices(true)
  end
  if deviceId ~= nil then
    local udn = tostring(deviceId)
    if not gatewayDevices[udn] then
      return {}
    end
    return stateForDevice(udn)
  end
  local out = {}
  for udn in pairs(gatewayDevices) do
    out[udn] = stateForDevice(udn)
  end
  return out
end

-- Never mutates stateStore; state updates only on HA-confirmed snapshot.
function setState(self, deviceId, state)
  if melodiousOff() then
    return false
  end
  return enqueueSet(deviceId, state)
end

function setMultiState(self, states)
  if melodiousOff() or type(states) ~= "table" then
    return false
  end
  local allOk = true
  for deviceId, state in pairs(states) do
    if deviceId ~= "count" and type(state) == "table" then
      if not enqueueSet(deviceId, state) then
        allOk = false
      end
    end
  end
  return allOk
end

-- Re-reads snapshot/config and broadcasts diffs. Does not add or remove
-- AutomationConfig devices; the writer owns config membership.
function refresh(self)
  if melodiousOff() then
    return false
  end
  pollOnce(true)
  return true
end

function status(self, gatewayId)
  local count = 0
  for _ in pairs(gatewayDevices) do
    count = count + 1
  end
  local errorStatus = 1
  if hasSnapshot then
    errorStatus = snapshotStale and 2 or 0
  end
  return {
    errorStatus = errorStatus,
    state = (monitorRunning and not stopRequested) and "running" or "stopped",
    devices = count,
    snapshotVersion = lastStateVersion,
    stale = snapshotStale,
    queueDepth = #httpQueue,
    config = CONFIG_FILE,
  }
end

function exit(self)
  stopRequested = true
  httpQueue = {}
  return true
end
