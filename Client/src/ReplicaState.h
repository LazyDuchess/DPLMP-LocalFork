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
static void readPanels(CVehicle *car, Panels &out) {
    auto data = field<char *>(car, 0x110);
    if (!data)
        return;
    out.clear();
    for (Id i = 0; i < 20; ++i) {
        auto part = data + i * 0xa0;
        if (part[0x90])
            continue; // stock
        auto &panel = out[i];
        panel.detached = part[0x91] != 0;
        for (int j = 0; j < 12; ++j) {
            float f = field<float>(part, 0x10 + 16 * (j / 3) + 4 * (j % 3));
            float limit = j < 9 ? 4.f : 31.f;
            panel.matrix[j] =
                std::isfinite(f) ? int16_t(std::lround(std::clamp(f, -limit, limit) * 1024)) : 0;
        }
    }
}
static void restorePanels(CVehicle *car, const Panels &next, Panels &previous) {
    if (next == previous)
        return;
    // Native restore initializes the panel manager and both animation samples.
    using Restore = void(__thiscall *)(CVehicle *, int, Matrix *, bool, bool);
    auto restore = reinterpret_cast<Restore>(0x5a486f);
    for (Id i = 0; i < 20; ++i) {
        auto it = next.find(i);
        if (it == next.end() && !previous.count(i))
            continue;
        if (it != next.end() && previous.count(i) && previous.at(i) == it->second)
            continue;
        alignas(16) Matrix m({1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}, {0, 0, 0, 1});
        if (it != next.end())
            for (int j = 0; j < 12; ++j)
                m.M[j / 3][j % 3] = it->second.matrix[j] / 1024.f;
        restore(car, i, &m, it != next.end() && it->second.detached, it == next.end());
    }
    if (field<void *>(car, 0x110))
        previous = next;
}

struct PedState {
    Pose input;
    bool active = false;
    CWeapon prop{};
    Id drawn = 0, shots = 0, strike = 0, actions = 0;
    void capture(CCharacter *ch) {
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
        if (p.health <= 0)
            return;
        if (!ch->GetVehicle()) {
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
        if ((p.actions & Reload) && !(actions & Reload))
            ch->ReloadWeapon();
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
