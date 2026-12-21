-- LuaJIT tests for CommitDeviceSettings in payload/activity/codexactivity.lua
-- keeping stored power sequences (a doubled Off, a wait, a Duration) through a
-- save that does not change the command or the power type.
--
-- Harness copied from codexactivity-ir-output-test.lua.
--
-- Run from the repo root:
--   luajit tools/touch-validator/codexactivity-double-off-test.lua

local scriptDir = debug.getinfo(1, "S").source:match("^@(.*/)") or "./"
local repoRoot = scriptDir .. "../.."

local NULL = setmetatable({}, { __tostring = function() return "null" end })

local function encodeJson(value)
  if value == NULL or value == nil then return "null" end
  local kind = type(value)
  if kind == "boolean" then return tostring(value) end
  if kind == "number" then
    if value == math.floor(value) then return string.format("%d", value) end
    return tostring(value)
  end
  if kind == "string" then
    return '"' .. value:gsub('[%c"\\]', function(c)
      local map = { ['"'] = '\\"', ["\\"] = "\\\\", ["\n"] = "\\n", ["\r"] = "\\r", ["\t"] = "\\t" }
      return map[c] or string.format("\\u%04x", c:byte())
    end) .. '"'
  end
  local count = 0
  for _ in pairs(value) do count = count + 1 end
  if count == 0 then return "[]" end
  if count == #value then
    local parts = {}
    for i, item in ipairs(value) do parts[i] = encodeJson(item) end
    return "[" .. table.concat(parts, ",") .. "]"
  end
  local keys = {}
  for key in pairs(value) do keys[#keys + 1] = tostring(key) end
  table.sort(keys)
  local parts = {}
  for i, key in ipairs(keys) do parts[i] = encodeJson(key) .. ":" .. encodeJson(value[key]) end
  return "{" .. table.concat(parts, ",") .. "}"
end

local function decodeJson(text)
  local pos = 1
  local parseValue
  local function skipWs()
    while pos <= #text and text:sub(pos, pos):match("%s") do pos = pos + 1 end
  end
  local function parseString()
    pos = pos + 1
    local out = {}
    while pos <= #text do
      local c = text:sub(pos, pos)
      if c == '"' then pos = pos + 1 return table.concat(out)
      elseif c == "\\" then
        local esc = text:sub(pos + 1, pos + 1)
        if esc == "u" then
          local code = tonumber(text:sub(pos + 2, pos + 5), 16) or 0
          out[#out + 1] = code < 128 and string.char(code) or "?"
          pos = pos + 6
        else
          local map = { n = "\n", t = "\t", r = "\r", b = "\b", f = "\f" }
          out[#out + 1] = map[esc] or esc
          pos = pos + 2
        end
      else
        out[#out + 1] = c
        pos = pos + 1
      end
    end
    error("unterminated string")
  end
  function parseValue()
    skipWs()
    local c = text:sub(pos, pos)
    if c == "{" then
      pos = pos + 1
      local obj = {}
      skipWs()
      if text:sub(pos, pos) == "}" then pos = pos + 1 return obj end
      while true do
        skipWs()
        local key = parseString()
        skipWs()
        pos = pos + 1
        obj[key] = parseValue()
        skipWs()
        if text:sub(pos, pos) == "}" then pos = pos + 1 return obj end
        pos = pos + 1
      end
    elseif c == "[" then
      pos = pos + 1
      local arr = {}
      skipWs()
      if text:sub(pos, pos) == "]" then pos = pos + 1 return arr end
      while true do
        arr[#arr + 1] = parseValue()
        skipWs()
        if text:sub(pos, pos) == "]" then pos = pos + 1 return arr end
        pos = pos + 1
      end
    elseif c == '"' then return parseString()
    elseif text:sub(pos, pos + 3) == "true" then pos = pos + 4 return true
    elseif text:sub(pos, pos + 4) == "false" then pos = pos + 5 return false
    elseif text:sub(pos, pos + 3) == "null" then pos = pos + 4 return NULL
    else
      local num = text:match("^-?%d+%.?%d*[eE]?[+-]?%d*", pos)
      pos = pos + #num
      return tonumber(num)
    end
  end
  return parseValue()
end

local hub = {
  blocker = "1\n",
  files = {},
  messages = {},
  saves = {},
  published = 0,
  configNewResult = true,
}

local noop = function() end
local uuidCounter = 0

package.preload["system"] = function()
  return {
    uuid = function()
      uuidCounter = uuidCounter + 1
      return string.format("00000000-0000-4000-8000-%012d", uuidCounter)
    end,
    sleep = noop,
    blockingSleep = noop,
    jiffies = function() return { tomillis = function() return 1000 end } end,
    addTask = function(_, fn) fn() return {} end,
    taskStatus = function() return "dead" end,
    isMessageRegistered = function() return true end,
    sendMessage = function(name, args)
      if name == "config_new" then
        hub.messages[#hub.messages + 1] = type(args) == "table" and table.concat(args, ",") or tostring(args)
        return hub.configNewResult
      end
      return true
    end,
  }
end
package.preload["json"] = function() return { null = NULL, encode = encodeJson, decode = decodeJson } end
package.preload["log"] = function()
  local logger = { notice = noop, error = noop, warning = noop, debug = noop, info = noop }
  return { logger = function() return logger end }
end
package.preload["tasks.harmonywebservices.core.resourcemanager"] = function()
  return {
    isAnySyncInProgress = function() return false end,
    getResource = function(name)
      local file = hub.files[name]
      if not file then return "404" end
      return "200", file.etag, decodeJson(file.text)
    end,
    getHubEtag = function(name) return hub.files[name] and hub.files[name].hetag end,
    saveResource = function(_, etag, value, name, _, hetag)
      hub.saves[#hub.saves + 1] = name
      hub.files[name] = {
        text = type(value) == "string" and value or encodeJson(value),
        etag = etag,
        hetag = hetag,
      }
      return true
    end,
  }
end
local digest = { configVersion = 7, stateVersion = 3 }
function digest.saveStateDigest() hub.published = hub.published + 1 end
package.preload["tasks.harmonywebservices.core.statedigest"] = function()
  return { instance = function() return digest end }
end
package.preload["tasks.connectserver.core.utils"] = function()
  return { broadcastEvent = noop }
end

local realOpen = io.open
io.open = function(path, mode)
  local text
  if path == "/data/resources/DeviceList.json" then
    text = hub.files.DeviceList and hub.files.DeviceList.text
  elseif path == "/data/codex/cloud_blocker.conf" then
    text = hub.blocker
  else
    return realOpen(path, mode)
  end
  if not text then return nil end
  return { read = function() return text end, close = noop }
end

package.path = repoRoot .. "/payload/activity/?.lua;" .. package.path
local plugin = require("codexactivity")

local function findUpvalue(fn, name, seen)
  seen = seen or {}
  if type(fn) ~= "function" or seen[fn] then return nil end
  seen[fn] = true
  local i = 1
  while true do
    local upName, value = debug.getupvalue(fn, i)
    if upName == nil then return nil end
    if upName == name then return value end
    if type(value) == "function" then
      local found = findUpvalue(value, name, seen)
      if found ~= nil then return found end
    end
    i = i + 1
  end
end

local processRequest = assert(findUpvalue(plugin.discover, "processRequest"), "could not reach processRequest")

local function setResource(name, value, etag)
  hub.files[name] = { text = encodeJson(value), etag = etag or "et-0", hetag = "h-0" }
end

local function getResource(name)
  return decodeJson(hub.files[name].text)
end

local function press(name, order, duration)
  return { __type = "IRPressAction", IRCommandName = name, Order = order, Duration = duration or NULL, ActionId = 0 }
end

local function wait(ms, order, actionId)
  return { __type = "IRDelayAction", Delay = ms, Order = order, ActionId = actionId }
end

local function resetStore(typeId, on, off, toggle)
  hub.messages = {}
  hub.saves = {}
  hub.published = 0
  local commands = {}
  for i, name in ipairs({ "PowerOn", "PowerOff", "PowerOffConfirm", "PowerToggle", "Standby" }) do
    commands[i] = { Name = name, ["Id-"] = 39000010 + i, TransportType = 1 }
  end
  setResource("DeviceList", {
    DevicesWithFeatures = {
      {
        Device = { ["Id-"] = 39000010, Name = "Projector", Transport = 1, ControlPort = 1 },
        Commands = commands,
        DeviceFeatures = {
          { __type = "PowerFeature", PowerTypeId = typeId, PowerOnDelay = 1000,
            PowerOnActions = on, PowerOffActions = off, PowerToggleActions = toggle }
        }
      }
    }
  })
  setResource("ProtocolList", { Protocols = {} })
  setResource("ActivityList", { Activities = {} })
  setResource("FunctionList", { FunctionMaps = {} })
  setResource("MapList", { ButtonMaps = {} })
end

local passed = 0
local function check(name, cond, detail)
  if not cond then
    io.stderr:write("FAIL: " .. name .. (detail and (" - " .. tostring(detail)) or "") .. "\n")
    os.exit(1)
  end
  passed = passed + 1
end

-- An unrelated save: repeats and the power-on delay change, the power commands
-- do not. irOutput is left out to send what an older client sends.
local n = 0
local function save(power, irOutput)
  n = n + 1
  local request = {
    type = power.type, on = power.on or NULL, off = power.off or NULL, toggle = power.toggle or NULL,
    delayMs = 3000, alwaysOn = false, onBetweenActivities = false
  }
  local reply = processRequest(encodeJson({
    id = "double-off-" .. n,
    op = "CommitDeviceSettings",
    deviceId = 39000010,
    settings = {
      interKeyDelayMs = 100, interDeviceDelayMs = 500, repeats = 2,
      irOutput = irOutput, power = request
    }
  }))
  check("save succeeds", reply.ok == true, reply.error)
end

local function entry()
  return getResource("DeviceList").DevicesWithFeatures[1]
end

local function list(field)
  return encodeJson(entry().DeviceFeatures[1][field])
end

local FIELDS = { "PowerOnActions", "PowerOffActions", "PowerToggleActions" }
local discrete = { type = "discrete", on = "PowerOn", off = "PowerOff" }
local toggle = { type = "toggle", toggle = "PowerToggle" }
local singleOn = { press("PowerOn", 0) }
local doubledOff = { press("PowerOff", 1), wait(2000, 4, 7), press("PowerOff", 9) }

local kept = {
  { "doubled Off with a wait", 1, singleOn, doubledOff, {}, discrete },
  { "three Off presses", 1, singleOn,
    { press("PowerOff", 0), wait(500, 1, 0), press("PowerOff", 2), wait(500, 3, 0), press("PowerOff", 4) }, {}, discrete },
  { "Off then a confirm command", 1, singleOn,
    { press("PowerOff", 0), wait(500, 1, 0), press("PowerOffConfirm", 2) }, {}, discrete },
  { "Off presses with a Duration", 1, singleOn,
    { press("PowerOff", 0, 1000), wait(500, 1, 0), press("PowerOff", 2, 1000) }, {}, discrete },
  { "doubled On", 1, { press("PowerOn", 0), wait(1500, 1, 3), press("PowerOn", 2) }, { press("PowerOff", 0) }, {}, discrete },
  { "doubled Toggle", 2, {}, {}, { press("PowerToggle", 0), wait(2000, 1, 3), press("PowerToggle", 2) }, toggle },
  { "stored name in another case", 1, singleOn, { press("poweroff", 0), press("poweroff", 1) }, {}, discrete },
  { "single Off with its own Order and Duration", 1, singleOn, { press("PowerOff", 1, 0) }, {}, discrete },
}

for _, case in ipairs(kept) do
  local name, typeId, on, off, tog, power = unpack(case)
  for _, client in ipairs({ { "current client", 7 }, { "older client" } }) do
    resetStore(typeId, on, off, tog)
    local before = {}
    for _, field in ipairs(FIELDS) do before[field] = list(field) end
    save(power, client[2])
    check(name .. ": the save was written (" .. client[1] .. ")", entry().Device.PressMinRepeats == 2)
    for _, field in ipairs(FIELDS) do
      check(name .. ": " .. field .. " is unchanged (" .. client[1] .. ")", list(field) == before[field], list(field))
    end
  end
end

-- A changed command writes one press of the new one; the other list stays.
local single = function(name) return encodeJson({ press(name, 0) }) end
local doubledOn = { press("PowerOn", 0), press("PowerOn", 1) }

resetStore(1, doubledOn, doubledOff, {})
save({ type = "discrete", on = "PowerOn", off = "PowerOffConfirm" })
check("a new Off command writes one press", list("PowerOffActions") == single("PowerOffConfirm"), list("PowerOffActions"))
check("the unchanged On list stays", list("PowerOnActions") == encodeJson(doubledOn), list("PowerOnActions"))

resetStore(1, doubledOn, doubledOff, {})
save({ type = "discrete", on = "PowerToggle", off = "PowerOff" })
check("a new On command writes one press", list("PowerOnActions") == single("PowerToggle"), list("PowerOnActions"))
check("the unchanged Off list stays", list("PowerOffActions") == encodeJson(doubledOff), list("PowerOffActions"))

resetStore(2, {}, {}, { press("PowerToggle", 0), press("PowerToggle", 1) })
save({ type = "toggle", toggle = "Standby" })
check("a new toggle command writes one press", list("PowerToggleActions") == single("Standby"), list("PowerToggleActions"))

-- A changed power type rewrites the lists even where the names still match.
local leftoverToggle = { press("PowerToggle", 0), press("PowerToggle", 1) }
resetStore(2, doubledOn, doubledOff, leftoverToggle)
save(discrete)
check("toggle to discrete writes one On press", list("PowerOnActions") == single("PowerOn"), list("PowerOnActions"))
check("toggle to discrete writes one Off press", list("PowerOffActions") == single("PowerOff"), list("PowerOffActions"))
check("toggle to discrete empties the toggle list", list("PowerToggleActions") == "[]", list("PowerToggleActions"))

resetStore(1, doubledOn, doubledOff, leftoverToggle)
save(toggle)
check("discrete to toggle writes one press", list("PowerToggleActions") == single("PowerToggle"), list("PowerToggleActions"))
check("discrete to toggle empties On and Off", list("PowerOnActions") == "[]" and list("PowerOffActions") == "[]")

resetStore(1, doubledOn, doubledOff, {})
save({ type = "none" })
check("no power commands empties every list", list("PowerOnActions") == "[]" and
  list("PowerOffActions") == "[]" and list("PowerToggleActions") == "[]")

print(string.format("PASS codexactivity-double-off-test (%d checks)", passed))
