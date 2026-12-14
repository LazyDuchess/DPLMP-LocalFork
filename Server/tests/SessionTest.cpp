#include "mp/Session.h"
#include <thread>
#include <iostream>
using namespace mp;
struct Mock : Game {
    std::string note;
    int times = 0, resets = 0, key = 0;
    std::map<Id, Pose> changes;
    void reset() override {
        ++resets;
        changes.clear();
    }
    int api(const char *op, lua_State *L) override {
        if (!strcmp(op, "notify")) {
            size_t n;
            const char *msg = luaL_checklstring(L, 1, &n);
            note.assign(msg, n);
        }
        if (!strcmp(op, "keyPressed")) {
            lua_pushboolean(L, key == lua_tointeger(L, 1));
            return 1;
        }
        if (!strcmp(op, "setTime") && lua_tonumber(L, 1) > 0)
            ++times;
        return 0;
    }
    bool sample(const Entity &e, Pose &p) override {
        if (!changes.count(e.id))
            return false;
        p = changes.at(e.id);
        return true;
    }
};
int main(int argc, char **argv) {
    if (argc != 3 || enet_initialize())
        return 1;
    try {
        int port = atoi(argv[1]);
        const Id era = atoi(argv[2]);
        static_assert(levelForEra(Then) == 7 && levelForEra(Now) == 24);
        Mock x, y;
        {
            Session stale(x, "127.0.0.1", port, "WrongEra", era == Then ? Now : Then);
            bool rejected = false;
            for (int i = 0; i < 200 && !stale.self; ++i) {
                try {
                    stale.update(.01);
                } catch (const std::runtime_error &ex) {
                    rejected = std::string(ex.what()) == "Server disconnected";
                    break;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
            if (!rejected) throw std::runtime_error("Wrong era was not rejected");
            std::cout << "pass: stale era rejected" << std::endl;
        }
        x.resets = 0;
        auto a = std::make_unique<Session>(x, "127.0.0.1", port, "Alice", era);
        Session b(y, "127.0.0.1", port, "Bob", era);
        auto wait = [&](const char *task, auto done) {
            for (int i = 0; i < 500; i++) {
                if (a)
                    a->update(.01);
                b.update(.01);
                if (done()) {
                    std::cout << "pass: " << task << std::endl;
                    return;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
            throw std::runtime_error(task);
        };
        wait("join, package execution, time",
             [&] { return a->scene.size() == 2 && b.scene.size() == 2 && x.times && y.times; });
        Id alice = a->self, bob = b.self;
        a->send("probe", "echo", std::string("a\0b", 3));
        wait("binary packet", [&] { return x.note == std::string("a\0b", 3) && y.note.empty(); });
        a->send("probe", "origin", "");
        b.send("probe", "origin", "");
        wait("authoritative teleport",
             [&] { return b.scene.at(alice).pose.x == 0 && a->scene.at(bob).pose.x == 0; });
        auto press = [&](int key) {
            x.key = key;
            a->update(.01);
            x.key = 0;
            a->update(.01);
        };
        press(118);
        press(39);
        press(118);
        wait("client menu requests replicated car",
             [&] { return b.scene.size() == 3 && a->scene.size() == 3; });
        Id car = b.scene.rbegin()->first;
        if (b.scene.at(car).model != 1)
            throw std::runtime_error("car model");
        auto seat = b.scene.at(bob).pose;
        seat.car = car;
        seat.seat = 1;
        y.changes[bob] = seat;
        wait("passenger priority",
             [&] { return b.scene.at(car).owner == bob && b.scene.at(bob).pose.car == car; });
        seat.seat = 0;
        x.changes[alice] = seat;
        wait("driver priority", [&] { return a->scene.at(car).owner == alice; });
        auto moved = a->scene.at(car).pose;
        moved.z = 5;
        moved.health = .6f;
        moved.pitch = .3f;
        moved.roll = .4f;
        x.changes[car] = moved;
        wait("owner movement and damage", [&] { return b.scene.at(car).pose == moved; });
        x.changes.clear();
        y.changes.clear();
        // Bypass client-side ownership filtering. The server must still reject the sample.
        b.scene.at(car).owner = bob;
        y.changes[car] = moved;
        y.changes[car].health = .1f;
        b.update(.1);
        b.scene.at(car).owner = alice;
        y.changes.clear();
        b.send("probe", "echo", "processed");
        wait("input barrier", [&] { return y.note == "processed"; });
        auto barrier = b.tick + 2;
        wait("reject non-owner update", [&] {
            return a->tick >= barrier && a->scene.at(car).pose == moved;
        });
        a->send("probe", "far", "");
        b.send("probe", "far", "");
        wait("frozen car", [&] { return !b.scene.at(car).owner; });
        a->send("probe", "move", "");
        wait("instance isolation", [&] {
            return a->world == 1 && a->scene.size() == 3 && !a->scene.count(car) && !b.scene.count(alice) &&
                   x.resets == 2;
        });
        wait("NPC proximity ownership", [&] {
            for (auto &[id, entity] : a->scene)
                if (entity.kind == Npc && entity.owner == alice)
                    return true;
            return false;
        });
        a->send("probe", "return", "");
        wait("delete instance returns to default", [&] {
            return a->world == 0 && a->scene.size() == 3 && a->scene.count(car) && b.scene.count(alice);
        });
        auto afterCooldown = a->tick + 11;
        wait("spawn cooldown", [&] { return a->tick >= afterCooldown; });
        a->send("sandbox", "car", "4");
        wait("one car limit", [&] { return !b.scene.count(car) && b.scene.size() == 3; });
        press(119);
        press(119);
        wait("equipment", [&] { return b.scene.at(alice).weapon == 1; });
        a->send("probe", "origin", "");
        b.send("probe", "origin", "");
        wait("same arena", [&] { return b.scene.at(alice).pose.x == 0 && a->scene.at(bob).pose.x == 0; });
        a->scripts.at("sandbox")->call("onHit", bob);
        wait("sandbox damage", [&] { return b.scene.at(bob).pose.health == .75f; });
        auto rev = b.scene.at(bob).revision;
        Pose forged;
        forged.x = 5000;
        y.changes[bob] = forged;
        wait("reject client teleport",
             [&] { return b.scene.at(bob).revision != rev && b.scene.at(bob).pose.x == 0; });
        y.changes.clear();
        auto death = a->scene.at(alice).pose;
        death.health = 0;
        x.changes[alice] = death;
        wait("death", [&] { return b.scene.at(alice).pose.health == 0; });
        x.changes.clear();
        wait("Lua respawn", [&] { return b.scene.at(alice).pose.health > 0; });
        a.reset();
        wait("disconnect cleanup", [&] { return b.scene.size() == 1; });
    } catch (std::exception &e) {
        std::cerr << "FAIL: " << e.what() << std::endl;
        return 1;
    }
    enet_deinitialize();
}
