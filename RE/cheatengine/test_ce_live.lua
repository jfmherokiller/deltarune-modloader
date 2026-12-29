--[[ test_ce_live.lua - run the Cheat Engine scripts against a live game on Linux, without Cheat Engine.

  Implements the CE Lua API calls the scripts use (memory reads/writes through /proc/<pid>/mem,
  AOBScan over writable mappings, a recording address list, timers that never fire) and then runs
  the given scripts. Needs read/write access to the game's memory (ptrace_scope 0 or root).

    lua test_ce_live.lua <pid> <exe name> gm_layout.lua deltarune_stats.lua -e 'dr_instances(20)'
    lua test_ce_live.lua <pid> <exe name> gm_layout.lua runner_dissector.lua -e 'gm_globals()'

  Arguments after the exe name are script files, or -e <chunk> to run Lua code.
]]
local pid, exe = tonumber(arg[1]), arg[2]
assert(pid and exe, 'usage: lua test_ce_live.lua <pid> <exe name> <script|-e chunk>...')

local memr = assert(io.open('/proc/' .. pid .. '/mem', 'rb'))
local memw = io.open('/proc/' .. pid .. '/mem', 'r+b')

local function raw(a, n)
  if not a or a <= 0 or n <= 0 then return nil end
  if not memr:seek('set', a) then return nil end
  local ok, s = pcall(memr.read, memr, n)
  if not ok or not s or #s ~= n then return nil end
  return s
end

function readBytes(a, n, asTable)
  local s = raw(a, n); if not s then return nil end
  if asTable then return { s:byte(1, -1) } end
  return s:byte(1, -1)
end
function readQword(a) local s = raw(a, 8); return s and string.unpack('<i8', s) end
function readInteger(a, signed) local s = raw(a, 4); return s and string.unpack(signed and '<i4' or '<I4', s) end
function readSmallInteger(a) local s = raw(a, 2); return s and string.unpack('<I2', s) end
function readDouble(a) local s = raw(a, 8); return s and string.unpack('<d', s) end
function readFloat(a) local s = raw(a, 4); return s and string.unpack('<f', s) end
function readString(a, max)
  local s = raw(a, max or 64) or raw(a, 16); if not s then return nil end
  local z = s:find('\0', 1, true); return z and s:sub(1, z - 1) or s
end
function writeDouble(a, v)
  if not memw or not memw:seek('set', a) then return false end
  local ok = memw:write(string.pack('<d', v)); memw:flush(); return ok and true or false
end

local function regions()
  local out = {}
  for line in io.lines('/proc/' .. pid .. '/maps') do
    local s, e, perm, path = line:match('^(%x+)%-(%x+) (%S+) %S+ %S+ %S+%s*(.*)$')
    out[#out + 1] = { start = tonumber(s, 16), stop = tonumber(e, 16), perm = perm, path = path }
  end
  return out
end
function getAddressSafe(name)
  local want, base = name:lower(), nil
  for line in io.lines('/proc/' .. pid .. '/maps') do
    local s, off, path = line:match('^(%x+)%-%x+ %S+ (%x+) %S+ %S+%s*(.*)$')
    if path and path:lower():match('[/\\]' .. want:gsub('%p', '%%%0') .. '$') then
      local b = tonumber(s, 16) - tonumber(off, 16)
      if not base or b < base then base = b end
    end
  end
  return base
end
getAddress = getAddressSafe
function getOpenedProcessID() return pid end
process = exe
function getCheatEngineDir() return './' end

local function stringlist(items)
  return setmetatable({ Count = #items, destroy = function() end }, { __index = function(_, i) return items[i + 1] end })
end
function AOBScan(pattern, flags, alignType, alignParam)
  local needle = {}
  for byte in pattern:gmatch('%x%x') do needle[#needle + 1] = string.char(tonumber(byte, 16)) end
  needle = table.concat(needle)
  local align = (alignType == 1 and tonumber(alignParam, 16)) or 1
  local hits = {}
  for _, r in ipairs(regions()) do
    if r.perm:sub(2, 2) == 'w' then
      local chunk = 64 << 20
      for a = r.start, r.stop - 1, chunk do
        local data = raw(a, math.min(chunk, r.stop - a))
        if data then
          local i = data:find(needle, 1, true)
          while i do
            if (a + i - 1) % align == 0 then hits[#hits + 1] = string.format('%X', a + i - 1) end
            i = data:find(needle, i + 1, true)
          end
        end
      end
    end
  end
  return #hits > 0 and stringlist(hits) or nil
end

-- address list / timers / constants
vtByte, vtWord, vtDword, vtQword, vtSingle, vtDouble, vtString, vtAutoAssembler = 0, 1, 2, 3, 4, 6, 7, 13
RECORDS = {}
local list = {}
function list.createMemoryRecord()
  local mr = { Description = '', Address = '0', Type = vtDword, Count = 0, Child = {}, Offset = {}, String = {}, Active = false }
  function mr.Destroy() for i, r in ipairs(RECORDS) do if r == mr then table.remove(RECORDS, i) break end end end
  mr.destroy = mr.Destroy
  function mr.appendToEntry(h) h.Child[h.Count] = mr; h.Count = h.Count + 1 end
  RECORDS[#RECORDS + 1] = mr
  return mr
end
function list.getMemoryRecordByDescription(d) for _, r in ipairs(RECORDS) do if r.Description == d then return r end end end
function getAddressList() return list end
function createTimer() return { destroy = function() end, Enabled = false } end
function messageDialog(m) print('[dialog] ' .. tostring(m)) end
mtInformation, mbOK = 0, 0
function sleep() end

-- run
local i = 3
while arg[i] do
  if arg[i] == '-e' then assert(load(arg[i + 1], '-e'))(); i = i + 2
  else dofile(arg[i]); i = i + 1 end
end
