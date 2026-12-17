#include "mp/Session.h"
namespace mp {
Session::Session(Game &g, const std::string &address, int port, const std::string &name, Id era)
    : game(g), username(name), era(era) {
    ENetAddress a{};
    a.port = port;
    if (enet_address_set_host(&a, address.c_str()) != 0)
        throw std::runtime_error("Unknown server");
    host = enet_host_create(nullptr, 1, 1, 0, 0);
    if (!host)
        throw std::runtime_error("Cannot start ENet");
    host->maximumPacketSize = ScriptLimit + 128;
    server = enet_host_connect(host, &a, 1, Protocol);
    if (!server) {
        enet_host_destroy(host);
        throw std::runtime_error("Cannot connect");
    }
}
Session::~Session() {
    if (server)
        enet_peer_disconnect_now(server, 0);
    enet_host_destroy(host);
    scripts.clear();
    game.reset();
}
void Session::send(const std::string &package, const std::string &tag, const std::string &data) {
    if (self && tag.size() <= 48 && data.size() <= PayloadLimit)
        Packet(Custom).str(package).str(tag).str(data).send(server);
}
int Session::api(void *context, Script &vm, const char *key, lua_State *L) {
    auto &c = *static_cast<Session *>(context);
    std::string_view op(key);
    if (op == "send") {
        size_t a, b;
        auto tag = luaL_checklstring(L, 1, &a);
        auto data = luaL_checklstring(L, 2, &b);
        if (a > 48 || b > PayloadLimit)
            return luaL_error(L, "packet too large");
        c.send(vm.name, {tag, a}, {data, b});
        return 0;
    }
    if (op == "pushInputBlocker") {
        if (c.blockers.size() >= 64)
            return luaL_error(L, "blocker limit");
        c.blockers.push_back({c.nextBlocker++, &vm});
        lua_pushinteger(L, c.blockers.back().first);
        return 1;
    }
    if (op == "popInputBlocker") {
        Id token = Id(luaL_optinteger(L, 1, 0));
        for (auto i = c.blockers.rbegin(); i != c.blockers.rend(); ++i)
            if (i->second == &vm && (!token || i->first == token)) {
                c.blockers.erase(std::next(i).base());
                break;
            }
        return 0;
    }
    if (op == "inputBlocked") {
        lua_pushboolean(L, !c.blockers.empty());
        return 1;
    }
    if (op == "textInput" && (c.blockers.empty() || c.blockers.back().second != &vm))
        return 0;
    if (op == "entityPosition") {
        auto i = c.scene.find(Id(luaL_checkinteger(L, 1)));
        if (i == c.scene.end())
            return 0;
        Pose displayed;
        const auto &p = c.game.displayedPosition(i->first, displayed) ? displayed : i->second.pose;
        for (float v : {p.x, p.y, p.z})
            lua_pushnumber(L, v);
        return 3;
    }
    if (op == "variant") {
        auto it = c.scene.find(Id(luaL_checkinteger(L, 1)));
        if (it == c.scene.end())
            return 0;
        lua_pushboolean(L, it->second.variant);
        return 1;
    }
    if (op == "era") {
        lua_pushinteger(L, c.era);
        return 1;
    }
    if (op == "playerId") {
        lua_pushinteger(L, c.self);
        return 1;
    }
    if (op == "instance") {
        lua_pushinteger(L, c.world);
        return 1;
    }
    if (op == "players") {
        lua_newtable(L);
        for (auto &[id, e] : c.scene)
            if (e.kind == Player) {
                lua_pushstring(L, e.name.c_str());
                lua_rawseti(L, -2, id);
            }
        return 1;
    }
    if (op == "entityModel" || op == "entityHealth") {
        auto it = c.scene.find(Id(luaL_checkinteger(L, 1)));
        if (it == c.scene.end())
            return 0;
        if (op == "entityModel")
            lua_pushinteger(L, it->second.model);
        else
            lua_pushnumber(L, it->second.pose.health);
        return 1;
    }
    return c.game.api(key, L);
}
void Session::receive(Packet &p) {
    Id type = p.get();
    if (type == Welcome) {
        p.require(!self && p.get() == Protocol);
        self = p.get();
        rate = p.get();
        p.require(self && rate && rate <= 60 && p.get() == era);
        return;
    }
    p.require(self != 0);
    if (type == Package) {
        auto name = p.read(48), code = p.read(ScriptLimit);
        p.require(!tick && !scripts.count(name) && scripts.size() < 32);
        auto &vm = scripts[name];
        vm = std::make_unique<Script>(name, this, api);
        vm->bind({"send",
                  "variant",
                  "era",
                  "playerId",
                  "instance",
                  "keyPressed",
                  "notify",
                  "setTime",
                  "localVehicle",
                  "localNpc",
                  "destroyLocal",
                  "position",
                  "players",
                  "entityModel",
                  "entityHealth",
                  "createMarker",
                  "destroyMarker",
                  "attachMarker",
                  "setMarkerPosition",
                  "setMarkerName",
                  "setMarkerShape",
                  "menuCancelled",
                  "drawText",
                  "drawRect",
                  "drawEntityText",
                  "keyDown",
                  "screenSize",
                  "worldToScreen",
                  "entityPosition",
                  "pushInputBlocker",
                  "popInputBlocker",
                  "inputBlocked",
                  "textInput"});
        vm->load(code);
        return;
    }
    if (type == Reset) {
        world = p.get();
        scene.clear();
        blockers.clear();
        last.clear();
        motion.clear();
        game.reset();
        for (auto &[n, vm] : scripts)
            vm->call("onInstance", world);
    } else if (type == Erase) {
        auto id = p.get();
        scene.erase(id);
        last.erase(id);
        motion.erase(id);
        game.erase(id);
    } else if (type == Upsert) {
        Entity e;
        e.id = p.get();
        e.kind = p.get();
        e.world = world;
        e.model = p.get();
        e.variant = (e.model >> 31) != 0;
        e.model &= 0x7fffffff;
        e.owner = p.get();
        e.revision = p.get();
        e.weapon = p.get();
        e.grant = p.get();
        e.impact = p.get();
        e.source = p.get();
        e.item = p.get();
        auto impulse = p.get();
        e.impulseX = int16_t(impulse);
        e.impulseZ = int16_t(impulse >> 16);
        p.require(e.item <= 15 && std::abs(int(e.impulseX)) <= 1000 && std::abs(int(e.impulseZ)) <= 1000);
        auto prev = scene.find(e.id);
        e.name = p.read(32);
        if (prev != scene.end())
            e.name = prev->second.name;
        e.pose = p.pose(e.kind, prev == scene.end() ? nullptr : &prev->second.pose);
        p.require(e.revision && e.id && e.id < 0x80000000 && validModel(e.kind, e.model) && e.weapon <= 15 &&
                  (e.kind != Player || e.owner == e.id) && (e.id != self || e.kind == Player) &&
                  (!scene.count(e.id) || scene.at(e.id).kind == e.kind) &&
                  (scene.count(e.id) || scene.size() < 1200));
        auto &cursor = motion[e.id];
        if (prev == scene.end() || prev->second.revision != e.revision || prev->second.owner != e.owner ||
            prev->second.model != e.model || prev->second.pose.car != e.pose.car ||
            prev->second.pose.seat != e.pose.seat || prev->second.pose.distance2(e.pose) > 225 ||
            !e.pose.health || !e.owner || e.owner == self)
            cursor.start(e.pose);
        else
            cursor.aim();
        scene[e.id] = e;
    } else if (type == Entry) {
        Id car = p.get(), door = p.get(), options = p.get();
        if (scene.count(car) && scene.at(car).kind == Vehicle && door <= 8 && options <= PassengerApproval &&
            blockers.empty())
            game.driveSeat(car, door, options);
    } else if (type == Scenery) {
        PropKey key{p.get(), p.get()};
        p.require(key.second < 4096);
        auto action = p.get();
        p.require(action <= 2);
        if (action == 2) {
            LooseProp burst;
            burst.force = float(p.get()) / 100.f;
            p.require(burst.force <= 100000);
            burst.pose = p.rigid();
            game.debris(key, burst);
        }
        game.scenery(key, action != 0);
    } else if (type == PropMotion) {
        PropKey key{p.get(), p.get()};
        LooseProp state;
        state.owner = p.get();
        state.generation = p.get();
        state.force = float(p.get()) / 100.f;
        p.require(fragmentSlot(key) <= MaxFragments && state.force <= 100000);
        state.pose = p.rigid();
        game.propMotion(key, state);
    } else if (type == Playback) {
        Id id = p.get();
        auto ev = p.effect();
        if (scene.count(id) && id != self)
            game.playback(id, ev);
    } else if (type == EndTick) {
        tick = p.get();
        for (auto &[id, e] : scene)
            if (e.kind == Vehicle && e.owner && e.owner != self)
                motion.at(id).enqueue(e.pose);
        for (auto &[name, vm] : scripts)
            vm->call("onTick", 1.0 / rate);
    } else if (type == Custom) {
        auto name = p.read(48), tag = p.read(48), data = p.read(PayloadLimit);
        if (scripts.count(name))
            scripts.at(name)->call("onPacket", tag, data);
    } else
        throw std::runtime_error("Unknown server message");
}
bool Session::requestEntry(Id car, Id seat, Id door, Id options) {
    if (!self || !server || !blockers.empty())
        return false;
    for (auto &[name, vm] : scripts)
        if (!vm->call(seat ? "onPassengerEnter" : "onDriverEnter", self, car, seat))
            return false;
    Packet(Entry).put(world).put(car).put(seat).put(door).put(options).send(server);
    return true;
}
void Session::breakProp(PropKey key, const Pose &pos, const LooseProp *body, bool explosive, bool transient,
                        const Fragments &pieces) {
    if (!self || !server || key.second >= 4096 || !pos.valid())
        return;
    Packet p(Scenery);
    p.put(world)
        .put(key.first)
        .put(key.second)
        .point(pos)
        .put(Id(explosive) | (pieces.empty() ? Id(transient) << 1 : 4));
    if (!pieces.empty()) {
        if (!body || !std::isfinite(body->force) || pieces.size() > MaxFragments)
            return;
        p.put(Id(std::clamp(body->force * 100.f, 1.f, 10000000.f))).put(Id(pieces.size()));
        for (auto &[slot, pose] : pieces) {
            if (!slot || slot > MaxFragments || !pose.valid() || pose.distance2(pos) > 400)
                return;
            p.put(slot).rigid(pose);
        }
    } else if (body && body->pose.valid() && std::isfinite(body->force))
        p.put(Id(std::clamp(body->force * 100.f, 1.f, 10000000.f))).rigid(body->pose);
    else
        p.put(0);
    p.send(server);
}
void Session::moveProp(PropKey key, Id generation, const Pose &pose) {
    if (self && server && fragmentSlot(key) <= MaxFragments && pose.valid())
        Packet(PropMotion).put(world).put(key.first).put(key.second).put(generation).rigid(pose).send(server);
}
void Session::emit(const Effect &e) {
    if (server && self && e.valid())
        Packet(Playback).put(world).effect(e).send(server);
}
void Session::update(double dt) {
    ENetEvent ev{};
    for (int i = 0; i < 4096; i++) {
        int rc = enet_host_service(host, &ev, 0);
        if (!rc)
            break;
        if (rc < 0)
            throw std::runtime_error("Network failure");
        if (ev.type == ENET_EVENT_TYPE_CONNECT)
            Packet(Hello).put(Protocol).put(era).str(username).send(server);
        else if (ev.type == ENET_EVENT_TYPE_RECEIVE) {
            std::unique_ptr<ENetPacket, decltype(&enet_packet_destroy)> guard(ev.packet, enet_packet_destroy);
            Packet p(ev.packet);
            receive(p);
        } else {
            server = nullptr;
            throw std::runtime_error("Server disconnected");
        }
    }
    if (!self)
        return;
    auto render = [&](const Entity &e) {
        if (e.owner == self || !e.owner)
            return game.apply(e, self);
        Entity view = e;
        auto &cursor = motion.at(e.id);
        view.pose = e.kind == Vehicle ? cursor.vehicle(dt * rate) : cursor.advance(e.pose, dt * rate);
        game.apply(view, self, e.kind == Vehicle ? &cursor : nullptr);
    };
    // Materialize cars first so passengers can resolve their seat immediately.
    for (auto &[id, e] : scene)
        if (e.kind == Vehicle)
            render(e);
    for (auto &[id, e] : scene)
        if (e.kind != Vehicle)
            render(e);
    for (auto &[name, vm] : scripts)
        vm->call("onFrame", dt);
    for (auto &[name, vm] : scripts)
        vm->call("onRender", dt);
    blockers.erase(std::remove_if(blockers.begin(), blockers.end(), [](auto &b) { return b.second->failed; }),
                   blockers.end());
    elapsed += dt;
    if (elapsed < 1.0 / rate)
        return;
    elapsed = std::fmod(elapsed, 1.0 / rate);
    for (auto &[id, e] : scene) {
        if (e.owner != self)
            continue;
        Entity copy = e;
        if (!game.sample(e, copy.pose) || !copy.pose.valid())
            continue;
        if (last.count(id) && last.at(id) == copy)
            continue;
        Packet(Input)
            .put(id)
            .put(e.revision)
            .write(copy.pose, e.kind,
                   last.count(id) && last.at(id).revision == e.revision ? &last.at(id).pose : nullptr)
            .send(server);
        last[id] = copy;
    }
    enet_host_flush(host);
}
} // namespace mp
