local menu, car, item = nil, 0, 0
local labels = {"Revolver","Glock","Magnum","Uzi","AR10","Shotgun"}
function onPacket(tag, data)
    if tag == "time" then setTime(tonumber(data)) end
end
function onHit(target)
    send("hit", tostring(target))
end
local function show()
    notify(menu == "car" and ("Vehicle "..car.."   < >   F7 spawn") or (labels[item+1].."   < >   F8 equip"))
end
function onFrame()
    local action = keyPressed(118) and "car" or (keyPressed(119) and "equip")
    if action then
        if action == menu then
            send(menu, tostring(menu=="car" and car or item))
            menu = nil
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
