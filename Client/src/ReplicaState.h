#pragma once
// Included inside Multiplayer. These layouts are for the 32-bit PC game.
template <class T> static T &field(void *object, size_t offset) {
    return *reinterpret_cast<T *>(static_cast<char *>(object) + offset);
}
struct Drive {
    float axis[5]{};
    uint8_t flags[4]{};
};
static_assert(sizeof(Drive) == 24);
// Both handling implementations read axes 0..2. Bikes also use axis 4.
constexpr int DriveAxis[] = {0, 1, 2, 4};
static void readDrive(Pose &p, const Drive &d) {
    p.controls = p.buttons = 0;
    for (int i = 0; i < 4; ++i) {
        float value = std::isfinite(d.axis[DriveAxis[i]]) ? std::clamp(d.axis[DriveAxis[i]], -1.f, 1.f) : 0;
        p.controls |= Id(uint8_t(std::lround(value * 127))) << (8 * i);
        if (d.flags[i])
            p.buttons |= 1u << i;
    }
}
static void drive(CHandling *h, const Pose &p) {
    Drive d;
    for (int i = 0; i < 4; ++i) {
        d.axis[DriveAxis[i]] = int8_t(p.controls >> (8 * i)) / 127.f;
        d.flags[i] = (p.buttons >> i) & 1;
    }
    h->SendManipulationPacket(d.axis);
}
// Section and moving-part indices are separate on disk and in memory.
// The renderer uses +0x10c for morph weights and visibility. +0x110 is
// just the optional transform track, whose 0x91 flag selects world space.
// Collect the same physical joints used by CVehicle at 0x59f602. The
// moving-part cache may still correspond to another physics step when the
// network samples the live chassis. Resolve section -> hierarchy -> track.
static void sampleHinges(CVehicle *car, Matrix (&world)[20], bool (&live)[20]) {
    auto sections = field<char *>(car, 0x10c);
    auto hierarchy = field<char *>(car, 0x44);
    auto offsets = field<char *>(car, 0x48);
    auto indices = field<Id *>(car, 0x6c);
    auto spec = field<void *>(car, 0x40);
    if (!sections || !hierarchy || !offsets || !indices || !spec)
        return;
    Id count = std::min<Id>(20, field<uint16_t>(spec, 0x24));
    for (Id i = 0; i < count; ++i) {
        auto section = sections + i * 0x34;
        auto stage = field<int16_t>(section, 0xc);
        auto joint = field<void *>(section, 0x14);
        if ((stage != 2 && stage != 3) || !joint)
            continue;
        Id slot = field<uint16_t>(hierarchy + indices[i] * 0x20, 0x18);
        if (slot >= 20)
            continue;
        world[slot] = fromGLM(toGLM(field<Matrix>(joint, 0x10)) * toGLM(field<Matrix>(offsets, i * 0x50)));
        live[slot] = true;
    }
}
static void readPanels(CVehicle *car, Pose &p) {
    auto parts = field<char *>(car, 0x110);
    auto sections = field<char *>(car, 0x10c);
    p.panels.clear();
    Matrix world[20];
    bool live[20]{};
    if (parts && sections)
        sampleHinges(car, world, live);
    const float origin[] = {p.x, p.y, p.z};
    auto weight = [](float value) -> uint8_t {
        return std::isfinite(value) ? uint8_t(std::lround(std::clamp(value, 0.f, 1.f) * 255)) : 0;
    };
    for (Id i = 0; i < 20; ++i) {
        Panel panel;
        panel.transformed = live[i] || (parts && !parts[i * 0xa0 + 0x90]);
        if (sections && i < field<Id>(car, 0x74)) {
            auto section = sections + 0x34 * i;
            panel.crush = weight(field<float>(section, 4));
            panel.bend = weight(field<float>(section, 8));
            panel.material = uint8_t(section[0x30]) & 3;
            panel.detached = field<int16_t>(section, 0xc) >= 4;
        }
        if (!panel.transformed && !panel.crush && !panel.bend && !panel.material && !panel.detached)
            continue;
        if (panel.transformed) {
            auto part = parts + i * 0xa0;
            panel.worldSpace = live[i] || part[0x91] != 0;
            const auto &matrix = live[i] ? world[i] : field<Matrix>(part, 0x10);
            for (int j = 0; j < 12; ++j) {
                float f = matrix.M[j / 3][j % 3];
                if (panel.worldSpace && j >= 9)
                    f -= origin[j - 9];
                float limit = j < 9 ? 4.f : 31.f;
                panel.matrix[j] =
                    std::isfinite(f) ? int16_t(std::lround(std::clamp(f, -limit, limit) * 1024)) : 0;
            }
        }
        p.panels.emplace(i, panel);
    }
}
// World-space tracks on the wire are relative to the chassis origin but
// still use the axes of the source tick. Undo its rotation before blending
// so a turn never swings the hinge ahead of the bumper.
static glm::mat4 localPanel(const Panel &panel, const Pose &source) {
    glm::mat4 m(1.f);
    for (int j = 0; j < 12; ++j)
        m[j / 3][j % 3] = panel.matrix[j] / 1024.f;
    if (panel.worldSpace) {
        auto q = glm::quat(glm::vec3(source.pitch, source.yaw, source.roll));
        m = glm::mat4_cast(glm::conjugate(q)) * m;
    }
    return m;
}
static glm::mat4 panelAt(Id i, const Panel &panel, const Pose &shown, const Motion *motion) {
    if (!motion || motion->snapshots.size() < 2)
        return localPanel(panel, shown);
    const auto &a = motion->snapshots[0], &b = motion->snapshots[1];
    auto next = localPanel(panel, b);
    auto it = a.panels.find(i);
    if (it == a.panels.end() || !it->second.transformed || it->second.worldSpace != panel.worldSpace)
        return next;
    auto prev = localPanel(it->second, a);
    // Match the game's four-vector matrix blend. Keep the damage and
    // visibility flags discrete, including on the first frame after repair.
    return prev + (next - prev) * float(motion->phase);
}
struct HangingPanels {
    CVehicle *car = nullptr;
    std::map<Id, glm::mat4> local;
};
static std::map<CHandling *, HangingPanels> hangingPanels;
static void drawHangingPanels(CHandling *h, const Matrix &chassis) {
    auto found = hangingPanels.find(h);
    if (found == hangingPanels.end())
        return;
    auto parts = field<char *>(found->second.car, 0x110);
    if (!parts)
        return;
    // The game blends the +0x50 and +0x10 transforms independently of
    // the chassis. Both must use the exact pose selected for this draw.
    for (auto &[i, local] : found->second.local) {
        auto part = parts + i * 0xa0;
        if (!part[0x90] && part[0x91]) {
            auto world = fromGLM(toGLM(chassis) * local);
            field<Matrix>(part, 0x10) = field<Matrix>(part, 0x50) = world;
            part[0x92] = 0;
            part[0x93] = 1;
        }
    }
}
static void restorePanels(CVehicle *car, const Pose &p, const Motion *motion, CHandling *remote,
                          const VehicleTransform &transform) {
    auto &next = p.panels;
    auto sections = field<char *>(car, 0x10c);
    if (!sections && !next.empty()) {
        reinterpret_cast<bool(__thiscall *)(CVehicle *)>(0x59f497)(car);
        sections = field<char *>(car, 0x10c);
    }
    auto parts = field<char *>(car, 0x110);
    for (Id i = 0; i < 20; ++i) {
        auto it = next.find(i);
        bool active = it != next.end();
        Panel stock;
        stock.transformed = false;
        const Panel &panel = active ? it->second : stock;
        if (sections && i < field<Id>(car, 0x74)) {
            auto section = sections + 0x34 * i;
            field<float>(section, 4) = panel.crush / 255.f;
            field<float>(section, 8) = panel.bend / 255.f;
            section[0x30] = panel.material;
            // Native rendering skips stages >= 4 (0x5ac29a). A local
            // collision may have advanced the stage even on an unchanged
            // network snapshot. Restore visibility independently of morphs.
            auto &stage = field<int16_t>(section, 0xc);
            if (panel.detached)
                stage = 4;
            else if (stage >= 4)
                stage = panel.crush || panel.bend ? 1 : 0;
            section[0x10] = (section[0x10] & ~1) | int(panel.detached);
        }
        if (!panel.transformed && (!parts || parts[i * 0xa0 + 0x90]))
            continue;
        alignas(16) Matrix m = fromGLM(glm::mat4(1.f));
        if (panel.transformed) {
            auto local = panelAt(i, panel, p, motion);
            if (panel.worldSpace) {
                if (remote) {
                    auto &frame = hangingPanels[remote];
                    frame.car = car;
                    frame.local.emplace(i, local);
                }
                m = fromGLM(transform.matrix() * local);
            } else
                m = fromGLM(local);
        }
        using Restore = void(__thiscall *)(CVehicle *, int, Matrix *, bool, bool);
        reinterpret_cast<Restore>(0x5a486f)(car, i, &m, panel.worldSpace, !panel.transformed);
    }
}
// The retail on-foot state machine stores CharacterData and CCharacter
// as its first two members. Never drive it during a vehicle transition.
static void *onFoot(CCharacter *ch) {
    auto data = reinterpret_cast<char *>(ch) + 0x10;
    auto state = reinterpret_cast<char *>(ch) + 0x190;
    if (ch->GetVehicle() || ch->GetEnteringVehicle() || field<int>(ch, 0x670) != 1 ||
        field<void *>(state, 0) != data || field<CCharacter *>(state, 4) != ch)
        return nullptr;
    return state;
}
static Id fallPhase(CCharacter *ch) {
    auto state = onFoot(ch);
    if (!state || ch->GetHealth() <= 0)
        return Grounded;
    int mode = field<int>(state, 8);
    bool moving = field<int>(ch, 0x624) == 0x82;
    if (mode == 0x1b)
        return moving ? FallMoving : FallIdle;
    if (mode == 0x1c)
        return moving ? LandMoving : LandIdle;
    return Grounded;
}
static void stripHeld(CCharacter *ch) {
    // HolsterWeapon only posts an animation request. Mirror the actual
    // holster event (0x51e614) and cancel both pending draw references
    // before the inventory can free the item they point at.
    auto state = onFoot(ch);
    field<void *>(ch, 0x5c4) = nullptr;
    if (state) {
        field<void *>(state, 0x60) = nullptr;
        field<int>(state, 0x74) = 0;
    }
    for (int flag : {0x79e, 0x7aa, 0x7ab, 0x7ac, 0x7ad, 0x7ae})
        field<uint8_t>(ch, flag) = 0;
    reinterpret_cast<void(__thiscall *)(CCharacter *)>(0x4e814d)(ch);
    field<int>(ch, 0x650) = 0;
    field<Id>(ch, 0x678) =
        reinterpret_cast<Id(__thiscall *)(void *)>(0x5c34d9)(reinterpret_cast<void *>(0x703d6c));
    if (auto target = field<void *>(ch, 0x674))
        reinterpret_cast<void(__thiscall *)(void *)>(0x520574)(target);
    if (state) {
        int mode = field<int>(state, 8);
        if (mode == 1 || mode == 0xf || mode == 0x10)
            ch->ForceIdleMode();
        else
            reinterpret_cast<void(__thiscall *)(void *)>(0x512477)(state);
    }
}
struct PedState {
    Pose input;
    bool active = false;
    CWeapon prop{};
    bool requestingReload = false;
    Id reloads = 0;
    Id drawn = 0, shots = 0, strike = 0, actions = 0;
    Id lastFall = Grounded;
    void syncFall(CCharacter *ch) {
        auto state = onFoot(ch);
        if (!state || !input.fall) {
            lastFall = Grounded;
            return;
        }
        // Start the native sequence once. The wait/land step below
        // releases it when the owner lands, including a late first pose.
        bool moving = input.fall == FallMoving || input.fall == LandMoving;
        int mode = field<int>(state, 8);
        bool starting = lastFall == Grounded || (lastFall >= LandIdle && input.fall <= FallMoving);
        if (starting && (mode != 0x1b || (field<int>(ch, 0x624) == 0x82) != moving))
            reinterpret_cast<void(__thiscall *)(void *, bool, bool)>(0x5140ee)(state, !moving, true);
        lastFall = input.fall;
    }
    void capture(CCharacter *ch) {
        input.pitch = std::clamp(field<float>(ch, 0x408), -3.14f, 3.14f);
        // Capture both the input edge and the native automatic reload timer.
        bool request = field<uint8_t>(ch, 0x79e) != 0 || field<int>(ch, 0x190 + 0x74) > 0;
        if (request && !requestingReload)
            ++input.reloads;
        requestingReload = request;
        auto v = ch->GetVelocity();
        input.vx = v->X;
        input.vz = v->Z;
        auto flag = [&](int offset, Id bit) { return field<uint8_t>(ch, offset) ? bit : 0u; };
        input.actions = (input.actions & Reload) | flag(0x7a7, Strafe) | flag(0x7b3, Scared) |
                        flag(0x7af, Crouch) | flag(0x7b0, Duck) | flag(0x79e, Reload);
        auto weapon = ch->GetWeapon();
        input.held = 0;
        if (weapon && weapon->pData && unsigned(weapon->pData->WeaponType) < 15)
            input.held = weapon->pData->WeaponType + 1;
        auto target = field<void *>(ch, 0x674);
        if (target && field<int>(target, 0x14) != -1) {
            Vector4 point;
            reinterpret_cast<Vector4 *(__thiscall *)(void *, Vector4 *)>(0x520bbf)(target, &point);
            if (fabsf(point.X) < 30000 && fabsf(point.Y) < 30000 && fabsf(point.Z) < 30000) {
                input.aimX = point.X;
                input.aimY = point.Y;
                input.aimZ = point.Z;
                input.actions |= Aim;
            }
        }
    }
    void arm(CCharacter *ch, Id held) {
        if (!held) {
            if (drawn)
                ch->HolsterWeapon();
            drawn = 0;
            return;
        }
        auto current = ch->GetWeapon();
        if (current && current->pData && current->pData->WeaponType == int(held - 1)) {
            drawn = held;
            return;
        }
        // The game's inventory manager has 18 local records. Never accept
        // addresses, ammo counts or animation hashes from another machine.
        auto mgr = *reinterpret_cast<char **>(0x70c6c4);
        if (!mgr)
            return;
        static_assert(sizeof(CWeaponData) == 0x30);
        for (int i = 0; i < 18; ++i) {
            auto &data = field<CWeaponData>(mgr, 4 + i * 0x30);
            if (data.WeaponType != int(held - 1))
                continue;
            if (drawn != held || prop.pData != &data) {
                reinterpret_cast<CWeapon *(__thiscall *)(CWeapon *, CWeaponData *, int, bool, int)>(0x438599)(
                    &prop, &data, 999, true, 0);
                drawn = held;
            }
            ch->DrawWeapon({&prop});
            return;
        }
    }
    void play(CCharacter *ch, CCharacter *victim) {
        auto &p = input;
        if (p.health <= 0) {
            lastFall = Grounded;
            return;
        }
        syncFall(ch);
        if (!ch->GetVehicle() && !p.fall) {
            ch->Walk(Vector4(p.vx, 0, p.vz, 0), p.actions & Strafe, p.actions & Scared);
            ch->Crouch(p.actions & Crouch, p.actions & Duck);
        }
        arm(ch, p.held);
        auto target = field<void *>(ch, 0x674);
        if (target && (p.actions & Aim)) {
            Vector4 point(p.aimX, p.aimY, p.aimZ, 1);
            // SetTarget takes a reference, not a by-value vector.
            reinterpret_cast<void(__thiscall *)(CCharacter *, Vector4 *)>(0x4e8750)(ch, &point);
        } else if (target && (actions & Aim))
            reinterpret_cast<void(__thiscall *)(void *)>(0x520574)(target);
        // The target point alone only turns an AI character horizontally.
        field<float>(ch, 0x404) = field<float>(ch, 0x408) = p.pitch;
        if (p.reloads != reloads && ch->ValidWeapon()) {
            auto w = ch->GetWeapon();
            if (w && w->pData) {
                // A replica may still have a full magazine after a dropped draw animation.
                if (w->CurrentAmmo >= w->pData->AmmoSize[0] && w->CurrentAmmo > 0)
                    --w->CurrentAmmo;
                ch->ReloadWeapon();
                reloads = p.reloads;
            }
        }
        if (!p.held)
            shots = p.shots;
        if (p.shots != shots && ch->ValidWeapon()) {
            // Keep short bursts across a low-rate tick, but never replay a
            // whole history after a reset or a malformed counter jump.
            if (p.shots - shots > 4)
                shots = p.shots - 1;
            ch->ShootWeapon(false, false, 0);
            ++shots;
        }
        if (p.strike != strike) {
            if (victim && victim != ch && !victim->GetVehicle() && victim->GetHealth() > 0 &&
                messageMelee.m_Result == InjectionResult::Success) {
                ch->Melee(victim);
                // Replay the game's knockdown and get-up sequence even when
                // interpolation has moved the victim outside the hit test.
                messageMelee.thiscall(victim, ch);
            }
            strike = p.strike;
        }
        actions = p.actions;
    }
};
