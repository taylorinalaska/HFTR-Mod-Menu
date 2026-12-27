-- Dumps the script API visible in the running VM: every global table that contains functions,
-- with kind (C = native bind, L = Lua-defined) and, for natives, the closure's bind data as
-- reported by the bridge helper __hf_bindinfo (size | image pointers | signature string).
-- Run: hfctl lua @file tools\lua\dump_api.lua > kb\lua_api_<state>.tsv
local TAB = string.char(9)
local out, seen = {}, {}
local function kind(f)
  local ok, info = pcall(debug.getinfo, f, "S")
  if ok and info then return info.what == "C" and "C" or "L" end
  return "?"
end
local function row(tbl, name, f)
  local k = kind(f)
  local info = (k == "C" and __hf_bindinfo) and __hf_bindinfo(f) or ""
  out[#out + 1] = tbl .. TAB .. name .. TAB .. k .. TAB .. info
end
local function functions_of(t)
  local fns = {}
  for fk, fv in pairs(t) do
    if type(fk) == "string" and type(fv) == "function" then fns[#fns + 1] = fk end
  end
  table.sort(fns)
  return fns
end
local names = {}
for k, v in pairs(_G) do if type(k) == "string" then names[#names + 1] = k end end
table.sort(names)
for _, k in ipairs(names) do
  local v = _G[k]
  if type(v) == "function" then
    row("_G", k, v)
  elseif type(v) == "table" and not seen[v] and k ~= "_G" then
    seen[v] = true
    -- Methods shared through a metatable (e.g. the entity bind used by every entity class) are
    -- listed once, under "@index:<first table that uses them>".
    local mt = getmetatable(v)
    if mt and type(mt.__index) == "table" and not seen[mt.__index] then
      seen[mt.__index] = true
      for _, fk in ipairs(functions_of(mt.__index)) do row("@index:" .. k, fk, mt.__index[fk]) end
    end
    for _, fk in ipairs(functions_of(v)) do row(k, fk, v[fk]) end
  end
end
return table.concat(out, string.char(10))
