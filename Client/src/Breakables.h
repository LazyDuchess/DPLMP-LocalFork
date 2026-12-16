// Static instances use a shared render/collision disable mask. Resolve the
// region again on every application, since streaming recycles its storage.
static InlineHook smashStatic, resolveSmash, freePiece, createPiece;
struct Breakables {
    std::set<PropKey> broken, changed;
    std::map<PropKey, LooseProp> pending;
    struct ReplicaBody {
        LooseProp state;
        Motion cursor;
        Pose sent;
        void *piece = nullptr;
        DWORD retry = 0;
        bool active = false, correct = false, sampled = false;
    };
    std::map<PropKey, ReplicaBody> moving;
    Id lastTick = 0;
    bool restoring = false, inSmash = false, rebuildingFragments = false;
    struct Resolution {
        void *data = nullptr;
        PropKey key{};
        Id slot = 0;
    } resolving;
    std::set<PropKey> explosive;
    // The fragment manager recycles twenty intrusive list nodes. Never
    // assume that an address from an earlier frame still has the same body.
    static void *physics(void *piece) {
        auto mgr = *reinterpret_cast<char **>(0x70c680);
        if (!mgr || !piece)
            return nullptr;
        auto end = mgr + 0x1420;
        auto node = field<char *>(end, 4);
        for (int n = 0; node && node != end && n < 20; ++n, node = field<char *>(node, 4))
            if (node + 0x10 == piece)
                return field<void *>(piece, 0xa0);
        return nullptr;
    }
    static void discard(void *piece) {
        if (!physics(piece))
            return;
        auto mgr = *reinterpret_cast<char **>(0x70c680);
        reinterpret_cast<void(__thiscall *)(void *, void *, void *)>(0x53489a)(mgr, piece, mgr + 0x10);
    }
    static Pose sample(void *body) {
        Pose p;
        auto &m = field<Matrix>(body, 0x10);
        auto angles = glm::eulerAngles(glm::quat_cast(toGLM(m)));
        p.x = m.pos.X;
        p.y = m.pos.Y;
        p.z = m.pos.Z;
        p.pitch = angles.x;
        p.yaw = angles.y;
        p.roll = angles.z;
        auto &v = field<Vector4>(body, 0x90), &w = field<Vector4>(body, 0xb0);
        auto cap = [](float f) { return std::clamp(f, -100.f, 100.f); };
        p.vx = cap(v.X);
        p.vy = cap(v.Y);
        p.vz = cap(v.Z);
        p.aimX = cap(w.X);
        p.aimY = cap(w.Y);
        p.aimZ = cap(w.Z);
        return p;
    }
    static void placeBody(void *piece, void *body, const Pose &p, bool replica) {
        auto q = glm::quat(glm::vec3(p.pitch, p.yaw, p.roll));
        alignas(16) Vector4 pos(p.x, p.y, p.z, 1), rot(q.x, q.y, q.z, q.w), linear(p.vx, p.vy, p.vz, 0),
            angular(p.aimX, p.aimY, p.aimZ, 0);
        // Only the owner integrates motion. On handoff restore its linear
        // and angular velocity, including a spinning or falling fence.
        if (replica)
            linear = angular = Vector4{};
        reinterpret_cast<void(__fastcall *)(void *, Vector4 *)>(0x5c5133)(body, &linear);
        reinterpret_cast<void(__fastcall *)(void *, Vector4 *)>(0x5c514b)(body, &angular);
        reinterpret_cast<void(__fastcall *)(void *, Vector4 *, Vector4 *)>(0x5c4eda)(body, &pos, &rot);
        // Physical::Draw blends the fragment cache with the rigid body matrix.
        auto shown = networkMatrix(p);
        std::memcpy(piece, &shown, sizeof(Matrix));
        if (replica)
            renderMatrices.insert_or_assign(piece, shown);
    }
    void receive(PropKey key, const LooseProp &next) {
        if (!broken.count(staticProp(key)))
            return;
        auto &b = moving[key];
        if (!b.active || b.state.generation != next.generation || b.state.pose.distance2(next.pose) > 100) {
            b.cursor.start(next.pose);
            b.correct = b.active || !b.piece || next.owner != session->self;
        }
        b.active = true;
        b.state = next;
    }
    void released(void *piece) {
        for (auto &[key, b] : moving)
            if (b.piece == piece) {
                b.piece = nullptr;
                b.retry = GetTickCount() + 1500;
            }
    }
    bool remotePiece(void *piece, Id self) const {
        for (auto &[key, b] : moving)
            if (piece && piece == b.piece && b.active && b.state.owner != self)
                return true;
        return false;
    }
    // Resolve the actual instance, including secondary sections of a fence.
    bool identify(void *data, PropKey &key) const {
        auto r = region(current.first);
        auto cfg = r ? field<void *>(r, 4) : nullptr;
        if (!cfg)
            return false;
        auto base = field<uintptr_t>(cfg, 0);
        auto offset = field<uintptr_t>(data, 0x44) - base;
        if (!base || offset % 16 || offset / 16 >= field<uint16_t>(cfg, 0x12) || offset / 16 >= 4096)
            return false;
        key = {current.first, Id(offset / 16)};
        return true;
    }
    void capture(PropKey key, void *piece, void *data) {
        auto body = physics(piece);
        if (!body)
            return;
        if (restoring) {
            auto it = moving.find(key);
            // A one-shot burst or a mismatched break variant must never
            // leave behind a locally simulated body with no network state.
            if (it == moving.end() || !it->second.active) {
                discard(piece);
                return;
            }
        }
        auto &b = moving[key];
        if (b.piece != piece && b.piece && restoring)
            discard(b.piece);
        b.piece = piece;
        b.retry = 0;
        if (!b.active) {
            b.state.force = field<float>(data, 0x20);
            b.state.pose = sample(body);
            b.sampled = b.state.pose.valid();
        } else {
            b.correct = true;
            // The allocation can occur after a sibling's simulation pass.
            // Pin it before the game can draw or collide with the new piece.
            placeBody(piece, body, b.state.pose, b.state.owner != session->self);
        }
    }
    PropKey current{};
    void restore(PropKey bodyKey, ReplicaBody &b, void *r) {
        auto key = staticProp(bodyKey);
        auto cfg = field<void *>(r, 4);
        auto mgr = *reinterpret_cast<void **>(0x70c67c);
        if (!cfg || !mgr || !field<void *>(cfg, 0) || key.second >= field<uint16_t>(cfg, 0x12))
            return;
        // Recreate through the static instance path so the game supplies
        // collision bounds, materials and model from the resident region.
        alignas(16) unsigned char data[0x50]{};
        auto &p = b.state.pose;
        // A persistent body already contains the result of the impact.
        // Only one-shot debris needs another impulse on the receiving PC.
        if (!b.active)
            field<Vector4>(data, 0) = {p.vx, p.vy, p.vz, 0};
        field<Vector4>(data, 0x10) = {p.x, p.y, p.z, 1};
        field<float>(data, 0x20) = b.state.force;
        data[0x2c] = data[0x2f] = 1;
        field<void *>(data, 0x3c) = r;
        field<Id>(data, 0x40) = key.second;
        current = key;
        rebuildingFragments = fragmentSlot(bodyKey) != 0;
        restoring = true;
        set(key, false);
        smashStatic.thiscall(mgr, data);
        set(key, true);
        restoring = false;
        rebuildingFragments = false;
        b.correct = true;
        b.retry = GetTickCount() + 1500;
    }
    void burst(PropKey key, const LooseProp &impact) {
        if (changed.count(key) || restoring || smashStatic.m_Result != InjectionResult::Success)
            return;
        auto r = region(key.first);
        auto cfg = r ? field<void *>(r, 4) : nullptr;
        if (!cfg || !field<void *>(cfg, 0) || key.second >= field<uint16_t>(cfg, 0x12))
            return;
        auto instance = field<char *>(cfg, 0) + 16 * key.second;
        alignas(16) Matrix m;
        reinterpret_cast<Matrix *(__thiscall *)(void *, Matrix *)>(0x47af79)(instance, &m);
        Pose origin{m.pos.X, m.pos.Y, m.pos.Z};
        if (origin.distance2(impact.pose) > 4)
            return;
        ReplicaBody b;
        b.state = impact;
        restore(key, b, r);
    }
    void simulate(Session &s, float dt) {
        bool tick = lastTick != s.tick;
        lastTick = s.tick;
        unsigned creates = 2;
        auto self = s.scene.find(s.self);
        if (self == s.scene.end())
            return;
        for (auto &[key, b] : moving) {
            if (!b.active)
                continue;
            auto &state = b.state;
            if (!b.piece && creates && state.pose.distance2(self->second.pose) < 10000 &&
                (!b.retry || int(GetTickCount() - b.retry) >= 0)) {
                if (auto r = region(key.first)) {
                    restore(key, b, r);
                    --creates;
                }
            }
            auto body = physics(b.piece);
            if (!body) {
                b.piece = nullptr;
                continue;
            }
            if (state.owner != s.self || b.correct) {
                if (tick)
                    b.cursor.enqueue(state.pose);
                const auto &p = b.correct ? state.pose : b.cursor.buffered(dt * s.tickRate());
                placeBody(b.piece, body, p, state.owner != s.self);
                b.correct = false;
                b.sent = p;
            } else if (tick) {
                auto pose = sample(body);
                if (pose.valid() && !(pose == b.sent)) {
                    s.moveProp(key, state.generation, pose);
                    b.sent = pose;
                }
            }
        }
    }
    static void *region(Id id) {
        auto mgr = *reinterpret_cast<void **>(0x70c678);
        return mgr ? reinterpret_cast<void *(__thiscall *)(void *, Id)>(0x47af05)(mgr, id) : nullptr;
    }
    static bool set(PropKey key, bool value) {
        auto r = region(key.first);
        if (!r || key.second >= 4096)
            return false;
        auto &word = field<Id>(r, 0x14 + 4 * (key.second / 32));
        Id mask = 1u << (key.second % 32);
        if (value)
            word |= mask;
        else
            word &= ~mask;
        return true;
    }
    void apply(PropKey key, bool value) {
        if (value) {
            broken.insert(key);
            changed.insert(key);
        } else {
            for (Id slot = 0; slot <= MaxFragments; ++slot) {
                auto it = moving.find(fragmentKey(key, slot));
                if (it != moving.end()) {
                    discard(it->second.piece);
                    moving.erase(it);
                }
            }
            broken.erase(key);
            changed.erase(key);
        }
        set(key, value);
    }
    void reset() {
        // Same cleanup pair used by the game's region reset. Drop detached
        // runtime pieces before reenabling static rendering and collisions.
        auto props = *reinterpret_cast<void **>(0x70c67c);
        auto regions = *reinterpret_cast<void **>(0x70c678);
        std::set<Id> dirty;
        for (auto key : changed)
            dirty.insert(key.first);
        using Clear = void(__thiscall *)(void *, Id);
        for (auto id : dirty)
            if (props && regions && region(id)) {
                reinterpret_cast<Clear>(0x5322a9)(props, id);
                reinterpret_cast<Clear>(0x5280e7)(regions, id);
            }
        for (auto &[key, b] : moving)
            discard(b.piece);
        moving.clear();
        explosive.clear();
        changed.clear();
        pending.clear();
        broken.clear();
    }
    void frame(Session &s, float dt) {
        // Reapply only to resident regions. One lookup per region.
        void *r = nullptr;
        Id id = 0;
        bool first = true;
        for (auto key : broken) {
            if (first || id != key.first) {
                first = false;
                id = key.first;
                r = region(id);
            }
            if (r)
                field<Id>(r, 0x14 + 4 * (key.second / 32)) |= 1u << (key.second % 32);
        }
        simulate(s, dt);
        unsigned budget = 48;
        while (!pending.empty() && budget--) {
            auto it = pending.begin();
            auto found = moving.find(it->first);
            LooseProp *state = nullptr;
            if (found != moving.end()) {
                auto &b = found->second;
                if (b.sampled && b.state.pose.distance2(it->second.pose) <= 400)
                    state = &b.state;
                if (auto body = physics(b.piece)) {
                    auto latest = sample(body);
                    if (latest.valid() && latest.distance2(it->second.pose) <= 400) {
                        state = &b.state;
                        state->pose = latest;
                    }
                }
            }
            auto &impact = it->second;
            Fragments pieces;
            if (!state) {
                for (Id slot = 1; slot <= MaxFragments; ++slot) {
                    auto part = moving.find(fragmentKey(it->first, slot));
                    if (part == moving.end() || !part->second.sampled)
                        continue;
                    auto pose = part->second.state.pose;
                    if (auto body = physics(part->second.piece)) {
                        auto latest = sample(body);
                        if (latest.valid() && latest.distance2(impact.pose) <= 400)
                            pose = latest;
                    }
                    if (pose.distance2(impact.pose) <= 400)
                        pieces.emplace(slot, pose);
                }
            }
            s.breakProp(it->first, impact.pose, state ? state : &impact, explosive.erase(it->first) != 0,
                        !state && pieces.empty(), pieces);
            pending.erase(it);
        }
    }
    void smash(void *mgr, void *data) {
        auto r = field<void *>(data, 0x3c);
        auto parent = current;
        current = {field<Id>(r, 0), field<Id>(data, 0x40)};
        Id before[128];
        std::memcpy(before, static_cast<char *>(r) + 0x14, sizeof(before));
        auto outer = inSmash;
        inSmash = true;
        smashStatic.thiscall(mgr, data);
        inSmash = outer;
        current = parent;
        // One impact can disable multiple linked sections of a fence.
        auto config = field<void *>(r, 4);
        if (!config)
            return;
        auto instances = field<char *>(config, 0);
        for (Id i = 0; instances && i < 128; ++i) {
            Id added = field<Id>(r, 0x14 + 4 * i) & ~before[i];
            if (!added)
                continue;
            for (Id bit = 0; bit < 32; ++bit) {
                if (!(added & (1u << bit)))
                    continue;
                Id index = i * 32 + bit;
                PropKey key{field<Id>(r, 0), index};
                changed.insert(key);
                if (broken.count(key) || index >= field<uint16_t>(config, 0x12))
                    continue;
                alignas(16) Matrix mat;
                reinterpret_cast<Matrix *(__thiscall *)(void *, Matrix *)>(0x47af79)(instances + 16 * index,
                                                                                     &mat);
                auto &impact = pending[key];
                impact.pose = {mat.pos.X, mat.pos.Y, mat.pos.Z};
                auto v = field<Vector4>(data, 0);
                auto speed = [](float f) { return std::isfinite(f) ? std::clamp(f, -100.f, 100.f) : 0.f; };
                impact.pose.vx = speed(v.X);
                impact.pose.vy = speed(v.Y);
                impact.pose.vz = speed(v.Z);
                impact.force = field<float>(data, 0x20);
            }
        }
    }
};
