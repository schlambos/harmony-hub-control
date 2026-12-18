-- LuaJIT / Lua 5.1 test: every payload Lua file must load cleanly and keep
-- its main chunk's peak active locals below 190 (hard cap is 200).
--
-- Lua 5.1 (used by the hub's stock /usr/bin/lua) and LuaJIT both enforce a
-- hard compile-time limit of 200 simultaneously active local variables per
-- function. A file that crosses 200 fails at loadfile() time, which on a hub
-- prevents netservicestarter (or a plugin) from starting at all. Failing CI at
-- 190 gives at least 10 locals of headroom before a merge can break main.
--
-- Run from the repo root:
--   luajit tools/touch-validator/lua-main-locals-test.lua

local scriptDir = debug.getinfo(1, "S").source:match("^@(.*/)") or "./"
local repoRoot = (arg and arg[1]) or (scriptDir .. "../..")
local compile = loadstring or load

local MAX_LOCALS = 189
local HARD_LIMIT = 200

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

local function stripPrologue(src)
  if src:sub(1, 3) == "\239\187\191" then
    src = src:sub(4)
  end
  if src:sub(1, 2) == "#!" then
    src = src:gsub("^#[^\r\n]*", "")
  end
  return src
end

-- Returns peak active main-chunk locals (0..200), or nil + error + overLimit
-- when the chunk itself fails to compile.
local function countMainLocals(src, label)
  local body = stripPrologue(src)
  local chunk, err = compile(body, "@" .. (label or "chunk"))
  if not chunk then
    local over = type(err) == "string" and err:find("more than 200 local variables", 1, true) ~= nil
    return nil, err, over
  end

  -- Measure peak active locals in the main chunk by binary-searching the
  -- maximum number of top-level probe locals that can be prepended before
  -- Lua 5.1 / LuaJIT hits its 200-local cap.
  local lo, hi = 0, HARD_LIMIT
  while lo < hi do
    local mid = math.floor((lo + hi + 1) / 2)
    local decls = {}
    for i = 1, mid do
      decls[i] = "local __melodious_local_probe_" .. i .. "=nil"
    end
    local probed, probeErr = compile(table.concat(decls, ";") .. "; " .. body, "@" .. (label or "chunk"))
    if probed then
      lo = mid
    else
      assert(type(probeErr) == "string" and probeErr:find("more than 200 local variables", 1, true),
        "unexpected probe error for " .. tostring(label) .. ": " .. tostring(probeErr))
      hi = mid - 1
    end
  end
  return HARD_LIMIT - lo, nil, false
end

local function makeLocalsChunk(n)
  local lines = {}
  for i = 1, n do
    lines[i] = "local v" .. i .. " = " .. i
  end
  return table.concat(lines, "\n")
end

-- Self-tests: verify boundary behavior at 189, 190, 200, 201, and scoped blocks.
do
  local n189, err189, over189 = countMainLocals(makeLocalsChunk(189), "self:189")
  check("self-test: 189 locals passes (< 190)", n189 == 189 and not over189, tostring(err189 or n189))

  local n190, err190, over190 = countMainLocals(makeLocalsChunk(190), "self:190")
  check("self-test: 190 locals is flagged (>= 190)", n190 == 190 and not over190, tostring(err190 or n190))

  local n200, err200, over200 = countMainLocals(makeLocalsChunk(200), "self:200")
  check("self-test: 200 locals is flagged (>= 190)", n200 == 200 and not over200, tostring(err200 or n200))

  local n201, err201, over201 = countMainLocals(makeLocalsChunk(201), "self:201")
  check("self-test: 201 locals fails compile with >200 error",
    n201 == nil and over201 == true, tostring(err201))

  local scopedOk = makeLocalsChunk(180)
    .. "\ndo\n" .. makeLocalsChunk(9) .. "\nend\n"
    .. "\ndo\n" .. makeLocalsChunk(9) .. "\nend\n"
  local nScopedOk = countMainLocals(scopedOk, "self:scoped-ok")
  check("self-test: disjoint do/end blocks reuse slots (189 peak)", nScopedOk == 189, tostring(nScopedOk))

  local scopedFail = makeLocalsChunk(180) .. "\ndo\n" .. makeLocalsChunk(10) .. "\nend\n"
  local nScopedFail = countMainLocals(scopedFail, "self:scoped-fail")
  check("self-test: do/end peak pushing main chunk to 190 is caught", nScopedFail == 190, tostring(nScopedFail))

  local loopFail = makeLocalsChunk(185) .. "\nfor i = 1, 2 do local x = i end\n"
  local nLoopFail = countMainLocals(loopFail, "self:loop-fail")
  check("self-test: numeric for loop locals count toward peak", nLoopFail == 190, tostring(nLoopFail))

  local shebangOk = "#!/usr/bin/env luajit\nlocal a = 1\nreturn a\n"
  local nShebang = countMainLocals(shebangOk, "self:shebang")
  check("self-test: shebang and early return compile and count accurately", nShebang == 1, tostring(nShebang))
end

-- Discover every .lua file under payload/ (scripts, activity, mqtt, and any future file).
local p = assert(io.popen('find "' .. repoRoot .. '/payload" -type f -name "*.lua" | sort'))
local files = {}
for path in p:lines() do
  files[#files + 1] = path
end
p:close()

check("discovered payload Lua files", #files >= 3, tostring(#files))

local prefix = repoRoot:gsub("/+$", "") .. "/"
for _, path in ipairs(files) do
  local rel = path:sub(1, #prefix) == prefix and path:sub(#prefix + 1) or path:gsub("^.*/payload/", "payload/")
  local loaded, loadErr = loadfile(path)
  local f = assert(io.open(path, "r"))
  local src = f:read("*a")
  f:close()

  local locals, compileErr, overLimit = countMainLocals(src, rel)
  if not loaded or locals == nil then
    local detail = overLimit
      and string.format(">%d main-chunk locals (limit <= %d): %s", HARD_LIMIT, MAX_LOCALS, tostring(loadErr or compileErr))
      or string.format("failed to load: %s", tostring(loadErr or compileErr))
    check(rel .. ": loads and has < 190 main-chunk locals", false, detail)
  else
    check(string.format("%s: %d main-chunk locals (limit <= %d)", rel, locals, MAX_LOCALS),
      locals <= MAX_LOCALS,
      string.format("%s has %d main-chunk locals (must be < %d)", rel, locals, MAX_LOCALS + 1))
  end
end

print(string.format("%d/%d checks passed", count - failures, count))
os.exit(failures == 0 and 0 or 1)
