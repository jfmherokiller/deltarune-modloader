--[[ gm_layout.lua - find a GameMaker runner's structures in the attached process (Cheat Engine)

  Lua port of gm_layout.py (same folder); the trainers and the runner dissector use it instead
  of fixed offsets, so game updates and other GameMaker games keep working.
  Install: copy into "<Cheat Engine>\autorun\" next to runner_dissector.lua. It defines GMLayout.

    local L = GMLayout.discover(getAddressSafe('DELTARUNE.exe'))   -- error() on failure
    GMLayout.globalObject(L)            -- current global object (re-read each call)
    GMLayout.variableSlots(obj, L.varmapOffset)  -- { {id, rvalue}, ... }
    GMLayout.nameOf(L, id)              -- variable name or nil
    GMLayout.instances(L)               -- { {address, name, id, objectIndex, x, y}, ... }

  Found from the runner itself: YYObjectBase/CInstance vtables (MSVC RTTI), the global object
  (the YYObjectBase referenced from .data with the largest variable map; the map is at +0x48 on
  2023.x runners, +0x08 on 2024.x), the variable name table (the char*[] from .data that names the
  most globals; DELTARUNE's live table has no count next to it), the array layout (decoded from
  real arrays) and the CInstance object/member offsets (calibrated on the instances found).
  64-bit runners only.
]]

local M = { USER_BASE = 100000 }
GMLayout = M

local VARMAP_OFFSETS = { 0x48, 0x08 }
local OBJECT_OFFSETS = { 0x90, 0x88, 0x98 }
local MEMBER_OFFSETS = { 0xB0, 0xA8, 0xB8 }
local MEMBER_X = 0x38
local MAX_CAPACITY = 1 << 22
local MAX_ARRAY = 1 << 20
local K = { REAL=0, STRING=1, ARRAY=2, PTR=3, UNDEFINED=5, OBJECT=6, INT32=7, INT64=10, NULL=12, BOOL=13, REF=15, UNSET=0xFFFFFF }
M.KIND = K

