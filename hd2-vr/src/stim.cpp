/* The stim in the left hand while Y is held: the game's own syringe, where 0.32 drew a flat picture (the user: "we do
 * have the stim model we use when it triggers, is it possible to show that model instead?").
 *
 * The syringe's resource is known (and learnt again: for a moment after a stim is used, what the game spawns and links to
 * the local Helldiver goes to the log, and the first unit linked to him that is not his weapon is taken as it). Y held, a
 * unit of it is spawned - only while the resource is loaded (the game's own stims load it) - and linked to the left hand's
 * wield node, so the drawn hand carries it; it goes when the stim is used or Y let go. Not loaded: the picture. */
#include "common.h"

static HfFn_WorldSpawnUnit g_spawn;
static HfFn_WorldLinkUnit g_link;
static HfFn_WorldUnlinkUnit g_unlink;
static HfFn_WorldDestroyUnit g_destroy;
static HfFn_UnitResourceName g_name;
static HfFn_CanGetResource g_canGet;
static volatile double g_watchUntil;  /* after a stim's use: its spawns and links are looked at */
static volatile LONG g_watchLogs;
static uint64_t g_stimRes = 0x557EA199F0713919ull; /* the syringe's unit resource (build 25480438's: the lab saw the game
                                                     * link it to the right hand as a stim went in); learnt again at the
                                                     * first stim of a session */
static bool g_stimLearnt;
static const uint64_t kUnitType = 0xE0A48D0BE9A7453Full;

static void* SpawnDetour(void* world, const uint64_t* resource, const uint64_t* name, const float* pose, uint32_t s5, uint64_t s6, uint8_t s7, uint64_t s8)
{
    void* made = g_spawn(world, resource, name, pose, s5, s6, s7, s8);
    if (resource && NowSeconds() < g_watchUntil && InterlockedIncrement(&g_watchLogs) <= 80)
        LOG("stim: watch: unit %016llx spawned (%p)", (unsigned long long)*resource, made);
    return made;
}

static void LinkDetour(void* world, void* child, int32_t childNode, void* parent, uint16_t parentNode)
{
    g_link(world, child, childNode, parent, parentNode);
    CarryLinked(world, child, childNode, parent, parentNode);
    if (NowSeconds() >= g_watchUntil || !child || !parent || !g_avatar.unit) return;
    void* me = g_eng.unitFromHandle(g_avatar.unit);
    if (parent != me) return;
    uint32_t handle = 0;
    g_hf->read((uintptr_t)child + 8, &handle, 4);
    uint64_t res = handle && g_name ? g_name(handle) : 0;
    if (InterlockedIncrement(&g_watchLogs) <= 80)
        LOG("stim: watch: unit %016llx linked to the Helldiver's node %u (the left wield node %d, the right %d)", (unsigned long long)res,
            parentNode, g_avatar.arm[0][3], g_avatar.arm[1][3]);
    if (res && !g_stimLearnt && res != g_heldResource)
    {
        g_stimLearnt = true;
        if (res != g_stimRes) LOG("stim: the syringe is %016llx (it was %016llx): shown in the left hand while Y is held", (unsigned long long)res, (unsigned long long)g_stimRes);
        g_stimRes = res;
    }
}

static bool g_ready; /* both hooks in, every function found */
void StimInstall(HfMod* mod)
{
    uintptr_t exe = (uintptr_t)GetModuleHandleW(L"helldivers2.exe");
    g_unlink = hf_fn_WorldUnlinkUnit(mod);
    g_destroy = hf_fn_WorldDestroyUnit(mod);
    g_name = hf_fn_UnitResourceName(mod);
    if (!g_name && exe) g_name = (HfFn_UnitResourceName)(exe + 0x1FC120); /* (not resolved by its name: its known place, as eyes.cpp) */
    g_canGet = hf_fn_CanGetResource(mod);
    const char* missing = !g_unlink ? "WorldUnlinkUnit" : !g_destroy ? "WorldDestroyUnit" : !g_name ? "UnitResourceName" : !g_canGet ? "CanGetResource" : NULL;
    if (missing) { LOG("stim: %s not found: the stim stays a picture", missing); return; }
    /* the link hook first: the spawn hook alone would be of no use (and its detour calls the original it was given) */
    if (hf_hook_WorldLinkUnit(mod, LinkDetour, &g_link, 0) || !g_link) { LOG("stim: WorldLinkUnit could not be hooked: the stim stays a picture"); return; }
    if (hf_hook_WorldSpawnUnit(mod, SpawnDetour, &g_spawn, 0) || !g_spawn) { LOG("stim: WorldSpawnUnit could not be hooked: the stim stays a picture"); return; }
    g_ready = true;
    LOG("stim: the game's syringe is learnt at the first stim used");
}

void StimUsed() { g_watchLogs = 0; g_watchUntil = NowSeconds() + 2.5; }

static bool Alive(uint32_t u) { return u && (g_eng.alive ? (g_eng.alive(u) & 0xFF) != 0 : g_eng.unitFromHandle(u) != NULL); }

/* the spawned syringe: its world and handle */
static void* g_world;
static uint32_t g_unit;

static void Drop()
{
    if (!g_unit) return;
    void* u = Alive(g_unit) ? g_eng.unitFromHandle(g_unit) : NULL;
    if (u && g_world == g_eng.mainWorld())
    {
        g_unlink(g_world, u);
        g_destroy(g_world, u);
    }
    g_unit = 0;
    g_world = NULL;
}

/* each game frame: true while the syringe is in the hand (the picture is not wanted then) */
bool StimHold(bool on)
{
    if (!on || Lefty() || !g_ready || !g_stimRes || GameState() != HF_STATE_MISSION || !g_avatar.unit || g_avatar.arm[0][3] < 0) { Drop(); return false; }
    void* world = g_eng.mainWorld();
    if (g_unit && (world != g_world || !Alive(g_unit))) { g_unit = 0; g_world = NULL; }
    if (g_unit) return true;
    void* me = g_eng.unitFromHandle(g_avatar.unit);
    if (!world || !me || !g_canGet(kUnitType, g_stimRes)) return false;
    static const float identity[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    uint64_t none = 0;
    void* made = g_spawn(world, &g_stimRes, &none, identity, 0, 0, 1, 0);
    if (!made) return false;
    g_hf->read((uintptr_t)made + 8, &g_unit, 4);
    g_world = world;
    g_link(world, made, 0, me, (uint16_t)g_avatar.arm[0][3]);
    static int logs;
    if (logs++ < 5) LOG("stim: the syringe (unit %08x) in the left hand", g_unit);
    return true;
}
