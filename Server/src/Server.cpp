#include "Server.h"
#include <vector>
#include <algorithm>
#include <iostream>
#include <fstream>
#include <sstream>
#include <chrono>
#include <csignal>
namespace mp {
namespace fs = std::filesystem;
static volatile std::sig_atomic_t stop = 0;
static void requestStop(int) { stop = 1; }
static std::string trim(std::string s) {
    auto first = s.find_first_not_of(" \t\r");
    return first == s.npos ? "" : s.substr(first, s.find_last_not_of(" \t\r") - first + 1);
}
static std::string source(const fs::path &path) {
    if (!fs::exists(path))
        return {};
    std::ifstream f(path, std::ios::binary);
    if (!f || fs::file_size(path) > ScriptLimit)
        throw std::runtime_error("Unreadable or oversized " + path.string());
    return {std::istreambuf_iterator<char>(f), {}};
}
void Server::load(const fs::path &config) {
    std::ifstream file(config);
    if (!file)
        throw std::runtime_error("Cannot open " + config.string());
    std::string list;
    for (std::string line; std::getline(file, line);) {
        line = trim(line.substr(0, line.find('#')));
        if (line.empty())
            continue;
        auto pos = line.find('=');
        if (pos == line.npos)
            throw std::runtime_error("Expected key=value");
        auto k = trim(line.substr(0, pos)), v = trim(line.substr(pos + 1));
        if (k == "era") {
            if (v == "78" || v == "1978")
                era = Then;
            else if (v == "06" || v == "2006")
                era = Now;
            else
                throw std::runtime_error("Invalid era (expected 78 or 06)");
            continue;
        }
        if (k == "packages") {
            list = v;
            continue;
        }
        size_t end = 0;
        auto n = std::stoul(v, &end);
        if (end != v.size() || !n || n > 65535)
            throw std::runtime_error("Invalid " + k);
        if (k == "port")
            port = n;
        else if (k == "tick_rate" && n <= 60)
            rate = n;
        else if (k == "max_players" && n <= 128)
            capacity = n;
        else if (k == "radius")
            radius = n;
        else
            throw std::runtime_error("Invalid setting " + k);
    }
    std::istringstream names(list);
    std::set<std::string> enabled;
    for (std::string name; std::getline(names, name, ',');) {
        name = trim(name);
        if (name.empty() || name.size() > 48 ||
            name.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") !=
                name.npos ||
            enabled.size() >= 32 || !enabled.insert(name).second)
            throw std::runtime_error("Invalid or duplicate package " + name);
        auto dir = config.parent_path() / "packages" / name;
        auto client = source(dir / "client.lua"), server = source(dir / "server.lua");
        if (client.empty() && server.empty())
            throw std::runtime_error("Missing scripts for " + name);
        if (!client.empty())
            downloads[name] = client;
        if (!server.empty()) {
            auto &vm = scripts[name];
            vm = std::make_unique<Script>(name, this, api);
            vm->bind({"createInstance", "deleteInstance", "movePlayer", "instance", "spawn",
                      "teleport",       "vehicle",        "npc",        "destroy",  "position",
                      "send",           "name",           "equip",      "health",   "damage",
                      "owner",          "players",        "era",        "swapSkin", "variant",
                      "stripWeapons",   "equippedWeapon"});
            vm->load(server);
        }
    }
}
// The launcher needs the level before DPL initializes. No player slot or Lua
// join event is allocated for this unconnected query on the game port.
template <Id Era> static int ENET_CALLBACK queryEra(ENetHost *host, void *) {
    constexpr char query[] = "DPLMP/9 ERA?";
    if (host->receivedDataLength != sizeof(query) - 1 ||
        std::memcmp(host->receivedData, query, sizeof(query) - 1) != 0)
        return 0;
    enet_uint8 reply[] = {
        'D', 'P', 'L', 'M', 'P', '/', query[6], ' ', Era == Then ? '7' : '0', Era == Then ? '8' : '6'};
    enet_host_send_raw(host, &host->receivedAddress, reply, sizeof(reply));
    return 1;
}

Server::Server(const fs::path &config) {
    load(config);
    ENetAddress addr{};
    addr.port = port;
    host = enet_host_create(&addr, capacity, 1, 0, 0);
    if (!host)
        throw std::runtime_error("Cannot bind UDP port");
    enet_host_set_intercept(host, era == Then ? queryEra<Then> : queryEra<Now>);
    host->maximumPacketSize = ScriptLimit + 128;
    host->maximumWaitingData = 512 * 1024;
    std::cout << "Listening on UDP " << port << " at " << rate << " Hz, era " << era << std::endl;
}
Server::~Server() { enet_host_destroy(host); }
void Server::remove(Id id) {
    entities.erase(id);
    boarding.erase(id);
    lastCollision.erase(id);
    lastCrash.erase(id);
    for (auto &[peer, c] : clients)
        c.lastStrike.erase(id);
    for (auto &[key, e] : entities) {
        if (e.pose.ride.car == id) {
            e.pose.ride = {};
            boarding.erase(key);
        }
        if (e.pose.car == id) {
            e.pose.car = e.pose.seat = 0;
            ++e.revision;
        }
        if (e.owner == id) {
            e.owner = 0;
            ++e.revision;
        }
    }
}
void Server::move(Id id, Id world) {
    auto &e = entities.at(id);
    if (e.world == world)
        return;
    e.world = world;
    e.pose.ride = {};
    boarding.erase(id);
    e.pose.car = e.pose.seat = 0;
    ++e.revision;
    for (auto &[p, c] : clients)
        if (c.id == id) {
            c.sent.clear();
            c.sceneryCursor = 0;
            c.propVersions.clear();
            c.entryCar = 0;
            c.world = world;
            c.projectiles.clear();
            Packet(Reset).put(world).send(p);
        }
}
static Id integer(lua_State *L, int i) {
    auto n = luaL_checkinteger(L, i);
    if (n < 0 || n > UINT32_MAX)
        luaL_error(L, "ID out of range");
    return Id(n);
}
static Pose coords(lua_State *L, int i) {
    Pose p{float(luaL_checknumber(L, i)), float(luaL_checknumber(L, i + 1)),
           float(luaL_checknumber(L, i + 2)), float(luaL_optnumber(L, i + 3, 0))};
    if (!p.valid())
        luaL_error(L, "invalid coordinates");
    return p;
}
int Server::api(void *ctx, Script &vm, const char *op, lua_State *L) {
    auto &s = *static_cast<Server *>(ctx);
    std::string_view k(op);
    auto result = [&](Id n) {
        lua_pushinteger(L, n);
        return 1;
    };
    if (k == "era")
        return result(s.era);
    if (k == "createInstance") {
        auto w = s.nextWorld++;
        s.worlds.insert(w);
        return result(w);
    }
    if (k == "players") {
        lua_newtable(L);
        int i = 0;
        for (auto &[p, c] : s.clients)
            if (c.id) {
                lua_pushinteger(L, c.id);
                lua_rawseti(L, -2, ++i);
            }
        return 1;
    }
    auto id = integer(L, 1);
    if (k == "deleteInstance") {
        if (!id || !s.worlds.erase(id))
            return 0;
        s.props.erase(id);
        for (auto it = s.entities.begin(); it != s.entities.end();) {
            auto &e = (it++)->second;
            if (e.world == id) {
                if (e.kind == Player)
                    s.move(e.id, 0);
                else
                    s.remove(e.id);
            }
        }
        return 0;
    }
    if (k == "vehicle" || k == "npc") {
        auto model = integer(L, 2);
        Id kind = k == "npc" ? Npc : Vehicle;
        if (!s.worlds.count(id) || !validModel(kind, model) || s.entities.size() >= 1024)
            return 0;
        auto pose = coords(L, 3);
        Id key = s.nextId++;
        s.entities[key] = {key, kind, id, model, 0, 1, 0, pose};
        s.entities[key].variant = kind == Npc && lua_toboolean(L, 7);
        return result(key);
    }
    if (k == "send") {
        size_t a, b;
        auto tag = luaL_checklstring(L, 2, &a);
        auto data = luaL_checklstring(L, 3, &b);
        if (a > 48 || b > PayloadLimit)
            return luaL_error(L, "packet too large");
        for (auto &[p, c] : s.clients)
            if (c.id && p->state == ENET_PEER_STATE_CONNECTED && (!id || c.id == id))
                Packet(Custom).str(vm.name).str({tag, a}).str({data, b}).send(p);
        return 0;
    }
    auto it = s.entities.find(id);
    if (it == s.entities.end())
        return 0;
    auto &e = it->second;
    if (k == "instance")
        return result(e.world);
    if (k == "variant") {
        lua_pushboolean(L, e.variant);
        return 1;
    }
    if (k == "swapSkin" && e.kind != Vehicle) {
        Id model = integer(L, 2);
        if (!validModel(e.kind, model))
            return luaL_error(L, "invalid skin");
        e.model = model;
        e.variant = lua_toboolean(L, 3);
        ++e.revision;
        return 0;
    }
    if (k == "owner")
        return result(e.owner);
    if (k == "position") {
        for (float v : {e.pose.x, e.pose.y, e.pose.z, e.pose.yaw})
            lua_pushnumber(L, v);
        return 4;
    }
    if (k == "health") {
        lua_pushnumber(L, e.pose.health);
        return 1;
    }
    if (k == "damage") {
        double amount = luaL_checknumber(L, 2);
        if (amount > 0 && e.pose.health > 0) {
            if (!lua_isnoneornil(L, 3)) {
                auto src = s.entities.find(integer(L, 3));
                if (src == s.entities.end() || src->second.world != e.world || src->first == id)
                    return 0;
                auto &a = src->second;
                e.source = a.id;
                e.item = a.kind == Vehicle ? 0 : a.weapon;
                e.impulseX = int16_t(std::lround(a.pose.vx * 10));
                e.impulseZ = int16_t(std::lround(a.pose.vz * 10));
                ++e.impact;
            }
            e.pose.health = std::max(0., e.pose.health - amount);
            ++e.revision;
        }
        return 0;
    }
    if (k == "destroy") {
        if (e.kind != Player)
            s.remove(id);
        return 0;
    }
    if (k == "teleport") {
        auto p = coords(L, 2);
        p.health = e.pose.health;
        p.panels = e.pose.panels;
        p.shots = e.pose.shots;
        p.reloads = e.pose.reloads;
        p.strike = e.pose.strike;
        p.held = e.pose.held;
        e.pose = p;
        ++e.revision;
        return 0;
    }
    if (e.kind != Player)
        return 0;
    if (k == "name") {
        for (auto &[p, c] : s.clients)
            if (c.id == id) {
                lua_pushstring(L, c.name.c_str());
                return 1;
            }
    }
    if (k == "movePlayer") {
        Id w = integer(L, 2);
        if (s.worlds.count(w))
            s.move(id, w);
    }
    if (k == "spawn") {
        Id model = integer(L, 2);
        if (!validModel(Player, model))
            return luaL_error(L, "invalid skin");
        for (auto &[peer, conn] : s.clients)
            if (conn.id == id)
                conn.entryCar = 0;
        s.boarding.erase(id);
        s.lastCollision.erase(id);
        e.pose = coords(L, 3);
        e.model = model;
        e.variant = lua_toboolean(L, 7);
        e.owner = id;
        e.weapon = 0;
        ++e.revision;
    }
    if (k == "equippedWeapon") {
        if (!e.weapon)
            return 0;
        return result(e.weapon - 1);
    }
    if (k == "stripWeapons") {
        e.weapon = e.pose.held = 0;
        ++e.grant;
        ++e.revision;
    }
    if (k == "equip") {
        auto n = integer(L, 2);
        if (n <= 14) {
            e.weapon = n + 1;
            ++e.grant;
        }
    }
    return 0;
}
void Server::receive(Connection &c, Packet &p) {
    auto type = p.get();
    if (!c.id) {
        p.require(type == Hello && p.get() == Protocol && p.get() == era);
        c.name = p.read(32);
        p.require(!c.name.empty() &&
                  c.name.find_first_not_of(
                      "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_- .") == c.name.npos);
        c.id = nextId++;
        entities[c.id] = {c.id, Player};
        entities[c.id].name = c.name;
        Packet(Welcome).put(Protocol).put(c.id).put(rate).put(era).send(c.peer);
        for (auto &[name, code] : downloads)
            Packet(Package).str(name).str(code).send(c.peer);
        Packet(Reset).put(0).send(c.peer);
        fire("onJoin", c.id);
        return;
    }
    if (type == Custom) {
        p.require((c.budget += 32) <= 1200);
        auto name = p.read(48), tag = p.read(48), data = p.read(PayloadLimit);
        if (scripts.count(name))
            scripts.at(name)->call("onPacket", c.id, tag, data);
        return;
    }
    if (type == PropMotion) {
        auto world = p.get();
        PropKey key{p.get(), p.get()};
        Id generation = p.get();
        auto pose = p.rigid();
        if (world != c.world)
            return;
        auto &bodies = props[world].bodies;
        auto it = bodies.find(key);
        if (it == bodies.end())
            return;
        auto &body = it->second;
        if (body.owner != c.id || body.generation != generation || body.pose.distance2(pose) > 400)
            return;
        if (!(body.pose == pose)) {
            body.pose = pose;
            ++body.version;
        }
        return;
    }
    if (type == Entry || type == Scenery) {
        p.require((c.budget += type == Entry ? 64 : 4) <= 1200);
        if (type == Entry)
            entry(c, p);
        else
            breakProp(c, p);
        return;
    }
    if (type == Playback) {
        p.require((c.budget += 32) <= 1200);
        if (p.get() == c.world)
            playback(c, p.effect());
        return;
    }
    p.require(type == Input);
    auto id = p.get(), revision = p.get();

    auto it = entities.find(id);
    if (it == entities.end())
        return;
    auto &e = it->second;
    if (e.owner != c.id || e.revision != revision || e.world != c.world || e.pose.health <= 0)
        return;
    // Server-side transitions invalidate in-flight samples. Bound client movement
    // relative to the last published pose, including bursts within one tick.
    auto published = c.sent.find(id);
    if (published == c.sent.end() || published->second.revision != revision)
        return;
    const float step = 20.f + 150.f / rate;
    auto pose = p.pose(e.kind, &e.pose);
    if (e.kind == Player && !e.weapon)
        pose.held = 0;
    if (pose.strike != e.pose.strike) {
        auto victim = entities.find(pose.target);
        if (victim == entities.end() || victim->first == id || victim->second.kind == Vehicle ||
            victim->second.world != e.world || victim->second.pose.health <= 0 || victim->second.pose.car ||
            pose.car || e.pose.distance2(victim->second.pose) > 16 ||
            (c.lastStrike.count(id) && tick - c.lastStrike[id] < std::max(1u, rate / 2)))
            pose.target = 0;
        else
            c.lastStrike[id] = tick;
    } else
        pose.target = e.pose.target;
    const float displacement = published->second.pose.distance2(pose);
    if (displacement > step * step) {
        // Native water recovery can move the player straight to shore in one
        // frame. Echoing the old position here puts them back in the water.
        // Only accept the transform, never a seat change into another car,
        // healing or combat input bundled with the discontinuity.
        if (id == c.id && e.kind == Player && !pose.car && !pose.seat && displacement <= 1000.f * 1000.f &&
            (!c.recoveryTick || tick - c.recoveryTick >= rate)) {
            e.pose.x = pose.x;
            e.pose.y = pose.y;
            e.pose.z = pose.z;
            e.pose.yaw = pose.yaw;
            e.pose.health = std::min(e.pose.health, pose.health);
            e.pose.car = e.pose.seat = c.entryCar = 0;
            e.pose.ride = {};
            boarding.erase(id);
            c.recoveryTick = tick;
        }
        // Snap observers and invalidate samples queued before the correction.
        ++e.revision;
        return;
    }
    // Passenger seats are allocated only by Entry. During an approved takeover
    // the native front-row animation can report seat 1 before seat 0.
    bool granted = c.entryCar && tick - c.entryTick < rate * 8 && id == c.id;
    bool driverGrant = granted && !c.entrySeat;
    bool riderGrant = granted && c.entrySeat && c.entryCar == pose.car && c.entrySeat == pose.seat;
    if (pose.car && !riderGrant && (pose.car != e.pose.car || pose.seat != e.pose.seat) &&
        (!driverGrant || c.entryCar != pose.car || pose.seat > 1)) {
        ++e.revision;
        return;
    }
    auto &ride = pose.ride;
    if (ride.serial == e.pose.ride.serial)
        ride = e.pose.ride;
    else {
        auto v = entities.find(ride.car);
        bool enter = ride.action == Enter || ride.action == Hijack;
        if (e.kind != Player || v == entities.end() || v->second.kind != Vehicle ||
            v->second.world != e.world || ride.action == Evicted || !ride.action ||
            (enter ? (e.pose.car || e.pose.distance2(v->second.pose) > 64) : (e.pose.car != ride.car))) {
            ride = e.pose.ride;
        } else {
            boarding.erase(id);
            if (enter && granted && c.entrySeat && c.entryCar == ride.car && ride.door == c.entrySeat) {
                ride.action = Enter;
                // A passenger commits the selected seat without sliding to the wheel.
                ride.options = CommitEntry;
            } else if (enter && driverGrant && c.entryCar == ride.car) {
                ride.options |= CommitEntry;
                bool hijacking = ride.action == Hijack;
                ride.action = Enter;
                if (ride.door == 0 || (ride.door == 1 && (ride.options & 1 || hijacking || !pose.car)))
                    for (auto &[key, other] : entities)
                        if (key != id && other.pose.car == ride.car && !other.pose.seat)
                            ride.action = Hijack;
                boarding[id] = tick;
            } else if (enter) {
                ride = e.pose.ride;
            }
        }
    }
    if (pose.car) {
        auto car = entities.find(pose.car);
        if (e.kind != Player || car == entities.end() || car->second.world != c.world ||
            car->second.kind != Vehicle || pose.distance2(car->second.pose) > 400 ||
            (e.pose.car != pose.car && e.pose.distance2(car->second.pose) > 400)) {
            ++e.revision;
            return;
        }
        for (auto &[other, x] : entities)
            if (other != id && x.pose.car == pose.car && x.pose.seat == pose.seat) {
                if (pose.seat || !boarding.count(id) || tick == boarding.at(id) ||
                    tick - boarding.at(id) > rate * 6 || ride.action != Hijack || ride.car != pose.car ||
                    ride.door > 1 || pose.distance2(car->second.pose) > 64) {
                    ++e.revision;
                    return;
                }
                x.pose.ride = {x.pose.ride.serial + 1, pose.car, Evicted};
                x.pose.car = x.pose.seat = 0;
                // The victim reports the endpoint of the native exit.
                // Keep the last known position until that sample arrives.
                ++x.revision;
                boarding.erase(other);
            }
        if (!pose.seat || riderGrant)
            c.entryCar = 0;
        // The native slide across the front row visits seat 1 first.
        if (!pose.seat || ride.action != Hijack || ride.car != pose.car)
            boarding.erase(id);
    }
    if (e.kind == Vehicle && (pose.buttons & VehicleExploded)) {
        pose.health = 0;
        pose.buttons &= ~VehicleExploded; // step latches once for all destruction paths
    }
    pose.health = std::min(e.pose.health, pose.health);
    if (pose.car || !pose.health)
        pose.fall = Grounded;
    e.pose = pose;
}
void Server::disconnect(ENetPeer *peer) {
    auto it = clients.find(peer);
    if (it == clients.end())
        return;
    auto id = it->second.id;
    clients.erase(it);
    if (id) {
        dead.erase(id);
        fire("onLeave", id);
        remove(id);
    }
}
void Server::send(Connection &c) {
    for (auto i = c.sent.begin(); i != c.sent.end();) {
        auto it = entities.find(i->first);
        if (it == entities.end() || it->second.world != c.world) {
            Packet(Erase).put(i->first).send(c.peer);
            i = c.sent.erase(i);
        } else
            ++i;
    }
    for (auto &[id, e] : entities) {
        if (e.world != c.world || (e.kind == Player && !e.owner))
            continue;
        auto i = c.sent.find(id);
        if (i != c.sent.end() && i->second == e)
            continue;
        Packet(Upsert)
            .put(id)
            .put(e.kind)
            .put(e.model | (Id(e.variant) << 31))
            .put(e.owner)
            .put(e.revision)
            .put(e.weapon)
            .put(e.grant)
            .put(e.impact)
            .put(e.source)
            .put(e.item)
            .put(uint16_t(e.impulseX) | (Id(uint16_t(e.impulseZ)) << 16))
            .str(i == c.sent.end() ? e.name : "")
            .write(e.pose, e.kind, i == c.sent.end() ? nullptr : &i->second.pose)
            .send(c.peer);
        c.sent[id] = e;
    }
    unsigned remaining = 128;
    const auto &log = props[c.world].order;
    while (c.sceneryCursor < log.size()) {
        auto key = log[c.sceneryCursor++];
        Packet(Scenery).put(key.first).put(key.second).put(1).send(c.peer);
        if (!--remaining)
            break;
    }
    if (remaining && c.sceneryCursor == log.size())
        for (auto &[key, body] : props[c.world].bodies) {
            auto &known = c.propVersions[key];
            if (known == body.version)
                continue;
            Packet(PropMotion)
                .put(key.first)
                .put(key.second)
                .put(body.owner)
                .put(body.generation)
                .put(Id(body.force * 100.f + .5f))
                .rigid(body.pose)
                .send(c.peer);
            known = body.version;
            if (!--remaining)
                break;
        }
    Packet(EndTick).put(tick).send(c.peer);
}
// A region and a static instance index identify the same piece of scenery
// after streaming. Never send native addresses to another machine.
Id Server::propOwner(Id world, const Pose &at) const {
    float range = std::min(150.f, float(radius)), best = range * range;
    Id owner = 0;
    for (auto &[peer, c] : clients) {
        if (!c.id || c.world != world)
            continue;
        auto &a = entities.at(c.id);
        if (!a.owner || !a.pose.health || a.pose.seat)
            continue;
        auto v = entities.find(a.pose.car);
        bool driver = v != entities.end() && v->second.pose.health;
        float d = (driver ? v->second.pose : a.pose).distance2(at);
        if (d > range * range)
            continue;
        // Prefer drivers in the immediate collision area, even over a closer pedestrian.
        float score = driver && d < 25 * 25 ? d - 625 : d;
        if (score < best || (score == best && (!owner || c.id < owner))) {
            best = score;
            owner = c.id;
        }
    }
    return owner;
}
void Server::breakProp(Connection &c, Packet &packet) {
    auto world = packet.get();
    PropKey key{packet.get(), packet.get()};
    auto pos = packet.point();
    Id flags = packet.get();
    bool explosive = flags & 1, transient = flags & 2;
    Id force = packet.get();
    if (world != c.world || key.second >= 4096 || force > 10000000)
        return;
    auto &log = props[world];
    bool accepted = log.broken.count(key);
    if (!accepted && log.broken.size() < 32768 && propOwner(world, pos) == c.id) {
        if (flags & 4) {
            Id count = packet.get();
            if (!force || !count || count > MaxFragments || transient)
                return;
            Fragments pieces;
            for (Id i = 0; i < count; ++i) {
                Id slot = packet.get();
                auto pose = packet.rigid();
                if (!slot || slot > MaxFragments || pose.distance2(pos) > 400 ||
                    !pieces.emplace(slot, pose).second)
                    return;
            }
            // Commit the entire group together. At capacity leave the static
            // object broken without creating unsupervised physical replicas.
            if (log.bodies.size() + count <= 1024)
                for (auto &[slot, pose] : pieces)
                    log.bodies[fragmentKey(key, slot)] = {pose, float(force) / 100.f, c.id};
        } else if (force) {
            auto pose = packet.rigid();
            if (pose.distance2(pos) > 400)
                return;
            if (!transient) {
                if (log.bodies.size() < 1024)
                    log.bodies[key] = {pose, float(force) / 100.f, c.id};
            } else {
                // A shattered object has no single persistent body. Replay
                // its impact once on nearby clients, never on late joins.
                for (auto &[peer, other] : clients)
                    if (other.id && other.id != c.id && other.world == world &&
                        entities.at(other.id).pose.distance2(pos) < 10000)
                        Packet(Scenery)
                            .put(key.first)
                            .put(key.second)
                            .put(2)
                            .put(force)
                            .rigid(pose)
                            .send(peer);
            }
        }
        log.broken.insert(key);
        log.order.push_back(key);
        if (explosive) {
            Effect event{Blast, 0, pos.x, pos.y, pos.z};
            for (auto &[peer, other] : clients)
                if (other.id && other.id != c.id && other.world == world)
                    Packet(Playback).put(c.id).effect(event).send(peer);
            blast(world, c.id, pos);
        }
        return;
    }
    Packet(Scenery).put(key.first).put(key.second).put(accepted).send(c.peer);
}
void Server::entry(Connection &c, Packet &p) {
    Id world = p.get(), car = p.get(), seat = p.get(), door = p.get(), options = p.get();
    auto it = entities.find(car);
    auto &a = entities.at(c.id);
    if (world != c.world || seat > 3 || door > 8 || options > 3 || it == entities.end() ||
        it->second.kind != Vehicle || it->second.world != world || !it->second.pose.health || a.pose.car ||
        !a.owner || !a.pose.health || a.pose.distance2(it->second.pose) > 64)
        return;
    if (seat && seat != door)
        return;
    if (seat) {
        for (auto &[peer, other] : clients)
            if (other.id != c.id && other.entryCar == car && other.entrySeat == seat &&
                tick - other.entryTick < rate * 8)
                return;
    }
    if (seat)
        for (auto &[id, e] : entities)
            if (e.pose.car == car && e.pose.seat == seat)
                return;
    for (auto &[name, vm] : scripts)
        if (!vm->call(seat ? "onPassengerEnter" : "onDriverEnter", c.id, car, seat))
            return;
    if (!entities.count(car) || c.world != world || entities.at(car).world != world || a.pose.car ||
        !a.pose.health || !entities.at(car).pose.health)
        return;
    // Reserve only. The character remains on foot until the native entry completes.
    c.entryCar = car;
    c.entrySeat = seat;
    c.entryTick = tick;
    Packet(Entry).put(car).put(door).put(seat ? PassengerApproval : (options | CommitEntry)).send(c.peer);
}
void Server::blast(Id world, Id source, const Pose &center) {
    // Snapshot victims before invoking packages. Damage may destroy entities.
    std::map<Id, double> victims;
    for (auto &[id, e] : entities)
        if (e.world == world && e.pose.health && e.pose.distance2(center) < 8.5f * 8.5f)
            victims[id] = std::sqrt(e.pose.distance2(center));
    for (auto [id, d] : victims)
        if (entities.count(id) && entities.at(id).world == world)
            fire("onExplosionHit", id, source, d);
}
void Server::playback(Connection &c, Effect fx) {
    auto &actor = entities.at(c.id);
    Pose center{fx.x, fx.y, fx.z};
    if (fx.vehicle) {
        auto target = entities.find(fx.vehicle);
        if (fx.type != Round || target == entities.end() || target->second.kind != Vehicle ||
            target->second.world != c.world || actor.pose.distance2(target->second.pose) > 125 * 125)
            return;
        auto &car = target->second.pose;
        center.x += car.x;
        center.y += car.y;
        center.z += car.z;
    }
    if (!actor.owner || (!actor.pose.health && fx.type != Blast))
        return;
    if (fx.type == Crash) {
        auto vehicle = entities.find(fx.object);
        if (vehicle == entities.end() || vehicle->second.kind != Vehicle || vehicle->second.owner != c.id ||
            vehicle->second.world != c.world || actor.pose.car != fx.object || actor.pose.seat ||
            fx.dx <= 0 || fx.dx > .51f || fx.dy < 0 || fx.dy > 4.01f || fx.serial > 3 ||
            (lastCrash.count(fx.object) && tick - lastCrash.at(fx.object) < std::max(1u, rate / 4)))
            return;
        lastCrash[fx.object] = tick;
        // Use the authoritative car position and occupancy, never a client-supplied victim.
        auto &car = vehicle->second.pose;
        fx.x = car.x;
        fx.y = car.y;
        fx.z = car.z;
        std::vector<Id> riders;
        for (auto &[peer, other] : clients) {
            if (!other.id || other.world != c.world || other.id == c.id)
                continue;
            auto &occupant = entities.at(other.id).pose;
            if (occupant.car == fx.object && occupant.seat && occupant.health)
                riders.push_back(other.id);
            if (occupant.car == fx.object || occupant.distance2(car) < 2500)
                Packet(Playback).put(c.id).effect(fx).send(peer);
        }
        for (auto rider : riders)
            if (entities.count(rider) && entities.count(fx.object) &&
                entities.at(rider).pose.car == fx.object)
                fire("onPassengerCrash", rider, fx.object, double(fx.dx), double(fx.dy));
        return;
    }
    if (fx.type == RunOver) {
        // Only the victim's transition into HitByCarMode is conclusive.
        auto car = entities.find(fx.object);
        if (car == entities.end() || car->second.kind != Vehicle || car->second.world != c.world ||
            actor.pose.car || actor.pose.distance2(car->second.pose) > 144 ||
            (lastCollision.count(c.id) && tick - lastCollision.at(c.id) < rate))
            return;
        auto &p = car->second.pose;
        lastCollision[c.id] = tick;
        fire("onVehicleHit", c.id, fx.object, double(std::hypot(p.vx, p.vz)));
    } else if (fx.type == Blast) {
        auto flight = c.projectiles.find(fx.serial);
        if (flight == c.projectiles.end() || tick - flight->second.first > rate * 10 ||
            flight->second.second.distance2(center) > 400.f * 400.f)
            return;
        c.projectiles.erase(flight);
        blast(c.world, c.id, center);
    } else {
        if (actor.pose.distance2(center) > (fx.vehicle ? 225 : 64) || !actor.weapon || fx.object >= 15 ||
            (actor.weapon != fx.object + 1 && actor.pose.held != fx.object + 1) ||
            (era == Then) != (fx.object < 7) || (fx.type == Launch) != (fx.object == 6 || fx.object == 13))
            return;
        if (fx.vehicle)
            fire("onVehicleShot", fx.vehicle, c.id, fx.object);
        if (fx.type == Launch) {
            for (auto it = c.projectiles.begin(); it != c.projectiles.end();)
                if (tick - it->second.first > rate * 10)
                    it = c.projectiles.erase(it);
                else
                    ++it;
            if (!fx.serial || c.projectiles.count(fx.serial) || c.projectiles.size() >= 8 ||
                (!c.projectiles.empty() && tick - c.launchTick < rate / 5))
                return;
            c.launchTick = tick;
            c.projectiles[fx.serial] = {tick, center};
        }
    }
    for (auto &[peer, other] : clients)
        if (other.id && other.id != c.id && other.world == c.world && other.sent.count(c.id))
            Packet(Playback).put(c.id).effect(fx).send(peer);
}
void Server::step() {
    ++tick;

    for (auto &[p, c] : clients)
        if (c.id) {
            auto &e = entities.at(c.id);
            if (e.owner && e.pose.health == 0 && !dead.count(c.id)) {
                dead.insert(c.id);
                e.pose.car = e.pose.seat = 0;
                e.pose.ride = {};
                boarding.erase(c.id);
                fire("onDeath", c.id);
            }
        }
    fire("onTick", 1.0 / rate);
    std::vector<Id> destroyed;
    for (auto &[id, e] : entities)
        if (e.kind == Vehicle && !e.pose.health && !(e.pose.buttons & VehicleExploded)) {
            e.pose.buttons |= VehicleExploded;
            ++e.revision;
            destroyed.push_back(id);
        }
    for (auto id : destroyed)
        if (entities.count(id))
            blast(entities.at(id).world, id, entities.at(id).pose);
    for (auto &[id, e] : entities) {
        if (e.kind == Player) {
            if (e.pose.health > 0)
                dead.erase(id);
            continue;
        }
        Id selected = 0;
        int priority = 0;
        float best = float(radius) * radius;
        for (auto &[peer, c] : clients)
            if (c.id && c.world == e.world) {
                auto &player = entities.at(c.id);
                if (!player.owner || !player.pose.health)
                    continue;
                auto &p = player.pose;
                if (p.car == id && p.seat)
                    continue;
                int rank = p.car == id ? 2 : 0;
                float dist = p.distance2(e.pose);
                if (rank > priority || (rank == priority && dist < best)) {
                    priority = rank;
                    selected = c.id;
                    best = dist;
                }
            }
        if (!e.pose.health)
            selected = 0;
        if (!selected && e.kind == Vehicle)
            e.pose.vx = e.pose.vy = e.pose.vz = 0;
        if (e.owner != selected) {
            e.owner = selected;
            ++e.revision;
        }
    }
    for (auto &[world, log] : props)
        for (auto &[key, body] : log.bodies) {
            Id owner = propOwner(world, body.pose);
            if (owner == body.owner)
                continue;
            body.owner = owner;
            ++body.generation;
            ++body.version;
            if (!owner)
                body.pose.vx = body.pose.vy = body.pose.vz = body.pose.aimX = body.pose.aimY =
                    body.pose.aimZ = 0;
        }
    for (auto i = clients.begin(); i != clients.end();) {
        auto &c = (i++)->second;
        c.budget = 0;
        if (!c.id) {
            if (++c.waiting > 10 * rate) {
                enet_peer_disconnect_now(c.peer, 1);
                disconnect(c.peer);
            }
            continue;
        }
        if (c.peer->state != ENET_PEER_STATE_CONNECTED)
            continue;
        try {
            send(c);
        } catch (const std::runtime_error &) {
            enet_peer_disconnect_now(c.peer, 1);
            disconnect(c.peer);
        }
    }
    enet_host_flush(host);
}
void Server::run() {
    using Clock = std::chrono::steady_clock;
    std::signal(SIGINT, requestStop);
    std::signal(SIGTERM, requestStop);
    auto period = std::chrono::microseconds(1000000 / rate);
    auto next = Clock::now() + period;
    while (!stop) {
        auto now = Clock::now();
        if (now >= next) {
            step();
            next = std::max(next + period, now);
            continue;
        }
        ENetEvent ev{};
        int rc = enet_host_service(
            host, &ev, std::chrono::duration_cast<std::chrono::milliseconds>(next - now).count() + 1);
        if (rc < 0)
            throw std::runtime_error("ENet service failed");
        if (!rc)
            continue;
        if (ev.type == ENET_EVENT_TYPE_CONNECT)
            clients[ev.peer].peer = ev.peer;
        else if (ev.type == ENET_EVENT_TYPE_RECEIVE) {
            try {
                auto &c = clients.at(ev.peer);
                if (ev.packet->dataLength > 8192 || ++c.budget > 1200)
                    throw std::runtime_error("packet limit");
                Packet p(ev.packet);
                receive(c, p);
            } catch (const std::exception &err) {
                std::cerr << err.what() << '\n';
                disconnect(ev.peer);
                enet_peer_disconnect_now(ev.peer, 1);
            }
            enet_packet_destroy(ev.packet);
        } else
            disconnect(ev.peer);
    }
}
} // namespace mp
