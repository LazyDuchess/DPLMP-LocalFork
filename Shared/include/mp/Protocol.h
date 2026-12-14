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
constexpr Id Protocol = 0x44504c03, ScriptLimit = 65536, PayloadLimit = 4096;
constexpr Id Then = 1978, Now = 2006;
constexpr int levelForEra(Id era) { return era == Then ? 7 : 24; }
enum Message : Id { Hello, Welcome, Package, Reset, Upsert, Erase, Input, Custom, EndTick };
enum Kind : Id { Player = 1, Vehicle, Npc };
// Only non-stock panels are transmitted. The fourth column of each
// affine transform is implicit. Components are in units of 1/1024.
struct Panel {
    std::array<int16_t, 12> matrix{};
    bool detached = false;
    bool operator==(const Panel &b) const { return matrix == b.matrix && detached == b.detached; }
};
using Panels = std::map<Id, Panel>;
enum Action : Id { Strafe = 1, Scared = 2, Crouch = 4, Duck = 8, Aim = 16, Reload = 32 };
struct Pose {
    float x = 0, y = 0, z = 0, yaw = 0, health = 1;
    Id car = 0, seat = 0;
    float pitch = 0, roll = 0;
    Id controls = 0, buttons = 0;
    Panels panels;
    Id actions = 0, held = 0, shots = 0, strike = 0, target = 0;
    float vx = 0, vz = 0, aimX = 0, aimY = 0, aimZ = 0;
    bool valid() const {
        if (actions > 63 || held > 15 || buttons > 15 || std::abs(vx) > 100 || std::abs(vz) > 100 ||
            !(std::isfinite(vx) && std::isfinite(vz) && std::abs(aimX) < 30000 && std::abs(aimY) < 30000 &&
              std::abs(aimZ) < 30000))
            return false;
        return std::abs(x) < 20000 && std::abs(y) < 20000 && std::abs(z) < 20000 && std::abs(yaw) < 100 &&
               health >= 0 && health <= 1 && seat <= 8 && std::abs(pitch) <= 4 && std::abs(roll) <= 4;
    }
    bool operator==(const Pose &b) const {
        return x == b.x && y == b.y && z == b.z && yaw == b.yaw && health == b.health && car == b.car &&
               seat == b.seat && pitch == b.pitch && roll == b.roll && controls == b.controls &&
               buttons == b.buttons && panels == b.panels && actions == b.actions && held == b.held &&
               shots == b.shots && strike == b.strike && target == b.target && vx == b.vx && vz == b.vz &&
               aimX == b.aimX && aimY == b.aimY && aimZ == b.aimZ;
    }
    float distance2(const Pose &b) const {
        return (x - b.x) * (x - b.x) + (y - b.y) * (y - b.y) + (z - b.z) * (z - b.z);
    }
};
struct Entity {
    Id id = 0, kind = 0, world = 0, model = 0, owner = 0, revision = 1, weapon = 0;
    Pose pose;
    Id grant = 0;
    std::string name;
    bool operator==(const Entity &b) const {
        return revision == b.revision && owner == b.owner && pose == b.pose && weapon == b.weapon &&
               grant == b.grant;
    }
};
using Scene = std::map<Id, Entity>;
inline bool validModel(Id kind, Id model) {
    return kind == Vehicle ? model <= 97 && model != 55 : (kind == Npc || kind == Player) && model <= 205;
}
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
            for (auto &[i, panel] : p.panels)
                for (int j = 0; j < 12; j += 2)
                    put(uint16_t(panel.matrix[j]) | (Id(uint16_t(panel.matrix[j + 1])) << 16));
        } else {
            put(p.car).put(p.seat).put(p.actions | (p.held << 8)).put(p.shots).put(p.strike).put(p.target);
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
                        panel.detached = (detached & (1u << i)) != 0;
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
            p.car = get();
            p.seat = get();
            Id flags = get();
            p.actions = flags & 255;
            p.held = flags >> 8;
            p.shots = get();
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
