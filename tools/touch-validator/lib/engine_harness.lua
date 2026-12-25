-- Shared scaffolding for the Lua engine tests in tools/touch-validator/:
-- the JSON codec, the upvalue lookup, the check reporters, and the fake
-- hub fixture the codexactivity tests load the plugin against. Test code
-- only; no hub is contacted and nothing is written.
--
--   local H = require("engine_harness")
--   local NULL, encodeJson, decodeJson = H.NULL, H.encodeJson, H.decodeJson

local M = {}

local harnessDir = debug.getinfo(1, "S").source:match("^@(.*/)") or "./"
local repoRoot = harnessDir .. "../../.."

M.repoRoot = repoRoot

-- Minimal JSON (test code only). null decodes to the sentinel the plugin
-- sees as json.null.
local NULL = setmetatable({}, { __tostring = function() return "null" end })
M.NULL = NULL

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
M.encodeJson = encodeJson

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
    local s = text:match("^%-?%d+%.?%d*[eE]?[%-+]?%d*", pos)
    if not s or s == "" then error("bad JSON at " .. pos) end
    pos = pos + #s
    return tonumber(s)
  end
  return parseValue()
end
M.decodeJson = decodeJson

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
M.findUpvalue = findUpvalue

local function noop() return nil end
M.noop = noop

-- The PASS/FAIL reporter most tests use. Returns the check function and
-- its counters, for the closing "%d/%d checks passed" line.
function M.newReporter()
  local stats = { failures = 0, count = 0 }
  local function check(name, ok, detail)
    stats.count = stats.count + 1
    if ok then
      print("PASS " .. name)
    else
      stats.failures = stats.failures + 1
      print("FAIL " .. name .. (detail and (" (" .. tostring(detail) .. ")") or ""))
    end
  end
  return check, stats
end

-- The fail-fast reporter: the first failed check writes to stderr and
-- exits. `sep` is the separator before the detail (" — " or " - ").
function M.newFailFastReporter(sep)
  local stats = { passed = 0 }
  local function check(name, cond, detail)
    if not cond then
      io.stderr:write("FAIL: " .. name .. (detail and (sep .. tostring(detail)) or "") .. "\n")
      os.exit(1)
    end
    stats.passed = stats.passed + 1
  end
  return check, stats
end

