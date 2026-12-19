-- LuaJIT test: no payload Lua file may read an undeclared global.
--
-- payload/activity/codexactivity.lua and payload/mqtt/codexmqtt.lua are
-- loaded with require() as module(..., package.seeall) plugins, so they see
-- the engine's real _G. netservicestarter.lua is a task file and sees only
-- the small works/sandbox.lua environment; its own suite
-- (netservicestarter-sandbox-globals-test.lua) checks that environment.
--
-- The failure this catches: restore() calls addToAutoGroup() with
-- `string.find(deviceType, ...)` while only `groupType` is in scope. That
-- reads a global that happens to be nil at runtime and raises "bad argument
-- #1 to 'find'" after the ignore record was already cleared, losing the
-- device (#506).
--
-- Any global the file itself assigns is its own (module exports such as
-- instance and pair). The sandbox files may use only the engine's API plus
-- require()d libraries, so every remaining read has to be a typo.
--
-- Run from the repo root:
--   luajit tools/touch-validator/payload-globals-test.lua

local scriptDir = debug.getinfo(1, "S").source:match("^@(.*/)") or "./"
local repoRoot = scriptDir .. "../.."

local okUtil, jutil = pcall(require, "jit.util")
local okBc, bc = pcall(require, "jit.bc")
if not okUtil or not okBc then
  print("FAIL this test needs LuaJIT (jit.util and jit.bc)")
  os.exit(1)
end

-- The real _G the engine's plugins run in (Lua 5.1, plus the globals this
-- repository's engine stubs and payload installers provide).
local ENGINE_GLOBALS = {
  "_G", "_VERSION", "arg", "assert", "collectgarbage", "coroutine", "debug",
  "dofile", "error", "gcinfo", "getfenv", "getmetatable", "io", "ipairs",
  "lfs", "load", "loadfile", "loadstring", "math", "module", "newproxy",
  "next", "os", "package", "pairs", "pcall", "print", "rawequal", "rawget",
  "rawset", "require", "select", "setfenv", "setmetatable", "string",
  "table", "tonumber", "tostring", "type", "unpack", "xpcall",
}

-- Every payload Lua file. The task sandbox file is checked by its own suite,
-- but the same typo check applies to it and to anything added later.
local PAYLOAD_LUA_FILES = {
  "payload/activity/codexactivity.lua",
  "payload/mqtt/codexmqtt.lua",
  "payload/haautomation/haautomation.lua",
  "payload/scripts/netservicestarter.lua",
}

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

local function setOf(list)
  local set = {}
  for _, name in ipairs(list) do set[name] = true end
  return set
end

-- Calls visit(op, name, line) for every global read (GGET) and write (GSET)
-- in func and in every function nested in it.
local function walkGlobals(func, visit, seen)
  seen = seen or {}
  if seen[func] then return end
  seen[func] = true
  for n = -1, -1000000000, -1 do
    local k = jutil.funck(func, n)
    if k == nil then break end
    if type(k) == "proto" then walkGlobals(k, visit, seen) end
  end
  for pc = 1, 1000000000 do
    local line = bc.line(func, pc)
    if not line then break end
    local op, name = line:match("%s(G[GS]ET)%s+%d+%s+%d+%s+; \"(.-)\"")
    if op then
      visit(op, name, jutil.funcinfo(func, pc).currentline)
    end
  end
end

-- Returns a sorted list of "name (line a, b)" for globals the chunk reads
-- but neither the engine nor the chunk itself declares.
local function undeclaredGlobals(chunk, engineGlobals)
  local allowed = setOf(engineGlobals)
  local reads, order = {}, {}
  walkGlobals(chunk, function(op, name)
    if op == "GSET" then allowed[name] = true end
  end)
  walkGlobals(chunk, function(op, name, line)
    if op == "GGET" and not allowed[name] then
      if not reads[name] then
        reads[name] = {}
        order[#order + 1] = name
      end
      table.insert(reads[name], tostring(line))
    end
  end)
  table.sort(order)
  local out = {}
  for _, name in ipairs(order) do
    out[#out + 1] = name .. " (line " .. table.concat(reads[name], ", ") .. ")"
  end
  return out
end

-- Self-tests: the reader has to see what it claims to see.
do
  local hits = undeclaredGlobals(assert(loadstring([[
    local groupType = "lamp"
    if string.find(deviceType, "sensor$") then return end
    return groupType
  ]])), ENGINE_GLOBALS)
  check("self-test: an undeclared read is flagged",
    #hits == 1 and hits[1]:find("^deviceType %(line 2%)"), table.concat(hits, "; "))

  hits = undeclaredGlobals(assert(loadstring([[
    local function outer()
      return function()
        if never then return string.find("x", "x") end
      end
    end
    return outer
  ]])), ENGINE_GLOBALS)
  check("self-test: globals in nested functions and untaken branches are flagged",
    #hits == 1 and hits[1]:find("^never %(line 3%)"),
    table.concat(hits, "; "))

  hits = undeclaredGlobals(assert(loadstring([[
    local string = require("string")
    local lfs = require("lfs")
    instance = function() end
    local ok = pcall(function() return type(tostring(tonumber("1"))), instance end)
    for _, v in ipairs({}) do local _ = v end
    return string.format("%s", ok), lfs, select("#", unpack({})), assert, error
  ]])), ENGINE_GLOBALS)
  check("self-test: engine globals, required libraries and the file's own globals pass",
    #hits == 0, table.concat(hits, "; "))
end

for _, rel in ipairs(PAYLOAD_LUA_FILES) do
  local chunk, err = loadfile(repoRoot .. "/" .. rel)
  check(rel .. " compiles", chunk ~= nil, err)
  if chunk then
    local hits = undeclaredGlobals(chunk, ENGINE_GLOBALS)
    check(rel .. " reads no undeclared global",
      #hits == 0, "undeclared: " .. table.concat(hits, "; "))
  end
end

print(string.format("%d checks, %d failed", count, failures))
os.exit(failures == 0 and 0 or 1)