#include "mp/Session.h"
#include "Multiplayer.h"
#include "Core.h"
#include "scan.h"
#include "LuaCharacter.h"
#include "dpl/CCharacterManager.h"
#include "dpl/CHandling.h"
#include "dpl/UINotification.h"
#include "mathutil.h"
#include <windows.h>
#include <algorithm>
#include <set>

namespace Multiplayer {
using namespace mp;
static std::string host, username = "Unnamed";
static int port = 7126;
static Id era = Now;
int StartupLevel() { return levelForEra(era); }
static void notify(const char *msg) {
    if (auto *ui = UINotification::GetInstance()) {
        UINotification::SetCustomString(msg);
        ui->Clear();
        ui->Show(0, 0, 137, 3, true);
    }
}

// Use the game's GiveWeapon mission node with an initialized base and no mission links.
static void equip(Id item) {
    struct Node {
        uintptr_t table;
        char fields[28];
        int model;
        int padding;
    } node{};
    reinterpret_cast<void(__thiscall *)(Node *)>(0x486d41)(&node);
    node.table = 0x648ff0;
    node.model = item - 1;
    bool active = false;
    int wire = 0;
    reinterpret_cast<void(__thiscall *)(Node *, bool *, int *)>(0x49ae73)(&node, &active, &wire);
}
static InlineHook messageMelee, takeDamage;
#include "ReplicaState.h"
#include "MapMarkers.h"
struct Replica {
    PedState ped;
    Drive drive;
    CHandling *controller = nullptr;
    CCharacter *character = nullptr;
    Pose displayed;
    Panels panels;
    bool owned = false, isPlayer = false;
    Id rideSerial = 0, impactSerial = 0;
    float grace = 0;
    bool eviction = false;
    AutoPtr<CCharacter, int> actor{};
    std::shared_ptr<VehicleSpawnRequest> vehicle;
    Id model = 0, revision = 0, grant = 0;
    bool acquired = false;
    CVehicle *car() const { return vehicle ? vehicle->m_Vehicle : nullptr; }
};
static CHandling *handling(CVehicle *car) {
    CHandling *h = nullptr;
    car->GetHandling(&h);
    if (!h)
        return nullptr;
    auto table = *reinterpret_cast<uintptr_t **>(h);
    // Only the known car and bike Teleport implementations use this ABI.
    return table[63] == 0x58ad5d || table[63] == 0x58f7d4 ? h : nullptr;
}
// The car and bike Teleport implementations pass the third argument
// to the physics body's linear velocity setter.
static void *body(CHandling *h) {
    if (!h)
        return nullptr;
    auto table = *reinterpret_cast<uintptr_t **>(h);
    return field<void *>(h, table[63] == 0x58ad5d ? 0x54 : 0xa0);
}
static void place(CVehicle *car, const Pose &p) {
    auto h = handling(car);
    if (!h)
        return;
    auto table = *reinterpret_cast<uintptr_t **>(h);
    using Teleport = void(__thiscall *)(CHandling *, Vector4, Vector4, Vector4);
    auto q = glm::quat(glm::vec3(p.pitch, p.yaw, p.roll));
    reinterpret_cast<Teleport>(table[63])(h, {p.x, p.y, p.z, 1}, {q.x, q.y, q.z, q.w}, {p.vx, 0, p.vz, 0});
    // QueryVehicleDamageInternal sums the two damage accumulators.
    auto dmg = reinterpret_cast<float *>(reinterpret_cast<char *>(car) + 0x574);
    dmg[0] = 1 - p.health;
    dmg[1] = 0;
}
static bool readCar(CVehicle *car, Pose &p) {
    auto h = handling(car);
    if (!h)
        return false;
    auto table = *reinterpret_cast<uintptr_t **>(h);
    alignas(16) Matrix m;
    reinterpret_cast<Matrix *(__thiscall *)(CHandling *, Matrix *)>(table[2])(h, &m);
    if (auto physics = body(h)) {
        auto &v = field<Vector4>(physics, 0x90);
        p.vx = std::clamp(v.X, -100.f, 100.f);
        p.vz = std::clamp(v.Z, -100.f, 100.f);
    }
    p.x = m.pos.X;
    p.y = m.pos.Y;
    p.z = m.pos.Z;
    auto angles = glm::eulerAngles(glm::quat_cast(toGLM(m)));
    p.pitch = angles.x;
    p.yaw = angles.y;
    p.roll = angles.z;
    auto damage = reinterpret_cast<float(__thiscall *)(CVehicle *, bool)>(0x59f126)(car, true);
    p.health = std::clamp(1.f - damage, 0.f, 1.f);
    return true;
}
class Adapter final : public Game {
    std::map<Id, Replica> objects;
    Scene local;
    Id localId = 0x80000000;
    std::set<int> pressed, held;
    bool cancelled = false;
    Id user = 0;

