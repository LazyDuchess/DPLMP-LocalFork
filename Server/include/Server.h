#pragma once
#include "mp/Protocol.h"
#include "mp/Script.h"
#include <set>
#include <vector>
#include <filesystem>
namespace mp {
struct Connection {
    ENetPeer *peer = nullptr;
    Id id = 0, world = 0, budget = 0, waiting = 0;
    std::string name;
    Id launchTick = 0;
    std::map<Id, std::pair<Id, Pose>> projectiles;
    Scene sent;
    Id entrySeat = 0, entryCar = 0, entryTick = 0, recoveryTick = 0;
    size_t sceneryCursor = 0;
    std::map<PropKey, Id> propVersions;
    std::map<Id, Id> lastStrike;
};
class Server {
    std::map<ENetPeer *, Connection> clients;
    std::map<std::string, std::string> downloads;
    Scripts scripts;
    Scene entities;
    std::map<Id, Id> boarding, lastCollision, lastCrash;
    struct SceneryLog {
        std::set<PropKey> broken;
        std::vector<PropKey> order;
        std::map<PropKey, LooseProp> bodies;
    };
    std::map<Id, SceneryLog> props;
    void entry(Connection &, Packet &);
    Id propOwner(Id, const Pose &) const;
    void breakProp(Connection &, Packet &);
    void blast(Id world, Id source, const Pose &center);
    void playback(Connection &, Effect);
    std::set<Id> worlds{0};
    std::set<Id> dead;
    Id era = Now;
    Id nextWorld = 1, nextId = 1, tick = 0, rate = 20, radius = 150, port = 7126, capacity = 32;
    ENetHost *host = nullptr;
    void load(const std::filesystem::path &);
    void receive(Connection &, Packet &);
    void disconnect(ENetPeer *);
    void move(Id, Id);
    void remove(Id);
    void send(Connection &);
    void step();
    static int api(void *, Script &, const char *, lua_State *);
    template <typename... T> void fire(const char *event, T... args) {
        for (auto &[name, vm] : scripts)
            vm->call(event, args...);
    }

  public:
    explicit Server(const std::filesystem::path &);
    ~Server();
    void run();
};
} // namespace mp
