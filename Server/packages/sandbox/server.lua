local first, lastItem = 0, 6
if era()==2006 then first, lastItem = 7, 14 end
local skins = {0x52,0x53,0x54,0x3d,0x6f,0x3e,0x70,0x71,0xa7,0x23,0xb6,0xb5,0xc5,0xc4,0x98,0x8e,0x9c,0x8f,0xb2,0xba,0xb9,0xc9}
local points = {
    {2454.59,40.046,-4359.38,3.168},
    {-2189.33,0.068,3788,-1.638},
    {4563.16,19.669,-539.35,1.601}
}
local cars, deaths, equipped, cooldown, hits = {}, {}, {}, {}, {}
local elapsed, clock, last = 0, 12*3600, -1

local function respawn(id)
    spawn(id, skins[math.random(#skins)], table.unpack(points[math.random(#points)]))
    deaths[id], equipped[id] = nil, nil
end

function onJoin(id)
    respawn(id)
    send(id, "time", tostring(math.floor(clock)))
end

function onLeave(id)
    if cars[id] then destroy(cars[id]) end
    cars[id], deaths[id], equipped[id], cooldown[id], hits[id] = nil,nil,nil,nil,nil
end

function onDeath(id)
    deaths[id] = elapsed + 3
end

function onTick(dt)
    elapsed = elapsed + dt
    for id, at in pairs(deaths) do
        if elapsed >= at then respawn(id) end
    end
    clock = (clock + dt * 30) % 86400
    if math.floor(elapsed) ~= last then
        last = math.floor(elapsed)
        send(0, "time", tostring(math.floor(clock)))
    end
end

function onVehicleHit(id, car, speed)
    if not deaths[id] then damage(id, math.min(1, speed/32), car) end
end

function onPacket(id, tag, data)
    local n = tonumber(data)
    if not n or n<0 or n>0x7fffffff or n%1 ~= 0 or deaths[id] or health(id) <= 0 then return end
    if tag == "car" and n>=0 and n<=97 and n~=55 then
        if (cooldown[id] or 0)>elapsed then return end
        cooldown[id] = elapsed + 0.5
        if cars[id] then destroy(cars[id]) end
        local x,y,z = position(id)
        cars[id] = vehicle(instance(id), n, x,y,z-3,1.5708)
        if cars[id] then send(id, "myCar", tostring(cars[id])) end
    elseif tag == "equip" and n>=first and n<=lastItem then
        equip(id,n)
        equipped[id] = true
    elseif tag == "hit" and equipped[id] and n~=id and instance(n)==instance(id) then
        if (hits[id] or 0)>elapsed then return end
        local x,y,z = position(id)
        local a,b,c = position(n)
        if (a-x)^2+(b-y)^2+(c-z)^2 <= 100^2 then
            hits[id] = elapsed+0.15
            damage(n,0.25,id)
        end
    end
end
