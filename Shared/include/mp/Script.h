#pragma once
#include <map>
#include <string_view>
#include <lua.hpp>
#include <string>
#include <cstdio>
#include <cstdlib>
#include <stdexcept>
#include <memory>
namespace mp {
// Independent VMs, text-only chunks and bounded callbacks for downloaded scripts.
class Script {
    size_t used = 0;
    static void *allocate(void *ctx, void *ptr, size_t old, size_t bytes) {
        auto &n = static_cast<Script *>(ctx)->used;
        if (!ptr)
            old = 0;
        if (!bytes) {
            free(ptr);
            n -= old;
            return nullptr;
        }
        if (bytes > 4 * 1024 * 1024 - (n - old))
            return nullptr;
        void *out = realloc(ptr, bytes);
        if (out)
            n = n - old + bytes;
        return out;
    }
    static void limit(lua_State *L, lua_Debug *) { luaL_error(L, "script instruction budget exceeded"); }
    void push(unsigned v) { lua_pushinteger(L, v); }
    void push(double v) { lua_pushnumber(L, v); }
    void push(const std::string &s) { lua_pushlstring(L, s.data(), s.size()); }
    static int invoke(lua_State *L) {
        auto *self = static_cast<Script *>(lua_touserdata(L, lua_upvalueindex(1)));
        try {
            return self->api(self->context, *self, lua_tostring(L, lua_upvalueindex(2)), L);
        } catch (...) {
        }
        return luaL_error(L, "native API failed");
    }

  public:
    using Api = int (*)(void *, Script &, const char *, lua_State *);
    std::string name;
    void *context;
    Api api;
    lua_State *L;
    bool failed = false;
    Script(std::string package, void *context, Api api)
        : name(package), context(context), api(api), L(lua_newstate(allocate, this)) {
        if (!L)
            throw std::bad_alloc();
        luaL_requiref(L, "_G", luaopen_base, 1);
        lua_pop(L, 1);
        luaL_requiref(L, "math", luaopen_math, 1);
        lua_pop(L, 1);
        luaL_requiref(L, "string", luaopen_string, 1);
        lua_pop(L, 1);
        luaL_requiref(L, "utf8", luaopen_utf8, 1);
        lua_pop(L, 1);
        luaL_requiref(L, "table", luaopen_table, 1);
        lua_pop(L, 1);
        for (auto k : {"dofile", "loadfile", "load", "collectgarbage", "pcall", "xpcall", "setmetatable",
                       "getmetatable", "warn", "print"}) {
            lua_pushnil(L);
            lua_setglobal(L, k);
        }
    }
    ~Script() { lua_close(L); }
    Script(const Script &) = delete;
    void bind(std::initializer_list<const char *> names) {
        for (auto k : names) {
            lua_pushlightuserdata(L, this);
            lua_pushstring(L, k);
            lua_pushcclosure(L, invoke, 2);
            lua_setglobal(L, k);
        }
    }
    void load(const std::string &code) {
        lua_sethook(L, limit, LUA_MASKCOUNT, 200000);
        if (luaL_loadbufferx(L, code.data(), code.size(), name.c_str(), "t") || lua_pcall(L, 0, 0, 0))
            throw std::runtime_error(name + ": " +
                                     (lua_type(L, -1) == LUA_TSTRING ? lua_tostring(L, -1) : "load failed"));
    }
    template <typename... T> bool call(const char *event, const T &...args) {
        if (failed)
            return true;
        bool allow = true;
        // Push event names and potentially large strings inside the protected
        // call too. A script that exhausted its quota must not panic the host.
        auto dispatch = [&] {
            lua_getglobal(L, event);
            if (lua_isfunction(L, -1)) {
                (push(args), ...);
                lua_call(L, sizeof...(args), 1);
                allow = !lua_isboolean(L, -1) || lua_toboolean(L, -1);
                lua_pop(L, 1);
            }
        };
        lua_sethook(L, limit, LUA_MASKCOUNT, 200000);
        lua_pushcfunction(L, [](lua_State *state) -> int {
            (*static_cast<decltype(dispatch) *>(lua_touserdata(state, 1)))();
            return 0;
        });
        lua_pushlightuserdata(L, &dispatch);
        if (lua_pcall(L, 1, 0, 0)) {
            fprintf(stderr, "%s.%s: %s\n", name.c_str(), event,
                    lua_type(L, -1) == LUA_TSTRING ? lua_tostring(L, -1) : "error");
            lua_pop(L, 1);
            failed = true;
            return false;
        }
        return allow;
    }
};
using Scripts = std::map<std::string, std::unique_ptr<Script>>;
} // namespace mp
