#pragma once
#include <enet.h>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <map>
#include <string>
#include <stdexcept>

namespace mp {
using Id = uint32_t;
constexpr Id Protocol = 0x44504c02, ScriptLimit = 65536, PayloadLimit = 4096;
constexpr Id Then = 1978, Now = 2006;
constexpr int levelForEra(Id era) { return era == Then ? 7 : 24; }
enum Message : Id { Hello, Welcome, Package, Reset, Upsert, Erase, Input, Custom, EndTick };
enum Kind : Id { Player = 1, Vehicle, Npc };
struct Pose {
    float x = 0, y = 0, z = 0, yaw = 0, health = 1;
    Id car = 0, seat = 0;
    float pitch = 0, roll = 0;
    bool valid() const {
        return std::abs(x) < 20000 && std::abs(y) < 20000 && std::abs(z) < 20000 && std::abs(yaw) < 100 &&
               health >= 0 && health <= 1 && seat <= 8 && std::abs(pitch) <= 4 && std::abs(roll) <= 4;
    }
    bool operator==(const Pose &b) const {
        return x == b.x && y == b.y && z == b.z && yaw == b.yaw && health == b.health && car == b.car &&
               seat == b.seat && pitch == b.pitch && roll == b.roll;
    }
    float distance2(const Pose &b) const {
        return (x - b.x) * (x - b.x) + (y - b.y) * (y - b.y) + (z - b.z) * (z - b.z);
    }
};
struct Entity {
    Id id = 0, kind = 0, world = 0, model = 0, owner = 0, revision = 1, weapon = 0;
    Pose pose;
    Id grant = 0;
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
    Packet &write(const Pose &p) {
        for (float f : {p.x, p.y, p.z, p.yaw, p.health, p.pitch, p.roll}) {
            Id n;
            std::memcpy(&n, &f, 4);
            put(n);
        }
        return put(p.car).put(p.seat);
    }
    Pose pose() {
        Pose p;
        for (auto f : {&p.x, &p.y, &p.z, &p.yaw, &p.health, &p.pitch, &p.roll}) {
            auto n = get();
            std::memcpy(f, &n, 4);
        }
        p.car = get();
        p.seat = get();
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
