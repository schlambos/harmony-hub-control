-- The advanced editor's contract with the hub (docs/ADVANCED_EDITOR_REBUILD.md
-- §8.3, review M2): runs validateGraph() and commitActivityResources() from
-- payload/activity/codexactivity.lua on the cases in a JSON file and prints one
-- line per case, "<name>\t<ok|nil>\t<error>". Reached the same way as
-- codexactivity-validate-test.lua (upvalues of discover()); the 5th argument,
-- oldMapList (#178), is passed when a case has one. Nothing is written.
--
--   luajit tools/touch-validator/codexactivity-contract-run.lua <cases.json>
-- Driven by tools/webui-sim/test/advanced-editor-contract.test.mjs.

local casesPath = arg and arg[1]
if not casesPath then
  io.stderr:write("usage: luajit codexactivity-contract-run.lua <cases.json>\n")
  os.exit(2)
end
local scriptDir = debug.getinfo(1, "S").source:match("^@(.*/)") or "./"
local repoRoot = scriptDir .. "../.."

-- Minimal JSON decoder (test code only). null decodes to the same sentinel
-- the json stub below hands to the plugin, so its json.null checks work.
local NULL = {}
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
      if c == '"' then
        pos = pos + 1
        return table.concat(out)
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
  local function parseNumber()
    local s = text:match("^%-?%d+%.?%d*[eE]?[%-+]?%d*", pos)
    pos = pos + #s
    return tonumber(s)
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
    elseif c == '"' then
      return parseString()
    elseif text:sub(pos, pos + 3) == "true" then
      pos = pos + 4
      return true
    elseif text:sub(pos, pos + 4) == "false" then
      pos = pos + 5
      return false
    elseif text:sub(pos, pos + 3) == "null" then
      pos = pos + 4
      return NULL
    end
    return parseNumber()
  end
  return parseValue()
end

-- Stub the hub modules the plugin requires at load time.
local function noop() return nil end
package.preload["system"] = function()
  return { uuid = noop, sleep = noop, addTask = noop, isMessageRegistered = noop }
end
package.preload["json"] = function()
  return { null = NULL, encode = function() return "{}" end, decode = decodeJson }
end
package.preload["log"] = function()
  local logger = { notice = noop, error = noop, warning = noop, debug = noop, info = noop }
  return { logger = function() return logger end }
end
local resourceStubs = {}
package.preload["tasks.harmonywebservices.core.resourcemanager"] = function()
  return resourceStubs
end
package.preload["tasks.harmonywebservices.core.statedigest"] = function()
  return { instance = function() return { configVersion = 0, stateVersion = 0 } end }
end
package.preload["tasks.connectserver.core.utils"] = function() return {} end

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

local validateGraph = findUpvalue(plugin.discover, "validateGraph")
local commitActivityResources = findUpvalue(plugin.discover, "commitActivityResources")
if type(validateGraph) ~= "function" or type(commitActivityResources) ~= "function" then
  io.stderr:write("could not reach validateGraph/commitActivityResources in codexactivity.lua\n")
  os.exit(2)
end

local f = io.open(casesPath, "rb")
if not f then
  io.stderr:write("cannot read " .. casesPath .. "\n")
  os.exit(2)
end
local cases = decodeJson(f:read("*a"))
f:close()

local function oneLine(s)
  return (tostring(s or ""):gsub("[\t\n]", " "))
end

local blockerIndex
do
  local i = 1
  while true do
    local name = debug.getupvalue(commitActivityResources, i)
    if not name then break end
    if name == "blockerActive" then blockerIndex = i end
    i = i + 1
  end
end

for _, case in ipairs(cases) do
  local g = case.graph
  local old = case.oldMapList ~= nil and case.oldMapList ~= NULL and case.oldMapList or nil
  local ok, err
  if case.commit then
    -- commitActivityResources with the hub's current lists stubbed in:
    -- `blocker` false keeps the cloud-blocker guard off, `sync` true makes a
    -- valid graph stop at the sync guard (nothing past it is reached).
    local _, realBlocker = debug.getupvalue(commitActivityResources, blockerIndex)
    debug.setupvalue(commitActivityResources, blockerIndex, function() return case.commit.blocker ~= false end)
    local current = case.commit.current or {}
    resourceStubs.getResource = function(name)
      local value = current[name]
      if value == nil or value == NULL then return 404, nil, nil end
      return 200, "e1", value
    end
    resourceStubs.getHubEtag = function() return "h1" end
    resourceStubs.isAnySyncInProgress = function() return case.commit.sync ~= false end
    local files = case.commit.files
    local realOpen = io.open
    if files and files ~= NULL then
      io.open = function(p, m)
        local body = files[p]
        if body ~= nil then
          return { read = function() return body end, close = function() end }
        end
        return realOpen(p, m)
      end
    end
    local reply = commitActivityResources({
      baseRevision = case.commit.baseRevision ~= NULL and case.commit.baseRevision or nil,
      activityList = g.activityList, mapList = g.mapList, functionList = g.functionList,
    })
    io.open = realOpen
    debug.setupvalue(commitActivityResources, blockerIndex, realBlocker)
    ok, err = reply and reply.ok, reply and reply.error
  else
    ok, err = validateGraph(g.activityList, g.mapList, g.functionList, g.deviceList, old)
  end
  print(oneLine(case.name) .. "\t" .. (ok and "ok" or "nil") .. "\t" .. oneLine(err))
end
