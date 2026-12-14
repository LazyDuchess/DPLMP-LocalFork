// Adapter methods. The input state belongs to this connection.
Breakables props;
Id rideCar = 0, rideSeat = 0;
DWORD rideStart = 0;
Id requestedCar = 0, requestedDoor = 0, requestedOptions = 0;
DWORD sinceE = 0;
bool waitForRelease = false, approved = false;
std::set<int> typing;
bool displayedPosition(Id id, Pose &p) override {
    auto it = objects.find(id);
    if (it == objects.end() || !it->second.character)
        return false;
    auto pos = it->second.character->GetMatrix()->pos;
    p.x = pos.X;
    p.y = pos.Y;
    p.z = pos.Z;
    return true;
}
void propMotion(PropKey key, const LooseProp &state) override { props.receive(key, state); }
void scenery(PropKey key, bool disabled) override { props.apply(key, disabled); }
bool passenger() const {
    if (!session || !session->scene.count(user))
        return false;
    auto &p = session->scene.at(user).pose;
    if (rideCar && player && player->GetVehicle() && objects.count(rideCar) &&
        objects.at(rideCar).car() == player->GetVehicle())
        return true;
    return p.car && p.seat && p.ride.action != Hijack;
}
bool blocked() const { return session && !session->blockers.empty(); }
bool defer(CCharacter *ch, CVehicle *car, int door, bool hijack, bool flag) {
    if (!session || approved || !user || !ch || ch != player || !car)
        return false;
    if (blocked() || waitForRelease || passenger())
        return true;
    for (auto &[id, r] : objects)
        if (r.car() == car && !local.count(id)) {
            if (door < 0 || door > 8)
                return true;
            requestedCar = id;
            requestedDoor = Id(door);
            requestedOptions = Id(hijack) | (Id(flag) << 1);
            if (!(GetAsyncKeyState('E') & 0x8000) && !sinceE) {
                session->requestEntry(id, 0, requestedDoor, requestedOptions);
                requestedCar = 0;
            }
            return true;
        }
    return false;
}
void driveSeat(Id car, Id door, Id options) override {
    if (!player || blocked() || player->GetVehicle() || !objects.count(car))
        return;
    auto v = objects.at(car).car();
    if (!v)
        return;
    if (door > 8 || !handling(v) || !hasSeat(v, door) || field<uint8_t>(v, 0x45c) ||
        player->GetEnteringVehicle() || field<uint8_t>(player, 0x7b1))
        return;
    if (options == 4 && (!door || door > 3))
        return;
    rideCar = options == 4 ? car : 0;
    rideSeat = door;
    rideStart = GetTickCount();
    approved = true;
    player->EnterVehicle(v, door, options & 1, options & 2);
    approved = false;
}
static bool hasSeat(CVehicle *v, Id door) {
    return reinterpret_cast<bool(__fastcall *)(Id, void *, CVehicle *)>(0x5225b1)(door, nullptr, v);
}
void nearest(bool ride) {
    if (!ride && requestedCar) {
        session->requestEntry(requestedCar, 0, requestedDoor, requestedOptions);
        return;
    }
    auto from = player->GetMatrix()->pos;
    Id target = 0, seat = 0;
    float best = 25;
    for (auto &[id, r] : objects) {
        if (!r.car() || !handling(r.car()) || local.count(id) || !r.displayed.health)
            continue;
        auto &p = r.displayed;
        // Compare door locations, so a car across the road cannot win by its centre.
        for (Id door = ride ? 1 : 0; door <= (ride ? 3u : 1u); ++door) {
            // Use the same seat check as CCharacter::EnterVehicle. A two-door
            // model must never receive a fabricated rear passenger.
            if (!hasSeat(r.car(), door))
                continue;
            bool occupied = false;
            if (ride) {
                for (auto &[key, e] : session->scene)
                    if (e.pose.car == id && e.pose.seat == door)
                        occupied = true;
                if (occupied)
                    continue;
            }
            float side = (door & 1) ? .9f : -.9f, forward = door < 2 ? .45f : -.8f;
            float dx = p.x + side * cosf(p.yaw) + forward * sinf(p.yaw) - from.X;
            float dz = p.z - side * sinf(p.yaw) + forward * cosf(p.yaw) - from.Z;
            float dy = p.y - from.Y;
            float dist = dx * dx + dy * dy + dz * dz;
            if (dist < best) {
                target = id;
                seat = door;
                best = dist;
            }
        }
    }
    if (target) {
        bool occupied = false;
        for (auto &[id, e] : session->scene)
            if (e.pose.car == target && !e.pose.seat)
                occupied = true;
        session->requestEntry(target, ride ? seat : 0, seat, !ride && (occupied || seat == 1) ? 1 : 0);
    }
}
void entryFrame() {
    if (rideCar &&
        (!player || !objects.count(rideCar) || (!player->GetVehicle() && GetTickCount() - rideStart > 8000)))
        rideCar = 0;
    bool down = (GetAsyncKeyState('E') & 0x8000) != 0;
    if (cancelled || blocked() || !player || !user) {
        sinceE = requestedCar = 0;
        waitForRelease = down;
        return;
    }
    if (waitForRelease) {
        waitForRelease = down;
        return;
    }
    if (player->GetVehicle()) {
        if (passenger() && down) {
            player->ExitVehicle(0, 0, 0);
            rideCar = 0;
            waitForRelease = true;
        }
        sinceE = requestedCar = 0;
        return;
    }
    if (down && !sinceE)
        sinceE = GetTickCount();
    if (sinceE && (!down || GetTickCount() - sinceE >= 1000)) {
        nearest(GetTickCount() - sinceE >= 1000);
        waitForRelease = down;
        sinceE = requestedCar = 0;
    }
}
int textInput(lua_State *L) {
    std::string result;
    if (!cancelled && blocked()) {
        BYTE keys[256]{};
        GetKeyboardState(keys);
        for (int key = 32; key <= 222; ++key) {
            if (!(GetAsyncKeyState(key) & 0x8000)) {
                typing.erase(key);
                continue;
            }
            if (!typing.insert(key).second || (keys[VK_CONTROL] & 128) || (keys[VK_MENU] & 128))
                continue;
            WCHAR unicode[8];
            char bytes[32];
            int n = ToUnicode(key, MapVirtualKeyW(key, MAPVK_VK_TO_VSC), keys, unicode, 8, 4);
            if (n > 0 && unicode[0] >= 32) {
                int len = WideCharToMultiByte(CP_UTF8, 0, unicode, n, bytes, 32, nullptr, nullptr);
                result.append(bytes, len);
            }
        }
    }
    lua_pushlstring(L, result.data(), result.size());
    return 1;
}
int draw(lua_State *L) {
    size_t length;
    auto text = luaL_checklstring(L, 1, &length);
    float x = float(luaL_checknumber(L, 2)), y = float(luaL_checknumber(L, 3));
    if (length && length <= 256 && std::abs(x) < 32768 && std::abs(y) < 32768 &&
        Overlay::labels.size() < 128) {
        auto channel = [&](int i) {
            return DWORD(std::clamp<lua_Integer>(luaL_optinteger(L, i, 255), 0, 255));
        };
        int size = std::clamp<int>(int(luaL_optinteger(L, 4, 18)), 8, 80);
        DWORD color = channel(8) << 24 | channel(5) << 16 | channel(6) << 8 | channel(7);
        Overlay::labels.push_back({std::string(text, length), x, y, size, color, lua_toboolean(L, 9) != 0});
    }
    return 0;
}
int project(lua_State *L) {
    if (mainViewport) {
        // CPCViewport::Project uses the active combined matrix, including
        // aspect correction, zoom and camera shake. XY are normalized.
        Vector4 world(float(luaL_checknumber(L, 1)), float(luaL_checknumber(L, 2)),
                      float(luaL_checknumber(L, 3)), 1);
        alignas(16) Vector4 result;
        reinterpret_cast<Vector4 *(__thiscall *)(void *, Vector4 *, Vector4)>(0x5f0699)(mainViewport, &result,
                                                                                        world);
        if (!(result.W > .1f && result.X >= 0 && result.X < 1 && result.Y >= 0 && result.Y < 1))
            return 0;
        lua_pushnumber(L, result.X * Overlay::width);
        lua_pushnumber(L, result.Y * Overlay::height);
        lua_pushnumber(L, result.W);
        return 3;
    }
    auto camera = GameCamera::GetInstance();
    if (!camera)
        return 0;
    auto &m = camera->m_Matrix;
    float x = float(luaL_checknumber(L, 1)) - m.pos.X, y = float(luaL_checknumber(L, 2)) - m.pos.Y,
          z = float(luaL_checknumber(L, 3)) - m.pos.Z;
    auto dot = [&](const Vector4 &v) { return x * v.X + y * v.Y + z * v.Z; };
    // Camera basis stores the backward axis (from - at).
    float depth = -dot(m.forward);
    if (!(depth > .1f))
        return 0;
    float fov = Overlay::fov;
    float scale = Overlay::width * .5f / (depth * tanf(fov * .5f));
    float u = Overlay::width * .5f + dot(m.right) * scale, v = Overlay::height * .5f - dot(m.up) * scale;
    if (!(u >= 0 && u < Overlay::width && v >= 0 && v < Overlay::height))
        return 0;
    lua_pushnumber(L, u);
    lua_pushnumber(L, v);
    lua_pushnumber(L, depth);
    return 3;
}
