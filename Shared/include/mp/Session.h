#pragma once
#include "Protocol.h"
#include "Script.h"
#include <vector>
namespace mp {
// The render cursor never feeds back into authoritative state or input.
struct Motion {
    Pose from, shown;
    double age = 0;
    void start(const Pose &p) {
        from = shown = p;
        age = 0;
    }
    void aim() {
        from = shown;
        age = 0;
    }
    const Pose &advance(const Pose &to, double ticks) {
        age = std::min(1., age + ticks);
        shown = to;
        if (age >= 1)
            return shown;
        const float t = float(age);
        auto mix = [t](float a, float b) { return a + (b - a) * t; };
        shown.x = mix(from.x, to.x);
        shown.y = mix(from.y, to.y);
        shown.z = mix(from.z, to.z);
        shown.vx = mix(from.vx, to.vx);
        shown.vz = mix(from.vz, to.vz);
        if (from.actions & to.actions & Aim) {
            shown.aimX = mix(from.aimX, to.aimX);
            shown.aimY = mix(from.aimY, to.aimY);
            shown.aimZ = mix(from.aimZ, to.aimZ);
        }
        shown.controls = 0;
        for (int i = 0; i < 32; i += 8) {
            float v = mix(int8_t(from.controls >> i), int8_t(to.controls >> i));
            shown.controls |= Id(uint8_t(std::lround(v))) << i;
        }
        auto delta = [](float a, float b) { return std::remainder(b - a, 6.28318530718f); };
        float x = delta(from.pitch, to.pitch), y = delta(from.yaw, to.yaw), z = delta(from.roll, to.roll);
        // glm::eulerAngles flips both outer axes when crossing vertical pitch.
        constexpr float pi = 3.14159265f;
        float u = delta(from.pitch, to.pitch + pi), v = delta(from.yaw, pi - to.yaw),
              w = delta(from.roll, to.roll + pi);
        if (u * u + v * v + w * w < x * x + y * y + z * z) {
            x = u;
            y = v;
            z = w;
        }
        shown.pitch = from.pitch + t * x;
        shown.yaw = from.yaw + t * y;
        shown.roll = from.roll + t * z;
        return shown;
    }
};
struct Game {
    virtual ~Game() = default;
    virtual void scenery(PropKey, bool) {}
    virtual void driveSeat(Id, Id, Id) {}
    virtual void playback(Id, const Effect &) {}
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
    std::map<Id, Motion> motion;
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
    std::vector<std::pair<Id, Script *>> blockers;
    Id nextBlocker = 1;
    bool requestEntry(Id car, Id seat, Id door, Id options);
    void breakProp(PropKey key, const Pose &pos);
    void emit(const Effect &e);
    void update(double dt);
    void send(const std::string &, const std::string &, const std::string &);
};
} // namespace mp
