local menu, car, item = nil, 0, 0
local first = era()==1978 and 0 or 7
local labels = era()==1978
    and {"Revolver","Glock","Magnum","Uzi","AR10","Shotgun","Grenade Launcher"}
    or {"Beretta","Desert Eagle","P90","MP7","Steyr","Bullpup","HK69","Minigun"}
local models = {
    "BX-9",    "BX-9 Racer",    "Antilli VO3",    "Atlus",
    "Atlus Racer",    "Saxon",    "Saxon Cargo Trailer",    "Saxon Flatbed Trailer",
    "Saxon Tanker Trailer",    "Colonna",    "Colonna Racer",    "M700",
    "Hotrod",    "Indiana",    "Kramer",    "Kramer Racer",
    "Miyagi",    "Montara",    "Mutsumi 1000R",    "MX2000",
    "MX2000 Racer",    "Negotiator",    "Torrex",    "Torrex Racer",
    "Olympic",    "Paramedic",    "Prestige",    "Prestige Racer",
    "Boltus",    "Schweizer",    "Schweizer Racer",    "Security Van",
    "Teramo",    "Teramo Racer",    "Zenda",    "Zenda Racer",
    "Cerva",    "Cerva Racer",    "Bonsai",    "Bonsai Racer",
    "Brooklyn",    "Brooklyn Racer",    "Bus",    "Chauffeur",
    "Chopper",    "Zartex",    "Courier",    "Cerrano",
    "Cerrano Racer",    "Delivery Van",    "Dolva",    "Dolva Flatbed",
    "Dozer",    "Andec",    "Andec Racer",    "Eurotech Lifter",
    "Fairview",    "Firetruck",    "Grand Valley",    "Boldius",
    "Land Roamer",    "Meat Wagon",    "Melizzano",    "Melizzano Racer",
    "Raven",    "Raven Racer",    "Refuse Truck",    "Regina",
    "Regina Racer",    "Rhapsody",    "Rosalita",    "San Marino",
    "San Marino Racer",    "San Marino Spyder",    "San Marino Spyder Racer",    "School Bus",
    "Namorra",    "Pangea",    "Wayfarer",    "Wingar",
    "Woody",    "Wrecker",    "Yamashita 900",    "Mission Truck",
    "Prison Bus",    "Ram Raider",    "Prison Van",    "Pimp Wagon",
    "The Mexican's Ride",    "SWAT Van",    "Antilli VO3 Special",    "Cerva Punk",
    "Brooklyn Punk",    "Cerrano Punk",    "Andec Punk",    "Olympic Punk",
    "Torrex Turbo",    "Wayfarer Turbo",
}

local preview, myCar, carMarker
local arrows = {}
local function close()
    if preview then destroyLocal(preview) end
    preview, menu = nil, nil
end

function onInstance()
    -- The client has already destroyed all local objects and markers.
    preview, menu = nil, nil
    arrows, carMarker = {}, nil
end

function onPacket(tag, data)
    if tag == "time" then setTime(tonumber(data)) end
    if tag == "myCar" then
        if carMarker then destroyMarker(carMarker) end
        myCar, carMarker = tonumber(data), nil
    end
end

function onTick()
    local names = players()
    for id, handle in pairs(arrows) do
        if not names[id] then
            destroyMarker(handle)
            arrows[id] = nil
        end
    end
    for id, name in pairs(names) do
        if not arrows[id] then arrows[id] = createMarker("arrow", name, id) end
    end
    local model = myCar and entityModel(myCar)
    if model and not carMarker then
        carMarker = createMarker("circle", models[model+1], myCar)
    elseif not model and carMarker then
        destroyMarker(carMarker)
        carMarker = nil
    end
end

function onHit(target)
    send("hit", tostring(target))
end

local function show()
    if menu == "car" then
        if preview then destroyLocal(preview) end
        local x,y,z = position()
        if not x then close() return end
        preview = localVehicle(car, x,y,z-3,1.5708)
        notify(models[car+1].."   < >   F7 spawn   Esc cancel")
    else
        notify(labels[item+1].."   < >   F8 equip")
    end
end

function onFrame()
    if menuCancelled() or keyPressed(27) or keyPressed(8) or (entityHealth(playerId()) or 0)<=0 then
        close()
        return
    end
    local action = keyPressed(118) and "car" or (keyPressed(119) and "equip")
    if action then
        local confirm = action == menu
        close()
        if confirm then
            send(action, tostring(action=="car" and car or first+item))
        else
            menu = action
            show()
        end
    elseif menu then
        local step = keyPressed(39) and 1 or (keyPressed(37) and -1 or 0)
        if step ~= 0 then
            if menu=="car" then
                repeat car=(car+step)%98 until car~=55
            else
                item=(item+step)%#labels
            end
            show()
        end
    end
end
