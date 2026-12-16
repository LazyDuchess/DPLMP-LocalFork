#pragma once
#include <enet.h>
#include <cmath>
#include <array>
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <map>
#include <string>
#include <stdexcept>

namespace mp {
using Id = uint32_t;
constexpr Id Protocol = 0x44504c09, ScriptLimit = 65536, PayloadLimit = 4096;
constexpr Id Then = 1978, Now = 2006;
constexpr int levelForEra(Id era) { return era == Then ? 7 : 24; }
enum Message : Id {
    Hello,
    Welcome,
    Package,
    Reset,
    Upsert,
    Erase,
    Input,
    Custom,
    EndTick,
    Playback,
    Entry,
    Scenery,
    PropMotion
};
enum Kind : Id { Player = 1, Vehicle, Npc };
// Only non-stock panels are transmitted. The fourth column of each
// affine transform is implicit. Components are in units of 1/1024.
struct Panel {
    std::array<int16_t, 12> matrix{};
    bool detached = false;
    bool transformed = true, worldSpace = false;
    uint8_t crush = 0, bend = 0, material = 0;
    bool operator==(const Panel &b) const {
        return matrix == b.matrix && detached == b.detached && transformed == b.transformed &&
               worldSpace == b.worldSpace && crush == b.crush && bend == b.bend && material == b.material;
    }
};
using Panels = std::map<Id, Panel>;
constexpr Id VehicleExploded = 16;
enum Action : Id { Strafe = 1, Scared = 2, Crouch = 4, Duck = 8, Aim = 16, Reload = 32 };
// Entry and exit commands are latched until replaced. A serial prevents a
// repeated snapshot from restarting the animation.
enum EntryOption : Id { TakeDriverSeat = 1, CommitEntry = 2, PassengerApproval = 4 };
enum Ride : Id { Enter = 1, Hijack = 2, Leave = 3, Bail = 4, Evicted = 5 };
struct Transition {
    Id serial = 0, car = 0, action = 0, door = 0, options = 0;
    bool operator==(const Transition &b) const {
        return serial == b.serial && car == b.car && action == b.action && door == b.door &&
               options == b.options;
    }
};
// The two fall clips recover into idle and locomotion respectively.
// Keep the variant on landing for observers that missed the airborne tick.
enum FallPhase : Id { Grounded, FallIdle, FallMoving, LandIdle, LandMoving };
struct Pose {
    float x = 0, y = 0, z = 0, yaw = 0, health = 1;
    Id car = 0, seat = 0;
    float pitch = 0, roll = 0;
    Id controls = 0, buttons = 0;
    Panels panels;
    Id actions = 0, held = 0, shots = 0, reloads = 0, strike = 0, target = 0;
    float vx = 0, vy = 0, vz = 0, aimX = 0, aimY = 0, aimZ = 0;
    Transition ride;
    Id fall = Grounded;
    bool valid() const {
        if (ride.action > Evicted || ride.door > 8 || ride.options > 3)
            return false;
        if (fall > LandMoving || actions > 63 || held > 15 || buttons > 31 || std::abs(vx) > 100 ||
            std::abs(vz) > 100 ||
            !(std::abs(vy) <= 100 && std::isfinite(vx) && std::isfinite(vz) && std::abs(aimX) < 30000 &&
              std::abs(aimY) < 30000 && std::abs(aimZ) < 30000))
            return false;
        return std::abs(x) < 20000 && std::abs(y) < 20000 && std::abs(z) < 20000 && std::abs(yaw) < 100 &&
               health >= 0 && health <= 1 && seat <= 8 && std::abs(pitch) <= 4 && std::abs(roll) <= 4;
    }
    bool operator==(const Pose &b) const {
        return fall == b.fall && ride == b.ride && x == b.x && y == b.y && z == b.z && yaw == b.yaw &&
               health == b.health && car == b.car && seat == b.seat && pitch == b.pitch && roll == b.roll &&
               controls == b.controls && buttons == b.buttons && panels == b.panels && actions == b.actions &&
               held == b.held && shots == b.shots && reloads == b.reloads && strike == b.strike &&
               target == b.target && vx == b.vx && vy == b.vy && vz == b.vz && aimX == b.aimX &&
               aimY == b.aimY && aimZ == b.aimZ;
    }
    float distance2(const Pose &b) const {
        return (x - b.x) * (x - b.x) + (y - b.y) * (y - b.y) + (z - b.z) * (z - b.z);
    }
};
struct Entity {
    Id id = 0, kind = 0, world = 0, model = 0, owner = 0, revision = 1, weapon = 0;
    Pose pose;
    Id grant = 0;
    bool variant = false;
    std::string name;
    Id impact = 0, source = 0, item = 0;
    // Horizontal vehicle velocity, in tenths of a world unit per second.
    int16_t impulseX = 0, impulseZ = 0;
    bool operator==(const Entity &b) const {
        return revision == b.revision && owner == b.owner && pose == b.pose && weapon == b.weapon &&
               variant == b.variant && grant == b.grant && impact == b.impact;
    }
};
using PropKey = std::pair<Id, Id>;
// The low twelve bits address the region's static mask. Slot zero is the
// original body. Number the other physical pieces by their creation order.
constexpr Id MaxFragments = 20;
inline PropKey staticProp(PropKey key) { return {key.first, key.second & 4095}; }
inline PropKey fragmentKey(PropKey key, Id slot) {
    return {key.first, staticProp(key).second | (slot << 12)};
}
inline Id fragmentSlot(PropKey key) { return key.second >> 12; }
using Fragments = std::map<Id, Pose>;
// Physical scenery uses the static region/index for identity. aimXYZ holds
// angular velocity here. No native pointers or physics handles cross the wire.
struct LooseProp {
    Pose pose;
    float force = 0;
    Id owner = 0, generation = 1, version = 1;
};
using Scene = std::map<Id, Entity>;
inline bool validModel(Id kind, Id model) {
    return kind == Vehicle ? model <= 97 && model != 55 : (kind == Npc || kind == Player) && model <= 205;
}
// One-shot actions are reliable, ordered and never interpolated or replayed on join.
enum EffectType : Id { RunOver = 1, Round, Launch, Blast, Crash };
struct Effect {
    Id type = 0, object = 0;
    float x = 0, y = 0, z = 0, dx = 0, dy = 0, dz = 0;
    Id vehicle = 0, serial = 0;
    bool valid() const {
        return type >= RunOver && type <= Crash && std::abs(x) < 20000 && std::abs(y) < 20000 &&
               std::abs(z) < 20000 && std::abs(dx) <= 1000 && std::abs(dy) <= 1000 && std::abs(dz) <= 1000;
    }
};
struct Packet {
    std::string data;
    size_t offset = 0;
    explicit Packet(Message m) { put(m); }
    explicit Packet(ENetPacket *p) : data((char *)p->data, p->dataLength) {}
    void require(bool ok) {
        if (!ok)
            throw std::runtime_error("Invalid packet");
    }
    Packet &put(Id n) {
        for (int i = 0; i < 4; i++)
            data.push_back(char(n >> (8 * i)));
        return *this;
    }
    Id get() {
        require(data.size() - offset >= 4);
        Id n = 0;
        for (int i = 0; i < 4; i++)
            n |= Id((uint8_t)data[offset++]) << (8 * i);
        return n;
    }
    Packet &point(const Pose &p) {
        for (float v : {p.x, p.y, p.z}) {
            Id n;
            std::memcpy(&n, &v, 4);
            put(n);
        }
        return *this;
    }
    Pose point() {
        Pose p;
        for (auto v : {&p.x, &p.y, &p.z}) {
            auto n = get();
            std::memcpy(v, &n, 4);
        }
        require(p.valid());
        return p;
    }
    Packet &rigid(const Pose &p) {
        return point(p)
            .point({p.pitch, p.yaw, p.roll})
            .point({p.vx, p.vy, p.vz})
            .point({p.aimX, p.aimY, p.aimZ});
    }
    Pose rigid() {
        auto p = point(), r = point(), v = point(), w = point();
        p.pitch = r.x;
        p.yaw = r.y;
        p.roll = r.z;
        p.vx = v.x;
        p.vy = v.y;
        p.vz = v.z;
        p.aimX = w.x;
        p.aimY = w.y;
        p.aimZ = w.z;
        require(p.valid() && std::abs(p.yaw) <= 4 && std::abs(w.x) <= 100 && std::abs(w.y) <= 100 &&
                std::abs(w.z) <= 100);
        return p;
    }
    Packet &effect(const Effect &e) {
        put(e.type).put(e.object).put(e.vehicle).put(e.serial);
        for (float f : {e.x, e.y, e.z, e.dx, e.dy, e.dz}) {
            Id n;
            std::memcpy(&n, &f, 4);
            put(n);
        }
        return *this;
    }
    Effect effect() {
        Effect e{get(), get()};
        e.vehicle = get();
        e.serial = get();
        for (float *f : {&e.x, &e.y, &e.z, &e.dx, &e.dy, &e.dz}) {
            Id n = get();
            std::memcpy(f, &n, 4);
        }
        require(e.valid());
        return e;
    }
    Packet &str(const std::string &s) {
        put(Id(s.size()));
        data += s;
        return *this;
    }
    std::string read(size_t max) {
        auto n = get();
        require(n <= max && n <= data.size() - offset);
        offset += n;
        return data.substr(offset - n, n);
    }
    Packet &write(const Pose &p, Id kind, const Pose *base) {
        for (float f : {p.x, p.y, p.z, p.yaw, p.health, p.pitch, p.roll}) {
            Id n;
            std::memcpy(&n, &f, 4);
            put(n);
        }
        if (kind == Vehicle) {
            put(p.controls).put(p.buttons);
            for (float f : {p.vx, p.vy, p.vz}) {
                Id n;
                std::memcpy(&n, &f, 4);
                put(n);
            }
            if (base && base->panels == p.panels)
                return put(0xffffffff);
            Id mask = 0, detached = 0;
            for (auto &[i, panel] : p.panels) {
                require(i < 20);
                mask |= 1u << i;
                if (panel.detached)
                    detached |= 1u << i;
            }
            put(mask).put(detached);
            for (auto &[i, panel] : p.panels) {
                put(panel.crush | (Id(panel.bend) << 8) | (Id(panel.material) << 16) |
                    (Id(panel.transformed) << 24) | (Id(panel.worldSpace) << 25));
                if (!panel.transformed)
                    continue;
                for (int j = 0; j < 12; j += 2)
                    put(uint16_t(panel.matrix[j]) | (Id(uint16_t(panel.matrix[j + 1])) << 16));
            }
        } else {
            put(p.ride.serial)
                .put(p.ride.car)
                .put(p.ride.action | (p.ride.door << 8) | (p.ride.options << 16));
            put(p.car)
                .put(p.seat)
                .put(p.actions | (p.held << 8) | (p.fall << 16))
                .put(p.shots)
                .put(p.reloads)
                .put(p.strike)
                .put(p.target);
            for (float f : {p.vx, p.vz, p.aimX, p.aimY, p.aimZ}) {
                Id n;
                std::memcpy(&n, &f, 4);
                put(n);
            }
        }
        return *this;
    }
    Pose pose(Id kind, const Pose *base) {
        Pose p;
        for (auto f : {&p.x, &p.y, &p.z, &p.yaw, &p.health, &p.pitch, &p.roll}) {
            auto n = get();
            std::memcpy(f, &n, 4);
        }
        if (kind == Vehicle) {
            p.controls = get();
            p.buttons = get();
            for (float *f : {&p.vx, &p.vy, &p.vz}) {
                Id n = get();
                std::memcpy(f, &n, 4);
            }
            Id mask = get();
            if (mask == 0xffffffff) {
                require(base != nullptr);
                p.panels = base->panels;
            } else {
                Id detached = get();
                require(mask < (1u << 20) && !(detached & ~mask));
                for (Id i = 0; i < 20; ++i)
                    if (mask & (1u << i)) {
                        auto &panel = p.panels[i];
                        Id bits = get();
                        require(!(bits >> 26));
                        panel.crush = uint8_t(bits);
                        panel.bend = uint8_t(bits >> 8);
                        panel.material = uint8_t(bits >> 16);
                        require(panel.material <= 3);
                        panel.transformed = (bits >> 24) & 1;
                        panel.worldSpace = (bits >> 25) & 1;
                        panel.detached = (detached & (1u << i)) != 0;
                        if (!panel.transformed)
                            continue;
                        for (int j = 0; j < 12; j += 2) {
                            Id n = get();
                            panel.matrix[j] = int16_t(n);
                            panel.matrix[j + 1] = int16_t(n >> 16);
                        }
                        for (int j = 0; j < 9; ++j)
                            require(std::abs(int(panel.matrix[j])) <= 4096);
                    }
            }
        } else {
            p.ride.serial = get();
            p.ride.car = get();
            Id transition = get();
            p.ride.action = transition & 255;
            p.ride.door = (transition >> 8) & 255;
            p.ride.options = transition >> 16;
            p.car = get();
            p.seat = get();
            Id flags = get();
            p.actions = flags & 255;
            p.held = (flags >> 8) & 255;
            p.fall = flags >> 16;
            p.shots = get();
            p.reloads = get();
            p.strike = get();
            p.target = get();
            for (auto f : {&p.vx, &p.vz, &p.aimX, &p.aimY, &p.aimZ}) {
                auto n = get();
                std::memcpy(f, &n, 4);
            }
        }
        require(p.valid());
        return p;
    }
    void send(ENetPeer *peer) const {
        auto p = enet_packet_create(data.data(), data.size(), ENET_PACKET_FLAG_RELIABLE);
        if (!p || enet_peer_send(peer, 0, p) < 0) {
            if (p)
                enet_packet_destroy(p);
            throw std::runtime_error("ENet send failed");
        }
    }
};
} // namespace mp
