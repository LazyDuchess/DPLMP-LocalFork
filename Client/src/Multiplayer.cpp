#include "mp/Session.h"
#include "Multiplayer.h"
#include "Core.h"
#include "TextOverlay.h"
#include "PassengerCamera.h"
#include "VehicleTransform.h"
#include "dpl/CLifeSystem.h"
#include "dpl/GameCamera.h"
#ifdef _MSC_VER
#include <intrin.h>
#define CALL_SITE reinterpret_cast<uintptr_t>(_ReturnAddress())
#else
#define CALL_SITE reinterpret_cast<uintptr_t>(__builtin_return_address(0))
#endif
#include "dpl/CPCViewport.h"
#include "scan.h"
#include "LuaCharacter.h"
#include "dpl/CCharacterManager.h"
#include "dpl/CHandling.h"
#include "dpl/UINotification.h"
#include "mathutil.h"
#include <windows.h>
#include <algorithm>
#include <set>
#include <vector>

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

static InlineHook messageMelee, takeDamage, runMode, shoot, bullet, explosion, trace;
static Matrix networkMatrix(const Pose &p);
#include "ReplicaState.h"
#include "MapMarkers.h"
struct Replica {
    PedState ped;
    Drive drive;
    CHandling *controller = nullptr;
    CCharacter *character = nullptr;
    Pose displayed;
    VehicleTransform transform;
    bool owned = false, isPlayer = false;
    Id rideSerial = 0, impactSerial = 0;
    float grace = 0, reaction = 0;
    bool eviction = false;
    bool waitingForDoor = false;
    glm::vec2 approachVelocity{};
    float approachHold = 0;
    void approach(glm::vec2 velocity) {
        approachVelocity = velocity;
        approachHold = .12f;
    }
    AutoPtr<CCharacter, int> actor{};
    std::shared_ptr<VehicleSpawnRequest> vehicle;
    Id model = 0, revision = 0, grant = 0;
    bool acquired = false;
    bool stripping = false;
    Id addedGrant = 0;
    CVehicle *car() const { return vehicle ? vehicle->m_Vehicle : nullptr; }
};
// ClearAllWeapons walks a circular list until it reaches the sentinel,
// then pops count entries from the tail. Never enter it with partial links.
static bool inventoryReady(void *inventory) {
    auto base = reinterpret_cast<uintptr_t>(inventory);
    auto sentinel = base + 0x9c;
    auto count = field<Id>(inventory, 0x98);
    if (count > 12)
        return false;
    auto previous = sentinel;
    auto node = field<uintptr_t>(inventory, 0xa0);
    for (Id i = 0; i < count; ++i) {
        if (node < base || node >= base + 0x90 || (node - base) % 12)
            return false;
        auto link = reinterpret_cast<void *>(node);
        if (field<uintptr_t>(link, 0) != previous || !field<void *>(link, 8))
            return false;
        previous = node;
        node = field<uintptr_t>(link, 4);
    }
    return node == sentinel && field<uintptr_t>(inventory, 0x9c) == previous;
}
// CCharacterWeapons::AddWeapon returns whether the weapon was already
// present. Look it up after insertion and let the native selector check it.
static bool equip(Replica &r, CCharacter *ch, void *inventory, const Entity &e) {
    const int model = int(e.weapon) - 1;
    auto find = reinterpret_cast<CWeapon *(__thiscall *)(void *, int)>(0x4fb2b1);
    auto owned = find(inventory, model);
    auto held = ch->GetWeapon();
    bool drawn = held && held->pData && held->pData->WeaponType == model;
    if (!owned || r.addedGrant != e.grant) {
        if (!owned && field<Id>(inventory, 0x98) >= 12)
            return false;
        // Match GiveWeapon's clip count and unlimited starter pistols.
        reinterpret_cast<bool(__thiscall *)(void *, int, unsigned, bool)>(0x4fb5a0)(inventory, model, 1,
                                                                                    model == 0 || model == 7);
        owned = find(inventory, model);
        if (!owned)
            return false;
        // The driver copies the live gun's ammo back into the list every step.
        if (drawn && held != owned)
            reinterpret_cast<void(__thiscall *)(CWeapon *, unsigned)>(0x5251f4)(held, 1);
        r.addedGrant = e.grant;
    }
    // Cycling starts at the pending entry. Rebind it even on a refill
    // or after a strip. A delayed selection must not grant another clip.
    field<CWeapon *>(inventory, 0xa8) = owned;
    reinterpret_cast<bool(__thiscall *)(void *)>(0x4fb47a)(inventory);
    if (field<CWeapon *>(inventory, 0xa4) != owned)
        return false;
    if (held && !drawn && !ch->GetVehicle() && !ch->GetEnteringVehicle())
        ch->DrawWeapon({owned});
    return true;
}
static void updateInventory(Replica &r, CCharacter *ch, const Entity &e) {
    if (!e.pose.health || ch->GetHealth() <= 0 || ch->GetDeadState() == 3)
        return;
    // Vehicle entry can disable weapon input (4a216c). Forced exits and
    // respawns can skip the driver's restore at 4a2005. DrawWeapon and
    // the on-foot cycle handler both check this permission.
    if (e.weapon && !field<uint8_t>(ch, 0x7a5) && !ch->GetVehicle() && !ch->GetEnteringVehicle() &&
        !field<uint8_t>(ch, 0x7b1) && field<int>(ch, 0x670) == 1 && !ch->GetDeadState())
        field<uint8_t>(ch, 0x7a5) = 1;
    if (r.grant == e.grant)
        return;
    auto life = CLifeSystem::GetInstance();
    auto localPlayer = life ? life->GetPlayer() : nullptr;
    auto driver = localPlayer ? localPlayer->GetDriverBehaviour() : nullptr;
    if (!driver || driver->GetCharacter() != ch)
        return;
    auto inventory = reinterpret_cast<char *>(driver) + 0x20c;
    if (!inventoryReady(inventory))
        return;
    if (!e.weapon && !r.stripping) {
        stripHeld(ch);
        r.ped.input.held = 0;
        r.ped.input.actions &= ~(Aim | Reload);
        r.stripping = true;
        return;
    }
    if (r.stripping) {
        // Complete a pending strip even if a new grant arrived in between.
        if (ch->ValidWeapon() || field<void *>(ch, 0x5c4) || field<int>(ch, 0x650))
            stripHeld(ch);
        reinterpret_cast<void(__thiscall *)(void *)>(0x4fb55f)(inventory);
        r.stripping = false;
    }
    if (e.weapon && !equip(r, ch, inventory, e))
        return;
    r.grant = e.grant;
}
static CHandling *handling(CVehicle *car) {
    if (!car || field<uintptr_t>(car, 0) != 0x653170)
        return nullptr;
    auto h = field<CHandling *>(car, 0x4e0);
    if (!h)
        return nullptr;
    // Check the concrete PC class before touching any extended vtable slots.
    auto table = field<uintptr_t>(h, 0);
    if (table != 0x652780 && table != 0x652970)
        return nullptr;
    return field<void *>(h, table == 0x652780 ? 0x54 : 0xa0) ? h : nullptr;
}
// The car and bike Teleport implementations pass the third argument
// to the physics body's linear velocity setter.
static void *body(CHandling *h) {
    if (!h)
        return nullptr;
    auto table = field<uintptr_t>(h, 0);
    if (table != 0x652780 && table != 0x652970)
        return nullptr;
    return field<void *>(h, table == 0x652780 ? 0x54 : 0xa0);
}
// The handling renderer normally blends two physics steps. For replicas
// this would interpolate a second time and include local collision drift.
// Keep the exact network matrix for camera, rider and body queries alike.
static std::map<void *, Matrix> renderMatrices;
// The game may advance simulation between camera setup and drawing the
// chassis. Both passes use the first passenger transform of this presentation.
struct PassengerFrame {
    CHandling *target = nullptr;
    Matrix matrix;
    bool latched = false;

