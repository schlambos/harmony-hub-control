-- LuaJIT tests for automatic paired-remote activity map repair in
-- payload/activity/codexactivity.lua (issues #250, #86).
--
-- Covers:
-- 1. Boot repair on an Elite-only hub missing 16417Activity<id>.
-- 2. Installer flag (/data/codex/repair_remote_maps) trigger + removal.
-- 3. Explicit RepairRemoteActivityMaps request op (dryRun + apply).
-- 4. Deferred retry when HAL rf.info is temporarily unavailable at early boot.
-- 5. Backup creation + pruning older timestamped backups past 5.
-- 6. Rollback on MapList save failure or engine reload rejection.
-- 7. Refusal when cloud blocker is off or /etc/melodious-off is present.
-- 8. No-op idempotency on healthy hubs.
--
-- Run from the repo root:
--   luajit tools/touch-validator/codexactivity-remote-map-repair-test.lua

local scriptDir = debug.getinfo(1, "S").source:match("^@(.*/)") or "./"
local repoRoot = scriptDir .. "../.."

local NULL = setmetatable({}, { __tostring = function() return "null" end })

local function encodeJson(value)
  if value == NULL or value == nil then return "null" end
  local kind = type(value)
  if kind == "boolean" then return tostring(value) end
  if kind == "number" then
    if value == math.floor(value) then return string.format("%.0f", value) end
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
      pos = pos + 4 return true
    elseif text:sub(pos, pos + 4) == "false" then
      pos = pos + 5 return false
    elseif text:sub(pos, pos + 3) == "null" then
      pos = pos + 4 return NULL
    else
      local num = text:match("^%-?%d+%.?%d*[eE]?[%+%-]?%d*", pos)
      assert(num and #num > 0, "bad json at " .. pos)
      pos = pos + #num
      return tonumber(num)
    end
  end
  return parseValue()
end

local passed = 0
local function check(cond, name)
  assert(cond, "FAIL: " .. name)
  passed = passed + 1
end

local realIoOpen = io.open
local realOsRemove = os.remove
local realOsRename = os.rename
local pluginSrc = assert(realIoOpen(repoRoot .. "/payload/activity/codexactivity.lua", "r")):read("*a")
local pairFlag = "/var/volatile/codex-repair-paired-device-maps"
local reloadFlag = "/data/codex/reload_resources"

local function screenRemote(skin)
  return { EquadID = "16417", DeviceIndex = "1", RFID = "111", SkinId = tostring(skin) }
end

local function freshResources()
  return {
    ActivityList = '{"Activities":[]}',
    MapList = '{"ButtonMaps":[]}',
    FunctionList = '{"FunctionMaps":[]}',
    DeviceList = '{"DevicesWithFeatures":[]}',
    ProtocolList = '{"Protocols":[]}',
  }
end

local function addReceiver()
  return encodeJson({ DevicesWithFeatures = {
    { Device = { ["Id-"] = 10, Name = "Receiver", ParentDeviceModel = "" }, Commands = {
      { Name = "Vol_Up", FunctionId = NULL },
      { Name = "Dvr", FunctionId = 14 },
      { Name = "InputHDMI1", FunctionId = 23 },
    } },
  } })
end

local function brokenResources()
  return {
    ActivityList = encodeJson({
      Activities = {
        { ["Id-"] = 101, Name = "Watch TV", ActivityOrder = 0, Roles = { { ["DeviceId-"] = 10, __type = "VolumeActivityRole" } } },
        { ["Id-"] = 102, Name = "Listen to CD", ActivityOrder = 1, Roles = { { ["DeviceId-"] = 10, __type = "VolumeActivityRole" } } },
      }
    }),
    MapList = encodeJson({
      ButtonMaps = {
        {
          ["ButtonMapId-"] = 5301,
          ["ActivityId-"] = 101,
          ["RemoteId-"] = 8001,
          ["SurfaceId-"] = 7001,
          ["ButtonMapSurfaceId-"] = 7001,
          __type = "ActivityButtonMap",
          ButtonMapIdentifier = "16417Activity101",
          DateModified = NULL,
          Sequences = {},
          Buttons = {
            {
              __type = "HardRemoteButton", FunctionGroupType = 0, ButtonId = 2001, ButtonState = 1,
              ButtonKey = "VolumeUp",
              ButtonAction = { __type = "ButtonCommandAction", ["DeviceId-"] = 10, CommandName = "VolumeUp", ["FunctionId-"] = 0, Order = 0, EventType = 1, Id = 0 },
              ButtonLongPressAction = NULL, ButtonDoublePressAction = NULL,
            }
          }
        },
        {
          ["ButtonMapId-"] = 52944090,
          ["ActivityId-"] = 102,
          ["RemoteId-"] = 8001,
          ["SurfaceId-"] = 7001,
          ["ButtonMapSurfaceId-"] = 7001,
          __type = "ActivityButtonMap",
          ButtonMapIdentifier = "16414Activity102",
          DateModified = NULL,
          Sequences = {},
          Buttons = {
            {
              __type = "HardRemoteButton", FunctionGroupType = 0, ButtonId = 1878029714, ButtonState = 1,
              ButtonKey = "Dvr",
              ButtonAction = { __type = "ButtonCommandAction", ["DeviceId-"] = 10, CommandName = "Dvr", ["FunctionId-"] = 0, Order = 0, EventType = 1, Id = 0 },
              ButtonLongPressAction = NULL, ButtonDoublePressAction = NULL,
            },
            {
              __type = "HardRemoteButton", FunctionGroupType = 2, ButtonId = 1878029715, ButtonState = 1,
              ButtonKey = "Number1",
              ButtonAction = { __type = "ButtonCommandAction", ["DeviceId-"] = 10, CommandName = "1", ["FunctionId-"] = 0, Order = 0, EventType = 1, Id = 0 },
              ButtonLongPressAction = NULL, ButtonDoublePressAction = NULL,
            },
          }
        }
      }
    }),
    FunctionList = encodeJson({
      FunctionMaps = {
        { __type = "ActivityFunctionMap", ["ActivityId-"] = 101, FunctionGroups = {} },
        { __type = "ActivityFunctionMap", ["ActivityId-"] = 102, FunctionGroups = {} },
      }
    }),
    DeviceList = encodeJson({
      DevicesWithFeatures = {
        {
          Device = { ["Id-"] = 10, Name = "Amp" },
          Commands = {
            { Name = "VolumeUp", ["FunctionId-"] = 0 },
            { Name = "Dvr", ["FunctionId-"] = 0 },
            { Name = "1", ["FunctionId-"] = 0 },
          }
        }
      }
    }),
    ProtocolList = '{"Protocols":[]}',
  }
end

local function makeHarness(opts)
  opts = opts or {}
  local res = opts.resources or brokenResources()
  local fs = {
    ["/data/codex/cloud_blocker.conf"] = opts.blocker == false and "0\n" or "1\n",
  }
  if opts.melodiousOff then fs["/etc/melodious-off"] = "1\n" end
  if opts.flag then fs["/data/codex/repair_remote_maps"] = "" end
  for k, v in pairs(res) do
    fs["/data/resources/" .. k .. ".json"] = v
  end
  local dirs = { ["/data"] = true, ["/data/codex"] = true, ["/data/codex/resource-backups"] = true }
  for _, d in ipairs(opts.oldBackups or {}) do
    dirs["/data/codex/resource-backups/" .. d] = true
    fs["/data/codex/resource-backups/" .. d .. "/MapList.json"] = "{}"
  end
  local index = {}
  local idxN = 0
  for k in pairs(res) do
    idxN = idxN + 1
    index[k] = { etag = '"seed-' .. idxN .. '"', hetag = tostring(idxN) }
  end
  local state = {
    fs = fs,
    dirs = dirs,
    index = index,
    saves = {},
    reloads = {},
    broadcasts = 0,
    rfCalls = 0,
    halReadyAtPass = opts.halReadyAtPass or 0,
    failSaveOnce = opts.failSaveOnce or false,
    failReloadOnce = opts.failReloadOnce or false,
    rfDevices = opts.rfDevices or { screenRemote(111) },
    watchdog = 0,
    yields = 0,
    passes = 0,
    limit = opts.limit or 2,
    pendingOp = opts.pendingOp,
    digest = setmetatable({ configVersion = 1, stateVersion = 1 }, {
      __index = { saveStateDigest = function() end }
    }),
  }

  io.open = function(p, m)
    m = m or "r"
    if p:sub(1, 5) == "/data" or p:sub(1, 4) == "/var" or p:sub(1, 6) == "/cache" or p:sub(1, 4) == "/etc" then
      if m:sub(1, 1) == "r" then
        if fs[p] == nil then return nil, "enoent" end
        local body = fs[p]
        return { read = function() return body end, close = function() end }
      elseif m:sub(1, 1) == "w" then
        local buf = {}
        return {
          write = function(_, ...) for i = 1, select("#", ...) do buf[#buf + 1] = tostring(select(i, ...)) end return true end,
          close = function()
            fs[p] = table.concat(buf)
            if opts.onWrite then opts.onWrite(state, p) end
            return true
          end,
        }
      elseif m:sub(1, 1) == "a" then
        local buf = {}
        return {
          write = function(_, ...) for i = 1, select("#", ...) do buf[#buf + 1] = tostring(select(i, ...)) end return true end,
          close = function() fs[p] = (fs[p] or "") .. table.concat(buf) end,
        }
      end
    end
    return realIoOpen(p, m)
  end
  os.remove = function(p) fs[p] = nil return true end
  os.rename = function(a, b) fs[b] = fs[a] fs[a] = nil return true end

  package.loaded["codexactivity"] = nil
  package.loaded["lfs"] = nil
  package.loaded["system"] = nil
  package.loaded["json"] = nil
  package.loaded["log"] = nil
  package.loaded["tasks.hal.core.hbus"] = nil
  package.loaded["tasks.harmonywebservices.core.resourcemanager"] = nil
  package.loaded["tasks.harmonywebservices.core.statedigest"] = nil
  package.loaded["tasks.connectserver.core.utils"] = nil

  package.preload["lfs"] = function()
    return {
      mkdir = function(d)
        if dirs[d] or opts.failBackup and d:match("/%d+_%d+$") then return nil end
        dirs[d] = true
        return true
      end,
      rmdir = function(d) dirs[d] = nil return true end,
      dir = function(d)
        local items, seen = {}, {}
        local prefix = d .. "/"
        for k in pairs(dirs) do
          if k:sub(1, #prefix) == prefix then
            local rest = k:sub(#prefix + 1):match("^([^/]+)")
            if rest and not seen[rest] then seen[rest] = true items[#items + 1] = rest end
          end
        end
        for k in pairs(fs) do
          if k:sub(1, #prefix) == prefix then
            local rest = k:sub(#prefix + 1):match("^([^/]+)")
            if rest and not seen[rest] then seen[rest] = true items[#items + 1] = rest end
          end
        end
        local i = 0
        return function() i = i + 1 return items[i] end
      end,
    }
  end

  local workerFn, pluginObj
  local uuidN = 0
  package.preload["system"] = function()
    return {
      uuid = function() uuidN = uuidN + 1 return string.format("00000000-0000-4000-8000-%012d", uuidN) end,
      jiffies = function() return { tomillis = function() return 1000 end } end,
      tiggleWatchDog = function() state.watchdog = state.watchdog + 1 end,
      yield = function() state.yields = state.yields + 1 end,
      blockingSleep = function() end,
      sleep = function()
        state.passes = state.passes + 1
        if opts.onPass then opts.onPass(state) end
        if state.pendingOp and state.passes == 1 then
          fs["/var/volatile/codex-activity-request.json"] = encodeJson(state.pendingOp)
          state.pendingOp = nil
        end
        if state.passes >= state.limit and pluginObj then pluginObj:exit() end
      end,
      addTask = function(name, fn)
        if name == "codexactivity" then workerFn = fn else fn() end
        return {}
      end,
      taskStatus = function() return "dead" end,
      isMessageRegistered = function(name)
        if name == "hal_transaction" then return state.passes >= state.halReadyAtPass end
        return name == "config_new" or name == "process_activity"
      end,
      sendMessage = function(name, args)
        if name == "config_new" then
          local label = type(args) == "table" and table.concat(args, ",") or tostring(args)
          state.reloads[#state.reloads + 1] = label
          if state.failReloadOnce then
            state.failReloadOnce = false
            return false
          end
        end
        return true
      end,
    }
  end
  package.preload["json"] = function() return { null = NULL, decode = decodeJson, encode = encodeJson } end
  package.preload["log"] = function()
    local noop = function() end
    return { logger = function() return { notice = noop, warning = noop, error = noop, debug = noop } end }
  end
  package.preload["tasks.hal.core.hbus"] = function()
    return {
      instance = function()
        return {
          command = function(_, cmd)
            if cmd == "rf.info" then
              state.rfCalls = state.rfCalls + 1
              return { code = 200, data = { Devices = state.rfDevices } }
            end
          end
        }
      end
    }
  end
  package.preload["tasks.harmonywebservices.core.resourcemanager"] = function()
    return {
      isAnySyncInProgress = function() return false end,
      getResource = function(name)
        local entry = index[name]
        if not entry then return nil, "missing" end
        local raw = fs["/data/resources/" .. name .. ".json"]
        if not raw then return nil, "enoent" end
        return "200", entry.etag, decodeJson(raw)
      end,
      getHubEtag = function(name) return index[name] and index[name].hetag end,
      updateIndexInfo = function(name, params)
        for key, value in pairs(params) do index[name][key] = value end
      end,
      saveResource = function(_, etag, value, name, _, hetag)
        if state.failSaveOnce then
          state.failSaveOnce = false
          return nil, "disk full"
        end
        state.saves[#state.saves + 1] = name
        fs["/data/resources/" .. name .. ".json"] = type(value) == "string" and value or encodeJson(value)
        index[name] = { etag = etag, hetag = hetag }
        return true
      end,
    }
  end
  package.preload["tasks.harmonywebservices.core.statedigest"] = function()
    return { instance = function() return state.digest end }
  end
  package.preload["tasks.connectserver.core.utils"] = function()
    return {
      broadcastEvent = function() state.broadcasts = state.broadcasts + 1 end,
      createResponse = function() return {} end,
    }
  end

  assert(loadstring(pluginSrc))("codexactivity")
  pluginObj = _G.codexactivity:instance()
  pluginObj:discover()
  if workerFn then assert(coroutine.resume(coroutine.create(workerFn))) end
  return state
end

-- 1. Deferred retry when HAL isn't ready on early boot passes.
do
  local s = makeHarness({ halReadyAtPass = 2, limit = 30 })
  local maps = decodeJson(s.fs["/data/resources/MapList.json"]).ButtonMaps
  local found
  for _, m in ipairs(maps) do
    if m.ButtonMapIdentifier == "16417Activity102" then found = m end
  end
  check(found ~= nil, "deferred boot retry creates 16417Activity102 once HAL comes up")
  check(#s.saves == 1, "only saves once after HAL comes up")
  check(found.Buttons[1].ButtonKey == "DVR" and #found.Buttons == 1, "Dvr -> DVR and Number1 dropped")
end

-- 2. Backup pruning past 5 timestamped backups (leaving settings_* untouched).
do
  local s = makeHarness({
    oldBackups = {
      "20260101_000001", "20260101_000002", "20260101_000003",
      "20260101_000004", "20260101_000005", "settings_20260101_000001",
    }
  })
  check(s.dirs["/data/codex/resource-backups/20260101_000001"] == nil, "oldest resource backup pruned")
  check(s.dirs["/data/codex/resource-backups/20260101_000002"] ~= nil, "4 newer old backups kept")
  check(s.dirs["/data/codex/resource-backups/settings_20260101_000001"] ~= nil, "settings backup never pruned")
end

-- 3. Explicit RepairRemoteActivityMaps op (dryRun does not write; apply writes).
do
  local s = makeHarness({
    halReadyAtPass = 99, -- skip auto boot check so only explicit op runs
    limit = 2,
    pendingOp = { id = "dry-1", op = "RepairRemoteActivityMaps", remotes = { "16417" }, dryRun = true },
  })
  local resp = decodeJson(s.fs["/var/volatile/codex-activity-response.json"])
  check(resp.ok == true and resp.dryRun == true and resp.repaired == 2, "dryRun reports activity and device maps")
  check(resp.created[1] == "16417Activity102", "dryRun names 16417Activity102")
  check(resp.created[2] == "16417Device10", "dryRun names 16417Device10")
  check(#s.saves == 0, "dryRun writes nothing")
end

-- 4. Rollback on save failure leaves original MapList intact.
do
  local before = brokenResources().MapList
  local s = makeHarness({ failSaveOnce = true })
  check(s.fs["/data/resources/MapList.json"] == before, "save failure rolls back to original MapList")
  check(s.broadcasts == 0, "save failure does not broadcast new revision")
end

-- 5. Rollback on engine reload failure restores original MapList.
do
  local before = brokenResources().MapList
  local s = makeHarness({ failReloadOnce = true })
  local after = decodeJson(s.fs["/data/resources/MapList.json"])
  check(#after.ButtonMaps == #decodeJson(before).ButtonMaps, "reload failure restores original map count")
  check(s.broadcasts == 0, "reload failure does not publish new revision")
end

-- 6. Cloud blocker off / melodious-off refuses to write anything.
do
  local before = brokenResources().MapList
  local s1 = makeHarness({ blocker = false, flag = true })
  check(#s1.saves == 0 and s1.fs["/data/resources/MapList.json"] == before, "cloud blocker off skips repair")
  local s2 = makeHarness({ melodiousOff = true, flag = true })
  check(#s2.saves == 0 and s2.fs["/data/resources/MapList.json"] == before, "melodious-off skips repair")
end

-- 7. A sequence press on a Smart Control hard key (#369) is mirrored into a
-- created Touch map with its sequence, instead of being dropped.
do
  local res = brokenResources()
  local maps = decodeJson(res.MapList).ButtonMaps
  for _, m in ipairs(maps) do
    if m.ButtonMapIdentifier == "16414Activity102" then
      m.Sequences = {
        {
          SequenceId = 501, Name = "TurnOnAmp",
          Actions = {
            { __type = "ButtonCommandAction", ["DeviceId-"] = 10, CommandName = "VolumeUp", ["FunctionId-"] = 0, Order = 1, EventType = 0, Id = 0 },
          },
        },
      }
      m.Buttons[#m.Buttons + 1] = {
        __type = "HardRemoteButton", FunctionGroupType = 0, ButtonId = 1878029716, ButtonState = 1,
        ButtonKey = "Green",
        ButtonAction = { __type = "ButtonSequenceAction", SequenceId = 501, Order = 0, EventType = 1, Id = 0 },
        ButtonLongPressAction = NULL, ButtonDoublePressAction = NULL,
      }
    end
  end
  res.MapList = encodeJson({ ButtonMaps = maps })
  local s = makeHarness({ resources = res })
  local found
  for _, m in ipairs(decodeJson(s.fs["/data/resources/MapList.json"]).ButtonMaps) do
    if m.ButtonMapIdentifier == "16417Activity102" then found = m end
  end
  local green
  if found then
    for _, b in ipairs(found.Buttons) do if b.ButtonKey == "Green" then green = b end end
  end
  check(green ~= nil and green.ButtonAction.__type == "ButtonSequenceAction" and green.ButtonAction.SequenceId == 501,
    "created Touch map carries the Smart Control sequence press")
  local seqFound = false
  if found and found.Sequences then
    for _, seq in ipairs(found.Sequences) do
      if seq.SequenceId == 501 and seq.Name == "TurnOnAmp" then seqFound = true end
    end
  end
  check(seqFound, "created Touch map carries the sequence itself")
end

local function deviceMap(state)
  for _, map in ipairs(decodeJson(state.fs["/data/resources/MapList.json"]).ButtonMaps) do
    if map.ButtonMapIdentifier == "16417Device10" then return map end
  end
end

local stockCases = {}
local function recordStockCase(state, label)
  stockCases[#stockCases + 1] = {
    label = label,
    maps = state.fs["/data/resources/MapList.json"],
    devices = state.fs["/data/resources/DeviceList.json"],
  }
end

local function buttonFor(map, key)
  for _, button in ipairs(map.Buttons) do
    if button.ButtonKey == key or button.TextOnRemote == key then return button end
  end
end

-- Real map shape; every skin sends the same EquadID. No Logitech surface or
-- activity is available on a fresh hub, and the remote starts with no maps.
for _, skin in ipairs({100, 102, 105, 108, 99, 111, 112}) do
  local res = freshResources()
  res.DeviceList = addReceiver()
  local s = makeHarness({ resources = res, rfDevices = {screenRemote(skin)}, flag = skin == 102 })
  local map = deviceMap(s)
  check(map and map["DeviceId-"] == 10 and map.__type == "DeviceButtonMap", "boot repairs skin " .. skin)
  local soft, dvr, vol = unpack(map.Buttons)
  check(soft.TextOnRemote == "InputHDMI1" and soft.MenuItem.MenuName == "Device.10" and
    soft.MenuItem.IndexInMenu == 0 and soft.ButtonAction["FunctionId-"] == 23, "real soft button shape")
  check(dvr.ButtonKey == "DVR" and vol.ButtonKey == "VolumeUp" and
    vol.ButtonAction.CommandName == "Vol_Up", "hard keys match exact command aliases")
  check(#s.saves == 1 and s.reloads[1] == "MapList" and s.broadcasts == 1 and s.yields > 0 and
    s.watchdog > 0 and not s.fs["/data/codex/repair_remote_maps"], "one backed-up reload, revision and watchdog")
  local backedUp = false
  for path, text in pairs(s.fs) do
    if path:match("^/data/codex/resource%-backups/[^/]+/MapList%.json$") and text == res.MapList then
      backedUp = true
    end
  end
  check(backedUp, "backed up original MapList bytes")
  recordStockCase(s, "boot, skin " .. skin)
end

do
  local res = freshResources()
  res.DeviceList = addReceiver()
  local s = makeHarness({ resources = res, rfDevices = {}, onPass = function(state)
    if state.passes == 1 then
      check(not deviceMap(state) and #state.saves == 0, "no maps before pairing")
      state.rfDevices = {screenRemote(105), { EquadID = "16417", DeviceIndex = "2", RFID = "222", SkinId = "111" }}
      state.fs[pairFlag] = ""
    end
  end })
  check(deviceMap(s) and #s.saves == 1 and #decodeJson(s.fs["/data/resources/MapList.json"]).ButtonMaps == 1,
    "pairing creates one shared map for both screen remotes")
  recordStockCase(s, "pairing")
end

do
  local s = makeHarness({ resources = freshResources(), rfDevices = {screenRemote(102)}, limit = 5, onPass = function(state)
    if state.passes == 1 then
      -- DeviceList is written by codex_webui, without an index change.
      state.initialDeviceEtag = state.index.DeviceList.etag
      state.fs["/data/resources/DeviceList.json"] = '{"DevicesWithFeatures":[{"Device":{"Id-":10,"Name":"Receiver"},"Commands":[]}]}'
      state.fs[reloadFlag] = "DeviceList\nFunctionList\nProtocolList\nRefreshDeviceMaps\n"
    elseif state.passes == 2 then
      check(deviceMap(state) and #deviceMap(state).Buttons == 0 and state.broadcasts == 1,
        "creating an empty IR device creates its map before publishing")
      check(state.index.DeviceList.etag ~= state.initialDeviceEtag, "C device write gets a fresh DeviceList etag")
      state.emptyMapId = deviceMap(state)["ButtonMapId-"]
      state.fs["/data/resources/DeviceList.json"] = addReceiver()
      state.fs[reloadFlag] = "DeviceList\nFunctionList\nProtocolList\nRefreshDeviceMaps\n"
    elseif state.passes == 3 then
      check(#deviceMap(state).Buttons == 3 and state.broadcasts == 2 and
        deviceMap(state)["ButtonMapId-"] == state.emptyMapId, "first import fills the same map")
      recordStockCase(state, "create and import")
      local devices = decodeJson(state.fs["/data/resources/DeviceList.json"])
      table.insert(devices.DevicesWithFeatures[1].Commands, { Name = "Play" })
      state.fs["/data/resources/DeviceList.json"] = encodeJson(devices)
      state.fs[reloadFlag] = "DeviceList\nFunctionList\nProtocolList\nRefreshDeviceMaps\n"
    end
  end })
  local map = deviceMap(s)
  check(map and map.Buttons[2].ButtonKey == "Play" and #map.Buttons == 4 and #s.saves == 3 and s.broadcasts == 3,
    "later imports keep the generated device screen up to date")
end

do
  local res = freshResources()
  res.DeviceList = addReceiver()
  local edited = makeHarness({
    resources = res,
    pendingOp = { id = "key-edit", op = "CommitDeviceScreen", deviceId = "10",
      hardKeys = { Menu = { command = "InputHDMI1" }, DVR = { clear = true } } },
  })
  local original = deviceMap(edited)
  local menu = buttonFor(original, "Menu")
  check(menu and menu.ButtonAction.CommandName == "InputHDMI1" and not buttonFor(original, "DVR"),
    "key edits work on an automatically repaired map")

  res.MapList = edited.fs["/data/resources/MapList.json"]
  local gapsOnly = makeHarness({ resources = res, flag = true, onPass = function(state)
    if state.passes == 1 then
      check(#state.saves == 0 and state.fs["/data/resources/MapList.json"] == res.MapList,
        "boot/install gap repair leaves the edited map byte-identical")
      state.fs[pairFlag] = ""
    end
  end, pendingOp = { id = "explicit-repair", op = "RepairRemoteActivityMaps", remotes = { "16417" } } })
  local repair = decodeJson(gapsOnly.fs["/var/volatile/codex-activity-response.json"])
  check(repair.ok and repair.repaired == 0 and #gapsOnly.saves == 0 and
      gapsOnly.fs["/data/resources/MapList.json"] == res.MapList and not gapsOnly.fs[pairFlag],
    "pairing and explicit gap repair on an edited map are no-ops")

  local refreshed = makeHarness({ resources = res, limit = 6, onPass = function(state)
    if state.passes == 1 then
      local devices = decodeJson(state.fs["/data/resources/DeviceList.json"])
      table.insert(devices.DevicesWithFeatures[1].Commands, { Name = "Sleep", FunctionId = 37 })
      state.fs["/data/resources/DeviceList.json"] = encodeJson(devices)
      -- Exact resource names written by C after an IR save.
      state.fs[reloadFlag] = "DeviceList\nFunctionList\nProtocolList\n"
    end
  end })
  local map = deviceMap(refreshed)
  local sleep = buttonFor(map, "Sleep")
  check(#refreshed.saves == 1 and refreshed.reloads[#refreshed.reloads] == "MapList" and
      encodeJson(buttonFor(map, "Menu")) == encodeJson(menu) and not buttonFor(map, "DVR") and
      sleep and sleep.MenuItem.IndexInMenu == 1 and sleep.ButtonAction["FunctionId-"] == 37,
    "C IR-save reload runs refresh repair and keeps both overrides while re-deriving soft buttons")
  recordStockCase(refreshed, "IR refresh with device key overrides")

  res.MapList = refreshed.fs["/data/resources/MapList.json"]
  local missing = makeHarness({ resources = res, onPass = function(state)
    if state.passes == 1 then
      local devices = decodeJson(state.fs["/data/resources/DeviceList.json"])
      local commands = devices.DevicesWithFeatures[1].Commands
      for i, command in ipairs(commands) do
        if command.Name == "InputHDMI1" then table.remove(commands, i); break end
      end
      state.fs["/data/resources/DeviceList.json"] = encodeJson(devices)
      state.fs[reloadFlag] = "DeviceList\nFunctionList\nProtocolList\n"
    end
  end })
  map = deviceMap(missing)
  check(not buttonFor(map, "Menu") and map.MelodiousDeviceKeyOverrides.Menu == "InputHDMI1",
    "refresh leaves a missing command's key blank without discarding the choice")
  res.MapList = missing.fs["/data/resources/MapList.json"]
  local restored = makeHarness({ resources = res, onPass = function(state)
    if state.passes == 1 then state.fs[reloadFlag] = "DeviceList\nFunctionList\nProtocolList\n" end
  end })
  local restoredMenu = buttonFor(deviceMap(restored), "Menu")
  check(restoredMenu and restoredMenu.ButtonAction.CommandName == "InputHDMI1",
    "refresh reapplies the choice when its command returns")
end

do
  local s = makeHarness({ resources = freshResources(), pendingOp = {
    id = "fresh-ha", op = "CommitHaDevices", set = {
      webhook = "http://ha.example.invalid/api/webhook/local", devices = {{
        entity = "light.kitchen", name = "Kitchen", commands = {{name = "BrightnessUp", value = "up"}},
      }},
    },
  } })
  local response = decodeJson(s.fs["/var/volatile/codex-activity-response.json"])
  local map = decodeJson(s.fs["/data/resources/MapList.json"]).ButtonMaps[1]
  check(response.ok and response.screensChanged and map.ButtonMapIdentifier == "16417Device" .. response.devices[1].deviceId,
    "the hub's managed-device writer creates a screen with no cloud template")
  check(map.Buttons[1].TextOnRemote == "BrightnessUp" and map.Buttons[2].ButtonKey == "VolumeUp",
    "a single command can be used on both the screen and the physical key")
end

do
  local s = makeHarness({ resources = freshResources(), onPass = function(state)
    if state.passes == 1 then
      state.fs["/data/resources/DeviceList.json"] = addReceiver()
      state.fs["/data/codex/repair_remote_maps"] = ""
    end
  end })
  check(deviceMap(s) and not s.fs["/data/codex/repair_remote_maps"], "install flag runs repair after boot")
end

do
  local res = freshResources()
  res.DeviceList = addReceiver()
  local old = {
    ["DeviceId-"] = 10, ["ButtonMapId-"] = 123, ButtonMapIdentifier = "16417Device10",
    __type = "DeviceButtonMap", Buttons = {},
  }
  res.MapList = encodeJson({ ButtonMaps = {old} })
  local s = makeHarness({ resources = res, onPass = function(state)
    if state.passes == 1 then state.fs[reloadFlag] = "DeviceList\nRefreshDeviceMaps\n" end
  end })
  check(s.fs["/data/resources/MapList.json"] == res.MapList and #s.saves == 0,
    "new commands leave an existing Logitech map byte-identical")

  old.ButtonMapIdentifier = "Device10"
  res.MapList = encodeJson({ ButtonMaps = {old} })
  s = makeHarness({ resources = res })
  local maps = decodeJson(s.fs["/data/resources/MapList.json"]).ButtonMaps
  check(#maps == 2 and maps[1].ButtonMapIdentifier == "16417Device10" and encodeJson(maps[2]) == encodeJson(old),
    "prefixed map is served before an untouched unprefixed legacy map")
end

do
  local res = freshResources()
  res.DeviceList = addReceiver()
  local s = makeHarness({ resources = res, rfDevices = {{ EquadID = "16422", DeviceIndex = "1" }} })
  check(s.fs["/data/resources/MapList.json"] == res.MapList and #s.saves == 0 and s.broadcasts == 0,
    "screenless-only hub stays byte-identical")
  s = makeHarness({ resources = res, failBackup = true })
  check(s.fs["/data/resources/MapList.json"] == res.MapList and #s.saves == 0,
    "backup failure prevents a repair")
end

do
  local res = freshResources()
  res.DeviceList = addReceiver()
  local replaced = false
  local s = makeHarness({ resources = res, limit = 30, onWrite = function(state, path)
    if not replaced and path:match("/resource%-backups/[^/]+/MapList%.json$") then
      replaced = true
      -- An out-of-process DeviceList writer raced the snapshot.
      state.fs["/data/resources/DeviceList.json"] = addReceiver():gsub('"Vol_Up"', '"VolumeUp"')
    end
  end })
  local map = deviceMap(s)
  check(replaced and #s.saves == 1 and s.broadcasts == 1 and map.Buttons[3].ButtonAction.CommandName == "VolumeUp",
    "a stale scan is retried against the new DeviceList without saving superseded commands")
end

-- Opt-in local proof with the owner's original resource bytes (not shipped).
if os.getenv("HUB1_RESOURCES") then
  local res = {}
  for name in pairs(freshResources()) do
    local f = assert(realIoOpen(os.getenv("HUB1_RESOURCES") .. "/" .. name .. ".json", "rb"))
    res[name] = f:read("*a")
    f:close()
  end
  local s = makeHarness({ resources = res, rfDevices = {
    screenRemote(99), { EquadID = "16414", DeviceIndex = "2" }
  } })
  for name, raw in pairs(res) do
    check(s.fs["/data/resources/" .. name .. ".json"] == raw, "Hub 1 stays byte-identical: " .. name)
  end
  check(#s.saves == 0 and #s.reloads == 0 and s.broadcasts == 0, "Hub 1 is a complete no-op")
end

io.open = realIoOpen
os.remove = realOsRemove
os.rename = realOsRename

-- Optional stock engine harness. Read the owner's decompiled Lua in place;
-- only the hardware dispatch at the end of buttonPress is stubbed.
if os.getenv("HARMONY_STOCK_LUA") then
  package.path = os.getenv("HARMONY_STOCK_LUA") .. "/?.lua;" .. package.path
  _G.json = require("json")
  local function instanceStub() return { instance = function() return {} end } end
  for _, name in ipairs({
    "tasks.harmonyengine.core.bthidmanager", "tasks.harmonyengine.core.kbdhidmanager",
    "tasks.eventqueue.core.actionqueue", "tasks.eventqueue.model.event",
    "tasks.eventqueue.core.haactionqueue", "tasks.automation.core.hamanager",
    "tasks.harmonyengine.apihandler.sleeptimer", "tasks.connectserver.core.engine",
    "tasks.harmonyengine.core.ipmanager", "tasks.harmonyengine.core.irmanager",
    "tasks.harmonywebservices.core.common", "tasks.harmonywebservices.core.preferencemanager",
    "common.preferences",
  }) do
    package.preload[name] = instanceStub
  end
  local account = {currentActivityId = "-1", devices = {}, protocols = {}}
  package.preload["tasks.harmonywebservices.core.session"] = function()
    return { getAccount = function() return account end }
  end
  package.loaded["tasks.harmonywebservices.core.statedigest"] = {
    instance = function() return { isDummyActivitySet = function() return false end } end,
  }
  local reader = require("tasks.harmonyengine.loader.userconfigreader")
  local activity = require("tasks.harmonyengine.apihandler.activity")
  local Device = require("tasks.harmonyengine.model.device")
  local dispatched
  activity.fireCommandsList = function(commands)
    dispatched = commands[1]
    return true, 200, "OK"
  end
  local function press(key)
    dispatched = nil
    activity.buttonPress({
      equadId = "16417", deviceId = "10", buttonName = key, buttonStatus = "press",
      cmd = "control.button?press",
    }, "remote", function() end)
    return dispatched
  end
  local receiver = Device()
  receiver.id = "10"
  account.devices["10"] = receiver
  for _, fixture in ipairs(stockCases) do
    local entry = decodeJson(fixture.devices).DevicesWithFeatures[1]
    for _, command in ipairs(entry.Commands) do
      command.Raw, command.KeyCode, command.ProtocolId, command.TransportType = NULL, "fixture", 1, 1
    end
    receiver.commands = reader.getCommandsAndToggleBytes(entry.Commands, "10")
    account.buttonMaps = reader.getButtonMaps({ButtonMaps = {}})
    check(not press("VolumeUp"), "stock engine drops key without the map: " .. fixture.label)
    account.buttonMaps = reader.getButtonMaps(decodeJson(fixture.maps))
    local hard = press("VolumeUp")
    local soft = press(0)
    check(hard and hard.name == "vol_up" and hard.deviceId == "10",
      "stock engine dispatches the device hard key: " .. fixture.label)
    check(soft and soft.name == "inputhdmi1" and soft.deviceId == "10",
      "stock engine dispatches the device soft key: " .. fixture.label)
    local map = decodeJson(fixture.maps).ButtonMaps[1]
    if map.MelodiousDeviceKeyOverrides then
      local overridden = press("Menu")
      check(overridden and overridden.name == "inputhdmi1" and not press("DVR"),
        "stock engine loads edited MapList: assigned Menu works and cleared DVR is silent")
    end
  end
end

print(string.format("%d/%d checks passed", passed, passed))
