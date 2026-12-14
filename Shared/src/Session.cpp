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
    if (op == "playerId") {
        lua_pushinteger(L, c.self);
        return 1;
    }
    if (op == "instance") {
        lua_pushinteger(L, c.world);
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
        vm->bind({"send", "playerId", "instance", "keyPressed", "notify", "setTime", "localVehicle",
                  "localNpc", "destroyLocal", "position"});
        vm->load(code);
        return;
    }
    if (type == Reset) {
        world = p.get();
        scene.clear();
        last.clear();
        game.reset();
        for (auto &[n, vm] : scripts)
            vm->call("onInstance", world);
    } else if (type == Erase) {
        auto id = p.get();
        scene.erase(id);
        last.erase(id);
        game.erase(id);
    } else if (type == Upsert) {
        Entity e;
        e.id = p.get();
        e.kind = p.get();
        e.world = world;
        e.model = p.get();
        e.owner = p.get();
        e.revision = p.get();
        e.weapon = p.get();
        e.grant = p.get();
        e.pose = p.pose();
        p.require(e.revision && e.id && e.id < 0x80000000 && validModel(e.kind, e.model) && e.weapon <= 15 &&
                  (e.kind != Player || e.owner == e.id) && (e.id != self || e.kind == Player) &&
                  (!scene.count(e.id) || scene.at(e.id).kind == e.kind) &&
                  (scene.count(e.id) || scene.size() < 1200));
        scene[e.id] = e;
    } else if (type == EndTick) {
        tick = p.get();
        for (auto &[name, vm] : scripts)
            vm->call("onTick", 1.0 / rate);
    } else if (type == Custom) {
        auto name = p.read(48), tag = p.read(48), data = p.read(PayloadLimit);
        if (scripts.count(name))
            scripts.at(name)->call("onPacket", tag, data);
    } else
        throw std::runtime_error("Unknown server message");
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
    // Materialize cars first so passengers can resolve their seat immediately.
    for (auto &[id, e] : scene)
        if (e.kind == Vehicle)
            game.apply(e, self);
    for (auto &[id, e] : scene)
        if (e.kind != Vehicle)
            game.apply(e, self);
    for (auto &[name, vm] : scripts)
        vm->call("onFrame", dt);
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
        Packet(Input).put(id).put(e.revision).write(copy.pose).send(server);
        last[id] = copy;
    }
    enet_host_flush(host);
}
} // namespace mp