-- The fake hub the codexactivity tests share: resources with etags, the
-- files the plugin reads directly, and a record of every reload and
-- publish. `opts` carries the differences tests have:
--   module             plugin module to load (default "codexactivity")
--   modulePath         package.path entry for it (default payload/activity)
--   hubFields          extra fields merged into each fresh hub table
--   images             image resources (staged/deleted, preferencemanager)
--   account            accountId the preferencemanager stub reports
--   stubs              package.preload overrides: name -> function(F) module
--   open               io.open override: function(F, path, mode) -> file|nil
--   store              create the hub at once, with setResource/getResource
--   assertProcessRequest  assert processRequest instead of exit(2)
--   noProcessRequest   do not look up processRequest at all
function M.newActivityFixture(opts)
  opts = opts or {}
  local F = { uuidCounter = 0 }

  local function seedFiles(state)
    for name, value in pairs(state or {}) do
      F.uuidCounter = F.uuidCounter + 1
      F.hub.files[name] = {
        text = encodeJson(value),
        etag = '"seed-' .. F.uuidCounter .. '"',
        hetag = tostring(F.uuidCounter),
      }
    end
  end

  function F.reset(state)
    F.hub = {
      files = {}, -- name -> { text, etag, hetag }
      blocker = "1\n",
      messages = {},
      published = 0,
      saves = {},
      failSave = nil,
      configNewResult = true,
    }
    if opts.images then
      F.hub.staged = {} -- path -> bytes
      F.hub.deleted = {}
    end
    if opts.hubFields then
      for key, value in pairs(opts.hubFields) do F.hub[key] = value end
    end
    seedFiles(state)
    return F.hub
  end

  function F.setResource(name, value, etag)
    F.hub.files[name] = { text = encodeJson(value), etag = etag or "et-0", hetag = "h-0" }
  end

  function F.getResource(name)
    return decodeJson(F.hub.files[name].text)
  end

  function F.resetStore()
    F.hub.messages = {}
    F.hub.saves = {}
    F.hub.published = 0
  end

  function F.stored(name) return decodeJson(F.hub.files[name].text) end

  if opts.store then F.reset() end

  local digest = setmetatable({ configVersion = 7, stateVersion = 3 }, {
    __index = { saveStateDigest = function() F.hub.published = F.hub.published + 1 end },
  })
  F.digest = digest

  local stubs = {}
  stubs["system"] = function()
    return {
      uuid = function()
        F.uuidCounter = F.uuidCounter + 1
        return string.format("00000000-0000-4000-8000-%012d", F.uuidCounter)
      end,
      sleep = noop,
      blockingSleep = noop,
      jiffies = function() return { tomillis = function() return 1000 end } end,
      -- The engine barrier answers at once.
      addTask = function(_, fn) fn() return {} end,
      taskStatus = function() return "dead" end,
      isMessageRegistered = function() return true end,
      sendMessage = function(name, args)
        if name == "config_new" then
          F.hub.messages[#F.hub.messages + 1] = type(args) == "table" and table.concat(args, ",") or tostring(args)
          return F.hub.configNewResult
        end
        return true
      end,
    }
  end
  stubs["json"] = function()
    return { null = NULL, encode = encodeJson, decode = decodeJson }
  end
  stubs["log"] = function()
    local logger = { notice = noop, error = noop, warning = noop, debug = noop, info = noop }
    return { logger = function() return logger end }
  end
  if opts.images then
    stubs["tasks.harmonywebservices.core.resourcemanager"] = function()
      return {
        isAnySyncInProgress = function() return false end,
        -- As the stock store answers: JSON as a table, an image as its file path,
        -- a deleted file's index entry as "not found", a damaged file as a failed
        -- decode, and a file with no index entry (orphan) as not there.
        getResource = function(name)
          local file = F.hub.files[name]
          if not file or file.orphan then return nil, "indexInfo not available for the resource " .. name end
          if file.locked or F.hub.onGet and F.hub.onGet(name) then return nil, "Input/output error" end
          if file.gone then return nil, "file [" .. name .. (file.image and ".png" or ".json") .. "] not found" end
          if file.image then
            return 200, file.etag, "resources/" .. name .. ".png"
          end
          local ok, value = pcall(decodeJson, file.text)
          if not ok then return nil, "Failed to decode json file" end
          return "200", file.etag, value
        end,
        getHubEtag = function(name) return F.hub.files[name] and F.hub.files[name].hetag end,
        saveResource = function(contentType, etag, value, name, _, hetag)
          if F.hub.onSave then F.hub.onSave(name) end
          F.hub.saves[#F.hub.saves + 1] = name
          if F.hub.failSave == name then
            F.hub.failSave = nil -- one failed write; the restore after it succeeds
            return nil, "disk full"
          end
          if F.hub.lostSave == name then
            F.hub.lostSave = nil
            F.hub.files[name].etag, F.hub.files[name].hetag = etag, hetag -- only its index entry is written
            return true
          end
          if contentType == "image/png" then
            F.hub.files[name] = { bytes = value, etag = etag, hetag = hetag, image = true }
          else
            local text = type(value) == "string" and value or encodeJson(value)
            if F.hub.cutSave == name then
              F.hub.cutSave = nil
              text = text:sub(1, math.floor(#text / 2))
            end
            F.hub.files[name] = {
              text = text,
              etag = etag,
              hetag = hetag,
            }
          end
          if F.hub.afterSave then F.hub.afterSave(name) end
          return true
        end,
        deleteResource = function(_, name)
          F.hub.deleted[#F.hub.deleted + 1] = name
          if F.hub.files[name] and F.hub.stuck ~= name then F.hub.files[name].gone = true end
        end,
      }
    end
    F.account = opts.account or "12345678"
    stubs["tasks.harmonywebservices.core.preferencemanager"] = function()
      return setmetatable({}, { __index = function(_, key) if key == "accountId" then return F.account end end })
    end
  else
    stubs["tasks.harmonywebservices.core.resourcemanager"] = function()
      return {
        isAnySyncInProgress = function() return false end,
        getResource = function(name)
          local file = F.hub.files[name]
          if not file then return "404" end
          return "200", file.etag, decodeJson(file.text)
        end,
        getHubEtag = function(name) return F.hub.files[name] and F.hub.files[name].hetag end,
        saveResource = function(_, etag, value, name, _, hetag)
          if F.hub.failSave == name then
            F.hub.failSave = nil -- one failed write; the restore after it succeeds
            return nil, "disk full"
          end
          F.hub.saves[#F.hub.saves + 1] = name
          F.hub.files[name] = {
            text = type(value) == "string" and value or encodeJson(value),
            etag = etag,
            hetag = hetag,
          }
          return true
        end,
      }
    end
  end
  stubs["tasks.harmonywebservices.core.statedigest"] = function()
    return { instance = function() return digest end }
  end
  stubs["tasks.connectserver.core.utils"] = function()
    return { broadcastEvent = noop }
  end
  if opts.stubs then
    for name, factory in pairs(opts.stubs) do stubs[name] = factory end
  end
  for name, factory in pairs(stubs) do
    package.preload[name] = function() return factory(F) end
  end

  -- The plugin reads DeviceList's text and the cloud blocker straight
  -- from disk.
  local realOpen = io.open
  F.realOpen = realOpen
  if opts.open then
    io.open = function(path, mode) return opts.open(F, path, mode) end
  elseif opts.images then
    io.open = function(path, mode)
      local text
      if path == "/data/codex/cloud_blocker.conf" then
        text = F.hub.blocker
      elseif path == "/data/discovery/RuntimeConfig.json" then
        text = F.hub.discovery
      elseif path == "/data/resources/index.json" then
        local index = {}
        for name, file in pairs(F.hub.files) do
          if not file.orphan then index[name] = '{"type":"application/json"}' end
        end
        text = encodeJson(index)
      elseif path:find("^/data/resources/") then
        local broken = F.hub.onOpen and F.hub.onOpen(path:match("([^/]+)%.json$"))
        if broken == "open" then return nil, path .. ": Too many open files", 24 end
        if broken == "read" then return { read = function() return nil, "Input/output error", 5 end, close = noop } end
        local file = F.hub.files[path:match("([^/]+)%.json$") or ""]
        if not file or file.gone or file.image then return nil, path .. ": No such file or directory", 2 end
        if file.locked then return nil, path .. ": Input/output error", 5 end
        text = file.text
      elseif F.hub.staged[path] ~= nil or path:find("^/var/volatile/") then
        text = F.hub.staged[path]
      else
        return realOpen(path, mode)
      end
      if not text then return nil end
      return { read = function() return text end, close = noop }
    end
  else
    io.open = function(path, mode)
      local text
      if path == "/data/resources/DeviceList.json" then
        text = F.hub.files.DeviceList and F.hub.files.DeviceList.text
      elseif path == "/data/codex/cloud_blocker.conf" then
        text = F.hub.blocker
      elseif F.hub.openList and path:find("^/data/resources/CD_") then
        return F.hub.openList(path)
      else
        return realOpen(path, mode)
      end
      if not text then return nil end
      return { read = function() return text end, close = noop }
    end
  end

  function F.cleanup() io.open = realOpen end

  package.path = (opts.modulePath or (repoRoot .. "/payload/activity/?.lua")) .. ";" .. package.path
  F.plugin = require(opts.module or "codexactivity")

  if not opts.noProcessRequest then
    F.processRequest = findUpvalue(F.plugin.discover, "processRequest")
    if opts.assertProcessRequest then
      assert(type(F.processRequest) == "function", "could not reach processRequest")
    elseif type(F.processRequest) ~= "function" then
      io.stderr:write("could not reach processRequest in codexactivity.lua\n")
      os.exit(2)
    end
  end

  return F
end

return M
