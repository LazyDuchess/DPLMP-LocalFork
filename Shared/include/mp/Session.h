#pragma once
#include "Protocol.h"
#include "Script.h"
namespace mp {
struct Game {
    virtual ~Game() = default;
    virtual void reset() {}
    virtual void erase(Id) {}
    virtual void apply(const Entity &, Id) {}
    virtual bool sample(const Entity &, Pose &) { return false; }
    virtual int api(const char *, lua_State *) { return 0; }
};
class Session {
    Game &game;
    std::string username;
    ENetHost *host = nullptr;
    ENetPeer *server = nullptr;
    Scene last;
    double elapsed = 0;
    Id rate = 20;
    const Id era;
    static int api(void *, Script &, const char *, lua_State *);
    void receive(Packet &);

  public:
    Scene scene;
    Scripts scripts;
    Id self = 0, world = 0, tick = 0;
    Session(Game &, const std::string &, int, const std::string &, Id era);
    ~Session();
    Session(const Session &) = delete;
    void update(double dt);
    void send(const std::string &, const std::string &, const std::string &);
};
} // namespace mp