    const Matrix &use(CHandling *h, const Matrix &current) {
        if (h != target || !target)
            return current;
        if (!latched) {
            matrix = current;
            latched = true;
        }
        return matrix;
    }
};
static PassengerFrame passengerFrame;
void FinishRender() { passengerFrame.latched = false; }
static InlineHook carMatrix, bikeMatrix, carPose, bikePose, fragmentMatrix;
static InlineHook carInput, bikeInput;
static bool canRide(CVehicle *v) {
    auto h = handling(v);
    return h &&
           (field<uintptr_t>(h, 0) == 0x652780 ? bikeInput : carInput).m_Result == InjectionResult::Success;
}
// The follow camera also calls the non-interpolating accessor, which
// otherwise includes physics drift since the last network placement.
template <bool bike> static Matrix *__fastcall vehiclePose(CHandling *h, void *, Matrix *out) {
    auto i = renderMatrices.find(h);
    if (i == renderMatrices.end())
        return (bike ? bikePose : carPose).thiscall<Matrix *>(h, out);
    *out = passengerFrame.latched ? passengerFrame.use(h, i->second) : i->second;
    return out;
}
template <bool bike> static Matrix *__fastcall vehicleMatrix(CHandling *h, void *, Matrix *out, float alpha) {
    auto i = renderMatrices.find(h);
    if (i != renderMatrices.end()) {
        // Only the actual CVehicle::Draw query may latch a new frame.
        // Earlier simulation queries can run before the next network update.
        bool drawing = CALL_SITE == 0x5a2fb1;
        *out = drawing || passengerFrame.latched ? passengerFrame.use(h, i->second) : i->second;
        if (drawing)
            drawHangingPanels(h, *out);
        return out;
    }
    return (bike ? bikeMatrix : carMatrix).thiscall<Matrix *>(h, out, alpha);
}
static Matrix *__fastcall pieceMatrix(Matrix *out, Matrix *previous, Matrix *current, float alpha) {
    auto i = renderMatrices.find(previous);
    if (i != renderMatrices.end()) {
        *out = i->second;
        return out;
    }
    return fragmentMatrix.fastcall<Matrix *>(out, previous, current, alpha);
}
// Both handling and fragment renderers must see the buffered pose even
// when the physics world defers a transform or advances another substep.
static Matrix networkMatrix(const Pose &p) {
    auto m = glm::mat4_cast(glm::quat(glm::vec3(p.pitch, p.yaw, p.roll)));
    m[3] = glm::vec4(p.x, p.y, p.z, 1);
    return fromGLM(m);
}
static void place(CVehicle *car, CHandling *h, const Pose &p, const VehicleTransform &transform,
                  bool remote) {
    auto physics = body(h);
    if (!physics)
        return;
    const auto &q = transform.rotation;
    // Refresh the native cache as well so taking control starts at the last
    // displayed transform and the original interpolation path can resume.
    using Teleport = void(__thiscall *)(CHandling *, Vector4, Vector4, Vector4);
    auto teleport = field<uintptr_t>(h, 0) == 0x652780 ? 0x58ad5d : 0x58f7d4;
    reinterpret_cast<Teleport>(teleport)(h, {p.x, p.y, p.z, 1}, {q.x, q.y, q.z, q.w}, {p.vx, p.vy, p.vz, 0});
    if (remote)
        renderMatrices.insert_or_assign(h, fromGLM(transform.matrix()));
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
        p.vy = std::clamp(v.Y, -100.f, 100.f);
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
static std::unique_ptr<Session> session;
static void *mainViewport = nullptr;
static InlineHook createGrenade, createRocket, stepGrenade, stepRocket;
static InlineHook crashCamera;
static InlineHook cameraUpdate, viewportDestroy, validWeapon, visualShot;
static PassengerCamera followCamera;
// GameCamera::Draw calls IViewport::SetCameraToWorldTransform (+0xa8).
// Only adjust that pass. Other callers include the map and reflections.
static void __fastcall setCamera(void *viewport, void *, Matrix *view) {
    alignas(16) Matrix adjusted;
    if (CALL_SITE == 0x55b179 && view && followCamera.car) {
        auto target = renderMatrices.find(passengerFrame.target);
        auto camera = GameCamera::GetInstance();
        // GameCamera::Draw uses the override (+c8) instead of the main
        // controller (+c4) for temporary views. Leave those views alone.
        if (target != renderMatrices.end() && camera && !field<void *>(camera, 0xc8)) {
            const auto &shown = passengerFrame.use(passengerFrame.target, target->second);
            followCamera.anchor = glm::vec3(toGLM(shown.pos));
            auto native = toGLM(*view);
            // Preserve the native handedness even for reflected view bases.
            bool reflected = glm::determinant(glm::mat3(native)) < 0;
            if (reflected)
                native[2] = -native[2];
            auto eye = followCamera.adjust(glm::vec3(native[3]), glm::quat_cast(native),
                                           field<uintptr_t>(camera, 0xc4));
            if (followCamera.ready) {
                auto result = glm::mat4_cast(followCamera.facing);
                if (reflected)
                    result[2] = -result[2];
                result[3] = glm::vec4(eye, view->pos.W);
                adjusted = fromGLM(result);
                view = &adjusted;
            }
        }
    }
    cameraUpdate.thiscall(viewport, view);
}
static void __fastcall releaseViewport(void *viewport, void *) {
    if (mainViewport == viewport)
        mainViewport = nullptr;
    viewportDestroy.thiscall(viewport);
}
void CaptureViewport(void *viewport) {
    if (viewport && field<uintptr_t>(viewport, 0) == 0x655910 && !field<int>(viewport, 0xc) &&
        viewportDestroy.m_Result == InjectionResult::Success)
        mainViewport = viewport;
}
#include "Breakables.h"
class Adapter final : public Game {
    std::map<Id, Replica> objects;
    Scene local;
    Id localId = 0x80000000;
    std::set<int> pressed, held;
    bool cancelled = false;
    Id user = 0;

  public:
    bool remoteCar(CVehicle *car) const {
        if (car)
            for (auto &[id, r] : objects)
                if (r.car() == car && r.revision && !r.owned && !local.count(id))
                    return true;
        return false;
    }
    CCharacter *player = nullptr;
#include "PlayerInput.h"
    std::vector<Effect> outgoing;
    // Native fragment slots are recycled. Bind a fresh sequence on every
    // successful allocation and only report the step of that exact object.
    struct Flight {
        Id owner, serial;
    };
    std::map<void *, Flight> fragments;
    Id sequence = 0;
    Flight replay{};
    void *stepping = nullptr;
    void record(const Effect &ev) {
        if (user && ev.valid() && outgoing.size() < 24)
            outgoing.push_back(ev);
    }
    void bindFlight(void *piece, Id model, void *data) {
        fragments.erase(piece);
        if (!user)
            return;
        if (replay.owner) {
            fragments[piece] = replay;
            return;
        }
        if (!session || !session->scene.count(user))
            return;
        auto &e = session->scene.at(user);
        if (e.weapon != model + 1 && e.pose.held != model + 1)
            return;
        auto &x = field<Vector4>(data, 0), &v = field<Vector4>(data, 0x10);
        if (!++sequence)
            ++sequence;
        fragments[piece] = {user, sequence};
        record({Launch, model, x.X, x.Y, x.Z, v.X, v.Y, v.Z, 0, sequence});
    }
    bool detonation(Vector4 p) {
        auto it = fragments.find(stepping);
        if (it == fragments.end())
            return false;
        if (it->second.owner != user)
            return true;
        record({Blast, 0, p.X, p.Y, p.Z, 0, 0, 0, 0, it->second.serial});
        return false;
    }
    Id carFor(void *physics) {
        for (auto &[id, r] : objects)
            if (physics && r.car() && body(handling(r.car())) == physics && !local.count(id))
                return id;
        return 0;
    }
    void roundHit(Effect fx, void *physics) {
        // Keep the shot relative to the hit car as it moves between ticks.
        if (auto car = carFor(physics)) {
            auto &p = objects.at(car).displayed;
            fx.x -= p.x;
            fx.y -= p.y;
            fx.z -= p.z;
            fx.vehicle = car;
        }
        record(fx);
    }
    void playback(Id id, const Effect &ev) override {
        auto it = objects.find(id);
        if (it == objects.end() || !it->second.isPlayer)
            return;
        auto ch = it->second.character;
        Vector4 pos(ev.x, ev.y, ev.z, 1), dir(ev.dx, ev.dy, ev.dz, 0);
        auto mgr = *reinterpret_cast<void **>(0x70c6c8);
        if (ev.type == Crash) {
            auto car = objects.find(ev.object);
            auto camera = GameCamera::GetInstance();
            if (!camera || !player || car == objects.end() || !car->second.car() ||
                crashCamera.m_Result != InjectionResult::Success)
                return;
            if (player->GetVehicle() == car->second.car() && passenger())
                crashCamera.thiscall(camera, bool(ev.serial & 1), ev.dx, ev.dy, bool(ev.serial & 2));
            else if (ev.dx >= .30f) {
                // The positional effect attenuates with distance for bystanders.
                reinterpret_cast<void(__thiscall *)(GameCamera *, Vector4 *, float, float, bool)>(0x55a935)(
                    camera, &pos, ev.dx * .3f, ev.dy, false);
            }
            return;
        }
        if (ev.type == RunOver) {
            auto car = objects.find(ev.object);
            if (!ch || car == objects.end() || !car->second.car() || ch->GetVehicle())
                return;
            auto physics = body(handling(car->second.car()));
            auto state = reinterpret_cast<char *>(ch) + 0x190;
            if (!physics || field<CCharacter *>(state, 4) != ch ||
                runMode.m_Result != InjectionResult::Success)
                return;
            // Enter the committed mode directly, bypassing local collision thresholds.
            runMode.thiscall(state, &dir, static_cast<Vector4 *>(nullptr), physics);
            it->second.reaction = .65f;
        } else if (mgr && ev.type == Blast && explosion.m_Result == InjectionResult::Success) {
            explosion.thiscall(mgr, pos, 2.f, 8.5f, 6, 2, 0);
        } else if (mgr && ch && ev.object < 15 && (ev.object < 7) == (era == Then)) {
            if (ev.type == Round && ev.object != 6 && ev.object != 13 &&
                bullet.m_Result == InjectionResult::Success) {
                // Replay the actual post-spread ray through the native vehicle damage/decal path.
                if (ev.vehicle) {
                    auto car = objects.find(ev.vehicle);
                    if (car == objects.end() || !car->second.car())
                        return;
                    auto &p = car->second.displayed;
                    pos.X += p.x;
                    pos.Y += p.y;
                    pos.Z += p.z;
                }
                bullet.thiscall(mgr, pos, dir, ev.object, ch, 0, 1, 0);
            } else if (ev.type == Launch && ev.object == 6 &&
                       createGrenade.m_Result == InjectionResult::Success) {
                replay = {id, ev.serial};
                reinterpret_cast<void(__thiscall *)(void *, Vector4, Vector4)>(0x52eda0)(mgr, pos, dir);
                replay = {};
            } else if (ev.type == Launch && ev.object == 13 &&
                       createRocket.m_Result == InjectionResult::Success) {
                replay = {id, ev.serial};
                reinterpret_cast<void(__thiscall *)(void *, Vector4 *, Vector4, CCharacter *, void *)>(
                    0x52ecf9)(mgr, &pos, dir, ch, nullptr);
                replay = {};
            }
        }
    }

    bool isPlayer(CCharacter *ch) const {
        if (!ch)
            return false;
        for (auto &[id, r] : objects)
            if (r.isPlayer && r.character == ch)
                return true;
        return false;
    }
    // Some automatic fire paths skip TakeDamage on network characters.
    // Use the nearest standing/crouched replica along the actual spread ray,
    // bounded by the first surface in the game's own physics trace.
    void automaticHit(Vector4 start, Vector4 dir, float limit) {
        if (!(limit > 0) || hits.size() >= 32)
            return;
        float len = std::sqrt(dir.X * dir.X + dir.Y * dir.Y + dir.Z * dir.Z);
        if (!(len > .001f))
            return;
        float best = std::min(limit, 100.f);
        Id victim = 0;
        for (auto &[id, r] : objects) {
            auto ch = r.character;
            if (!r.isPlayer || !ch || ch == player || ch->GetVehicle() || ch->GetHealth() <= 0)
                continue;
            auto p = ch->GetMatrix()->pos;
            float height = (r.ped.input.actions & Crouch) ? 1.15f : 1.8f;
            for (float h = .27f; h <= height; h += .31f) {
                float x = p.X - start.X, y = p.Y + h - start.Y, z = p.Z - start.Z;
                float t = (x * dir.X + y * dir.Y + z * dir.Z) / len;
                float d = x * x + y * y + z * z - t * t;
                if (t <= 0 || d > .09f)
                    continue;
                float entry = t - std::sqrt(.09f - d);
                if (entry < best) {
                    victim = id;
                    best = entry;
                }
            }
        }
        if (victim)
            hits.push_back(victim);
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
            r.waitingForDoor = false;
            r.eviction = false;
            return false;
        }
        if (r.rideSerial != cmd.serial) {
            auto it = objects.find(cmd.car);
            auto car = it == objects.end() ? nullptr : it->second.car();
            if (!car)
                return false;
            r.rideSerial = cmd.serial;
            r.waitingForDoor = false;
            if (mine && cmd.action != Evicted)
                return false;
            r.eviction = mine;
            if (cmd.action == Enter || cmd.action == Hijack) {
                r.waitingForDoor = true;
                r.approachHold = 0;
                r.grace = cmd.action == Hijack ? 4.f : 3.5f;
            } else if (ch->GetVehicle() == car && !field<uint8_t>(ch, 0x7b2)) {
                ch->ExitVehicle(cmd.action == Bail      ? 5
                                : cmd.action == Evicted ? 1
                                                        : 0,
                                cmd.options & 1, (cmd.options >> 1) & 1);
                r.grace = cmd.action == Bail ? 1.4f : 2.f;
            }
        }
        // An entry can arrive before the handling body or a usable door
        // exists. Retry until accepted, then leave the native transition alone.
        if (r.waitingForDoor && r.grace > 0) {
            auto it = objects.find(cmd.car);
            auto car = it == objects.end() ? nullptr : it->second.car();
            if (car && handling(car) && !ch->GetVehicle() && !ch->GetEnteringVehicle() &&
                !field<uint8_t>(ch, 0x7b1) && hasSeat(car, cmd.door)) {
                // The native NPC entry skips the player's run-up. Follow
                // the owner's route until the selected door is in reach.
                auto h = handling(car);
                alignas(16) Matrix m;
                auto table = field<uintptr_t *>(h, 0);
                reinterpret_cast<Matrix *(__thiscall *)(CHandling *, Matrix *)>(table[2])(h, &m);
                // A delayed packet may already put the owner at the door.
                // Bound catch-up speed so that gap still plays as a run.
                auto here = ch->GetMatrix()->pos;
                auto gap = glm::vec2(p.x - here.X, p.z - here.Z);
                float length = glm::length(gap);
                if (!p.car && length > .4f && length < 8.f && seatDistance(car, m, cmd.door, here) > 2.25f) {
                    auto direction = gap / length;
                    float step = std::min(length, std::max(0.f, Core::DeltaTime) * 6.f);
                    r.approach(direction * 6.f);
                    GameCharacter(ch).SetPosition(here.X + direction.x * step, p.y,
                                                  here.Z + direction.y * step);
                    return true;
                }
                if (!p.car && seatDistance(car, m, cmd.door, {p.x, p.y, p.z, 1}) > 2.25f) {
                    auto delta = glm::vec2(p.x - r.displayed.x, p.z - r.displayed.z);
                    auto speed = glm::length(delta) / std::max(.001f, Core::DeltaTime);
                    // The owner can be following a scripted path with no
                    // movement input. Derive the gait from actual travel and
                    // bridge duplicate poses between network updates.
                    if (speed > .05f)
                        r.approach(glm::normalize(delta) * std::min(speed, 6.f));
                    return false;
                }
                ch->EnterVehicle(car, cmd.door, (cmd.options & TakeDriverSeat) || cmd.action == Hijack, true);
            }
            if (ch->GetVehicle() || ch->GetEnteringVehicle() || field<uint8_t>(ch, 0x7b1))
                r.waitingForDoor = false;
        }
        if ((cmd.action == Enter || cmd.action == Hijack) &&
            (ch->GetEnteringVehicle() || field<uint8_t>(ch, 0x7b1)))
            return true;
        if (cmd.action == Evicted) {
            if (field<uint8_t>(ch, 0x7b2))
                return true;
            if (mine && !ch->GetVehicle())
                r.grace = 0;
        }
        if (cmd.action == Enter && p.car && ch->GetVehicle() && !ch->GetEnteringVehicle())
            r.grace = 0;
        return r.grace > 0;
    }
    bool takingOver(Id car) const {
        for (auto &[id, r] : objects)
            if (r.character && r.displayed.ride.car == car && r.displayed.ride.action == Hijack &&
                (r.grace > 0 || r.character->GetEnteringVehicle()))
                return true;
        return false;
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
        }
    }
    void controls(CHandling *h, const Drive &d) {
        for (auto &[id, r] : objects)
            if (r.controller == h && r.owned) {
                r.drive = d;
                break;
            }
    }
    void syncGround(void *state) {
        auto ch = field<CCharacter *>(state, 4);
        if (!ch)
            return;
        for (auto &[id, r] : objects) {
            if (r.character != ch || r.owned || !r.ped.active || r.grace > 0 || r.reaction > 0)
                continue;
            auto &p = r.ped.input;
            if (p.health && !p.car && state == onFoot(ch))
                field<uint8_t>(state, 0xba) = p.fall == FallIdle || p.fall == FallMoving;
            break;
        }
    }
    void step(CCharacter *ch) {
        for (auto &[id, r] : objects) {
            if (r.character != ch || !r.ped.active || r.reaction > 0)
                continue;
            auto &p = r.ped.input;
            if (r.grace > 0) {
                if (r.waitingForDoor && !r.owned && p.health && !p.car && !field<uint8_t>(ch, 0x7b1)) {
                    if (auto state = onFoot(ch)) {
                        auto v = r.approachHold > 0 ? r.approachVelocity : glm::vec2{};
                        ch->Walk(Vector4(v.x, 0, v.y, 0), false, false);
                        // Start the native skin-specific walk/run blend once
                        // from idle. Leave its phase and the door animation alone.
                        if (r.approachHold > 0 && field<int>(state, 8) == 1)
                            reinterpret_cast<void(__thiscall *)(void *, float, bool)>(0x51305f)(
                                state, glm::length(v), false);
                    }
                }
                return;
            }
            if (r.owned) {
                r.ped.capture(ch);
            } else {
                if (ch->GetEnteringVehicle() || field<uint8_t>(ch, 0x7b1))
                    return;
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
            if (r.controller == passengerFrame.target)
                passengerFrame = {};
            renderMatrices.erase(r.controller);
            hangingPanels.erase(r.controller);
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
    void trackPassenger(float dt) {
        // Use the same cached matrix as vehicleMatrix, after interpolation.
        // Never retain native pointers across frames or vehicle removal.
        if (player && session->scene.count(user)) {
            auto &p = session->scene.at(user).pose;
            auto it = objects.find(p.car);
            if (p.health && p.seat && it != objects.end() && !it->second.owned && it->second.car() &&
                player->GetVehicle() == it->second.car()) {
                auto m = renderMatrices.find(it->second.controller);
                if (m != renderMatrices.end()) {
                    auto &pose = it->second.displayed;
                    if (passengerFrame.target != it->second.controller ||
                        glm::distance(followCamera.anchor, glm::vec3(toGLM(m->second.pos))) > 10.f) {
                        passengerFrame = {};
                        passengerFrame.target = it->second.controller;
                    }
                    followCamera.follow(p.car, glm::vec3(toGLM(m->second.pos)), dt,
                                        std::hypot(pose.vx, pose.vz));
                    return;
                }
            }
        }
        passengerFrame = {};
        followCamera = {};
    }
    void reset() override {
        passengerFrame = {};
        followCamera = {};
        renderMatrices.clear();
        hangingPanels.clear();
        props.reset();
        Overlay::labels.clear();
        typing.clear();
        sinceE = requestedCar = 0;
        waitForRelease = false;
        while (!objects.empty())
            erase(objects.begin()->first);
        handles.clear();
        approaching = false;
        rideCar = requestedCar = sinceE = 0;
        user = 0;
        local.clear();
        hits.clear();
        outgoing.clear();
        fragments.clear();
        held.clear();
    }
    void frame(CCharacter *ch) {
        renderMatrices.clear();
        hangingPanels.clear();
        player = ch;
        Overlay::labels.clear();
        if (!blocked())
            typing.clear();
        for (auto &[id, r] : objects) {
            r.approachHold = std::max(0.f, r.approachHold - Core::DeltaTime);
            r.grace = std::max(0.f, r.grace - Core::DeltaTime);
            r.reaction = std::max(0.f, r.reaction - Core::DeltaTime);
        }
        pressed.clear();
        DWORD pid = 0;
        GetWindowThreadProcessId(GetForegroundWindow(), &pid);
        cancelled = !ch || pid != GetCurrentProcessId() || Core::IsGamePaused() || ch->GetHealth() <= 0;
        for (int key : {8,   13,  27,  37,  38,  39,  40,  84,  89,  160, 112,
                        113, 114, 115, 116, 117, 118, 119, 120, 121, 122, 123}) {
            if (pid == GetCurrentProcessId() && (GetAsyncKeyState(key) & 0x8000)) {
                if (held.insert(key).second)
                    pressed.insert(key);
            } else
                held.erase(key);
        }
        entryFrame();
        for (auto &[id, e] : local)
            apply(e, 0);
    }
    void apply(const Entity &e, Id self, const Motion *motion = nullptr) override {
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
        bool wasOwner = r.owned;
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
            if (!r.controller)
                return;
            if (r.owned && wasOwner && r.revision && r.impactSerial != e.impact) {
                // Preserve the owner's native deformation and decal updates.
                auto &damage = field<float>(r.car(), 0x574);
                damage = std::max(damage, 1.f - p.health - field<float>(r.car(), 0x578));
            } else if (e.owner != self || (changed && self)) {
                r.transform.update(p, motion, e.owner, Core::DeltaTime, changed || wasOwner || !p.health);
                r.displayed.x = r.transform.position.x;
                r.displayed.y = r.transform.position.y;
                r.displayed.z = r.transform.position.z;
                place(r.car(), r.controller, r.displayed, r.transform, !r.owned);
                if (r.controller && !r.owned && e.owner)
                    drive(r.controller, p);
                restorePanels(r.car(), p, motion, r.owned ? nullptr : r.controller, r.transform);
                if ((p.buttons & VehicleExploded || p.health == 0) && !field<uint8_t>(r.car(), 0x45c) &&
                    r.revision != e.revision)
                    r.car()->Explode();
                if (changed)
                    r.drive = {};
            }
            r.impactSerial = e.impact;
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
                r.ped.reloads = p.reloads;
                r.ped.strike = p.strike;
                r.ped.active = true;
            }
            if (!r.owned)
                r.ped.input = p;
        }
        GameCharacter actor(ch);
        bool respawn = r.revision && !r.displayed.health && p.health;
        bool hit = r.revision && r.impactSerial != e.impact;
        if (hit)
            impact(r, ch, e);
        r.impactSerial = e.impact;
        bool animating = animateRide(r, ch, p, mine);
        r.displayed = p;
        if (changed || e.owner != self || (mine && r.eviction)) {
            auto car = p.car && objects.count(p.car) ? objects.at(p.car).car() : nullptr;
            if (mine && p.car && !car && p.seat)
                return; // wait for streamed vehicle before sampling
            if (!animating && ch->GetVehicle() && ch->GetVehicle() != car)
                ch->EjectFromVehicle();
            if (!animating && car && handling(car) && hasSeat(car, p.seat) && !ch->GetVehicle() &&
                !ch->GetEnteringVehicle() && !field<uint8_t>(ch, 0x7b1)) {
                // The previous driver can still be playing the exit animation.
                auto driver = field<CCharacter *>(car, 0x4e4);
                if (p.seat || ((!driver || driver == ch || !isPlayer(driver)) && !takingOver(p.car)))
                    ch->TeleportToVehicle(car, p.seat, false);
            }
            if (p.health > 0 && (respawn || !r.revision || ch->GetHealth() <= 0 || ch->GetDeadState() == 3)) {
                actor.Revive();
                r.ped.input.vx = r.ped.input.vy = r.ped.input.vz = 0;
                r.ped.lastFall = Grounded;
                r.reaction = r.grace = 0;
                if (mine) {
                    approaching = false;
                    rideCar = requestedCar = sinceE = 0;
                }
            }
            // The forced exit already placed the local actor at the door.
            // Publish that endpoint without first applying the old seated pose.
            bool exiting = r.eviction && p.ride.action == Evicted && !car;
            if (!animating)
                r.eviction = false;
            if (!animating && !car && !r.reaction && !exiting && !(mine && hit)) {
                actor.SetPosition(p.x, p.y, p.z);
                actor.SetRotation(0, sinf(p.yaw / 2), 0, cosf(p.yaw / 2));
            }
            actor.SetHealth(p.health);
        }
        // Complete revival with the current animation set. Keep the old
        // model alive until the replacement has actually streamed in.
        if (mine && p.health && ch->GetModel() != int(e.model)) {
            if (!r.acquired) {
                Core::ResourceMgr->Acquire(Characters, e.model);
                r.acquired = true;
            } else if (Core::ResourceMgr->IsLoaded(Characters, e.model)) {
                actor.SwapSkin(e.model, e.model, e.variant);
                // SwapSkin acquired its own reference for the local player.
                Core::ResourceMgr->Release(Characters, e.model);
                r.acquired = false;
            }
        }
        if (!mine || ch->GetModel() == int(e.model))
            field<int>(ch, 0x790) = int(e.variant);
        if (mine)
            updateInventory(r, ch, e);
        else if (r.grant != e.grant && p.health) {
            if (!e.weapon && !p.held) {
                stripHeld(ch);
                r.ped.drawn = 0;
            }
            r.grant = e.grant;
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
            if (field<uint8_t>(r.car(), 0x45c))
                p.buttons |= VehicleExploded;
            readPanels(r.car(), p);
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
        p.fall = fallPhase(ch);
        if (r.stripping) {
            p.held = 0;
            p.actions &= ~(Aim | Reload);
        }
        p.car = p.seat = 0;
        if (auto car = ch->GetVehicle()) {
            for (auto &[id, x] : objects)
                if (x.car() == car && !local.count(id)) {
                    p.car = id;
                    auto driver = *reinterpret_cast<CCharacter **>(reinterpret_cast<char *>(car) + 0x4e4);
                    p.seat = rideCar == id                     ? rideSeat
                             : passenger() && e.pose.car == id ? e.pose.seat
                             : driver == ch                    ? 0
                                                               : std::clamp(int(ch->GetVehicleDoor()), 1, 8);
                    break;
                }
        }
        return true;
    }
    int api(const char *key, lua_State *L) override {
        std::string_view op(key);
        if (op == "textInput")
            return textInput(L);
        if (op == "drawText" || op == "drawEntityText")
            return draw(L, op == "drawEntityText");
        if (op == "drawRect")
            return rect(L);
        if (op == "keyDown") {
            lua_pushboolean(L, held.count(int(luaL_checkinteger(L, 1))));
            return 1;
        }
        if (op == "worldToScreen")
            return project(L);
        if (op == "screenSize") {
            lua_pushinteger(L, Overlay::width);
            lua_pushinteger(L, Overlay::height);
            return 2;
        }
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
            local[id].variant = kind == Npc && lua_toboolean(L, 6);
            lua_pushinteger(L, id);
            return 1;
        }
        return 0;
    }
};
static Adapter game;
bool InputBlocked() { return game.blocked(); }
bool IsPassenger() { return game.rideCar || game.passenger(); }
static thread_local bool passengerInput = false;
void PassengerInput(bool active) { passengerInput = active; }
static InlineHook setFov;
static void __fastcall viewportFov(void *viewport, void *, float radians) {
    if (radians > .3f && radians < 2.9f) {
        Overlay::fov = radians;
        CaptureViewport(viewport);
    }
    setFov.thiscall(viewport, radians);
}
// Only the death handler's pickup branch should see an empty hand.
static bool __fastcall hasWeapon(CCharacter *ch, void *) {
    if (CALL_SITE == 0x4ec66d && session && game.isPlayer(ch))
        return false;
    return validWeapon.thiscall<bool>(ch);
}
// NPC firing animation invokes the visual-only shot path, which picks another
// random ray. Remote rounds already carry the actual spread from the shooter.
static void __fastcall visualUpdate(void *mgr, void *, Vector4 start, Vector4 dir, Id model,
                                    CCharacter *who) {
    if (session && game.isPlayer(who)) {
        if (who != game.player)
            return;
        auto w = who->GetWeapon();
        if (w && w->pData && Id(w->pData->WeaponType) == model &&
            shoot.m_Result == InjectionResult::Success) {
            // Untargeted player fire sometimes follows the NPC visual branch.
            // Resolve it once with the native spread and collision path.
            shoot.thiscall(mgr, start, dir, w, who, 0.f, 0);
            return;
        }
    }
    visualShot.thiscall(mgr, start, dir, model, who);
}
// SmashDestroy normally discards the output pointer from Physical::Create.
// Retain that exact allocation before the twenty-slot pool can recycle it.
static bool __fastcall allocatePiece(void *mgr, void *, void *data, void *pool, void **out) {
    auto &props = game.props;
    auto &r = props.resolving;
    if (CALL_SITE != 0x5328fd || !r.data || out)
        return createPiece.thiscall<bool>(mgr, data, pool, out);
    auto key = fragmentKey(r.key, ++r.slot);
    if (props.restoring) {
        auto it = props.moving.find(key);
        if (!props.rebuildingFragments || it == props.moving.end() || !it->second.active || it->second.piece)
            return false;
    }
    void *piece = nullptr;
    bool ok = createPiece.thiscall<bool>(mgr, data, pool, &piece);
    if (ok && r.slot <= MaxFragments)
        props.capture(key, piece, r.data);
    return ok;
}
static void __fastcall resolveImpact(void *mgr, void *, void *data, void *cfg) {
    auto site = CALL_SITE;
    auto &props = game.props;
    if (session && session->self && site == 0x533e41 &&
        props.remotePiece(field<void *>(data, 0x40), session->self)) {
        // SmashFragment can destroy an existing physical fence again.
        field<Id>(data, 0x30) = 0;
        field<uint8_t>(data, 0x38) = 0;
        return;
    }
    PropKey key;
    if ((site != 0x533a89 && site != 0x533cc4) || !session || !session->self ||
        (!props.inSmash && !props.restoring) || freePiece.m_Result != InjectionResult::Success ||
        !props.identify(data, key)) {
        resolveSmash.thiscall(mgr, data, cfg);
        return;
    }
    if (props.restoring && key != props.current) {
        // Linked sections have their own network records and restore pass.
        field<Id>(data, 0x30) = 0;
        field<uint8_t>(data, 0x38) = 0;
        return;
    }
    auto outer = props.resolving;
    props.resolving = {data, key};
    // Quantizing force must not change which side of the shatter threshold won.
    if (props.restoring && field<void *>(cfg, 0x5c) && field<void *>(cfg, 0x68) &&
        field<uint8_t>(field<void *>(cfg, 0x5c), 0) == 1) {
        auto threshold = field<float>(field<void *>(cfg, 0x68), 0);
        auto &force = field<float>(data, 0x20);
        if (props.rebuildingFragments)
            force = std::max(force, threshold + 1.f);
        else if (props.moving.count(key))
            force = std::min(force, threshold);
    }
    resolveSmash.thiscall(mgr, data, cfg);
    if (!props.resolving.slot)
        props.capture(key, field<void *>(data, 0x40), data);
    props.resolving = outer;
}
// Block the transition before the game can create a joint or launch a
// detached panel. restorePanels applies the owner's visibility and pose.
static InlineHook changeSection;
static void *__fastcall sectionUpdate(void *section, void *, int stage, CVehicle *car, void *matrix,
                                      Id children, void *arg5, void *arg6) {
    if (stage >= 2 && stage <= 4 && session && game.remoteCar(car))
        return nullptr;
    return changeSection.thiscall<void *>(section, stage, car, matrix, children, arg5, arg6);
}
static void __fastcall releasePiece(void *piece, void *) {
    renderMatrices.erase(piece);
    if (session)
        game.props.released(piece);
    freePiece.thiscall(piece);
}
static void __fastcall staticImpact(void *mgr, void *, void *data) {
    if (session && session->self && data && field<void *>(data, 0x3c)) {
        // A passenger can never win prop ownership. Suppress the speculative
        // local smash before it creates independent linked fence segments.
        // Authoritative recreation calls the original trampoline directly.
        if (game.passenger() && !game.props.restoring) {
            field<Id>(data, 0x30) = 0;
            field<uint8_t>(data, 0x38) = 0;
            return;
        }
        game.props.smash(mgr, data);
    } else
        smashStatic.thiscall(mgr, data);
}
// The PC input manager polls all devices before dispatching mouse
// events and evaluating the global action maps. Drain DirectInput as
// usual, then neutralize both samples so escape and key-up cannot leak.
static InlineHook dispatchInput;
static void __fastcall routeInput(char *manager, void *) {
    // Consume the key that closed the last blocker even when Lua runs
    // before the poll that receives its DirectInput event.
    static bool closing = false;
    bool blocked = InputBlocked();
    if (blocked || closing) {
        std::memset(manager + 0x18, 0, 2 * 256); // keyboard
        std::memset(manager + 0x220, 0, 2 * 20); // mouse
        if (field<uint16_t>(manager, 0x590))
            std::memset(manager + 0x248 + 0x98, 0, 0xa0); // DirectInput pad axes and buttons
        if (field<uint16_t>(manager, 0x592)) {
            auto pad = manager + 0x3bc;
            std::memset(pad + 0xf0, 0, 0x40); // buttons and triggers
            std::memset(pad + 0x13c, 0, 16);  // sticks
            std::memset(pad + 0x14c, 0, 20);  // previous buttons, excluding connection flags
            std::memset(pad + 0x163, 0, 16);
        }
    }
    closing = blocked;
    dispatchInput.thiscall(manager);
}
static InlineHook characterStep, fireWeapon, addTargets;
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
    if (game.defer(ch, car, door, hijack, flag))
        return;
    bool pending = field<uint8_t>(ch, 0x7b1);
    enterVehicle.thiscall(ch, car, door, hijack, flag);
    if (!pending && (field<uint8_t>(ch, 0x7b1) || ch->GetEnteringVehicle() == car))
        game.captureRide(ch, car, hijack ? Hijack : Enter, door, Id(hijack) | (Id(flag) << 1));
}
static void __fastcall exitUpdate(CCharacter *ch, void *, int reason, bool first, bool second) {
    auto car = ch->GetVehicle();
    bool pending = field<uint8_t>(ch, 0x7b2);
    exitVehicle.thiscall(ch, reason, first, second);
    if (!pending && field<uint8_t>(ch, 0x7b2) && (reason == 0 || reason == 5))
        game.captureRide(ch, car, reason == 5 ? Bail : Leave, 0, Id(first) | (Id(second) << 1));
}
// The native collision test runs on the victim. Only a successful transition
// is sent, including the impulse selected by that simulation.
static void __fastcall runUpdate(void *state, void *, Vector4 *impulse, Vector4 *contact, void *physics) {
    auto ch = field<CCharacter *>(state, 4);
    Id car = game.carFor(physics);
    if (car && ch != game.player && game.isPlayer(ch))
        return;
    runMode.thiscall(state, impulse, contact, physics);
    if (car && ch == game.player && impulse && field<int>(state, 8) == 30)
        game.record({RunOver, car, 0, 0, 0, impulse->X, impulse->Y, impulse->Z});
}
static CCharacter *shooter = nullptr;
struct RayContact {
    bool traced = false;
    float distance = 0;
    void *body = nullptr;
};
static thread_local RayContact *surface = nullptr;
static int __fastcall traceUpdate(void *world, void *ray, void *result, int flags, float radius, void *ignore,
                                  void *filter, int group) {
    int hit = trace.fastcall<int>(world, ray, result, flags, radius, ignore, filter, group);
    if (surface && result && CALL_SITE == 0x52d592) {
        surface->traced = true;
        surface->distance = field<float>(result, 4);
        surface->body = field<void *>(result, 0x20);
        surface = nullptr;
    }
    return hit;
}
static void __fastcall shootUpdate(void *mgr, void *, Vector4 start, Vector4 dir, CWeapon *w, CCharacter *who,
                                   float spread, void *info) {
    if (game.player && w == reinterpret_cast<CWeapon *>(reinterpret_cast<char *>(game.player) + 0xd0))
        who = game.player;
    if (who && game.isPlayer(who) && who != game.player)
        return;
    auto old = shooter;
    shooter = who;
    shoot.thiscall(mgr, start, dir, w, who, spread, info);
    shooter = old;
}
static void __fastcall bulletUpdate(void *mgr, void *, Vector4 start, Vector4 dir, Id model, CCharacter *who,
                                    void *info, int flag, int extra) {
    auto actor = shooter ? shooter : who;
    if (actor && actor != game.player && game.isPlayer(actor))
        return;
    auto old = shooter;
    shooter = actor;
    auto before = game.hits.size();
    auto previous = surface;
    RayContact contact;
    // The native trace is shared with other queries, so only capture this round.
    surface = actor && actor == game.player ? &contact : nullptr;
    bullet.thiscall(mgr, start, dir, model, who, info, flag, extra);
    surface = previous;
    if (actor && actor == game.player) {
        game.roundHit({Round, model, start.X, start.Y, start.Z, dir.X, dir.Y, dir.Z}, contact.body);
        if (contact.traced && game.hits.size() == before && model != 6 && model != 13)
            game.automaticHit(start, dir,
                              contact.distance > 0 ? contact.distance : (contact.body ? 0.f : 100.f));
    }
    shooter = old;
}

