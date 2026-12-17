/* The game's own Lua (LuaJIT 2.1, lua51.dll exports its C API): a line of it run on the game's Lua thread, at its next
 * call. The engine's API is in there (stingray.Application, ...): graphics.cpp changes the display settings with it. */
#include "common.h"

typedef struct lua_State lua_State;
typedef int (*PcallFn)(lua_State*, int, int, int);
static PcallFn g_pcall;
static int (*g_load)(lua_State*, const char*);
static int (*g_top)(lua_State*);
static void (*g_settop)(lua_State*, int);
static const char* (*g_tostring)(lua_State*, int, size_t*);
static void (*g_setfield)(lua_State*, int, const char*);
static void* (*g_touserdata)(lua_State*, int);
static void (*g_pushnumber)(lua_State*, double);
static void (*g_pushcclosure)(lua_State*, int (*)(lua_State*), int);

/* HD2VR_ID(value): the pointer a Lua value of the engine's is (a unit's: its handle * 4 + 1, light userdata - the 2026-12-17 lab:
 * handle 0x00400482, string.format('%p') 0x01001209); carry.cpp tells its units by it */
static int IdOf(lua_State* L)
{
    g_pushnumber(L, (double)(uintptr_t)g_touserdata(L, 1));
    return 1;
}

static char g_code[3800];
static LuaDoneFn g_done;
static volatile LONG g_waiting;

static int PcallDetour(lua_State* L, int args, int results, int handler)
{
    if (g_waiting && InterlockedExchange(&g_waiting, 0))
    {
        int top = g_top(L);
        if (g_pushcclosure && g_setfield) { g_pushcclosure(L, IdOf, 0); g_setfield(L, -10002 /* LUA_GLOBALSINDEX */, "HD2VR_ID"); }
        bool ok = !g_load(L, g_code) && !g_pcall(L, 0, 1, 0);
        const char* s = g_tostring(L, -1, NULL);
        if (g_done) g_done(ok, s ? s : "");
        g_settop(L, top);
    }
    return g_pcall(L, args, results, handler);
}

bool LuaRun(const char* code, LuaDoneFn done)
{
    if (!g_pcall)
    {
        static bool tried;
        HMODULE m = GetModuleHandleW(L"lua51.dll");
        if (tried || !m) return false;
        tried = true;
        *(void**)&g_load = (void*)GetProcAddress(m, "luaL_loadstring");
        *(void**)&g_top = (void*)GetProcAddress(m, "lua_gettop");
        *(void**)&g_settop = (void*)GetProcAddress(m, "lua_settop");
        *(void**)&g_tostring = (void*)GetProcAddress(m, "lua_tolstring");
        *(void**)&g_setfield = (void*)GetProcAddress(m, "lua_setfield");
        *(void**)&g_touserdata = (void*)GetProcAddress(m, "lua_touserdata");
        *(void**)&g_pushnumber = (void*)GetProcAddress(m, "lua_pushnumber");
        *(void**)&g_pushcclosure = (void*)GetProcAddress(m, "lua_pushcclosure");
        if (!g_touserdata || !g_pushnumber) g_pushcclosure = NULL;
        void* call = (void*)GetProcAddress(m, "lua_pcall");
        if (!g_load || !g_top || !g_settop || !g_tostring || !call || g_hf->hook_ex(g_mod, (uintptr_t)call, (void*)PcallDetour, (void**)&g_pcall, 0))
        { LOG("lua: the game's Lua is not reached"); return false; }
    }
    if (g_waiting || strlen(code) >= sizeof g_code) return false;
    strcpy(g_code, code);
    g_done = done;
    InterlockedExchange(&g_waiting, 1);
    return true;
}
