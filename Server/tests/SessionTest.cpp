#include "mp/Session.h"
#include <thread>
#include <iostream>
using namespace mp;
struct Mock : Game {
    Effect lastFx{};
    Id sender = 0, count = 0;
    void playback(Id id, const Effect &ev) override {
        sender = id;
        lastFx = ev;
        ++count;
    }
    std::string note, typed;
    bool sawChat = false, sawRoster = false;
    int boxes = 0;
    int bursts = 0;
    void debris(PropKey key, const LooseProp &impact) override {
        if (key == PropKey{5, 34} && impact.force == 40 && impact.pose.vx == 5)
            ++bursts;
    }
    Id entry = 0, entryFlags = 0;
    std::map<PropKey, bool> props;
    std::map<PropKey, LooseProp> loose;
    void propMotion(PropKey k, const LooseProp &p) override { loose[k] = p; }
    void driveSeat(Id id, Id, Id flags) override {
        entry = id;
        entryFlags = flags;
    }
    void scenery(PropKey key, bool value) override { props[key] = value; }
    int times = 0, resets = 0, key = 0;
    std::map<Id, Pose> changes;
    std::map<Id, std::string> markers;
    Id preview = 0;
    int created = 0, destroyed = 0;
    void reset() override {
        ++resets;
        props.clear();
        loose.clear();
        changes.clear();
        markers.clear();
        preview = 0;
    }
    int api(const char *op, lua_State *L) override {
        if (!strcmp(op, "screenSize")) {
            lua_pushinteger(L, 1280);
            lua_pushinteger(L, 720);
            return 2;
        }
        if (!strcmp(op, "drawRect"))
            ++boxes;
        if (!strcmp(op, "drawText") && std::string(luaL_checkstring(L, 1)) == "PLAYERS")
            sawRoster = true;
        if (!strcmp(op, "drawText") && std::string(luaL_checkstring(L, 1)) == "Alice: hello")
            sawChat = true;
        if (!strcmp(op, "textInput")) {
            lua_pushstring(L, typed.c_str());
            typed.clear();
            return 1;
        }
        if (!strcmp(op, "position")) {
            for (int i = 0; i < 3; ++i)
                lua_pushnumber(L, 0);
            return 3;
        }
        if (!strcmp(op, "localVehicle")) {
            if (preview)
                return luaL_error(L, "preview leaked");
            ++created;
            preview = 0x80000000u + lua_tointeger(L, 1);
            lua_pushinteger(L, preview);
            return 1;
        }
        if (!strcmp(op, "destroyLocal")) {
            if (lua_tointeger(L, 1) != preview)
                return luaL_error(L, "wrong preview");
            ++destroyed;
            preview = 0;
        }
        if (!strcmp(op, "createMarker")) {
            Id id = lua_tointeger(L, 3);
            markers[id] = std::string(lua_tostring(L, 1)) + ":" + lua_tostring(L, 2);
            lua_pushinteger(L, id);
            return 1;
        }
        if (!strcmp(op, "destroyMarker"))
            markers.erase(lua_tointeger(L, 1));
        if (!strcmp(op, "notify")) {
            size_t n;
            const char *msg = luaL_checklstring(L, 1, &n);
            note.assign(msg, n);
        }
        if (!strcmp(op, "keyPressed") || !strcmp(op, "keyDown")) {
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
        Motion cursor;
        Pose left, right;
        left.yaw = 3.13f;
        right.yaw = -3.13f;
        right.x = 4;
        right.controls = 0x64009c;
        right.vx = 2;
        cursor.start(left);
        auto mid = cursor.advance(right, .5);
        if (mid.x != 2 || mid.vx != 1 || mid.controls != 0x3200ce || std::abs(mid.yaw) < 3 ||
            !(cursor.advance(right, .5) == right))
            throw std::runtime_error("interpolation");
        cursor.start(left);
        cursor.enqueue(right);
        auto next = right;
        next.x = 8;
        cursor.enqueue(next);
        if (cursor.buffered(.5).x != 0 || cursor.buffered(1).x != 2 || cursor.buffered(.75).x != 5)
            throw std::runtime_error("jitter buffer discarded a tick");
        cursor.start(left);
        if (cursor.buffered(1).x != left.x)
            throw std::runtime_error("stale car after correction");
        cursor.start(left);
        cursor.enqueue(right);
        if (cursor.vehicle(.5).x != 2 || cursor.vehicle(.5).x != 4 || cursor.vehicle(2).x != 4)
            throw std::runtime_error("vehicle delay or extrapolation on packet loss");
        cursor.enqueue(next);
        auto third = next;
        third.x = 12;
        cursor.enqueue(third);
        auto recovering = cursor.vehicle(.5).x;
        if (recovering <= 6 || recovering >= 8 || cursor.vehicle(2).x != 12)
            throw std::runtime_error("vehicle burst recovery");
        cursor.start(left);
        if (cursor.vehicle(1).x != left.x)
            throw std::runtime_error("stale vehicle after authority change");
        std::cout << "pass: vehicle latency, packet gaps and authority changes\n";
        Pose invalidFall;
        invalidFall.fall = LandMoving + 1;
        if (invalidFall.valid())
            throw std::runtime_error("unknown fall phase accepted");
        Pose base;
        base.panels[0] = {{1024, 0, 0, 0, 1024, 0, 0, 0, 1024, 0, 0, 0}, true};
        Packet full(Input), delta(Input);
        full.write(base, Vehicle, nullptr);
        delta.write(base, Vehicle, &base);
        if (delta.data.size() >= full.data.size())
            throw std::runtime_error("panel delta size");
        delta.get();
        bool invalid = false;
        try {
            delta.pose(Vehicle, nullptr);
        } catch (const std::runtime_error &) {
            invalid = true;
        }
        if (!invalid)
            throw std::runtime_error("missing panel baseline");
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
            if (!rejected)
                throw std::runtime_error("Wrong era was not rejected");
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
        a->send("probe", "skin", "alt");
        wait("alternate skin", [&] {
            return a->scene.at(alice).variant && b.scene.at(alice).variant && b.scene.at(alice).model == 82;
        });
        a->send("probe", "skin", "base");
        wait("same model base skin",
             [&] { return !a->scene.at(alice).variant && !b.scene.at(alice).variant; });
        a->send("probe", "origin", "");
        b.send("probe", "origin", "");
        wait("authoritative teleport",
             [&] { return b.scene.at(alice).pose.x == 0 && a->scene.at(bob).pose.x == 0; });
        auto fallPose = a->scene.at(alice).pose;
        for (Id phase : {FallIdle, LandIdle, Grounded, FallMoving, LandMoving, Grounded}) {
            fallPose.fall = phase;
            fallPose.y = (phase == FallIdle || phase == FallMoving) ? 6.f : 0.f;
            x.changes[alice] = fallPose;
            wait(("owner fall and landing phase " + std::to_string(phase)).c_str(), [&] {
                auto &p = b.scene.at(alice).pose;
                return p.fall == phase && p.y == fallPose.y;
            });
        }
        x.changes.clear();
        auto press = [&](int key) {
            x.key = key;
            a->update(.01);
            x.key = 0;
            a->update(.01);
        };
        press(120);
        if (a->blockers.size() != 1)
            throw std::runtime_error("travel input blocker");
        press(27);
        a->send("sandbox", "travel", "999");
        a->send("probe", "echo", "invalid destination");
        wait("cancel and invalid destination keep position", [&] {
            return x.note == "invalid destination" && a->blockers.empty() && a->scene.at(alice).pose.x == 0;
        });
        press(120);
        press(37);
        press(120);
        wait("F9 wraps to last spawn and replicates teleport", [&] {
            auto &p = b.scene.at(alice).pose;
            return a->blockers.empty() && p.x == 4563.16f && p.z == -539.35f && p.yaw == 1.601f;
        });
        a->send("probe", "origin", "");
        wait("return from spawn menu test", [&] { return b.scene.at(alice).pose.x == 0; });
        wait("named player arrows",
             [&] { return x.markers[alice] == "arrow:Alice" && x.markers[bob] == "arrow:Bob"; });
        press(160);
        if (!x.sawRoster || x.boxes < 6 || !a->blockers.empty())
            throw std::runtime_error("roster");
        press(89);
        if (a->blockers.size() != 1)
            throw std::runtime_error("chat input blocker");
        x.typed = "hello";
        a->update(.01);
        press(13);
        wait("sandbox chat and input release", [&] { return a->blockers.empty() && x.sawChat && y.sawChat; });
        a->breakProp({5, 32}, {0, 0, 0});
        wait("nearby prop replicated", [&] { return x.props[{5, 32}] && y.props[{5, 32}]; });
        LooseProp burst;
        burst.force = 40;
        burst.pose.vx = 5;
        a->breakProp({5, 34}, {}, &burst, false, true);
        a->breakProp({5, 34}, {}, &burst, false, true);
        wait("shattered debris once and permanent scenery mask",
             [&] { return y.bursts == 1 && y.props[{5, 34}] && !y.loose.count({5, 34}); });
        b.breakProp({5, 33}, {900, 0, 0});
        wait("distant prop rejected", [&] { return y.props.count({5, 33}) && !y.props.at({5, 33}); });
        press(118);
        if (a->blockers.size() != 1)
            throw std::runtime_error("menu input blocker");
        press(27);
        if (!a->blockers.empty())
            throw std::runtime_error("menu blocker not released");
        if (x.preview || x.destroyed != 1)
            throw std::runtime_error("cancel");
        press(118);
        press(39);
        if (x.preview != 0x80000001u || x.destroyed != 2 || y.preview || b.scene.size() != 2)
            throw std::runtime_error("cycle");
        press(118);
        wait("client menu requests replicated car",
             [&] { return b.scene.size() == 3 && a->scene.size() == 3; });
        Id car = b.scene.rbegin()->first;
        if (b.scene.at(car).model != 1)
            throw std::runtime_error("car model");
        wait("private car marker and preview cleanup", [&] {
            return !x.preview && x.created == x.destroyed && x.markers[car] == "circle:BX-9 Racer" &&
                   !y.markers.count(car);
        });
        auto seat = b.scene.at(bob).pose;
        seat.car = car;
        seat.seat = 1;
        if (b.requestEntry(car, 3, 3, 0))
            throw std::runtime_error("client entry veto");
        b.requestEntry(car, 2, 2, 0);
        b.send("probe", "echo", "veto");
        wait("server entry veto", [&] { return y.note == "veto" && !b.scene.at(bob).pose.car; });
        b.requestEntry(car, 1, 1, 0);
        wait("passenger approved before boarding",
             [&] { return y.entry == car && !b.scene.at(bob).pose.car; });
        y.entry = 0;
        a->requestEntry(car, 1, 1, 0);
        a->send("probe", "echo", "reserved");
        wait("another rider cannot take the reserved seat", [&] { return x.note == "reserved" && !x.entry; });
        // Exercise both joining an occupied car and boarding before the driver.
        auto drive = [&] {
            a->requestEntry(car, 0, 0, 0);
            wait("driver approval commits seat",
                 [&] { return x.entry == car && x.entryFlags == CommitEntry; });
            auto driver = a->scene.at(alice).pose;
            driver.ride = {1, car, Enter, 0, 0};
            x.changes[alice] = driver;
            wait("observer sees driver entry before seating", [&] {
                auto &p = b.scene.at(alice).pose;
                return !p.car && p.ride.action == Enter && p.ride.options == CommitEntry;
            });
            driver.car = car;
            x.changes[alice] = driver;
            wait("driver priority",
                 [&] { return a->scene.at(car).owner == alice && b.scene.at(alice).pose.car == car; });
        };
        if (era == Now)
            drive();
        seat.ride = {1, car, Enter, 1};
        y.changes[bob] = seat;
        y.changes[bob].car = y.changes[bob].seat = 0;
        wait("passenger approach before seat assignment", [&] {
            auto &p = a->scene.at(bob).pose;
            return p.ride.action == Enter && p.ride.door == 1 && p.ride.options == CommitEntry && !p.car;
        });
        y.changes[bob] = seat;
        y.changes[bob].fall = FallMoving;
        wait("passenger seated without control or stale fall state", [&] {
            auto &p = a->scene.at(bob).pose;
            return p.car == car && p.seat == 1 && p.fall == Grounded && b.scene.at(car).owner != bob &&
                   b.scene.at(bob).pose.car == car;
        });
        y.changes.clear();
        if (era == Then)
            drive();
        b.send("sandbox", "equip", era == Then ? "0" : "7");
        wait("passenger equipment", [&] { return a->scene.at(bob).weapon != 0; });
        auto rider = b.scene.at(bob).pose;
        rider.held = era == Then ? 1 : 8;
        rider.actions = Aim;
        rider.aimY = 3;
        rider.shots = 1;
        y.changes[bob] = rider;
        wait("passenger aims and fires without taking control", [&] {
            auto &p = a->scene.at(bob).pose;
            return p.shots == 1 && p.aimY == 3 && p.seat == 1 && a->scene.at(car).owner == alice;
        });
        y.changes.clear();
        Effect crash{Crash, car, 0, 0, 0, .4f, 2.f, 0, 0, 3};
        b.emit(crash);
        b.send("probe", "echo", "crash barrier");
        wait("passenger cannot report a crash", [&] { return y.note == "crash barrier" && !x.count; });
        b.emit({Round, rider.held - 1, rider.x, rider.y, rider.z, 0, 0, 1});
        wait("drive-by round replay", [&] { return x.sender == bob && x.lastFx.type == Round; });
        a->emit(crash);
        a->emit(crash);
        wait("single crash effect and passenger damage", [&] {
            auto &p = b.scene.at(bob).pose;
            return y.count == 1 && y.lastFx.type == Crash && p.health == .75f && p.seat == 1 &&
                   a->scene.at(bob).pose.health == p.health;
        });
        y.count = 0;
        LooseProp falling;
        falling.force = 50;
        falling.pose.vy = 6;
        a->breakProp({7, 14}, {0, 0, 0}, &falling);
        wait("driver priority for physical prop",
             [&] { return y.loose[{7, 14}].owner == alice && x.loose[{7, 14}].owner == alice; });
        falling.pose.roll = 1.2f;
        falling.pose.x = 4;
        falling.pose.aimZ = 3;
        a->moveProp({7, 14}, x.loose.at({7, 14}).generation, falling.pose);
        wait("prop rotation, translation and velocity",
             [&] { return y.loose.at({7, 14}).pose == falling.pose; });
        auto launched = falling.pose;
        launched.y = 15;
        launched.vy = 80;
        b.moveProp({7, 14}, y.loose.at({7, 14}).generation, launched);
        b.send("probe", "echo", "fence barrier");
        wait("passenger cannot launch driver-owned fence", [&] {
            return y.note == "fence barrier" && x.loose.at({7, 14}).pose == falling.pose &&
                   y.loose.at({7, 14}).pose == falling.pose;
        });
        PropKey fence{7, 15};
        auto first = fragmentKey(fence, 1), last = fragmentKey(fence, MaxFragments);
        auto other = falling.pose;
        other.x += 2;
        a->breakProp(fence, {}, &falling, false, false, {{1, falling.pose}, {MaxFragments, other}});
        wait("shattered fence shares one static mask and two distinct bodies", [&] {
            return y.props[fence] && !y.props.count(first) && !y.props.count(last) && x.loose.count(first) &&
                   y.loose.count(first) && y.loose.count(last) && y.loose.at(first).owner == a->self &&
                   y.loose.at(last).pose == other;
        });
        auto tipped = falling.pose;
        tipped.roll += .5f;
        a->moveProp(first, x.loose.at(first).generation, tipped);
        wait("moving a fragment preserves its sibling",
             [&] { return y.loose.at(first).pose == tipped && y.loose.at(last).pose == other; });
        auto moved = a->scene.at(car).pose;
        moved.z = 5;
        moved.health = .6f;
        moved.vy = 3.f;
        moved.pitch = .3f;
        moved.roll = .4f;
        moved.controls = 0x1234ff;
        moved.buttons = 5;
        moved.panels[19] = {{1024, 0, 0, 0, 1024, 0, 0, 0, 1024, -200, 0, 4}, true};
        moved.panels[2] = {{1024, 0, 0, 0, 1024, 0, 0, 0, 1024, 1, 2, 3}, false};
        moved.panels[2].crush = 180;
        moved.panels[2].worldSpace = true;
        moved.panels[7].transformed = false;
        moved.panels[7].bend = 35;
        moved.panels[7].material = 1;
        x.changes[car] = moved;
        wait("owner movement and damage", [&] { return b.scene.at(car).pose == moved; });
        moved.x += 1;
        x.changes[car] = moved;
        wait("panel delta retained during movement", [&] { return b.scene.at(car).pose == moved; });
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
        wait("reject non-owner update", [&] { return a->tick >= barrier && a->scene.at(car).pose == moved; });
        moved.panels[2].detached = true;
        moved.panels.erase(7);
        x.changes[car] = moved;
        wait("panel detached and other section restored", [&] { return b.scene.at(car).pose == moved; });
        x.changes.clear();
        moved.panels[2].detached = false;
        x.changes[car] = moved;
        wait("owner restores attached deformed panel", [&] { return b.scene.at(car).pose == moved; });
        x.changes.clear();
        auto leave = b.scene.at(bob).pose;
        leave.z = moved.z; // passenger exits next to the moved car
        leave.ride = {2, car, Leave, 1};
        leave.car = leave.seat = 0;
        y.changes[bob] = leave;
        wait("passenger exit", [&] { return a->scene.at(bob).pose.ride.action == Leave; });
        auto before = b.scene.at(bob).revision;
        y.changes[bob].car = car;
        wait("reject occupied seat without entry", [&] {
            return b.scene.at(bob).revision != before && !b.scene.at(bob).pose.car &&
                   b.scene.at(car).owner == alice;
        });
        b.requestEntry(car, 0, 1, 1);
        wait("hijack approved", [&] { return y.entry == car; });
        leave.ride = {3, car, Enter, 1, 1};
        y.changes[bob] = leave;
        wait("occupied driver entry", [&] { return b.scene.at(bob).pose.ride.action == Hijack; });
        leave.car = car;
        leave.seat = 1;
        y.changes[bob] = leave;
        wait("intermediate shotgun seat",
             [&] { return a->scene.at(bob).pose.seat == 1 && a->scene.at(car).owner == alice; });
        const auto beforeEviction = a->scene.at(alice).pose;
        leave.seat = 0;
        y.changes[bob] = leave;
        wait("driver displaced", [&] {
            auto &p = a->scene.at(alice).pose;
            return !p.car && p.ride.action == Evicted && p.distance2(beforeEviction) == 0 &&
                   a->scene.at(car).owner == bob && b.scene.at(car).owner == bob;
        });
        y.changes.clear();
        auto exitPose = a->scene.at(alice).pose;
        exitPose.x += 1.5f;
        x.changes[alice] = exitPose;
        wait("native carjack exit endpoint accepted", [&] { return b.scene.at(alice).pose.x == exitPose.x; });
        x.changes.clear();
        a->send("probe", "origin", "");
        wait("pedestrian at origin", [&] { return b.scene.at(alice).pose.z == 0; });
        auto crossing = moved;
        crossing.z = -1;
        crossing.x = 0;
        crossing.vz = -30;
        y.changes[car] = crossing;
        wait("no predicted runover",
             [&] { return a->scene.at(car).pose.vz == -30 && !a->scene.at(alice).impact; });
        a->emit({RunOver, car, 0, 0, 0, 0, 5, -22});
        a->emit({RunOver, car, 0, 0, 0, 0, 5, -22});
        wait("victim confirms runover once", [&] {
            auto &v = a->scene.at(alice);
            return y.sender == alice && y.count == 1 && y.lastFx.type == RunOver && y.lastFx.dz == -22 &&
                   v.impact && v.source == car && v.pose.health < 1 && v.pose.health > 0;
        });
        y.changes.clear();
        leave.car = 0;
        leave.ride = {4, car, Bail};
        y.changes[bob] = leave;
        wait("moving exit", [&] { return a->scene.at(bob).pose.ride.action == Bail; });
        y.changes.clear();
        a->send("probe", "far", "");
        b.send("probe", "far", "");
        wait("unowned prop retains transform", [&] {
            auto &p = x.loose.at({7, 14});
            return !p.owner && !p.pose.vy && p.pose.x == 4;
        });
        wait("frozen car", [&] { return !b.scene.at(car).owner && !b.scene.at(car).pose.vz; });
        press(118);
        if (!x.preview)
            throw std::runtime_error("preview before world change");
        a->send("probe", "move", "");
        wait("instance isolation", [&] {
            return x.props.empty() && x.loose.empty() && a->world == 1 && a->scene.size() == 3 &&
                   !a->scene.count(car) && !b.scene.count(alice) && x.resets == 2 && !x.preview &&
                   !x.markers.count(bob);
        });
        wait("NPC proximity ownership", [&] {
            for (auto &[id, entity] : a->scene)
                if (entity.kind == Npc && entity.owner == alice)
                    return true;
            return false;
        });
        a->send("probe", "return", "");
        wait("delete instance returns to default", [&] {
            return x.props[{5, 32}] && x.loose[{7, 14}].pose.x == 4 && a->world == 0 &&
                   a->scene.size() == 3 && a->scene.count(car) && b.scene.count(alice);
        });
        wait("returning to a region restores both frozen fragments", [&] {
            return x.props[fence] && x.loose.count(first) && x.loose.count(last) &&
                   x.loose.at(first).pose.roll == tipped.roll && x.loose.at(last).pose.x == other.x &&
                   !x.loose.at(first).pose.vy && !x.loose.at(last).pose.vy;
        });
        wait("own car marker restored after instance change",
             [&] { return x.markers[car] == "circle:BX-9 Racer" && !y.markers.count(car); });
        auto afterCooldown = a->tick + 11;
        wait("spawn cooldown", [&] { return a->tick >= afterCooldown; });
        a->send("sandbox", "car", "4");
        wait("one car limit", [&] { return !b.scene.count(car) && b.scene.size() == 3; });
        press(119);
        press(119);
        Id item = era == Then ? 1u : 8u;
        wait("equipment", [&] { return b.scene.at(alice).weapon == item; });
        a->send("sandbox", "equip", era == Then ? "7" : "0");
        a->send("probe", "echo", "filtered");
        wait("equipment barrier", [&] { return x.note == "filtered"; });
        barrier = a->tick + 2;
        wait("reject wrong era", [&] { return a->tick >= barrier && a->scene.at(alice).weapon == item; });
        a->send("probe", "origin", "");
        b.send("probe", "origin", "");
        b.send("probe", "resetHealth", "");
        wait("same arena", [&] { return b.scene.at(alice).pose.x == 0 && a->scene.at(bob).pose.x == 0; });
        a->send("probe", "strip", "");
        wait("strip from another package",
             [&] { return !b.scene.at(alice).weapon && !a->scene.at(alice).weapon; });
        a->send("sandbox", "hit", std::to_string(bob));
        a->send("sandbox", "equip", std::to_string(item - 1));
        wait("stripped player cannot deal stale damage",
             [&] { return b.scene.at(alice).weapon == item && b.scene.at(bob).pose.health == 1; });
        auto ped = a->scene.at(alice).pose;
        ped.actions = Strafe | Aim | Crouch;
        ped.vx = 2;
        ped.vz = -1;
        ped.aimX = 4;
        ped.aimY = 1;
        ped.aimZ = 8;
        ped.held = item;
        ped.pitch = .45f;
        ped.reloads = 2;
        ped.shots = 1;
        x.changes[alice] = ped;
        wait("animation, equipment, shot and aim", [&] { return b.scene.at(alice).pose == ped; });
        ped.strike = 1;
        ped.target = bob;
        x.changes[alice] = ped;
        wait("melee victim", [&] { return b.scene.at(alice).pose == ped; });
        ped.strike = 2;
        ped.target = alice;
        x.changes[alice] = ped;
        wait("invalid melee rejected", [&] {
            auto &p = b.scene.at(alice).pose;
            return p.strike == 2 && !p.target;
        });
        x.changes.clear();
        a->scripts.at("sandbox")->call("onHit", bob);
        wait("sandbox damage", [&] {
            auto &v = b.scene.at(bob);
            return v.pose.health == .75f && v.source == alice && v.item == item && v.impact &&
                   a->scene.at(bob).impact == v.impact;
        });
        Id automatic = era == Then ? 3 : 9;
        a->send("sandbox", "equip", std::to_string(automatic));
        wait("automatic grant", [&] { return b.scene.at(alice).weapon == automatic + 1; });
        a->emit({Round, automatic, 0, 1, 0, 0, 0, 1});
        wait("round playback", [&] { return y.lastFx.type == Round && y.lastFx.object == automatic; });
        Id targetCar = b.scene.rbegin()->first;
        auto target = b.scene.at(targetCar).pose;
        a->emit({Round, automatic, -target.x, 1 - target.y, -target.z, 0, 0, 1, targetCar});
        wait("vehicle hit relative to car and shared health", [&] {
            return y.lastFx.vehicle == targetCar && b.scene.at(targetCar).pose.health < 1 &&
                   a->scene.at(targetCar).pose.health == b.scene.at(targetCar).pose.health;
        });
        auto cooldown = b.tick + 4;
        wait("burst cooldown", [&] { return b.tick >= cooldown; });
        a->scripts.at("sandbox")->call("onHit", bob);
        wait("automatic damage", [&] { return b.scene.at(bob).pose.health == .5f; });
        auto rev = b.scene.at(bob).revision;
        Pose shore;
        shore.x = 124;
        shore.y = 6;
        y.changes[bob] = shore;
        wait("local water recovery snaps both clients without healing", [&] {
            auto &remote = a->scene.at(bob);
            return b.scene.at(bob).revision != rev && b.scene.at(bob).pose.x == 124 && remote.pose.x == 124 &&
                   remote.pose.y == 6 && remote.pose.health == .5f;
        });
        y.changes.clear();
        b.send("probe", "origin", "");
        wait("script teleport overrides recovery",
             [&] { return b.scene.at(bob).pose.x == 0 && a->scene.at(bob).pose.x == 0; });
        rev = b.scene.at(bob).revision;
        Pose forged;
        forged.x = 5000;
        y.changes[bob] = forged;
        wait("reject excessive client teleport",
             [&] { return b.scene.at(bob).revision != rev && b.scene.at(bob).pose.x == 0; });
        y.changes.clear();
        b.send("sandbox", "equip", std::to_string(item - 1));
        wait("second equipment grant", [&] { return b.scene.at(bob).weapon == item; });
        b.scripts.at("sandbox")->call("onHit", alice);
        wait("lethal impact on both clients", [&] {
            auto &v = a->scene.at(alice);
            return !v.pose.health && v.source == bob && v.item == item &&
                   b.scene.at(alice).impact == v.impact;
        });
        wait("Lua respawn empty handed and stationary", [&] {
            auto &e = b.scene.at(alice);
            return e.pose.health > 0 && !e.weapon && !e.pose.held && !e.pose.vx && !e.pose.vz &&
                   !e.pose.shots;
        });
        a->send("probe", "origin", "");
        b.send("probe", "far", "");
        wait("projectile range setup",
             [&] { return b.scene.at(alice).pose.x == 0 && a->scene.at(bob).pose.x == 1000; });
        Id explosive = era == Then ? 6 : 13;
        a->send("sandbox", "equip", std::to_string(explosive));
        wait("launcher granted", [&] { return b.scene.at(alice).weapon == explosive + 1; });
        auto number = y.count;
        a->emit({Blast, 0, 0, 0, 0, 0, 0, 0, 0, 42});
        a->emit({Launch, explosive, 0, 1, 0, 0, 0, 25, 0, 42});
        a->emit({Blast, 0, 0, 0, 0, 0, 0, 0, 0, 41});
        wait("projectile and no unsolicited explosion", [&] {
            return y.count == number + 1 && y.lastFx.type == Launch && y.lastFx.dz == 25 &&
                   y.lastFx.serial == 42;
        });
        a->emit({Blast, 0, 0, 0, 0, 0, 0, 0, 0, 42});
        a->emit({Blast, 0, 0, 0, 0, 0, 0, 0, 0, 42});
        wait("one blast per projectile", [&] {
            return !b.scene.at(targetCar).pose.health && y.count == number + 2 && y.lastFx.type == Blast &&
                   !b.scene.at(alice).pose.health && b.scene.at(bob).pose.health == .5f;
        });
        a.reset();
        wait("disconnect cleanup", [&] { return b.scene.size() == 1 && !y.markers.count(alice); });
    } catch (std::exception &e) {
        std::cerr << "FAIL: " << e.what() << std::endl;
        return 1;
    }
    enet_deinitialize();
}
