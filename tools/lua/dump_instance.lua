-- Dumps the native functions reachable from the local actor's instance tables (actor, inventory,
-- current item / weapon, vehicle) in the same format as dump_api.lua.
local TAB = string.char(9)
local out, seen = {}, {}
local function dump(label, t)
  if type(t) ~= "table" then return end
  local function emit(src)
    if seen[src] then return end
    seen[src] = true
    local names = {}
    for k, v in pairs(src) do if type(k) == "string" and type(v) == "function" then names[#names + 1] = k end end
    table.sort(names)
    for _, k in ipairs(names) do
      local ok, info = pcall(debug.getinfo, src[k], "S")
      local kind = (ok and info and info.what == "C") and "C" or "L"
      out[#out + 1] = label .. TAB .. k .. TAB .. kind .. TAB .. ((kind == "C" and __hf_bindinfo) and __hf_bindinfo(src[k]) or "")
    end
  end
  emit(t)
  local mt = getmetatable(t)
  if mt and type(mt.__index) == "table" then emit(mt.__index) end
end
local a = g_localActor
if a then
  dump("actor", a.actor)
  dump("inventory", a.inventory)
  dump("actorStats", a.actorStats)
  dump("AI", a.AI)
  local item = a.inventory and a.inventory.GetCurrentItem and a.inventory:GetCurrentItem()
  if item then
    dump("item", item.item)
    dump("weapon", item.weapon)
  end
  local vid = a.actor and a.actor.GetLinkedVehicleId and a.actor:GetLinkedVehicleId()
  local veh = vid and System.GetEntity(vid)
  if veh then dump("vehicle", veh.vehicle) end
end
return table.concat(out, string.char(10))
