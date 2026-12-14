struct MapItem {
    Vector4 position;
    float yaw;
    Id type;
    const wchar_t *label;
    Id icon, color, options, extra;
};
static_assert(sizeof(MapItem) == 0x2c);
struct Marker {
    Id entity = 0;
    bool arrow = false;
    Pose point;
    wchar_t label[65]{};
};
// The pause menu retains the selected item's string pointer across frames.
static Marker markers[128];
static std::map<Id, Marker *> handles;
static Id nextHandle = 1;
static int markerApi(std::string_view op, lua_State *L) {
    if (op == "createMarker") {
        if (handles.size() == std::size(markers))
            return 0;
        static const char *shapes[] = {"circle", "arrow", nullptr};
        bool arrow = luaL_checkoption(L, 1, nullptr, shapes) != 0;
        size_t n;
        auto name = luaL_checklstring(L, 2, &n);
        Id entity = Id(luaL_optinteger(L, 3, 0));
        if (n > 64 || strchr(name, '%'))
            return luaL_error(L, "invalid marker label");
        for (auto &m : markers) {
            if (std::any_of(handles.begin(), handles.end(), [&](auto &h) { return h.second == &m; }))
                continue;
            m = {};
            m.arrow = arrow;
            m.entity = entity;
            MultiByteToWideChar(CP_UTF8, 0, name, int(n), m.label, 64);
            handles[nextHandle] = &m;
            lua_pushinteger(L, nextHandle++);
            return 1;
        }
        return 0;
    }
    auto it = handles.find(Id(luaL_checkinteger(L, 1)));
    if (it == handles.end())
        return 0;
    auto &m = *it->second;
    if (op == "destroyMarker")
        handles.erase(it);
    if (op == "attachMarker")
        m.entity = Id(luaL_checkinteger(L, 2));
    if (op == "setMarkerName") {
        size_t n;
        auto name = luaL_checklstring(L, 2, &n);
        if (n > 64 || strchr(name, '%'))
            return luaL_error(L, "invalid marker label");
        std::fill_n(m.label, 65, 0);
        MultiByteToWideChar(CP_UTF8, 0, name, int(n), m.label, 64);
    }
    if (op == "setMarkerShape") {
        static const char *shapes[] = {"circle", "arrow", nullptr};
        m.arrow = luaL_checkoption(L, 2, nullptr, shapes) != 0;
    }
    if (op == "setMarkerPosition") {
        Pose point{float(luaL_checknumber(L, 2)), float(luaL_checknumber(L, 3)),
                   float(luaL_checknumber(L, 4)), float(luaL_optnumber(L, 5, 0))};
        if (!point.valid())
            return luaL_error(L, "invalid marker position");
        m.point = point;
        m.entity = 0;
    }
    return 0;
}
