#pragma once
#include "Protocol.h"
#include "Script.h"
#include <vector>
#include <deque>
namespace mp {
// The render cursor never feeds back into authoritative state or input.
struct Motion {
    Pose from, shown;
    std::deque<Pose> snapshots;
    double phase = 0;
    // Consume tick snapshots at a continuous rate. Keep a tick in reserve
    // for late packets instead of restarting a lerp on every arrival.
    void enqueue(const Pose &p) {
        if (snapshots.empty())
            snapshots.push_back(shown);
        snapshots.push_back(p);
        if (snapshots.size() > 5) {
            snapshots.pop_front();
            phase = 0;
        }
    }
    // A vehicle already interpolates from the previous server tick. Don't
    // hold a second full tick in reserve. Drain bursts gradually and stop
    // at the newest confirmed pose if the next packet is late.
    const Pose &vehicle(double ticks) {
        phase = std::max(0., phase);
        if (snapshots.size() > 2)
            ticks *= 1.10;
        return buffered(ticks);
    }
    const Pose &buffered(double ticks) {
        if (snapshots.size() < 2)
            return shown;
        phase = std::min(double(snapshots.size() - 1), phase + ticks * (snapshots.size() > 3 ? 1.05 : 1.0));
        if (phase < 0)
            return shown;
        while (phase >= 1 && snapshots.size() > 1) {
            snapshots.pop_front();
            phase -= 1;
        }
        if (snapshots.size() == 1)
            return shown = snapshots.front();
        from = snapshots.front();
        age = 0;
        return advance(snapshots[1], phase);
    }
    double age = 0;
    void start(const Pose &p) {
        snapshots.clear();
        phase = -1;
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
        shown.vy = mix(from.vy, to.vy);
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
    virtual bool displayedPosition(Id, Pose &) { return false; }
    virtual void propMotion(PropKey, const LooseProp &) {}
    virtual void debris(PropKey, const LooseProp &) {}
    virtual void scenery(PropKey, bool) {}
    virtual void driveSeat(Id, Id, Id) {}
    virtual void playback(Id, const Effect &) {}
    virtual void reset() {}
    virtual void erase(Id) {}
    virtual void apply(const Entity &, Id, const Motion * = nullptr) {}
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
    void breakProp(PropKey key, const Pose &pos, const LooseProp *body = nullptr, bool explosive = false,
                   bool transient = false, const Fragments &pieces = {});
    void moveProp(PropKey key, Id generation, const Pose &pose);
    Id tickRate() const { return rate; }
    void emit(const Effect &e);
    void update(double dt);
    void send(const std::string &, const std::string &, const std::string &);
};
} // namespace mp
