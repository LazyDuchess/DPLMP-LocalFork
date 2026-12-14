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
            vm->bind({"createInstance", "deleteInstance", "movePlayer", "instance", "spawn", "teleport",
                      "vehicle", "npc", "destroy", "position", "send", "name", "equip", "health", "damage",
                      "owner", "players", "era"});
            vm->load(server);
        }
    }
}
// The launcher needs the level before DPL initializes. No player slot or Lua
// join event is allocated for this unconnected query on the game port.
template <Id Era> static int ENET_CALLBACK queryEra(ENetHost *host, void *) {
    constexpr char query[] = "DPLMP/4 ERA?";
    if (host->receivedDataLength != sizeof(query) - 1 ||
        std::memcmp(host->receivedData, query, sizeof(query) - 1) != 0)
        return 0;
    enet_uint8 reply[] = {
        'D', 'P', 'L', 'M', 'P', '/', '4', ' ', Era == Then ? '7' : '0', Era == Then ? '8' : '6'};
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
            c.world = world;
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
        s.boarding.erase(id);
        s.lastCollision.erase(id);
        e.pose = coords(L, 3);
        e.model = model;
        e.owner = id;
        e.weapon = 0;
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
    if (published->second.pose.distance2(pose) > step * step) {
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
            if (enter) {
                ride.action = Enter;
                if (ride.door == 0)
                    for (auto &[key, other] : entities)
                        if (key != id && other.pose.car == ride.car && !other.pose.seat)
                            ride.action = Hijack;
                boarding[id] = tick;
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
                    ride.door || pose.distance2(car->second.pose) > 64) {
                    ++e.revision;
                    return;
                }
                x.pose.ride = {x.pose.ride.serial + 1, pose.car, Evicted};
                x.pose.car = x.pose.seat = 0;
                auto &parked = car->second.pose;
                x.pose.x = parked.x - 2.f * std::cos(parked.yaw);
                x.pose.z = parked.z + 2.f * std::sin(parked.yaw);
                x.pose.y = parked.y;
                ++x.revision;
                boarding.erase(other);
            }
        boarding.erase(id);
    }
    if (e.kind == Player && e.pose.car && !pose.car) {
        c.exitedCar = e.pose.car;
        c.exitTick = tick;
    }
    pose.health = std::min(e.pose.health, pose.health);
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
            .put(e.model)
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
    Packet(EndTick).put(tick).send(c.peer);
}
// Sweep from the previous published center to this tick's center. Use
// measured displacement as a second check against parked cars and warps.
void Server::collisions() {
    struct Contact {
        Id player, car;
        float speed;
    };
    std::vector<Contact> contacts;
    for (auto &[peer, c] : clients) {
        if (!c.id)
            continue;
        auto &victim = entities.at(c.id);
        if (!victim.owner || !victim.pose.health || victim.pose.car ||
            (lastCollision.count(c.id) && tick - lastCollision.at(c.id) < rate))
            continue;
        for (auto &[id, old] : c.sent) {
            // A departing player can still be inside the moving car's footprint.
            if (id == c.exitedCar && tick - c.exitTick <= rate / 2)
                continue;
            if (old.kind != Vehicle || !entities.count(id))
                continue;
            auto &car = entities.at(id);
            auto &p = car.pose;
            if (!car.owner || !p.health || car.world != victim.world || car.revision != old.revision)
                continue;
            float dx = p.x - old.pose.x, dz = p.z - old.pose.z, d2 = dx * dx + dz * dz;
            float speed = std::hypot(p.vx, p.vz);
            if (speed < 4 || d2 < 0.0001f || d2 > std::pow(2 + speed * 3 / rate, 2) ||
                dx * p.vx + dz * p.vz <= 0)
                continue;
            float x = victim.pose.x - old.pose.x, z = victim.pose.z - old.pose.z;
            float t = std::clamp((x * dx + z * dz) / d2, 0.f, 1.f);
            float y = old.pose.y + t * (p.y - old.pose.y);
            if (std::abs(y - victim.pose.y) > 1.7f || std::hypot(x - t * dx, z - t * dz) > 1.4f)
                continue;
            contacts.push_back({c.id, id, speed});
            lastCollision[c.id] = tick;
            break;
        }
    }
    for (auto hit : contacts)
        fire("onVehicleHit", hit.player, hit.car, double(hit.speed));
}
void Server::step() {
    ++tick;
    collisions();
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
                int rank = p.car == id ? (p.seat == 0 ? 2 : 1) : 0;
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
            e.pose.vx = e.pose.vz = 0;
        if (e.owner != selected) {
            e.owner = selected;
            ++e.revision;
        }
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