-------------------------------------------------------------------- memory helpers
local function bytes(addr, n)
  -- readBytes(.., true) returns a table; turn it into a Lua string in chunks (unpack limits)
  if not addr or addr <= 0 or n <= 0 then return nil end
  local parts = {}
  local off = 0
  while off < n do
    local c = math.min(4096, n - off)
    local t = readBytes(addr + off, c, true)
    if not t or #t ~= c then return nil end
    parts[#parts + 1] = string.char(table.unpack(t))
    off = off + c
  end
  return table.concat(parts)
end
M.bytes = bytes
local function u64(a) if not a or a <= 0 then return nil end local v = readQword(a); return v end
local function i32(a) if not a or a <= 0 then return nil end local b = bytes(a, 4); return b and string.unpack('<i4', b) end
local function cstr(a, max)
  if not a or a <= 0 then return nil end
  local b = bytes(a, max + 1) or bytes(a, 64)
  if not b then return nil end
  local z = b:find('\0', 1, true)
  return z and b:sub(1, z - 1) or nil
end
M.u64, M.i32, M.cstr = u64, i32, cstr
local function identifier(s) return s and #s > 0 and #s <= 256 and s:match('^[%a_@][%w_@]*$') ~= nil end
local function plausibleName(s) return s and #s > 0 and #s < 256 and not s:find('[%z\1-\31\127]') end

-------------------------------------------------------------------- runner image
local function sections(base)
  local pe = i32(base + 0x3C)
  local h = pe and bytes(base + pe, 0x1A)
  if not h or h:sub(1, 4) ~= 'PE\0\0' then error('runner executable is not mapped') end
  local count, optSize = string.unpack('<I2', h, 7), string.unpack('<I2', h, 21)
  if string.unpack('<I2', h, 25) ~= 0x20B then error('32-bit runners (GameMaker Studio 1.4) are not supported') end
  local tbl = bytes(base + pe + 0x18 + optSize, 40 * count) or ''
  local out = {}
  for i = 0, #tbl // 40 - 1 do
    local name = tbl:sub(40 * i + 1, 40 * i + 8):gsub('%z+$', '')
    local size, rva = string.unpack('<I4I4', tbl, 40 * i + 9)
    if name == '.rdata' or name == '.data' then
      local data = bytes(base + rva, size)
      if not data then error('runner section ' .. name .. ' is not readable') end
      out[name] = { start = base + rva, data = data }
    end
  end
  if not out['.rdata'] or not out['.data'] then error('runner executable has no .rdata/.data section') end
  return out
end

local function findVtable(L, className)
  local mangled = '.?AV' .. className .. '@@\0'
  local descriptor
  for _, name in ipairs({ '.data', '.rdata' }) do
    local s = L.sections[name]
    local i = s.data:find(mangled, 1, true)
    if i then descriptor = s.start + (i - 1) - 0x10; break end
  end
  if not descriptor then return 0 end
  local r = L.sections['.rdata']
  local needle = string.pack('<I4', descriptor - L.base)
  local i = r.data:find(needle, 1, true)
  while i do
    local col = i - 1 - 12
    if col >= 0 and col % 4 == 0 then
      local sig, off, _, _, _, selfRva = string.unpack('<I4I4I4I4I4I4', r.data, col + 1)
      if sig == 1 and off == 0 and selfRva == r.start + col - L.base then
        local ref = string.pack('<I8', r.start + col)
        local j = r.data:find(ref, 1, true)
        while j and (j - 1) % 8 ~= 0 do j = r.data:find(ref, j + 1, true) end
        if j then return r.start + (j - 1) + 8 end
      end
    end
    i = r.data:find(needle, i + 1, true)
  end
  return 0
end

-- calls fn(slotAddress, value) for every aligned qword in .data that looks like a pointer
local function eachDataPointer(L, fn)
  local d = L.sections['.data']
  for o = 1, #d.data - 7, 8 do
    local v = string.unpack('<I8', d.data, o)
    if v > 0x10000 and v & 7 == 0 and v >> 48 == 0 then
      if fn(d.start + o - 1, v) then return end
    end
  end
end

-------------------------------------------------------------------- variable maps
function M.mapHeader(obj, offset)
  local hm = u64(obj + offset)
  local h = hm and hm ~= 0 and bytes(hm, 24)
  if not h then return nil end
  local cap, count, mask = string.unpack('<i4i4i4', h)
  if cap <= 0 or cap > MAX_CAPACITY or cap & (cap - 1) ~= 0 or mask ~= cap - 1 or count < 0 or count > cap then return nil end
  return cap, string.unpack('<I8', h, 17)
end

function M.variableSlots(obj, offset)
  local cap, elements = M.mapHeader(obj, offset)
  local data = cap and bytes(elements, cap * 16)
  local out = {}
  if not data then return out end
  for i = 0, cap - 1 do
    local rv, key, hash = string.unpack('<I8i4I4', data, 16 * i + 1)
    if hash ~= 0 and rv ~= 0 then out[#out + 1] = { key, rv } end
  end
  return out
end

function M.globalObject(L)
  for _, slot in ipairs(L.globalSlots) do
    local v = u64(slot)
    if v and v ~= 0 and u64(v) == L.vtableObject and M.mapHeader(v, L.varmapOffset) then return v end
  end
  return 0
end

local function findGlobal(L)
  local best, bestCount = {}, 0
  eachDataPointer(L, function(slot, v)
    if u64(v) ~= L.vtableObject then return end
    for _, off in ipairs(VARMAP_OFFSETS) do
      local n = #M.variableSlots(v, off)
      if n > bestCount then best, bestCount, L.varmapOffset = { slot }, n, off
      elseif n == bestCount and n > 0 and off == L.varmapOffset then best[#best + 1] = slot end
    end
  end)
  if #best == 0 then error('global object not found') end
  L.globalSlots = best
end

local function tableName(tbl, id)
  if not tbl or tbl == 0 or id < M.USER_BASE then return nil end
  local e = u64(tbl + 8 * (id - M.USER_BASE))
  local s = e and e ~= 0 and cstr(e, 255)
  return plausibleName(s) and s or nil
end

local function findNameTable(L, ids)
  table.sort(ids)
  local uniq = {}
  for _, id in ipairs(ids) do if id >= M.USER_BASE and uniq[#uniq] ~= id then uniq[#uniq + 1] = id end end
  if #uniq < 8 then return 0 end
  local probes = {}
  for i = 0, 7 do probes[#probes + 1] = uniq[1 + i * (#uniq - 1) // 7] end
  local best, bestScore = 0, #uniq // 2
  eachDataPointer(L, function(slot, tbl)
    local misses = 0
    for _, id in ipairs(probes) do
      if not tableName(tbl, id) then misses = misses + 1; if misses > 2 then return end end
    end
    local score = 0
    for _, id in ipairs(uniq) do
      local s = tableName(tbl, id)
      score = score + (identifier(s) and 2 or s and 1 or 0)
    end
    if score > bestScore then best, bestScore = slot, score end
  end)
  return best
end

-------------------------------------------------------------------- arrays
local function plausibleRValue(raw, o)
  local value, flags, kind = string.unpack('<I8I4I4', raw, o)
  kind = kind & 0xFFFFFF
  if kind == K.REAL or kind == K.BOOL then
    local x = string.unpack('<d', raw, o)
    if x == 0 then return false end
    if x == x and math.abs(x) > 1e-200 and math.abs(x) < 1e300 then return true end
    return nil
  end
  if kind == K.INT32 or kind == K.INT64 then return true end
  if kind == K.STRING then return (value ~= 0 and cstr(u64(value) or 0, 63) ~= nil) or nil end
  if kind == K.ARRAY or kind == K.OBJECT then return (value ~= 0 and u64(value) ~= nil) or nil end
  if kind == K.UNDEFINED or kind == K.UNSET or kind == K.NULL or kind == K.PTR or kind == K.REF then return false end
  return nil
end

function M.arrayFields(array, eo, lo)
  local elements, len = u64(array + eo), i32(array + lo)
  if not len or len < 0 or len > MAX_ARRAY or (len > 0 and (not elements or elements == 0)) then return nil end
  local n = math.min(len, 16)
  local data = ''
  if n > 0 then data = bytes(elements, 16 * n) end
  if not data then return nil end
  local set = 0
  for i = 0, n - 1 do
    local p = plausibleRValue(data, 16 * i + 1)
    if p == nil then return nil end
    if p then set = set + 1 end
  end
  return elements, len, set
end

local function calibrateArrays(L, arrays)
  local best, bestSet, bestSum
  for eo = 0, 0xA8, 8 do
    for lo = 0, 0xAC, 4 do
      if lo // 8 ~= eo // 8 then
        local ok, set, sum = true, 0, 0
        for i = 1, math.min(#arrays, 64) do
          local _, len, s = M.arrayFields(arrays[i], eo, lo)
          if not len then ok = false; break end
          set, sum = set + s, sum + len
        end
        if ok and set > 0 and (not best or set > bestSet or (set == bestSet and sum < bestSum)) then
          best, bestSet, bestSum = { eo, lo }, set, sum
        end
      end
    end
  end
  L.arrayLayout = best
end

-------------------------------------------------------------------- discovery
function M.discover(base)
  if not base or base == 0 then error('runner module not found') end
  local L = { base = base, varmapOffset = 0x48, globalSlots = {}, nameSlot = 0 }
  L.sections = sections(base)
  L.vtableObject = findVtable(L, 'YYObjectBase')
  L.vtableInstance = findVtable(L, 'CInstance')
  if L.vtableObject == 0 or L.vtableInstance == 0 then error('not a GameMaker runner (no YYObjectBase/CInstance RTTI)') end
  findGlobal(L)
  local slots = M.variableSlots(M.globalObject(L), L.varmapOffset)
  local ids, arrays = {}, {}
  for _, s in ipairs(slots) do
    ids[#ids + 1] = s[1]
    local raw = bytes(s[2], 16)
    if raw and string.unpack('<I4', raw, 13) & 0xFFFFFF == K.ARRAY then arrays[#arrays + 1] = string.unpack('<I8', raw) end
  end
  L.nameSlot = findNameTable(L, ids)
  calibrateArrays(L, arrays)
  L.sections = nil   -- the copies are only needed while discovering
  return L
end

function M.nameTable(L) return L.nameSlot ~= 0 and u64(L.nameSlot) or 0 end
function M.nameOf(L, id) return tableName(M.nameTable(L), id) end

-------------------------------------------------------------------- instances
local function calibrateInstances(L, hits)
  local ov, mv = {}, {}
  for i = 1, math.min(#hits, 256) do
    local a = hits[i]
    for _, off in ipairs(OBJECT_OFFSETS) do
      local o = u64(a + off)
      local name = o and o ~= 0 and cstr(u64(o) or 0, 127)
      if identifier(name) then ov[off] = (ov[off] or 0) + 1 end
    end
    for _, off in ipairs(MEMBER_OFFSETS) do
      local id, idx = i32(a + off + 4), i32(a + off + 8)
      if id and id >= M.USER_BASE and idx and idx >= 0 and idx < (1 << 20) then mv[off] = (mv[off] or 0) + 1 end
    end
  end
  local function best(votes, order)
    local pick, n = nil, 0
    for _, off in ipairs(order) do if (votes[off] or 0) > n then pick, n = off, votes[off] end end
    return pick
  end
  L.objectOffset, L.memberOffset = best(ov, OBJECT_OFFSETS), best(mv, MEMBER_OFFSETS)
end

-- addresses of every 8-aligned qword in writable memory holding value
function M.scanQword(value)
  local hex = {}
  for i = 0, 7 do hex[#hex + 1] = string.format('%02X', (value >> (8 * i)) & 0xFF) end
  local list = AOBScan(table.concat(hex, ' '), '+W', 1, '8')
  local out = {}
  if list then
    for i = 0, list.Count - 1 do out[#out + 1] = tonumber(list[i], 16) end
    list.destroy()
  end
  return out
end

function M.instanceInfo(L, a)
  if not L.objectOffset or u64(a) ~= L.vtableInstance then return nil end
  local o = u64(a + L.objectOffset)
  local name = o and o ~= 0 and cstr(u64(o) or 0, 127)
  if not identifier(name) then return nil end
  if not L.memberOffset then return { a, name, 0, -1 } end
  local m = bytes(a + L.memberOffset, MEMBER_X + 8)
  if not m then return { a, name, 0, -1 } end
  local _, id, idx = string.unpack('<I4i4i4', m)
  local x, y = string.unpack('<ff', m, MEMBER_X + 1)
  return { a, name, id, idx, x, y }
end

function M.instances(L)
  local hits = M.scanQword(L.vtableInstance)
  if not L.objectOffset then calibrateInstances(L, hits) end
  local out = {}
  for _, a in ipairs(hits) do
    local info = M.instanceInfo(L, a)
    if info then out[#out + 1] = info end
  end
  table.sort(out, function(p, q) if p[2]:lower() ~= q[2]:lower() then return p[2]:lower() < q[2]:lower() end return p[3] < q[3] end)
  return out
end

return M
