-- Skin refresh: a real remote sus firmware check carries the paired screen
-- remote's own skin while it is awake. Only when cloud blocker is enabled,
-- the message arrives over ltcp with source 3 (ltcp.rf), and exactly one
-- paired screen remote (EquadID 16417) exists in total, an empty or
-- disagreeing stored skin (hal rf.info) is written back at most once per
-- connection via hal rf.skinid; matching records are untouched.
--
-- Run from the repo root:
--   luajit tools/touch-validator/netservicestarter-skin-refresh-test.lua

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

local function noop() return nil end
local function anything()
  return setmetatable({}, { __index = function() return noop end })
end

local function encode(v)
  local t = type(v)
  if t == "string" then return '"' .. v:gsub('[%c"\\]', function(c) return string.format("\\u%04x", c:byte()) end) .. '"' end
  if t == "number" or t == "boolean" then return tostring(v) end
  if t ~= "table" then return "null" end
  if #v > 0 or next(v) == nil then
    local parts = {}
    for i = 1, #v do parts[i] = encode(v[i]) end
    return "[" .. table.concat(parts, ",") .. "]"
  end
  local keys = {}
  for k in pairs(v) do keys[#keys + 1] = k end
  table.sort(keys)
  local parts = {}
  for _, k in ipairs(keys) do parts[#parts + 1] = encode(k) .. ":" .. encode(v[k]) end
  return "{" .. table.concat(parts, ",") .. "}"
end

local function decodeJson(str)
  local pos = 1
  local function skip() pos = str:match("^%s*()", pos) end
  local parseVal
  local function parseStr()
    pos = pos + 1
    local out = {}
    while pos <= #str do
      local c = str:sub(pos, pos)
      if c == '"' then pos = pos + 1; return table.concat(out) end
      if c == "\\" then
        pos = pos + 1
        local esc = str:sub(pos, pos)
        if esc == "u" then
          out[#out + 1] = string.char(tonumber(str:sub(pos + 1, pos + 4), 16) % 256)
          pos = pos + 5
        else
          local map = { ['"'] = '"', ['\\'] = '\\', ['/'] = '/', n = '\n', r = '\r', t = '\t' }
          out[#out + 1] = map[esc] or esc
          pos = pos + 1
        end
      else
        out[#out + 1] = c
        pos = pos + 1
      end
    end
    error("unterminated string")
  end
  local function parseArr()
    pos = pos + 1
    local arr = {}
    skip()
    if str:sub(pos, pos) == "]" then pos = pos + 1; return arr end
    while true do
      skip()
      arr[#arr + 1] = parseVal()
      skip()
      local c = str:sub(pos, pos)
      if c == "]" then pos = pos + 1; return arr end
      assert(c == ",", "expected , in array at " .. pos)
      pos = pos + 1
    end
  end
  local function parseObj()
    pos = pos + 1
    local obj = {}
    skip()
    if str:sub(pos, pos) == "}" then pos = pos + 1; return obj end
    while true do
      skip()
      local k = parseStr()
      skip()
      assert(str:sub(pos, pos) == ":", "expected : at " .. pos)
      pos = pos + 1
      skip()
      obj[k] = parseVal()
      skip()
      local c = str:sub(pos, pos)
      if c == "}" then pos = pos + 1; return obj end
      assert(c == ",", "expected , in object at " .. pos)
      pos = pos + 1
    end
  end
  parseVal = function()
    skip()
    local c = str:sub(pos, pos)
    if c == '"' then return parseStr() end
    if c == "[" then return parseArr() end
    if c == "{" then return parseObj() end
    if str:sub(pos, pos + 3) == "true" then pos = pos + 4; return true end
    if str:sub(pos, pos + 4) == "false" then pos = pos + 5; return false end
    if str:sub(pos, pos + 3) == "null" then pos = pos + 4; return nil end
    local num, nextPos = str:match("^(-?%d+%.?%d*)()", pos)
    assert(num, "bad json at " .. pos)
    pos = nextPos
    return tonumber(num)
  end
  return parseVal()
end

local realOs = os

local function loadEnv(opts)
  opts = opts or {}
  local env = {
    blocker = opts.blocker or "1",
    now = 1792850000,
    files = {},
    handlers = {},
    logs = {},
    rfInfoCalls = 0,
    skinWrites = {},
    skinWriteCode = opts.skinWriteCode or 200,
    skinPersist = opts.skinPersist ~= false,
    rfDevices = opts.rfDevices or {},
    halDown = opts.halDown == true,
    digest = {
      tz = "EST5EDT,M3.2.0,M11.1.0",
      stateVersion = 55,
      configVersion = 55,
      contentVersion = 1,
      isSetupComplete = true,
    },
    pref = { mode = 3, remoteId = 20264150, accountId = "acc", save = noop },
    stored = {
      AutomationConfig = { etag = '"ac"', hetag = "1", resource = {} },
      Context = { etag = '"ctx"', hetag = "1", resource = { SetupSession = { Type = 0 } } },
      Settings = { etag = '"set"', hetag = "1", resource = { Settings = {} } },
      CapabilityList = { etag = '"cap"', hetag = "1", resource = { Capabilities = {} } },
    },
  }
  env.digest.saveStateDigest = noop

  package.loaded["os"] = setmetatable({
    time = function(...)
      if select("#", ...) == 0 then return env.now end
      return realOs.time(...)
    end,
  }, { __index = realOs })

  for _, mod in ipairs({
    "system", "json", "log", "socket.http", "socket",
    "tasks.connectserver.core.engine", "tasks.connectserver.core.utils",
    "tasks.mfg.core.mfgdata", "tasks.hal.core.hbus",
    "tasks.harmonywebservices.core.preferencemanager",
    "tasks.harmonywebservices.core.resourcemanager",
    "tasks.harmonywebservices.core.statedigest",
    "tasks.harmonywebservices.core.session",
    "tasks.harmonywebservices.apihandler.resource",
    "tasks.setup.apihandler.sync",
    "tasks.setup.apihandler.firmware",
    "tasks.harmonyengine.apihandler.harmonyengine",
  }) do
    package.loaded[mod] = nil
  end

  package.preload["system"] = function()
    local s = anything()
    rawset(s, "io", {
      open = function(path)
        if path == "/data/codex/cloud_blocker.conf" then
          return { read = function() return env.blocker end, close = noop }
        end
        return nil
      end,
    })
    rawset(s, "getFirmwareVersion", function() return "4.15.600" end)
    rawset(s, "uuid", function() return "aaaaaaaa-bbbb-4ccc-8ddd-eeeeeeeeeeee" end)
    rawset(s, "loadDataFile", function() return nil end)
    rawset(s, "fileExists", function() return false end)
    rawset(s, "saveDataFile", noop)
    return s
  end
  package.preload["json"] = function() return { encode = encode, decode = decodeJson, null = {} } end
  package.preload["log"] = function()
    local function capture(level)
      return function(text) env.logs[#env.logs + 1] = level .. ": " .. tostring(text) end
    end
    return { logger = function()
      return { notice = capture("notice"), warning = capture("warning"), error = capture("error"), debug = noop, info = noop }
    end }
  end
  package.preload["socket.http"] = function() return { request = noop } end
  package.preload["socket"] = function() return anything() end
  package.preload["tasks.hal.core.hbus"] = function()
    return { instance = function()
      return {
        command = function(_, cmd, params)
          if cmd == "rf.info" then
            env.rfInfoCalls = env.rfInfoCalls + 1
            if env.halDown then return nil end
            local devs = {}
            for i, d in ipairs(env.rfDevices) do
              devs[i] = { EquadID = d.EquadID, DeviceIndex = d.DeviceIndex, RFID = d.RFID, SkinId = d.SkinId }
            end
            return { code = 200, data = { EquadID = "34827", RFID = "9999", Devices = devs, DeviceCount = #devs } }
          end
          if cmd == "rf.skinid" then
            env.skinWrites[#env.skinWrites + 1] = { RFID = params.RFID, skinid = params.skinid }
            if env.skinWriteCode == 200 and env.skinPersist then
              for _, d in ipairs(env.rfDevices) do
                if tonumber(d.RFID) == params.RFID then d.SkinId = params.skinid end
              end
            end
            return { code = env.skinWriteCode, data = {} }
          end
          return nil
        end,
      }
    end }
  end
  package.preload["tasks.connectserver.core.utils"] = function()
    return {
      createResponse = function(cmd, code, msg, data, identity, binary)
        return { cmd = cmd, code = code, msg = msg, data = data, identity = identity, binary = binary }
      end,
      fixHbusData = noop,
    }
  end
  package.preload["tasks.connectserver.core.engine"] = function()
    env.engine = {
      registerMessage = function(mime, _, fn) env.handlers[mime] = fn end,
      processMessage = function(message)
        local fn = env.handlers[message.cmd:lower()]
        if not fn then return message.id, nil end
        return message.id, fn(message.cmd, nil, message.params)
      end,
    }
    return env.engine
  end
  package.preload["tasks.mfg.core.mfgdata"] = function() return { hasNetwork = false, skinId = "97", unitId = "UNIT-HUB-1" } end
  package.preload["tasks.harmonywebservices.core.preferencemanager"] = function() return env.pref end
  package.preload["tasks.harmonywebservices.core.statedigest"] = function()
    return { instance = function() return env.digest end }
  end
  package.preload["tasks.harmonywebservices.core.resourcemanager"] = function()
    local manager = {
      getResource = function(name, fromhal)
        local entry = env.stored[name]
        if not entry then return nil, "indexInfo not available for the resource " .. name end
        if fromhal then return "200", entry.etag end
        return "200", entry.etag, entry.resource
      end,
      getHubEtag = function(name) return env.stored[name] and env.stored[name].hetag end,
      getEtag = function(name) return env.stored[name] and env.stored[name].etag end,
      isAnySyncInProgress = function() return false end,
    }
    env.resources = manager
    return manager
  end
  package.preload["tasks.setup.apihandler.firmware"] = function()
    return { processCmdDefault = function(cmd) return { cmd = cmd, code = "506", native = true } end }
  end
  for _, name in ipairs({
    "tasks.harmonywebservices.apihandler.resource",
    "tasks.setup.apihandler.sync",
    "tasks.harmonywebservices.core.session",
    "tasks.harmonyengine.apihandler.harmonyengine",
  }) do
    package.preload[name] = function() return anything() end
  end

  local chunk = assert(loadfile(repoRoot .. "/payload/scripts/netservicestarter.lua"))
  chunk()
  return env
end

local function sus(env, skin, opts)
  opts = opts or {}
  local source = opts.source
  if not opts.explicitSource then source = 3 end
  local _, reply = env.engine.processMessage({
    id = opts.id or "sus-1",
    transport = opts.transport or "ltcp",
    source = source,
    cmd = "proxy.resource?get",
    params = {
      uri = "sus://product/" .. skin .. "/unit/U" .. skin .. "/image/latest/SysBuild=4.15.330",
      clientId = opts.clientId or "hal-ltcp-1",
    },
  })
  return reply
end

local function corrections(env)
  local n, line = 0, nil
  for _, entry in ipairs(env.logs) do
    if entry:find("skin corrected", 1, true) then n = n + 1; line = entry end
  end
  return n, line
end

-- 1. Two correctly paired screen remotes (Touch 99, 950 112), 950 checks:
--    no write, no log, both unchanged.
local two950 = loadEnv({ rfDevices = {
  { EquadID = "16417", DeviceIndex = "2", RFID = "222", SkinId = "99" },
  { EquadID = "16417", DeviceIndex = "3", RFID = "333", SkinId = "112" },
} })
local two950Reply = sus(two950, "112")
check("two paired {99,112}, 950 checks: no write, no log, unchanged",
  two950Reply.code == "200" and two950Reply.data.code == "304" and
  #two950.skinWrites == 0 and corrections(two950) == 0 and
  two950.rfDevices[1].SkinId == "99" and two950.rfDevices[2].SkinId == "112",
  "writes=" .. encode(two950.skinWrites) .. " skins=" .. two950.rfDevices[1].SkinId .. "," .. two950.rfDevices[2].SkinId)

-- 2. Reversed slot order (950 112, Touch 99), 950 checks:
--    no write, no log, both unchanged.
local twoRev = loadEnv({ rfDevices = {
  { EquadID = "16417", DeviceIndex = "2", RFID = "333", SkinId = "112" },
  { EquadID = "16417", DeviceIndex = "3", RFID = "222", SkinId = "99" },
} })
sus(twoRev, "112")
check("two paired reversed {112,99}, 950 checks: no write, no log, unchanged",
  #twoRev.skinWrites == 0 and corrections(twoRev) == 0 and
  twoRev.rfDevices[1].SkinId == "112" and twoRev.rfDevices[2].SkinId == "99",
  "writes=" .. encode(twoRev.skinWrites) .. " skins=" .. twoRev.rfDevices[1].SkinId .. "," .. twoRev.rfDevices[2].SkinId)

-- 3. Two correctly paired screen remotes (Touch 99, 950 112), Touch checks:
--    no write, no log, both unchanged.
local twoTouch = loadEnv({ rfDevices = {
  { EquadID = "16417", DeviceIndex = "2", RFID = "222", SkinId = "99" },
  { EquadID = "16417", DeviceIndex = "3", RFID = "333", SkinId = "112" },
} })
sus(twoTouch, "99")
check("two paired {99,112}, Touch checks: no write, no log, unchanged",
  #twoTouch.skinWrites == 0 and corrections(twoTouch) == 0 and
  twoTouch.rfDevices[1].SkinId == "99" and twoTouch.rfDevices[2].SkinId == "112",
  "writes=" .. encode(twoTouch.skinWrites) .. " skins=" .. twoTouch.rfDevices[1].SkinId .. "," .. twoTouch.rfDevices[2].SkinId)

-- 4. Sequential alternating checks (112, 112, 99, 99) across distinct
--    connections: never locks both records to one skin.
local twoSeq = loadEnv({ rfDevices = {
  { EquadID = "16417", DeviceIndex = "2", RFID = "222", SkinId = "99" },
  { EquadID = "16417", DeviceIndex = "3", RFID = "333", SkinId = "112" },
} })
for i, skin in ipairs({ "112", "112", "99", "99" }) do
  sus(twoSeq, skin, { clientId = "hal-ltcp-" .. i })
end
check("two paired sequential 112,112,99,99: no writes, records stay {99,112}",
  #twoSeq.skinWrites == 0 and corrections(twoSeq) == 0 and
  twoSeq.rfDevices[1].SkinId == "99" and twoSeq.rfDevices[2].SkinId == "112",
  "writes=" .. encode(twoSeq.skinWrites) .. " skins=" .. twoSeq.rfDevices[1].SkinId .. "," .. twoSeq.rfDevices[2].SkinId)

-- 5. Matching plus empty (both slot orders), fresh 111: no write, no log.
local matchEmpty = loadEnv({ rfDevices = {
  { EquadID = "16417", DeviceIndex = "1", RFID = "111", SkinId = "111" },
  { EquadID = "16417", DeviceIndex = "2", RFID = "222", SkinId = "" },
} })
sus(matchEmpty, "111")
check("matching plus empty {111,''}: no write, no log, unchanged",
  #matchEmpty.skinWrites == 0 and corrections(matchEmpty) == 0 and
  matchEmpty.rfDevices[1].SkinId == "111" and matchEmpty.rfDevices[2].SkinId == "",
  encode(matchEmpty.skinWrites))

local emptyMatch = loadEnv({ rfDevices = {
  { EquadID = "16417", DeviceIndex = "1", RFID = "222", SkinId = "" },
  { EquadID = "16417", DeviceIndex = "2", RFID = "111", SkinId = "111" },
} })
sus(emptyMatch, "111")
check("empty plus matching {'',111}: no write, no log, unchanged",
  #emptyMatch.skinWrites == 0 and corrections(emptyMatch) == 0 and
  emptyMatch.rfDevices[1].SkinId == "" and emptyMatch.rfDevices[2].SkinId == "111",
  encode(emptyMatch.skinWrites))

-- 6. Same model twice ({111,111} with fresh 111 and fresh 112) and {'',''}
--    with fresh 111: no write, no log.
local dup111Match = loadEnv({ rfDevices = {
  { EquadID = "16417", DeviceIndex = "1", RFID = "111", SkinId = "111" },
  { EquadID = "16417", DeviceIndex = "2", RFID = "222", SkinId = "111" },
} })
sus(dup111Match, "111")
check("same model twice {111,111}, fresh 111: no write, no log",
  #dup111Match.skinWrites == 0 and corrections(dup111Match) == 0, encode(dup111Match.skinWrites))

local dup111Other = loadEnv({ rfDevices = {
  { EquadID = "16417", DeviceIndex = "1", RFID = "111", SkinId = "111" },
  { EquadID = "16417", DeviceIndex = "2", RFID = "222", SkinId = "111" },
} })
sus(dup111Other, "112")
check("same model twice {111,111}, fresh 112: no write, no log",
  #dup111Other.skinWrites == 0 and corrections(dup111Other) == 0, encode(dup111Other.skinWrites))

local dupEmpty = loadEnv({ rfDevices = {
  { EquadID = "16417", DeviceIndex = "1", RFID = "111", SkinId = "" },
  { EquadID = "16417", DeviceIndex = "2", RFID = "222", SkinId = "" },
} })
sus(dupEmpty, "111")
check("two empty {'',''}, fresh 111: no write, no log",
  #dupEmpty.skinWrites == 0 and corrections(dupEmpty) == 0, encode(dupEmpty.skinWrites))

-- 7. Single screen remote missing (nil), empty (""), and "Juniper"
--    placeholder gain 111 with one write and one log line; home-button gate
--    then sees 111 and sus reply stays bare 304.
local missing = loadEnv({ rfDevices = {
  { EquadID = "16417", DeviceIndex = "1", RFID = "111", SkinId = nil },
} })
local missingReply = sus(missing, "111")
local mn, mLine = corrections(missing)
check("single missing skin: gains 111 with one write, one log, bare 304",
  missingReply.code == "200" and missingReply.data.code == "304" and
  #missing.skinWrites == 1 and missing.skinWrites[1].RFID == 111 and missing.skinWrites[1].skinid == "111" and
  missing.rfDevices[1].SkinId == "111" and mn == 1 and
  mLine:find("slot 1", 1, true) ~= nil and mLine:find('""', 1, true) ~= nil and mLine:find('"111"', 1, true) ~= nil,
  tostring(mLine))

local empty = loadEnv({ rfDevices = {
  { EquadID = "16417", DeviceIndex = "2", RFID = "222", SkinId = "" },
} })
local emptyReply = sus(empty, "111")
local en, eLine = corrections(empty)
check("single empty skin: gains 111 with one write, one log, bare 304, home-button gate passes",
  emptyReply.code == "200" and emptyReply.data.code == "304" and
  #empty.skinWrites == 1 and empty.skinWrites[1].RFID == 222 and empty.skinWrites[1].skinid == "111" and
  empty.rfDevices[1].SkinId == "111" and en == 1 and
  eLine:find("slot 2", 1, true) ~= nil and eLine:find('""', 1, true) ~= nil and eLine:find('"111"', 1, true) ~= nil,
  tostring(eLine))

local juniper = loadEnv({ rfDevices = {
  { EquadID = "16417", DeviceIndex = "2", RFID = "222", SkinId = "Juniper" },
} })
sus(juniper, "111")
local jn, jLine = corrections(juniper)
check("single Juniper placeholder: gains 111 with one write, one log",
  #juniper.skinWrites == 1 and juniper.skinWrites[1].RFID == 222 and juniper.skinWrites[1].skinid == "111" and
  juniper.rfDevices[1].SkinId == "111" and jn == 1 and
  jLine:find("slot 2", 1, true) ~= nil and jLine:find('"Juniper"', 1, true) ~= nil and jLine:find('"111"', 1, true) ~= nil,
  tostring(jLine))

-- 8. Single matching skin: no write, no log, and repeated checks stay bounded
--    to one rf.info read per connection.
local correct = loadEnv({ rfDevices = {
  { EquadID = "16417", DeviceIndex = "2", RFID = "222", SkinId = "111" },
} })
local correctReply = sus(correct, "111")
sus(correct, "111")
sus(correct, "111")
check("single matching skin x3: sus reply unchanged, 1 rf.info, no write, no log",
  correctReply.data.code == "304" and correct.rfInfoCalls == 1 and
  #correct.skinWrites == 0 and corrections(correct) == 0,
  "rfInfo=" .. correct.rfInfoCalls .. " writes=" .. #correct.skinWrites .. " logs=" .. corrections(correct))

-- 9. Single disagreeing skin: corrected with one write and one log line.
local disagree = loadEnv({ rfDevices = {
  { EquadID = "16417", DeviceIndex = "3", RFID = "333", SkinId = "112" },
} })
sus(disagree, "111")
local dn, dLine = corrections(disagree)
check("single disagreeing skin: corrected 112 -> 111 with one log line",
  #disagree.skinWrites == 1 and disagree.skinWrites[1].RFID == 333 and disagree.skinWrites[1].skinid == "111" and
  disagree.rfDevices[1].SkinId == "111" and dn == 1 and
  dLine:find("slot 3", 1, true) ~= nil and dLine:find('"112"', 1, true) ~= nil and dLine:find('"111"', 1, true) ~= nil,
  tostring(dLine))

-- 10. Repeated contacts on the same clientId: at most once per connection
--     regardless of outcome.
local repOk = loadEnv({ rfDevices = {
  { EquadID = "16417", DeviceIndex = "2", RFID = "222", SkinId = "" },
} })
sus(repOk, "111"); sus(repOk, "111"); sus(repOk, "111")
check("repeated single empty (persisted) x3: 1 rf.info, 1 write, 1 log",
  repOk.rfInfoCalls == 1 and #repOk.skinWrites == 1 and corrections(repOk) == 1,
  "rfInfo=" .. repOk.rfInfoCalls .. " writes=" .. #repOk.skinWrites .. " logs=" .. corrections(repOk))

local repFail = loadEnv({ skinWriteCode = 500, rfDevices = {
  { EquadID = "16417", DeviceIndex = "2", RFID = "222", SkinId = "" },
} })
sus(repFail, "111"); sus(repFail, "111"); sus(repFail, "111")
check("repeated write returns 500 x3: 1 rf.info, 1 write attempt, 0 logs",
  repFail.rfInfoCalls == 1 and #repFail.skinWrites == 1 and corrections(repFail) == 0,
  "rfInfo=" .. repFail.rfInfoCalls .. " writes=" .. #repFail.skinWrites .. " logs=" .. corrections(repFail))
sus(repFail, "111", { clientId = "hal-ltcp-2" })
check("new connection after failed write: retries once",
  repFail.rfInfoCalls == 2 and #repFail.skinWrites == 2 and corrections(repFail) == 0,
  "rfInfo=" .. repFail.rfInfoCalls .. " writes=" .. #repFail.skinWrites)

local repNoPersist = loadEnv({ skinPersist = false, rfDevices = {
  { EquadID = "16417", DeviceIndex = "2", RFID = "222", SkinId = "" },
} })
sus(repNoPersist, "111"); sus(repNoPersist, "111"); sus(repNoPersist, "111")
check("repeated write 200 non-persisting x3: 1 rf.info, 1 write attempt, 1 log",
  repNoPersist.rfInfoCalls == 1 and #repNoPersist.skinWrites == 1 and corrections(repNoPersist) == 1,
  "rfInfo=" .. repNoPersist.rfInfoCalls .. " writes=" .. #repNoPersist.skinWrites .. " logs=" .. corrections(repNoPersist))

local repAlt = loadEnv({ rfDevices = {
  { EquadID = "16417", DeviceIndex = "2", RFID = "222", SkinId = "111" },
} })
sus(repAlt, "112"); sus(repAlt, "99"); sus(repAlt, "112")
check("repeated alternating 112,99,112 same clientId: 1 rf.info, 1 write, 1 log",
  repAlt.rfInfoCalls == 1 and #repAlt.skinWrites == 1 and repAlt.skinWrites[1].skinid == "112" and
  corrections(repAlt) == 1 and repAlt.rfDevices[1].SkinId == "112",
  "rfInfo=" .. repAlt.rfInfoCalls .. " writes=" .. encode(repAlt.skinWrites))

-- 11. Non-RF transports, ltcp with source ~= 3, direct handler call, and cloud
--     blocker off: 0 rf.info, 0 writes, 0 logs.
for _, case in ipairs({
  { name = "websocket", opts = { transport = "websocket", explicitSource = true, source = 3 } },
  { name = "hbus_http", opts = { transport = "hbus_http", explicitSource = true, source = 3 } },
  { name = "xmpp", opts = { transport = "xmpp", explicitSource = true, source = 3 } },
  { name = "hal_http", opts = { transport = "hal_http", explicitSource = true, source = 3 } },
  { name = "ltcp source=nil", opts = { transport = "ltcp", explicitSource = true, source = nil } },
  { name = "ltcp source=1", opts = { transport = "ltcp", explicitSource = true, source = 1 } },
  { name = "ltcp source=2", opts = { transport = "ltcp", explicitSource = true, source = 2 } },
  { name = "ltcp source=4", opts = { transport = "ltcp", explicitSource = true, source = 4 } },
  { name = "ltcp source='3'", opts = { transport = "ltcp", explicitSource = true, source = "3" } },
  { name = "cloud blocker off", opts = { blocker = "0", transport = "ltcp" } },
}) do
  local env = loadEnv({
    blocker = case.opts.blocker,
    rfDevices = { { EquadID = "16417", DeviceIndex = "2", RFID = "222", SkinId = "" } },
  })
  sus(env, "111", case.opts)
  check("non-RF/gated caller (" .. case.name .. "): no rf.info, no write, no log",
    env.rfInfoCalls == 0 and #env.skinWrites == 0 and corrections(env) == 0,
    "rfInfo=" .. env.rfInfoCalls .. " writes=" .. #env.skinWrites .. " logs=" .. corrections(env))
end

local direct = loadEnv({ rfDevices = {
  { EquadID = "16417", DeviceIndex = "2", RFID = "222", SkinId = "" },
} })
direct.handlers["proxy.resource?get"]("proxy.resource?get", nil, {
  uri = "sus://product/111/unit/U111/image/latest/SysBuild=4.15.330",
  clientId = "direct-1",
})
check("direct handler call bypassing engine.processMessage: no rf.info, no write, no log",
  direct.rfInfoCalls == 0 and #direct.skinWrites == 0 and corrections(direct) == 0,
  "rfInfo=" .. direct.rfInfoCalls .. " writes=" .. #direct.skinWrites .. " logs=" .. corrections(direct))

-- 12. Unknown fresh skin, non-screen remote, and radio down: 0 writes, sus
--     reply unchanged.
local unknown = loadEnv({ rfDevices = {
  { EquadID = "16417", DeviceIndex = "1", RFID = "111", SkinId = "" },
} })
local unknownReply = sus(unknown, "5")
check("unknown fresh skin: no rf.info, no write, bare 304",
  unknownReply.code == "200" and unknownReply.data.code == "304" and
  unknown.rfInfoCalls == 0 and #unknown.skinWrites == 0,
  "rfInfo=" .. unknown.rfInfoCalls .. " writes=" .. #unknown.skinWrites)

local companion = loadEnv({ rfDevices = {
  { EquadID = "16422", DeviceIndex = "1", RFID = "111", SkinId = "" },
} })
local compReply = sus(companion, "111")
check("no screen remote paired: no write, bare 304",
  compReply.code == "200" and compReply.data.code == "304" and #companion.skinWrites == 0,
  encode(companion.skinWrites))

local down = loadEnv({ halDown = true, rfDevices = {
  { EquadID = "16417", DeviceIndex = "1", RFID = "111", SkinId = "" },
} })
local downReply = sus(down, "111")
check("radio down: sus reply unchanged, no write",
  downReply.code == "200" and downReply.data.code == "304" and #down.skinWrites == 0,
  encode(downReply))

print(string.format("%d checks, %d failures", count, failures))
os.exit(failures == 0 and 0 or 1)
