#pragma once
#include "mp/Protocol.h"
#include "mp/Script.h"
#include <set>
#include <filesystem>
namespace mp {
struct Connection {
    ENetPeer *peer = nullptr;
    Id id = 0, world = 0, budget = 0, waiting = 0;
    std::string name;
    Id exitedCar = 0, exitTick = 0;
    Scene sent;
    std::map<Id, Id> lastStrike;
};
class Server {
    std::map<ENetPeer *, Connection> clients;
    std::map<std::string, std::string> downloads;
    Scripts scripts;
    Scene entities;
    std::map<Id, Id> boarding, lastCollision;
    void collisions();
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