  public:
    CCharacter *player = nullptr;
    bool isPlayer(CCharacter *ch) const {
        if (!ch)
            return false;
        for (auto &[id, r] : objects)
            if (r.isPlayer && r.character == ch)
                return true;
        return false;
    }
    bool shot(CCharacter *ch, CCharacter *attacker) {
        if (!attacker || attacker == ch || !isPlayer(attacker))
            return false;
        for (auto &[id, r] : objects)
            if (r.isPlayer && r.character == ch) {
                // Only the shooter's simulation may request damage. Other peers
                // replay the confirmed hit, even if their local ray missed.
                if (attacker == player && hits.size() < 32)
                    hits.push_back(id);
                return true;
            }
        return false;
    }
    void captureRide(CCharacter *ch, CVehicle *car, Id action, int door, Id options) {
        if (!car || ch != player || !objects.count(user) || door < 0 || door > 8)
            return;
        for (auto &[id, r] : objects)
            if (r.car() == car && !local.count(id)) {
                auto &ride = objects.at(user).ped.input.ride;
                ride = {ride.serial + 1, id, action, Id(door), options};
                break;
            }
    }
    bool animateRide(Replica &r, CCharacter *ch, const Pose &p, bool mine) {
        auto &cmd = p.ride;
        if (!r.revision || !p.health || !cmd.serial) {
            r.rideSerial = cmd.serial;
            r.grace = 0;
            return false;
        }
        if (r.rideSerial != cmd.serial) {
            auto it = objects.find(cmd.car);
            auto car = it == objects.end() ? nullptr : it->second.car();
            if (!car)
                return false;
            r.rideSerial = cmd.serial;
            if (mine && cmd.action != Evicted)
                return false;
            r.eviction = mine;
            if (cmd.action == Enter || cmd.action == Hijack) {
                if (!ch->GetVehicle() && ch->GetEnteringVehicle() != car)
                    ch->EnterVehicle(car, cmd.door, (cmd.options & 1) || cmd.action == Hijack,
                                     cmd.options & 2);
                r.grace = cmd.action == Hijack ? 4.f : 2.5f;
            } else if (ch->GetVehicle() == car) {
                ch->ExitVehicle(cmd.action == Bail      ? 5
                                : cmd.action == Evicted ? 1
                                                        : 0,
                                cmd.options & 1, (cmd.options >> 1) & 1);
                r.grace = cmd.action == Bail ? 1.4f : 2.f;
            }
        }
        return r.grace > 0;
    }
    void impact(Replica &r, CCharacter *ch, const Entity &e) {
        auto src = objects.find(e.source);
        if (src == objects.end())
            return;
        auto &a = src->second;
        if (e.item && a.character && takeDamage.m_Result == InjectionResult::Success) {
            auto point = a.character->GetMatrix()->pos;
            int model = int(e.item) - 1;
            // The native handler selects the directional death animation
            // and sets the hit flag. Health is reconciled immediately below.
            float loss = std::max(.001f, r.displayed.health - e.pose.health);
            float scale = field<int>(ch, 0x760) == 0 ? .1f : 1.f;
            float modifier = field<float>(ch, 0x77c);
            float amount = loss / (scale * std::max(.01f, modifier));
            ch->SetHealth(r.displayed.health);
            takeDamage.thiscall(ch, amount, &point, &model, false, a.character);
            auto fx = *reinterpret_cast<void **>(0x70c704);
            if (fx && a.character != player) {
                auto pos = ch->GetMatrix()->pos;
                auto &aim = a.displayed;
                float h = aim.aimY - pos.Y;
                pos.Y += (aim.actions & Aim) && h >= 0 && h <= 2 ? h : 1.1f;
                alignas(16) Matrix m({1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}, pos);
                Id token[2]{};
                reinterpret_cast<void *(__thiscall *)(void *, Id *, Id, Matrix *)>(0x4de902)(fx, token,
                                                                                             0x168d0a97, &m);
            }
        } else if (!e.item && a.car() && !ch->GetVehicle()) {
            auto physics = body(a.controller);
            if (!physics || ch->GetHealth() <= 0)
                return;
            // HitByCar's final flag suppresses a second local damage roll.
            Vector4 velocity(e.impulseX * .1f, 0, e.impulseZ * .1f, 0);
            auto state = reinterpret_cast<char *>(ch) + 0x190;
            if (field<CCharacter *>(state, 4) != ch)
                return;
            reinterpret_cast<void(__thiscall *)(void *, Vector4 *, Vector4 *, void *, bool)>(0x51f4ea)(
                state, &velocity, nullptr, physics, true);
        }
    }
    void controls(CHandling *h, const Drive &d) {
        for (auto &[id, r] : objects)
            if (r.controller == h && r.owned) {
                r.drive = d;
                break;
            }
    }
    void step(CCharacter *ch) {
        for (auto &[id, r] : objects) {
            if (r.character != ch || !r.ped.active || r.grace > 0)
                continue;
            auto &p = r.ped.input;
            if (r.owned) {
                r.ped.capture(ch);
            } else {
                auto victim = objects.find(p.target);
                r.ped.play(ch, victim == objects.end() ? nullptr : victim->second.character);
            }
            break;
        }
    }
    bool melee(CCharacter *victim, CCharacter *attacker) {
        // The normal player request passes nullptr. The game resolves a
        // target during Step and only then calls MessageMelee on the victim.
        for (auto &[id, r] : objects) {
            if (!attacker || r.character != attacker || !r.ped.active)
                continue;
            if (!r.owned)
                return false; // replay delivers its confirmed message explicitly
            for (auto &[key, other] : objects)
                if (victim && other.character == victim && !local.count(key)) {
                    auto &input = r.ped.input;
                    input.target = key;
                    ++input.strike;
                    break;
                }
            break;
        }
        return true;
    }
    void fired(CWeapon *weapon) {
        for (auto &[id, r] : objects)
            if (r.owned && r.character &&
                reinterpret_cast<char *>(r.character) + 0xd0 == reinterpret_cast<char *>(weapon))
                ++r.ped.input.shots;
    }
    void mapItems(void *map) {
        for (auto &[id, marker] : handles) {
            auto &m = *marker;
            auto &p = m.point;
            if (m.entity) {
                auto it = objects.find(m.entity);
                if (it == objects.end())
                    continue;
                p = it->second.displayed;
                if (m.entity == user && player) {
                    auto mat = player->GetMatrix();
                    p.x = mat->pos.X;
                    p.y = mat->pos.Y;
                    p.z = mat->pos.Z;
                    p.yaw = atan2f(mat->forward.X, mat->forward.Z);
                }
            }
            MapItem item{{p.x, p.y, p.z, 1}, p.yaw, m.arrow ? 3u : 7u, m.label, 0, 0, 0, 0};
            if (m.arrow) {
                item.icon = 0xffffcf50;
                item.color = 1;
            } else {
                item.color = 0xff50cfff;
                item.options = 1;
            }
            reinterpret_cast<void(__thiscall *)(void *, MapItem *)>(0x4b9586)(map, &item);
        }
    }
    std::vector<Id> hits;
    void erase(Id id) override {
        auto it = objects.find(id);
        if (it == objects.end())
            return;
        auto &r = it->second;
        if (r.vehicle) {
            if (auto car = r.car()) {
                if (player && player->GetVehicle() == car)
                    player->EjectFromVehicle();
                for (auto &[other, x] : objects)
                    if (x.actor.m_pPointer && x.actor.m_pPointer->GetVehicle() == car)
                        x.actor.m_pPointer->EjectFromVehicle();
            }
            Core::VehSpawner->DestroyVehicle(r.vehicle.get());
        }
        if (auto ch = r.actor.m_pPointer) {
            for (auto &[key, other] : objects)
                if (other.character && field<CCharacter *>(other.character, 0x5f4) == ch)
                    field<CCharacter *>(other.character, 0x5f4) = nullptr;
            if (ch->GetVehicle())
                ch->EjectFromVehicle();
            CCharacterManager::GetInstance()->FreeCharacter(&r.actor);
        }
        if (r.acquired)
            Core::ResourceMgr->Release(Characters, r.model);
        objects.erase(it);
    }
    void reset() override {
        while (!objects.empty())
            erase(objects.begin()->first);
        handles.clear();
        user = 0;
        local.clear();
        hits.clear();
        held.clear();
    }
    void frame(CCharacter *ch) {
        player = ch;
        for (auto &[id, r] : objects)
            r.grace = std::max(0.f, r.grace - Core::DeltaTime);
        pressed.clear();
        DWORD pid = 0;
        GetWindowThreadProcessId(GetForegroundWindow(), &pid);
        cancelled = !ch || pid != GetCurrentProcessId() || Core::IsGamePaused() || ch->GetHealth() <= 0;
        for (int key : {8, 27, 37, 38, 39, 40, 112, 113, 114, 115, 116, 117, 118, 119, 120, 121, 122, 123}) {
            if (pid == GetCurrentProcessId() && (GetAsyncKeyState(key) & 0x8000)) {
                if (held.insert(key).second)
                    pressed.insert(key);
            } else
                held.erase(key);
        }
        for (auto &[id, e] : local)
            apply(e, 0);
    }
    void apply(const Entity &e, Id self) override {
        if (!player)
            return;
        if (objects.count(e.id) && objects.at(e.id).model != e.model)
            erase(e.id);
        auto &r = objects[e.id];
        if (self)
            user = self;
        r.isPlayer = e.kind == Player;
        if (e.kind == Vehicle)
            r.displayed = e.pose;
        r.owned = e.owner == self;
        r.model = e.model;
        const auto &p = e.pose;
        bool changed = r.revision != e.revision;
        if (e.kind == Vehicle) {
            if (!r.vehicle)
                r.vehicle =
                    Core::VehSpawner->RequestVehicle(tVehicleModelUID(e.model), p.x, p.y, p.z, p.yaw, true);
            if (!r.car())
                return;
            r.controller = handling(r.car());
            if (e.owner != self || (changed && self)) {
                place(r.car(), p);
                if (r.controller && !r.owned && e.owner)
                    drive(r.controller, p);
                restorePanels(r.car(), p, r.panels);
                if (changed)
                    r.drive = {};
            }
            r.revision = e.revision;
            return;
        }
        bool mine = e.id == self;
        CCharacter *ch = mine ? player : r.actor.m_pPointer;
        if (!mine && !ch) {
            if (!r.acquired) {
                Core::ResourceMgr->Acquire(Characters, e.model);
                r.acquired = true;
            }
            if (!Core::ResourceMgr->IsLoaded(Characters, e.model))
                return;
            Vector4 pos(p.x, p.y, p.z, 1), v(0, 0, 0, 0);
            auto mgr = CCharacterManager::GetInstance();
            mgr->CreateCharacter(&r.actor, ECharacterType(e.model), &pos, p.yaw,
                                 EnumAnimCondition::eACond_Default,
                                 e.kind == Player ? eCharacterRole_Network : eCharacterRole_Civilian, &v,
                                 false, {}, &v, false, 1.f);
            ch = r.actor.m_pPointer;
            if (!ch)
                return;
            mgr->CharacterSetNoFelon(ch, 2);
        }
        r.character = ch;
        if (self) {
            if (!r.ped.active || (changed && (r.owned || !r.ped.input.health))) {
                r.ped.input = p;
                r.ped.shots = p.shots;
                r.ped.strike = p.strike;
                r.ped.active = true;
            }
            if (!r.owned)
                r.ped.input = p;
        }
        GameCharacter actor(ch);
        if (mine && changed && ch->GetModel() != int(e.model))
            actor.SwapSkin(e.model, e.model);
        if (mine && e.weapon && r.grant != e.grant)
            equip(e.weapon);
        r.grant = e.grant;
        bool hit = r.revision && r.impactSerial != e.impact;
        if (hit)
            impact(r, ch, e);
        r.impactSerial = e.impact;
        r.displayed = p;
        bool animating = animateRide(r, ch, p, mine);
        if (changed || e.owner != self || (mine && r.eviction)) {
            auto car = p.car && objects.count(p.car) ? objects.at(p.car).car() : nullptr;
            if (!animating && ch->GetVehicle() && ch->GetVehicle() != car)
                ch->EjectFromVehicle();
            if (!animating && car && !ch->GetVehicle()) {
                // The previous driver can still be playing the exit animation.
                auto driver = field<CCharacter *>(car, 0x4e4);
                if (p.seat || !driver || driver == ch || !isPlayer(driver))
                    ch->TeleportToVehicle(car, p.seat, false);
            }
            if (p.health > 0 && (!r.revision || ch->GetHealth() <= 0 || ch->GetDeadState() == 3))
                actor.Revive();
            if (!animating)
                r.eviction = false;
            if (!animating && !car && !(mine && hit)) {
                actor.SetPosition(p.x, p.y, p.z);
                actor.SetRotation(0, sinf(p.yaw / 2), 0, cosf(p.yaw / 2));
            }
            actor.SetHealth(p.health);
        }
        r.revision = e.revision;
    }
    bool sample(const Entity &e, Pose &p) override {
        if (!player || !objects.count(e.id))
            return false;
        auto &r = objects.at(e.id);
        if (r.revision != e.revision)
            return false;
        if (e.kind == Vehicle) {
            if (!r.car() || !readCar(r.car(), p))
                return false;
            readDrive(p, r.drive);
            readPanels(r.car(), p);
            r.panels = p.panels;
            return true;
        }
        if (r.eviction)
            return false;
        p = r.ped.input;
        r.ped.input.actions &= ~Reload;
        auto ch = e.kind == Player ? player : r.actor.m_pPointer;
        if (!ch)
            return false;
        auto &m = *ch->GetMatrix();
        p.x = m.pos.X;
        p.y = m.pos.Y;
        p.z = m.pos.Z;
        p.yaw = atan2f(m.forward.X, m.forward.Z);
        p.health = std::clamp(ch->GetHealth(), 0.f, 1.f);
        p.car = p.seat = 0;
        if (auto car = ch->GetVehicle()) {
            for (auto &[id, x] : objects)
                if (x.car() == car && !local.count(id)) {
                    p.car = id;
                    auto driver = *reinterpret_cast<CCharacter **>(reinterpret_cast<char *>(car) + 0x4e4);
                    p.seat = driver == ch ? 0 : std::clamp(int(ch->GetVehicleDoor()), 1, 8);
                    break;
                }
        }
        return true;
    }
    int api(const char *key, lua_State *L) override {
        std::string_view op(key);
        if (op.find("Marker") != std::string_view::npos)
            return markerApi(op, L);
        if (op == "menuCancelled") {
            lua_pushboolean(L, cancelled);
            return 1;
        }
        if (op == "keyPressed") {
            lua_pushboolean(L, pressed.count(int(luaL_checkinteger(L, 1))));
            return 1;
        }
        if (op == "notify") {
            size_t n;
            auto s = luaL_checklstring(L, 1, &n);
            if (n <= 80 && !strchr(s, '%'))
                notify(s);
        }
        if (op == "setTime") {
            float seconds = float(luaL_checknumber(L, 1));
            auto clock = *reinterpret_cast<void **>(0x70c7e0);
            if (clock && seconds >= 0 && seconds < 86400)
                reinterpret_cast<void(__thiscall *)(void *, float)>(0x46c327)(clock, seconds);
        }
        if (op == "position" && player) {
            Vector4 p;
            player->GetPosition(&p);
            lua_pushnumber(L, p.X);
            lua_pushnumber(L, p.Y);
            lua_pushnumber(L, p.Z);
            return 3;
        }
        if (op == "destroyLocal") {
            Id id = Id(luaL_checkinteger(L, 1));
            if (local.erase(id))
                erase(id);
        }
        if ((op == "localVehicle" || op == "localNpc") && local.size() < 16) {
            Id kind = op == "localNpc" ? Npc : Vehicle, model = Id(luaL_checkinteger(L, 1));
            Pose p{float(luaL_checknumber(L, 2)), float(luaL_checknumber(L, 3)),
                   float(luaL_checknumber(L, 4)), float(luaL_optnumber(L, 5, 0))};
            if (!validModel(kind, model) || !p.valid())
                return 0;
            Id id = localId++;
            local[id] = {id, kind, 0, model, 0, 1, 0, p};
            lua_pushinteger(L, id);
            return 1;
        }
        return 0;
    }
};
static Adapter game;
static InlineHook carInput, bikeInput, characterStep, fireWeapon, addTargets;
static InlineHook attackMode, receiveMode, enterVehicle, exitVehicle;
static void __fastcall chooseAttack(void *state, void *) {
    auto victim = *reinterpret_cast<CCharacter **>(0x70702c);
    auto data = field<void *>(state, 0);
    if (!data || !game.isPlayer(victim))
        return attackMode.thiscall(state);
    // SetMeleeMode chooses grab for role zero and shove for the network role.
    // Scope the role override to this choice, preserving normal NPC combat.
    auto &role = field<int>(data, 0x750);
    int saved = role;
    role = eCharacterRole_Network;
    attackMode.thiscall(state);
    role = saved;
}
static void __fastcall chooseReaction(void *state, void *) {
    auto victim = field<CCharacter *>(state, 4);
    auto attacker = victim ? field<CCharacter *>(victim, 0x5f4) : nullptr;
    if (!attacker || !game.isPlayer(victim))
        return receiveMode.thiscall(state);
    // The victim may step before the attacker. Force the paired shove clip.
    auto &clip = field<int>(attacker, 0x624);
    auto &role = field<int>(attacker, 0x760);
    int saved = clip, oldRole = role;
    clip = 0x7a;
    role = eCharacterRole_Network;
    receiveMode.thiscall(state);
    role = oldRole;
    clip = saved;
}
static void __fastcall enterUpdate(CCharacter *ch, void *, CVehicle *car, int door, bool hijack, bool flag) {
    bool pending = field<uint8_t>(ch, 0x7b1);
    enterVehicle.thiscall(ch, car, door, hijack, flag);
    if (!pending && field<uint8_t>(ch, 0x7b1))
        game.captureRide(ch, car, hijack ? Hijack : Enter, door, Id(hijack) | (Id(flag) << 1));
}
static void __fastcall exitUpdate(CCharacter *ch, void *, int reason, bool first, bool second) {
    auto car = ch->GetVehicle();
    bool pending = field<uint8_t>(ch, 0x7b2);
    exitVehicle.thiscall(ch, reason, first, second);
    if (!pending && field<uint8_t>(ch, 0x7b2) && (reason == 0 || reason == 5))
        game.captureRide(ch, car, reason == 5 ? Bail : Leave, 0, Id(first) | (Id(second) << 1));
}
static void __fastcall damageUpdate(CCharacter *ch, void *, float amount, Vector4 *origin, int *model,
                                    bool flag, CCharacter *attacker) {
    if (model && amount > 0 && game.shot(ch, attacker))
        return;
    takeDamage.thiscall(ch, amount, origin, model, flag, attacker);
}
static void __fastcall carControls(CHandling *h, void *, Drive *d) {
    game.controls(h, *d);
    carInput.thiscall(h, d);
}
static void __fastcall bikeControls(CHandling *h, void *, Drive *d) {
    game.controls(h, *d);
    bikeInput.thiscall(h, d);
}
static void __fastcall characterUpdate(CCharacter *ch, void *) {
    game.step(ch);
    characterStep.thiscall(ch);
}
static bool __fastcall weaponUpdate(CWeapon *w, void *) {
    bool fired = fireWeapon.thiscall<bool>(w);
    if (fired)
        game.fired(w);
    return fired;
}
static void __fastcall meleeUpdate(CCharacter *victim, void *, CCharacter *attacker) {
    if (game.melee(victim, attacker))
        messageMelee.thiscall(victim, attacker);
}
static void __fastcall mapUpdate(void *manager, void *, void *map) {
    addTargets.thiscall(manager, map);
    if (map)
        game.mapItems(map);
}
void InstallHooks() {
    attackMode = InlineHook::Create(0x519e50, chooseAttack);
    receiveMode = InlineHook::Create(0x51a025, chooseReaction);
    enterVehicle = InlineHook::Create(0x4ebf46, enterUpdate);
    exitVehicle = InlineHook::Create(0x4eb560, exitUpdate);
    takeDamage = InlineHook::Create(0x4efc97, damageUpdate);
    carInput = InlineHook::Create(0x58cb57, carControls);
    bikeInput = InlineHook::Create(0x588c40, bikeControls);
    characterStep = InlineHook::Create(0x4f1b45, characterUpdate);
    messageMelee = InlineHook::Create(0x4ebe71, meleeUpdate);
    fireWeapon = InlineHook::Create(0x525268, weaponUpdate);
    addTargets = InlineHook::Create(0x47454b, mapUpdate);
}
static std::unique_ptr<Session> session;
void Option(const std::string &value) {
    if (value == "-era=78")
        era = Then;
    if (value == "-era=06")
        era = Now;
    if (value.rfind("-host=", 0) == 0)
        host = value.substr(6);
    if (value.rfind("-name=", 0) == 0)
        username = value.substr(6);
    if (value.rfind("-port=", 0) == 0)
        port = atoi(value.c_str() + 6);
}
void Stop() {
    if (session) {
        session.reset();
        enet_deinitialize();
    }
}
void Start() {
    if (host.empty() || enet_initialize() != 0)
        return;
    try {
        session = std::make_unique<Session>(game, host, port, username, era);
    } catch (const std::exception &ex) {
        enet_deinitialize();
        notify(ex.what());
    }
}
void Update(CCharacter *player, float dt) {
    if (!session)
        return;
    try {
        game.frame(player);
        session->update(dt);
        for (auto id : game.hits)
            for (auto &[name, vm] : session->scripts)
                vm->call("onHit", id);
        game.hits.clear();
    } catch (const std::exception &ex) {
        fprintf(stderr, "%s\n", ex.what());
        Stop();
        notify("Disconnected from server");
    }
}
} // namespace Multiplayer
