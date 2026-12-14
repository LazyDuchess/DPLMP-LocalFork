// Static instances use a shared render/collision disable mask. Resolve the
// region again on every application, since streaming recycles its storage.
static InlineHook smashStatic;
struct Breakables {
    std::set<PropKey> broken, changed;
    std::map<PropKey, Pose> pending;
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
        changed.clear();
        pending.clear();
        broken.clear();
    }
    void frame(Session &s) {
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
        unsigned budget = 48;
        while (!pending.empty() && budget--) {
            auto it = pending.begin();
            s.breakProp(it->first, it->second);
            pending.erase(it);
        }
    }
    void smash(void *mgr, void *data) {
        auto r = field<void *>(data, 0x3c);
        Id before[128];
        std::memcpy(before, static_cast<char *>(r) + 0x14, sizeof(before));
        smashStatic.thiscall(mgr, data);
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
                pending[key] = {mat.pos.X, mat.pos.Y, mat.pos.Z};
            }
        }
    }
};