template <Id model>
static bool __fastcall createFlight(void *mgr, void *, void *data, void *pool, void **out) {
    void *piece = nullptr;
    auto &hook = model == 6 ? createGrenade : createRocket;
    bool ok = hook.thiscall<bool>(mgr, data, pool, &piece);
    if (out)
        *out = piece;
    if (ok && piece && session)
        game.bindFlight(piece, model, data);
    return ok;
}
template <Id model> static int __fastcall stepFlight(void *piece, void *) {
    auto old = game.stepping;
    game.stepping = piece;
    int done = (model == 6 ? stepGrenade : stepRocket).thiscall<int>(piece);
    game.stepping = old;
    if (done == 1)
        game.fragments.erase(piece);
    return done;
}
static void __fastcall blastUpdate(void *mgr, void *, Vector4 pos, float power, float radius, int model,
                                   int size, void *car) {
    auto source = CALL_SITE;
    if (game.props.restoring)
        return;
    if ((source == 0x533b27 || source == 0x533d4e) && session && game.props.inSmash)
        game.props.explosive.insert(game.props.current);
    if ((source == 0x53823a || source == 0x539b93) && game.detonation(pos))
        return;
    explosion.thiscall(mgr, pos, power, radius, model, size, car);
}
static void __fastcall damageUpdate(CCharacter *ch, void *, float amount, Vector4 *origin, int *model,
                                    bool flag, CCharacter *attacker) {
    if ((amount > 0 || shooter) && game.shot(ch, shooter ? shooter : attacker))
        return;
    takeDamage.thiscall(ch, amount, origin, model, flag, attacker);
}
static void __fastcall crashUpdate(GameCamera *camera, void *, bool flash, float strength, float duration,
                                   bool sound) {
    if (CALL_SITE == 0x46fd06 && session && session->scene.count(session->self)) {
        const auto &p = session->scene.at(session->self).pose;
        auto car = session->scene.find(p.car);
        if (car != session->scene.end() && p.seat && game.passenger())
            return;
        if (car != session->scene.end() && !p.seat && car->second.owner == session->self)
            game.record(
                {Crash, p.car, p.x, p.y, p.z, strength, duration, 0, 0, Id(flash) | (Id(sound) << 1)});
    }
    crashCamera.thiscall(camera, flash, strength, duration, sound);
}
static void __fastcall carControls(CHandling *h, void *, Drive *d) {
    if (passengerInput)
        return;
    game.controls(h, *d);
    carInput.thiscall(h, d);
}
static void __fastcall bikeControls(CHandling *h, void *, Drive *d) {
    if (passengerInput)
        return;
    game.controls(h, *d);
    bikeInput.thiscall(h, d);
}
static InlineHook fallWait;
static void __fastcall waitForLanding(void *state, void *) {
    if (session)
        game.syncGround(state);
    fallWait.thiscall(state);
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
    // Project on the final back buffer with this frame's camera and character pose.
    Overlay::projectEntity = [](const Overlay::Label &l, float &x, float &y) {
        Pose p;
        if (!mainViewport || !game.displayedPosition(l.entity, p))
            return false;
        alignas(16) Vector4 out;
        reinterpret_cast<Vector4 *(__thiscall *)(void *, Vector4 *, Vector4)>(0x5f0699)(
            mainViewport, &out, Vector4(p.x, p.y + l.elevation, p.z, 1));
        if (!(out.W > .1f && out.X >= 0 && out.X <= 1 && out.Y >= 0 && out.Y <= 1))
            return false;
        x += out.X * Overlay::width;
        y += out.Y * Overlay::height;
        return true;
    };
    dispatchInput = InlineHook::Create(0x56a04f, routeInput);
    crashCamera = InlineHook::Create(0x55c92e, crashUpdate);
    carPose = InlineHook::Create(0x58bd65, vehiclePose<false>);
    bikePose = InlineHook::Create(0x581700, vehiclePose<true>);
    carMatrix = InlineHook::Create(0x58bd75, vehicleMatrix<false>);
    bikeMatrix = InlineHook::Create(0x581710, vehicleMatrix<true>);
    fragmentMatrix = InlineHook::Create(0x535c34, pieceMatrix);
    cameraUpdate = InlineHook::Create(0x5f0002, setCamera);
    viewportDestroy = InlineHook::Create(0x5f1bff, releaseViewport);
    validWeapon = InlineHook::Create(0x4e8163, hasWeapon);
    visualShot = InlineHook::Create(0x52d091, visualUpdate);
    changeSection = InlineHook::Create(0x5a6a70, sectionUpdate);
    createPiece = InlineHook::Create(0x534bab, allocatePiece);
    freePiece = InlineHook::Create(0x538ec1, releasePiece);
    resolveSmash = InlineHook::Create(0x533856, resolveImpact);
    smashStatic = InlineHook::Create(0x533952, staticImpact);
    setFov = InlineHook::Create(0x5effd2, viewportFov);
    trace = InlineHook::Create(0x5c6fd3, traceUpdate);
    runMode = InlineHook::Create(0x51db3f, runUpdate);
    shoot = InlineHook::Create(0x52ee12, shootUpdate);
    bullet = InlineHook::Create(0x52d228, bulletUpdate);
    createGrenade = InlineHook::Create(0x52f9b3, createFlight<6>);
    createRocket = InlineHook::Create(0x52f848, createFlight<13>);
    stepGrenade = InlineHook::Create(0x5381d8, stepFlight<6>);
    stepRocket = InlineHook::Create(0x5398d5, stepFlight<13>);
    explosion = InlineHook::Create(0x52e55e, blastUpdate);
    attackMode = InlineHook::Create(0x519e50, chooseAttack);
    receiveMode = InlineHook::Create(0x51a025, chooseReaction);
    enterVehicle = InlineHook::Create(0x4ebf46, enterUpdate);
    exitVehicle = InlineHook::Create(0x4eb560, exitUpdate);
    takeDamage = InlineHook::Create(0x4efc97, damageUpdate);
    carInput = InlineHook::Create(0x58cb57, carControls);
    bikeInput = InlineHook::Create(0x588c40, bikeControls);
    fallWait = InlineHook::Create(0x5141f6, waitForLanding);
    characterStep = InlineHook::Create(0x4f1b45, characterUpdate);
    messageMelee = InlineHook::Create(0x4ebe71, meleeUpdate);
    fireWeapon = InlineHook::Create(0x525268, weaponUpdate);
    addTargets = InlineHook::Create(0x47454b, mapUpdate);
}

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

        for (auto &e : game.outgoing)
            session->emit(e);
        game.outgoing.clear();
        session->update(dt);
        // Consume car and scenery snapshots from the same received tick.
        game.props.frame(*session, dt);
        game.trackPassenger(dt);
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
