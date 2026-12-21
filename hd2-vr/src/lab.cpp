/* Lab mode: development without a headset.
 *
 * On only while <mod folder>\lab.ini exists: a stand-in OpenXR runtime (xrfake.cpp) answers the mod's OpenXR calls, so
 * the whole VR path runs (frames, threads, pairing, pacing), with a made-up head and controllers the commands move.
 *
 * Commands: Documents\HellForge\temp\hd2vr-lab\cmd.txt, read about twice a second and deleted:
 *   snap <name> / snapfull <name>    the next presented frame as a BMP (half size / full)
 *   snapstereo <name> / stereo 0|1   the next stereo frame's eyes, red-cyan picture, depth and middle picture with its
 *                                    near depth in red as BMPs / stereo off, on
 *   stereoorder [n] / stereodilate <n>   the GPU order of n depth grabs and their copies / near edges dilated n depth texels
 *   pose <n>                         the made-up hands: 0 in front, 1 right hand raised, 2 wide, 3 circling, 4 the pad
 *   hand l|r x y z [pitch yaw roll]  a hand at metres from the head (x right, y up, -z ahead); no numbers: back to the pose
 *   btn l|r trigger|grip|a|b|click|menu|stick <value> [<y>] [ms]   a button (a = X / A, b = Y / B)
 *   tap2 l|r a|b                     that button tapped twice, 0.25 s apart (left b: Y twice, interaction mode)
 *   presskey u|r|d|l / slidekey <ab> the pointer pushes that stratagem key / pushes a and, still down, slides on to b
 *   terminal 0|1 / sense 0|1        interaction mode by hand / its watch (Y twice) outside missions too
 *   view <name>                      what each eye would see, the quads in it: <name>-left.bmp, -right.bmp
 *   aimeyes <0..3>                   fast 3D while aiming: by turns, the aiming eye 2 of 3, every frame, both eyes
 *   steady <n>                       spots of the next n pictures one after the other: steady.bin (flicker)
 *   hud 0|1|2 / pictures <name>      where the HUD is / the pictures F12 takes
 *   unhurt 0|1                       no damage to the Helldiver
 *   gotoent <resource> [metres]      walks to the newest entity of that resource / entities: the nearest of those spawned, to the log
 *   pad <lx> <ly> <lt> <rt> <buttons> <ms>   the virtual gamepad as it is, in play / car: the nearest vehicle, and you in it / tocar: to its driver's door
 *   tp <x> <y> [up]                  jumps there (from the sky, up metres over where it stands now); tpr: that far from here
 *   wf <n>                           the held gun's function n (1..12) pressed
 *   later <ms> <command>             the command then
 *   up <gun> <mech>                  the eye's height over the gunner's head
 *   goto [x y] [metres]              walks there (no place: to the last stratagem's beacon), until that near
 *   vitals                           the Helldiver's health and the mission's time left, to the log
 *   swing [ms]                       the left hand swings forward and up at 4 m/s, then its buttons let go (a throw)
 *   look <deg> / fakehead <deg> <hz> the head pitched down / turning from side to side
 *   headat <x> <y> <z>               the head moved (metres: x right, y up, -z ahead)
 *   key <name> / hold <name> <ms>    a key tapped / held in the game
 *   where / state / menu / strat     positions, the game's state, the menu presenter, the stratagem loadout
 *   gen                              the level generator's lists (map research): to the log and gen-*.bin
 *   map / mapsign <sx> <sy>          the arm pad's map: its places to the log, its image to pad.bmp / the axes' signs
 *   marktest <presents>              which frame each present shows (lab\marktest.csv)
 *   headset 0|1                      the headset goes away / is back (lab.ini headset=0: not there at the start)
 *   fakehz <hz> / window <w> <h> / lock 0|1 / maxfps <n> / lag <n> / person 0|1 / hide 0|1 / ovl <n> / log <text>
 *   injure <limb> <damage>           a hit on the local Helldiver (limb 0 head .. 5 right leg)
 *   upscalers                        counts calls into DLSS, XeSS and FSR 3.1 (which one the game's settings run)
 *   dump <rva> <len> / dumpptr <hex> <len>   game code / memory to a file */
#include "common.h"
#include <d3d12sdklayers.h>

static bool g_labFile;
static int g_labPose = 1;
static float g_labLook;   /* degrees the made-up head looks down */
static V3 g_labHeadAt;    /* the made-up head moved from its place (metres: x right, y up, -z ahead) */
static double g_nextPoll;
static wchar_t g_labDir[MAX_PATH];

bool LabActive() { return g_labFile; }
const wchar_t* LabDir() { return g_labDir; }

struct LabHand { bool set = false; V3 p{}; Q q = {0, 0, 0, 1}; };
struct LabButtons
{
    float trigger = 0, grip = 0, sx = 0, sy = 0;
    bool a = false, b = false, click = false, menu = false;
    double triggerUntil = 0, gripUntil = 0, aUntil = 0, bUntil = 0, clickUntil = 0, menuUntil = 0, stickUntil = 0;
    double aAgainAt = -1, bAgainAt = -1, pullAgainAt = -1; /* tap2: the second press, 0.1 s from then */
};
static bool Again(double at) { double now = NowSeconds(); return at >= 0 && now >= at && now < at + 0.1; }
static LabHand g_labHand[2];
static float g_gunAmp, g_gunHz; /* swinggun: the right hand turns from side to side */
static LabButtons g_labBtn[2];
static int g_labPress = -1, g_labSlideTo = -1; /* the stratagem key pushed; the key it slides on to (-1 none) */
static double g_labPressAt;
/* swing: the left hand moves forward and up at 4 m/s, then its buttons let go (a throw) */
static double g_chopFrom;       /* the right hand: drawn up in half a second, struck down in g_chopS, back */
static float g_chopS = 0.25f;
static double g_swingFrom, g_swingUntil;
static V3 g_swingOffset;

/* d3d_debug=1 in lab.ini: D3D12's debug layer, on before the game makes its device (Windows' "Graphics Tools" feature); what it
 * says, to the log as it comes - the game may end a moment later */
static DWORD WINAPI DebugMessages(void*)
{
    ID3D12InfoQueue* q = NULL;
    while (!q) { Sleep(5); if (XrDevice()) if (FAILED(XrDevice()->QueryInterface(__uuidof(ID3D12InfoQueue), (void**)&q))) { LOG("lab: no debug layer on the game's device"); return 0; } }
    LOG("lab: the debug layer's messages follow");
    static struct { int id; int n; } seen[256];
    for (;; Sleep(1))
    {
        UINT64 n = q->GetNumStoredMessages();
        for (UINT64 i = 0; i < n; i++)
        {
            SIZE_T size = 0;
            if (FAILED(q->GetMessage(i, NULL, &size)) || !size) continue;
            D3D12_MESSAGE* m = (D3D12_MESSAGE*)malloc(size);
            if (m && SUCCEEDED(q->GetMessage(i, m, &size)) && m->Severity <= D3D12_MESSAGE_SEVERITY_WARNING)
                for (auto& s : seen)
                {
                    if (s.n && s.id != (int)m->ID) continue;
                    s.id = (int)m->ID;
                    if (s.n++ < 6) LOG("d3d12: %d (severity %d): %.900s", (int)m->ID, (int)m->Severity, m->pDescription);
                    break;
                }
            free(m);
        }
        if (n) q->ClearStoredMessages();
    }
}
static void DebugLayer()
{
    typedef HRESULT(WINAPI * GetFn)(REFIID, void**);
    HMODULE d3d = LoadLibraryW(L"d3d12.dll");
    GetFn get = d3d ? (GetFn)(void*)GetProcAddress(d3d, "D3D12GetDebugInterface") : NULL;
    ID3D12Debug* d = NULL;
    if (!get || FAILED(get(__uuidof(ID3D12Debug), (void**)&d))) { LOG("lab: no D3D12 debug layer on this PC"); return; }
    d->EnableDebugLayer();
    d->Release();
    LOG("lab: D3D12's debug layer on%s", XrDevice() ? " - but the game's device is there already" : "");
    CloseHandle(CreateThread(NULL, 0, DebugMessages, NULL, 0, NULL));
}

static V3 g_beacon, g_goto;
/* what was spawned lately (gotoent) */
static struct { uint32_t entity; uint64_t resource; } g_spawned[4096];
static uint32_t g_spawnedN;
static void Spawned(HfMod*, const HfEventInfo* event, void*)
{
    const HfSpawnEvent* e = (const HfSpawnEvent*)event;
    g_spawned[g_spawnedN++ & 4095] = {e->entity, e->resource};
}
static bool EntityAt(uint32_t entity, V3* p)
{
    uint32_t u = WeaponsUnitOf(entity);
    const float* m = u ? g_eng.worldPose(u, 0) : NULL;
    float w[16];
    if (!m || g_hf->read((uintptr_t)m, w, sizeof w)) return false;
    *p = {w[12], w[13], w[14]};
    return true;
}
/* trace: what the game shows, hides and lights (units, their visibility groups, lights, links) for some seconds */
static double g_traceUntil;
static HfFn_UnitSetUnitVisibility g_unitVisible;
static HfFn_UnitSetVisibilityGroup g_groupVisible;
static HfFn_LightSetEnabled g_lightOn;
static void TraceUnit(uint32_t unit, uint8_t visible, uint8_t r8) { if (NowSeconds() < g_traceUntil) LOG("trace: unit %08x visible %u", unit, visible); g_unitVisible(unit, visible, r8); }
static void TraceGroup(uint32_t unit, uint32_t group, uint32_t visible) { if (NowSeconds() < g_traceUntil) LOG("trace: unit %08x group %08x visible %u", unit, group, visible); g_groupVisible(unit, group, visible); }
typedef uint32_t(__fastcall* CreateParticlesFn)(void* particles, uint64_t effect, const float* pose, uint64_t a, uint64_t b, uint64_t c);
static CreateParticlesFn g_createParticles;
static uint32_t __fastcall TraceParticles(void* particles, uint64_t effect, const float* pose, uint64_t a, uint64_t b, uint64_t c)
{
    uint32_t id = g_createParticles(particles, effect, pose, a, b, c);
    if (NowSeconds() < g_traceUntil) LOG("trace: particles %016llx as %08x at %.2f %.2f %.2f", (unsigned long long)effect, id, (double)pose[12], (double)pose[13], (double)pose[14]);
    return id;
}
/* the game's own way: a queue, made into effects later in the frame */
typedef uint64_t(__fastcall* QueueParticlesFn)(void* world, uint64_t effect, const float* pose, uint64_t a, uint64_t b);
static QueueParticlesFn g_queueParticles[2];
static void Queued(int which, uint64_t effect, const float* pose)
{
    if (NowSeconds() < g_traceUntil) LOG("trace: particles %016llx queued (%d) at %.2f %.2f %.2f", (unsigned long long)effect, which, (double)pose[12], (double)pose[13], (double)pose[14]);
}
static uint64_t __fastcall TraceQueue0(void* world, uint64_t effect, const float* pose, uint64_t a, uint64_t b) { Queued(0, effect, pose); return g_queueParticles[0](world, effect, pose, a, b); }
static uint64_t __fastcall TraceQueue1(void* world, uint64_t effect, const float* pose, uint64_t a, uint64_t b) { Queued(1, effect, pose); return g_queueParticles[1](world, effect, pose, a, b); }
static void TraceLight(void* light, uint8_t on) { if (NowSeconds() < g_traceUntil) LOG("trace: light %p on %u", light, on); g_lightOn(light, on); }
static float g_gotoNear;
static V3 g_driveTo;
static double g_driveUntil;

static double g_gotoUntil;
void LabBeacon(const float* at) { g_beacon = {at[0], at[1], at[2]}; }
static void JumpFrame();

/* Once a second, before the arms are solved: where the animation has each wrist in the gun's frame (the right hand's wield node),
 * and where the gun's joints say. */
void LabHands()
{
    static double next;
    GunPoints gun;
    V3 a, w;
    M3 ra, rw;
    JumpFrame();
    if (NowSeconds() < next || g_selection < 1 || g_selection > 3 || !BodyAttachWorld(1, &a, &ra)) return;
    next = NowSeconds() + 2;
    WeaponsGunPoints(&gun);
    if (!gun.haveRoot) return;
    for (int h = 0; h < 2; h++)
    {
        if (!BodyNodeWorld(g_avatar.arm[h][2], &w, &rw)) continue;
        V3 d = w - a;
        V3 l = {Dot(d, ra.r[0]), Dot(d, ra.r[1]), Dot(d, ra.r[2])};
        M3 r = MMul(rw, MT(ra));
        LOG("lab: hands: %016llx: the animated %s wrist at %.1f %.1f %.1f cm in the gun, its axes %.2f %.2f %.2f / %.2f %.2f %.2f / %.2f %.2f %.2f", (unsigned long long)g_heldResource, h ? "right" : "left",
            (double)(l.x * 100), (double)(l.y * 100), (double)(l.z * 100), (double)r.r[0].x, (double)r.r[0].y, (double)r.r[0].z, (double)r.r[1].x, (double)r.r[1].y, (double)r.r[1].z, (double)r.r[2].x, (double)r.r[2].y, (double)r.r[2].z);
    }
    const M3& r = gun.leftRot;
    LOG("lab: hands: the gun: left %d at %.1f %.1f %.1f, its axes %.2f %.2f %.2f / %.2f %.2f %.2f / %.2f %.2f %.2f; magazine %d at %.1f %.1f %.1f; %s", gun.haveLeft, (double)(gun.left.x * 100), (double)(gun.left.y * 100), (double)(gun.left.z * 100),
        (double)r.r[0].x, (double)r.r[0].y, (double)r.r[0].z, (double)r.r[1].x, (double)r.r[1].y, (double)r.r[1].z, (double)r.r[2].x, (double)r.r[2].y, (double)r.r[2].z, gun.haveMag, (double)(gun.mag.x * 100), (double)(gun.mag.y * 100), (double)(gun.mag.z * 100), gun.name);
}

/* A flight over the map, to test what stands at its other end: pushed up, then across, then let fall (HellForge's add_velocity; the
 * Helldiver's place is a physics capsule's and cannot be written). Every frame. */
static V3 g_jumpTo;
static double g_jumpUntil;
static bool g_jumpUp;
static void JumpFrame()
{
    V3 me;
    if (NowSeconds() > g_jumpUntil || !BodyNodeWorld(0, &me, NULL)) return;
    static V3 last;
    static double at;
    double now = NowSeconds();
    V3 v = (me - last) * (float)(1 / fmax(now - at, 0.001));
    last = me; at = now;
    if (Len(v) > 80) return;
    V3 to = {g_jumpTo.x - me.x, g_jumpTo.y - me.y, 0};
    float d = Len(to);
    if (d < 3) { g_jumpUntil = 0; float stop[3] = {-v.x, -v.y, 0}; g_hf->add_velocity(g_mod, stop); LOG("lab: over it, let fall"); return; }
    if (me.z > g_jumpTo.z) g_jumpUp = false;
    V3 want = to * (1 / d) * fminf(d * 1.5f, 22.0f) + V3{0, 0, g_jumpUp ? 24.0f : me.z > g_jumpTo.z ? -2.0f : 4.0f};
    float push[3] = {Clampf(want.x - v.x, -25, 25), Clampf(want.y - v.y, -25, 25), Clampf(want.z - v.z, -25, 25)};
    g_hf->add_velocity(g_mod, push);
}
static bool Jump(V3 to)
{
    g_jumpTo = to;
    g_jumpUp = true;
    g_jumpUntil = NowSeconds() + 45;
    return true;
}

static PadState g_rawPad;
static double g_rawPadUntil;
void LabPad(PadState* p)
{
    if (NowSeconds() < g_rawPadUntil) *p = g_rawPad;
}

static HfFn_ApplyDamage g_applyDamage;
static bool g_unhurt;
static void UnhurtDetour(void* health, uint32_t target, uint32_t kind, uint32_t element, uint32_t dealer, uint32_t owner, uint64_t creditor, int32_t amount, uint32_t s9,
    float s10, float* position, float* s12, uint32_t s13, uint8_t s14, uint8_t s15, uint32_t s16, uint32_t s17, uint32_t s18, uint8_t s19)
{
    if (g_unhurt && g_avatar.entity && (target & 0x3FFFFF) == (g_avatar.entity & 0x3FFFFF)) return;
    g_applyDamage(health, target, kind, element, dealer, owner, creditor, amount, s9, s10, position, s12, s13, s14, s15, s16, s17, s18, s19);
}

static HfFn_PerceptionUpdate g_sense;
static HfFn_EnemyDirectorTick g_director;
static bool g_calm;
static void CalmSense(void* p, float dt) { if (!g_calm) g_sense(p, dt); }
static void CalmDirector(void* h, float dt) { if (!g_calm) g_director(h, dt); }

void LabInit()
{
    wchar_t ini[MAX_PATH];
    swprintf(ini, MAX_PATH, L"%ls\\lab.ini", g_modDir);
    g_labFile = GetFileAttributesW(ini) != INVALID_FILE_ATTRIBUTES;
    if (!g_labFile) return;
    /* outside the mods folder: HellForge switches a mod off when files appear in its folder during a session */
    wchar_t install[MAX_PATH];
    wcscpy(install, g_modDir);
    for (int up = 0; up < 2; up++) { wchar_t* s = wcsrchr(install, L'\\'); if (s) *s = 0; }
    swprintf(g_labDir, MAX_PATH, L"%ls\\temp\\hd2vr-lab", install);
    CreateDirectoryW(g_labDir, NULL);
    g_labPose = (int)GetPrivateProfileIntW(L"lab", L"pose", 1, ini);
    XrFakeSetRate((int)GetPrivateProfileIntW(L"lab", L"fake_xr_hz", 90, ini));
    XrFakeChainLimit((int)GetPrivateProfileIntW(L"lab", L"fake_swapchains", 16, ini));
    XrFakeHeadset(GetPrivateProfileIntW(L"lab", L"headset", 1, ini) != 0);
    if (GetPrivateProfileIntW(L"lab", L"fake_meta", 0, ini)) XrFakeMeta(true);
    if (GetPrivateProfileIntW(L"lab", L"d3d_debug", 0, ini)) DebugLayer();
    g_hf->subscribe(g_mod, HF_ON_SPAWN, Spawned, NULL, 0);
    LOG("lab: trace hooks: %d %d %d", hf_hook_UnitSetUnitVisibility(g_mod, TraceUnit, &g_unitVisible, 0), hf_hook_UnitSetVisibilityGroup(g_mod, TraceGroup, &g_groupVisible, 0),
        hf_hook_LightSetEnabled(g_mod, TraceLight, &g_lightOn, 0));
    LOG("lab: ON (lab.ini present): the stand-in headset; pose %d; commands in %ls\\cmd.txt", g_labPose, g_labDir);
}

static void WriteLabFile(const wchar_t* name, const void* data, size_t size)
{
    wchar_t path[MAX_PATH];
    swprintf(path, MAX_PATH, L"%ls\\%ls", g_labDir, name);
    HANDLE f = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) { LOG("lab: could not write %ls", path); return; }
    DWORD written = 0;
    ::WriteFile(f, data, (DWORD)size, &written, NULL);
    CloseHandle(f);
    LOG("lab: wrote %ls (%lu bytes)", path, written);
}

/* memory at base + rva into lab\<tag>-<rva>.bin (4 KB at a time; a page that does not read ends it) */
static void Dump(uintptr_t base, uintptr_t rva, size_t len, const char* tag)
{
    if (len == 0 || len > (64u << 20)) return;
    uint8_t* buf = (uint8_t*)malloc(len);
    if (!buf) return;
    size_t got = 0;
    while (got < len)
    {
        size_t n = len - got < 4096 ? len - got : 4096;
        if (g_hf->read(base + rva + got, buf + got, n)) break;
        got += n;
    }
    wchar_t name[64];
    swprintf(name, 64, L"%hs-%llx.bin", tag, (unsigned long long)rva);
    WriteLabFile(name, buf, got);
    free(buf);
}

/* The level generator's block (map research): where HellForge says its lists are, the playable radius, and the lists
 * themselves to files. */
static void LabGeneration()
{
    HfGenerationCapacity have = {};
    have.size = sizeof have;
    int r = g_hf->size >= offsetof(HfApi, generation_capacity) + sizeof(void*) && g_hf->generation_capacity ? g_hf->generation_capacity(g_mod, NULL, &have) : -1;
    LOG("lab: gen: generation_capacity %d: size %u, block %u bytes, moved %u; locations %u, proxies %u, stamps %u, places %u, important %u, linked %u, "
        "route nodes %u edges %u points %u", r, have.size, have.block_bytes, have.moved, have.locations, have.minimap_proxies, have.mission_stamps,
        have.places, have.important_locations, have.linked_locations, have.route_nodes, have.route_edges, have.route_points);
    static const char* names[] = {"locations A", "locations B", "location types", "minimap proxies", "minimap shapes", "minimap U", "minimap V",
        "mission stamps", "objective list", "places", "place set", "clusters", "important", "linked", "route nodes", "route edges", "route classes",
        "route points"};
    for (int i = 0; i < 18; i++) LOG("lab: gen region %d (%s): at +0x%x, %u", i, names[i], have.regions[i].at, have.regions[i].places);
    HfGame* game = hf_global_Game(g_mod);
    uintptr_t lg = 0, block = 0;
    float radius = 0, border = 0;
    if (game) g_hf->read((uintptr_t)game + 0xAE288, &lg, 8);
    if (lg) { g_hf->read(lg + 0x2C8, &block, 8); g_hf->read(lg + 0x2D70, &radius, 4); g_hf->read(lg + 0x2D74, &border, 4); }
    V3 p = {0, 0, 0};
    M3 rr;
    bool me = g_avatar.unit && BodyNodeWorld(0, &p, &rr);
    LOG("lab: gen: game %p, level %p, its +0x2C8 %p; playable radius %.1f m (border %.3f); the Helldiver %s at %.1f %.1f %.1f", (void*)game,
        (void*)lg, (void*)block, (double)(radius * 1024), (double)border, me ? "is" : "is not known,", (double)p.x, (double)p.y, (double)p.z);
    if (!lg) return;
    Dump(lg, 0, 0x3000, "level");
    if (!block) return;
    static const uint32_t elem[18] = {0xE0, 0x40, 0x10, 0x30, 0x58, 4, 4, 0x10, 0x200, 8, 0x10, 0xE0, 0x108, 0x18, 0x98, 0x48, 1, 8};
    for (int i = 0; i < 18; i++)
    {
        uint32_t at = have.regions[i].at, n = have.regions[i].places;
        if (!at || !n) continue;
        size_t len = (size_t)n * elem[i];
        if (len > (4u << 20)) len = 4u << 20;
        char tag[32];
        snprintf(tag, sizeof tag, "gen%02d", i);
        Dump(block, at, len, tag);
    }
}

/* Which upscaler the game runs (upscalers): counts calls into each one's per-frame entry point (DLSS through NVIDIA's
 * NGX core, XeSS, FSR 3.1). Each takes at most four arguments; a four-argument detour passes any of them through. */
typedef intptr_t (*Fwd4)(void*, void*, void*, void*);
static Fwd4 g_upOrig[4];
static volatile LONG g_upCount[4];
static intptr_t UpDetour0(void* a, void* b, void* c, void* d) { InterlockedIncrement(&g_upCount[0]); return g_upOrig[0](a, b, c, d); }
static intptr_t UpDetour1(void* a, void* b, void* c, void* d) { InterlockedIncrement(&g_upCount[1]); return g_upOrig[1](a, b, c, d); }
static intptr_t UpDetour2(void* a, void* b, void* c, void* d) { InterlockedIncrement(&g_upCount[2]); return g_upOrig[2](a, b, c, d); }
static intptr_t UpDetour3(void* a, void* b, void* c, void* d) { InterlockedIncrement(&g_upCount[3]); return g_upOrig[3](a, b, c, d); }
static void LabUpscalers()
{
    static bool hooked;
    static const char* entry[4][2] = {{"_nvngx.dll", "NVSDK_NGX_D3D12_EvaluateFeature"}, {"_nvngx.dll", "NVSDK_NGX_D3D12_EvaluateFeature_C"},
        {"libxess.dll", "xessD3D12Execute"}, {"amd_fidelityfx_upscaler_dx12.dll", "ffxDispatch"}};
    static const Fwd4 detours[4] = {UpDetour0, UpDetour1, UpDetour2, UpDetour3};
    if (!hooked)
    {
        hooked = true;
        for (int i = 0; i < 4; i++)
        {
            HMODULE m = GetModuleHandleA(entry[i][0]);
            void* f = m ? (void*)GetProcAddress(m, entry[i][1]) : NULL;
            int r = f ? g_hf->hook_ex(g_mod, (uintptr_t)f, (void*)detours[i], (void**)&g_upOrig[i], 0) : -1;
            LOG("lab: upscalers: %s!%s %s", entry[i][0], entry[i][1], !f ? "not found" : r ? "not hooked" : "counted");
        }
    }
    LOG("lab: upscalers: calls so far: DLSS %ld + %ld, XeSS %ld, FSR %ld", g_upCount[0], g_upCount[1], g_upCount[2], g_upCount[3]);
}


static void LabCommand(const char* line);
static bool g_labEven;  /* the stand-in's eyes see as far to each side */
static struct { double at; char line[256]; } g_later[16];
void LabPoll()
{
    if (!g_labFile) return;
    double now = NowSeconds();
    for (auto& l : g_later)
        if (l.at > 0 && now >= l.at) { l.at = 0; LabCommand(l.line); }
    if (now < g_nextPoll) return;
    g_nextPoll = now + 0.5;
    wchar_t path[MAX_PATH];
    swprintf(path, MAX_PATH, L"%ls\\cmd.txt", g_labDir);
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, 0, NULL);
    if (f == INVALID_HANDLE_VALUE) return;
    static FILETIME last; /* a sandboxed game cannot delete it: each version once */
    FILETIME written = {};
    GetFileTime(f, NULL, NULL, &written);
    if (!CompareFileTime(&written, &last)) { CloseHandle(f); return; }
    last = written;
    char text[4096];
    DWORD got = 0;
    ReadFile(f, text, sizeof text - 1, &got, NULL);
    CloseHandle(f);
    DeleteFileW(path);
    text[got] = 0;
    for (char* line = strtok(text, "\r\n"); line; line = strtok(NULL, "\r\n")) LabCommand(line);
}


static void LabCommand(const char* line)
{
    char cmd[32] = "", arg[256] = "";
    unsigned long long a = 0, b = 0;
    sscanf(line, "%31s %255[^\n]", cmd, arg);
    LOG("lab: > %s", line);
    if (!strcmp(cmd, "snap") || !strcmp(cmd, "snapfull"))
    {
        char p[MAX_PATH];
        snprintf(p, sizeof p, "%ls\\%s.bmp", g_labDir, arg[0] ? arg : "snap");
        XrRequestSnapshot(p, !strcmp(cmd, "snapfull"));
    }
    else if (!strcmp(cmd, "snapstereo"))
    {
        char p[MAX_PATH];
        snprintf(p, sizeof p, "%ls\\%s", g_labDir, arg[0] ? arg : "stereo");
        StereoRequestSnap(p);
    }
    else if (!strcmp(cmd, "stereo")) { g_cfg.stereo = atoi(arg); LOG("lab: stereo %d", g_cfg.stereo); }
    else if (!strcmp(cmd, "lopkeep")) GameLopKeep(atoi(arg) != 0);
    else if (!strcmp(cmd, "cloudown")) EyesLabClouds(atoi(arg) != 0);
    else if (!strcmp(cmd, "calm"))
    {
        /* (measurements need a scene that stands still: enemies sense nothing, no patrols come) */
        static bool hooked;
        if (!hooked) hooked = !hf_hook_PerceptionUpdate(g_mod, CalmSense, &g_sense, 0) && !hf_hook_EnemyDirectorTick(g_mod, CalmDirector, &g_director, 0);
        g_calm = atoi(arg) != 0;
        LOG("lab: the enemies sense nothing: %s", !hooked ? "NOT hooked" : g_calm ? "on" : "off");
    }
    else if (!strcmp(cmd, "midold")) XrMidOld(atoi(arg) != 0);
    else if (!strcmp(cmd, "trim")) { g_cfg.trimViews = atoi(arg); LOG("lab: each eye's own reach %d", g_cfg.trimViews); }
    else if (!strcmp(cmd, "fovea")) { g_cfg.foveation = atoi(arg); LOG("lab: foveation %d", g_cfg.foveation); }
    else if (!strcmp(cmd, "foveaall")) RateLab(atoi(arg));
    else if (!strcmp(cmd, "gen")) { g_cfg.frameGen = atoi(arg); LOG("lab: each picture sent once: %d", XrFrameGenOn()); }
    else if (!strcmp(cmd, "crop")) XrLabCrop(atoi(arg) != 0);
    else if (!strcmp(cmd, "fakemeta")) XrFakeMeta(atoi(arg) != 0);
    else if (!strcmp(cmd, "fakefov")) { g_labEven = atoi(arg) == 0; LOG("lab: the stand-in's view: %s", g_labEven ? "even" : "a Quest 3's"); }
    else if (!strcmp(cmd, "viewreach")) XrFakeReach((float)atof(arg));
    else if (!strcmp(cmd, "turns")) { int w = 0; float v = 0; sscanf(arg, "%d %f", &w, &v); StereoTurnTune(w, v); }
    else if (!strcmp(cmd, "aimeyes")) GameAimPolicy(atoi(arg));
    else if (!strcmp(cmd, "shader")) { wchar_t p[MAX_PATH]; swprintf(p, MAX_PATH, L"%ls\\turn.hlsl", g_labDir); StereoLabShader(p); }
    else if (!strcmp(cmd, "truth")) { g_labTruth = atoi(arg) != 0; LOG("lab: the left eye shows %s", g_labTruth ? "fast 3D's idea of the right one" : "its own picture"); }
    else if (!strcmp(cmd, "bodies")) StereoLabBodies(atoi(arg) != 0);
    else if (!strcmp(cmd, "taken")) { extern double g_labTakenUntil; g_labTakenUntil = NowSeconds() + atof(arg); LOG("lab: his hands taken for %s s", arg); }
    else if (!strcmp(cmd, "gunmirror")) g_cfg.gunMirror = atoi(arg) != 0;
    else if (!strcmp(cmd, "padat")) { sscanf(arg, "%f %f %f %f", &g_padAt[0], &g_padAt[1], &g_padAt[2], &g_padAt[3]); LOG("lab: the arm pad %.3f from the elbow, %.3f out, %.0f deg about, %.3f aside", (double)g_padAt[0], (double)g_padAt[1], (double)g_padAt[2], (double)g_padAt[3]); }
    else if (!strcmp(cmd, "gputime")) GpuTime(atoi(arg));
    else if (!strcmp(cmd, "floor")) XrFakeFloor((float)atof(arg));
    else if (!strcmp(cmd, "switches")) SwitchesLog();
    else if (!strcmp(cmd, "eachdlss")) EyesLabOwn(atoi(arg) != 0);
    else if (!strcmp(cmd, "motion")) { char p[MAX_PATH]; snprintf(p, sizeof p, "%ls\\motion.bin", g_labDir); StereoMotionDump(p); }
    else if (!strcmp(cmd, "forward")) { g_cfg.eyeForward = (float)atof(arg); LOG("lab: the eyes %.2f m ahead", (double)g_cfg.eyeForward); }
    else if (!strcmp(cmd, "option")) { int o = 0, v = 0; sscanf(arg, "%d %d", &o, &v); if (o >= 0 && o < OPT_COUNT) OptionSet(o, v); }
    else if (!strcmp(cmd, "stereoorder")) StereoOrderTest(arg[0] ? atoi(arg) : 8);
    else if (!strcmp(cmd, "luado")) Render2Lua(arg);
    else if (!strcmp(cmd, "fx")) GraphicsLabFx(arg);
    else if (!strcmp(cmd, "fsrtwin")) StereoLabFsrTwin(atoi(arg));
    else if (!strcmp(cmd, "netloop")) { float s = 0, t = 0; sscanf(arg, "%f %f", &s, &t); NetBodyLabLoop(s, t); }
    else if (!strcmp(cmd, "netdump")) NetBodyLabDump();
    else if (!strcmp(cmd, "carried") || !strcmp(cmd, "luaid") || !strcmp(cmd, "piece")) CarryLab(cmd, arg);
    else if (!strcmp(cmd, "graphics")) OptionNext(OPT_GRAPHICS, "lab");
    else if (!strcmp(cmd, "hud")) { g_cfg.hud = atoi(arg); LOG("lab: hud %d", g_cfg.hud); }
    else if (!strcmp(cmd, "view"))
    {
        char p[MAX_PATH];
        snprintf(p, sizeof p, "%ls\\%s", g_labDir, arg[0] ? arg : "view");
        XrFakeView(p);
    }
    else if (!strcmp(cmd, "steady")) XrFakeSteady(atoi(arg));
    else if (!strcmp(cmd, "pictures")) Pictures(arg[0] ? arg : "lab");
    else if (!strcmp(cmd, "walk")) { int d = 0, s = 1; sscanf(arg, "%d %d", &d, &s); g_cfg.walkDirection = d; g_cfg.walkStick = s; LOG("lab: walk_direction %d, walk_stick %d", d, s); }
    else if (!strcmp(cmd, "swinggun")) { g_gunAmp = 0; g_gunHz = 0.5f; sscanf(arg, "%f %f", &g_gunAmp, &g_gunHz); LOG("lab: the gun swings +-%.0f deg at %.2f Hz", (double)g_gunAmp, (double)g_gunHz); }
    else if (!strcmp(cmd, "aimstats")) { extern void AimStats(); AimStats(); }
    else if (!strcmp(cmd, "dumptex")) Render2Dump(arg, g_labDir);
    else if (!strcmp(cmd, "lead")) { g_cfg.aimLead = (float)atof(arg); LOG("lab: aim_lead %.2f", (double)g_cfg.aimLead); }
    else if (!strcmp(cmd, "openmenu")) Render2OpenMenu(atoi(arg));
    else if (!strcmp(cmd, "rwlog")) EyesLogRenders();
    else if (!strcmp(cmd, "dlsslog")) StereoNgxLog();
    else if (!strcmp(cmd, "rtcat") && sscanf(arg, "%llu %llu", &a, &b) == 2) Render2Catalog((int)a, (int)b);
    else if (!strcmp(cmd, "timeline"))
    {
        char p[MAX_PATH];
        snprintf(p, sizeof p, "%ls\\timeline.csv", g_labDir);
        Render2Timeline(arg[0] ? atoi(arg) : 100, p);
    }
    else if (!strcmp(cmd, "rwtrace")) Render2Trace(arg[0] ? atoi(arg) : 2);
    else if (!strcmp(cmd, "snapright"))
    {
        /* the right eye's last picture (stereo=1) */
        char name[64] = "right", p[MAX_PATH];
        sscanf(arg, "%63s", name);
        snprintf(p, sizeof p, "%ls\\%s.bmp", g_labDir, name);
        if (EyesPicture()) XrRequestSnapshotOf(EyesPicture(), D3D12_RESOURCE_STATE_COPY_SOURCE, p);
        else LOG("lab: no right eye picture yet");
    }
    else if (!strcmp(cmd, "snapdlss"))
    {
        /* snapdlss <name> <run 0|1> <state hex> */
        char name[64] = "dlss", p[MAX_PATH];
        int index = 0;
        unsigned state = 0x1000; /* UNORDERED_ACCESS... read as given */
        sscanf(arg, "%63s %d %x", name, &index, &state);
        snprintf(p, sizeof p, "%ls\\%s.bmp", g_labDir, name);
        if (StereoNgxOutput(index)) XrRequestSnapshotOf(StereoNgxOutput(index), (int)state, p);
    }
    else if (!strcmp(cmd, "stereodilate")) StereoSetDilate(atoi(arg));
    else if (!strcmp(cmd, "pose")) { g_labPose = atoi(arg); LOG("lab: pose %d", g_labPose); }
    else if (!strcmp(cmd, "roll")) { g_cfg.supportRollDeg = (float)atof(arg); LOG("lab: the left palm turned %.0f deg up on the gun", (double)g_cfg.supportRollDeg); }
    else if (!strcmp(cmd, "dump") && sscanf(arg, "%llx %llx", &a, &b) == 2) Dump(g_hf->module_base("helldivers2.exe", NULL), (uintptr_t)a, (size_t)b, "code");
    else if (!strcmp(cmd, "dumpgame") && sscanf(arg, "%llx %llx", &a, &b) == 2) Dump(g_hf->module_base("game.dll", NULL), (uintptr_t)a, (size_t)b, "game");
    else if (!strcmp(cmd, "dumpptr") && sscanf(arg, "%llx %llx", &a, &b) == 2) Dump(0, (uintptr_t)a, (size_t)b, "mem");
    else if (!strcmp(cmd, "mapgen")) LabGeneration();
    else if (!strcmp(cmd, "look")) { g_labLook = (float)atof(arg); LOG("lab: head pitched %.0f deg down", (double)g_labLook); }
    else if (!strcmp(cmd, "probe")) { extern volatile LONG g_probeLogs; InterlockedExchange(&g_probeLogs, arg[0] ? atoi(arg) : 5); }
    else if (!strcmp(cmd, "scenes")) { g_cfg.scenes360 = atoi(arg); LOG("lab: scenes around you %d", g_cfg.scenes360); }
    else if (!strcmp(cmd, "unitsnear")) LabUnitsNear(arg[0] ? (float)atof(arg) : 4.0f);
    else if (!strcmp(cmd, "turn")) LabTurn((float)atof(arg));
    else if (!strcmp(cmd, "sheet")) { float a = 0.72f, b = 0.38f, w = 1.0f; sscanf(arg, "%f %f %f", &a, &b, &w); LabSheet(a, b, w); }
    else if (!strcmp(cmd, "cursorabs"))
    {
        int x = 0, y = 0;
        sscanf(arg, "%d %d", &x, &y);
        LabCursorTo(x, y);
        POINT p = {};
        GetCursorPos(&p);
        ScreenToClient(XrGameWindow(), &p);
        LOG("lab: the real cursor asked to %d %d of the game's window: it is at %ld %ld", x, y, p.x, p.y);
    }
    else if (!strcmp(cmd, "headat")) { float x = 0, y = 0, z = 0; sscanf(arg, "%f %f %f", &x, &y, &z); g_labHeadAt = {x, y, z}; LOG("lab: the head moved to %.2f %.2f %.2f", (double)x, (double)y, (double)z); }
    else if (!strcmp(cmd, "person")) { g_cfg.firstPerson = atoi(arg) == 1; LOG("lab: %s person", g_cfg.firstPerson ? "first" : "third"); }
    else if (!strcmp(cmd, "hide")) { g_cfg.hideHead = atoi(arg); LOG("lab: hide head %d", g_cfg.hideHead); }
    else if (!strcmp(cmd, "hold") || !strcmp(cmd, "key"))
    {
        /* key <name> / hold <name> <ms> (an underscore for a space in the name) */
        char name[32] = "";
        int ms = 80;
        sscanf(arg, "%31s %d", name, &ms);
        for (char* c = name; *c; c++) if (*c == '_') *c = ' ';
        WORD vk = ParseKey(name, 0);
        InputUpdate();
        if (vk && GameFocused()) { InputTap(vk, ms); LOG("lab: %s for %d ms", name, ms); }
        else LOG("lab: key %s not sent (focused %d)", name, GameFocused());
    }
    else if (!strcmp(cmd, "menu"))
    {
        HfMenuStates* m = hf_global_MenuStates(g_mod);
        uint32_t p = 0, d = 0;
        if (m) { g_hf->read((uintptr_t)m + 0x4294, &p, 4); g_hf->read((uintptr_t)m + 0x42B0, &d, 4); }
        LOG("lab: menu states %p: presenter %u, depth %u", (void*)m, p, d);
    }
    else if (!strcmp(cmd, "state")) LOG("lab: game state %u, on the ground %d, selection %u, held %016llx", GameState(), LocalOnGround(), g_selection, (unsigned long long)g_heldResource);
    else if (!strcmp(cmd, "log")) LOG("lab: ---- %s ----", arg);
    else if (!strcmp(cmd, "strat")) StratLogLoadout();
    else if (!strcmp(cmd, "stratcode")) { extern void StratLabCode(const char*); StratLabCode(arg); }
    else if (!strcmp(cmd, "ovl")) { StratDumpImages(g_labDir, atoi(arg)); NoticeDump(g_labDir); HudDump(g_labDir); OptionsDump(g_labDir); }
    else if (!strcmp(cmd, "notice")) Notice("no controls: sandbox on", "HellForge settings: sandbox off");
    else if (!strcmp(cmd, "map")) MapLog();
    else if (!strcmp(cmd, "noaim")) { extern double g_labNoAimUntil; g_labNoAimUntil = NowSeconds() + atof(arg) / 1000.0; LOG("lab: no aiming for %s ms", arg); }
    else if (!strcmp(cmd, "wheel")) { InputUpdate(); InputWheel(atoi(arg)); LOG("lab: mouse wheel %s", arg); }
    else if (!strcmp(cmd, "mapsign")) { float sx = 1, sy = 1; sscanf(arg, "%f %f", &sx, &sy); MapSign(sx, sy); }
    else if (!strcmp(cmd, "padstats")) PadStats();
    else if (!strcmp(cmd, "where"))
    {
        V3 p;
        M3 r;
        uint32_t presenter = 0;
        HfMenuStates* m = hf_global_MenuStates(g_mod);
        if (m) g_hf->read((uintptr_t)m + 0x4294, &presenter, 4);
        if (g_avatar.unit && BodyNodeWorld(0, &p, &r))
            LOG("lab: where: %.2f %.2f %.2f, facing %.0f deg; state %u, presenter %u, selection %u, on the ground %d", (double)p.x,
                (double)p.y, (double)p.z, (double)(atan2f(r.r[1].y, r.r[1].x) / kDeg), GameState(), presenter, g_selection, LocalOnGround());
        else LOG("lab: where: no Helldiver; state %u, presenter %u", GameState(), presenter);
    }
    else if (!strcmp(cmd, "hand"))
    {
        char side = 0;
        float x = 0, y = 0, z = 0, p = 0, yw = 0, rl = 0;
        int n = sscanf(arg, " %c %f %f %f %f %f %f", &side, &x, &y, &z, &p, &yw, &rl);
        int h = side == 'r' ? 1 : 0;
        if (h == 0) g_swingOffset = {0, 0, 0};
        if (n >= 4)
        {
            g_labHand[h].set = true;
            g_labHand[h].p = {x, y, z};
            g_labHand[h].q = QMul(QMul(QAxisAngle({0, 1, 0}, yw * kDeg), QAxisAngle({1, 0, 0}, p * kDeg)), QAxisAngle({0, 0, -1}, rl * kDeg));
            LOG("lab: %s hand at %.2f %.2f %.2f, pitch %.0f yaw %.0f roll %.0f", h ? "right" : "left", (double)x, (double)y, (double)z, (double)p, (double)yw, (double)rl);
        }
        else { g_labHand[h].set = false; LOG("lab: %s hand back to the pose", h ? "right" : "left"); }
    }
    else if (!strcmp(cmd, "btn"))
    {
        char side = 0, what[16] = "";
        float v = 0, v2 = 0;
        int ms = 0;
        int n = sscanf(arg, " %c %15s %f %f %d", &side, what, &v, &v2, &ms);
        int h = side == 'r' ? 1 : 0;
        LabButtons& bt = g_labBtn[h];
        if (!strcmp(what, "stick")) { bt.sx = v; bt.sy = v2; bt.stickUntil = n >= 5 && ms > 0 ? NowSeconds() + ms / 1000.0 : 1e18; }
        else
        {
            if (n == 4) ms = (int)v2;
            double until = n >= 4 && ms > 0 ? NowSeconds() + ms / 1000.0 : 1e18;
            if (!strcmp(what, "trigger")) { bt.trigger = v; bt.triggerUntil = until; }
            else if (!strcmp(what, "grip")) { bt.grip = v; bt.gripUntil = until; }
            else if (!strcmp(what, "a")) { bt.a = v > 0.5f; bt.aUntil = until; }
            else if (!strcmp(what, "b")) { bt.b = v > 0.5f; bt.bUntil = until; }
            else if (!strcmp(what, "click")) { bt.click = v > 0.5f; bt.clickUntil = until; }
            else if (!strcmp(what, "menu")) { bt.menu = v > 0.5f; bt.menuUntil = until; }
        }
        LOG("lab: %s %s %.2f %.2f (%d ms)", h ? "right" : "left", what, (double)v, (double)v2, ms);
    }
    else if (!strcmp(cmd, "tap2"))
    {
        char side = 0, what[8] = "";
        sscanf(arg, " %c %7s", &side, what);
        LabButtons& bt = g_labBtn[side == 'r' ? 1 : 0];
        double now = NowSeconds();
        if (!strcmp(what, "pull")) { bt.trigger = 1; bt.triggerUntil = now + 0.09; bt.pullAgainAt = now + 0.22; }
        else if (!strcmp(what, "a")) { bt.a = true; bt.aUntil = now + 0.1; bt.aAgainAt = now + 0.25; }
        else if (!strcmp(what, "b")) { bt.b = true; bt.bUntil = now + 0.1; bt.bAgainAt = now + 0.25; }
        LOG("lab: %s %s tapped twice, 0.25 s apart", side == 'r' ? "right" : "left", what);
    }
    else if (!strcmp(cmd, "swing")) { g_swingFrom = NowSeconds(); g_swingUntil = g_swingFrom + (arg[0] ? atof(arg) : 150) / 1000.0; g_swingOffset = {0, 0, 0}; LOG("lab: the left hand swings"); }
    else if (!strcmp(cmd, "chop")) { g_chopS = arg[0] ? (float)atof(arg) / 1000 : 0.25f; g_chopFrom = NowSeconds(); LOG("lab: the right hand drawn up and struck down"); }
    else if (!strcmp(cmd, "melee")) { g_labMelee = atoi(arg) != 0; LOG("lab: guns held %s", g_labMelee ? "as melee weapons" : "as guns"); }
    else if (!strcmp(cmd, "meleetilt")) { g_cfg.meleeTilt = (float)atof(arg); LOG("lab: melee angle %.0f", (double)g_cfg.meleeTilt); }
    else if (!strcmp(cmd, "presskey"))
    {
        const char* keys = "urdl";
        const char* k = strchr(keys, arg[0]);
        if (k && arg[0]) { g_labPress = (int)(k - keys); g_labSlideTo = -1; g_labPressAt = NowSeconds(); LOG("lab: pressing key %c", arg[0]); }
    }
    else if (!strcmp(cmd, "slidekey"))
    {
        const char* keys = "urdl";
        const char *a = arg[0] ? strchr(keys, arg[0]) : NULL, *b = arg[0] && arg[1] ? strchr(keys, arg[1]) : NULL;
        if (a && b && a != b) { g_labPress = (int)(a - keys); g_labSlideTo = (int)(b - keys); g_labPressAt = NowSeconds(); LOG("lab: pressing key %c, sliding on to %c", arg[0], arg[1]); }
    }
    else if (!strcmp(cmd, "terminal")) TerminalLab(atoi(arg) != 0);

    else if (!strcmp(cmd, "sense")) { extern bool g_labSenseAnywhere; g_labSenseAnywhere = atoi(arg) != 0; LOG("lab: the terminal watch %s", g_labSenseAnywhere ? "everywhere" : "in missions"); }
    else if (!strcmp(cmd, "unhurt"))
    {
        static bool hooked;
        if (!hooked) hooked = !hf_hook_ApplyDamage(g_mod, UnhurtDetour, &g_applyDamage, 0);
        g_unhurt = atoi(arg) != 0;
        LOG("lab: no damage to the Helldiver: %s", !hooked ? "NOT hooked" : g_unhurt ? "on" : "off");
    }
    else if (!strcmp(cmd, "gotoent") || !strcmp(cmd, "entities"))
    {
        unsigned long long want = 0;
        float m = 1.2f;
        V3 me = {0, 0, 0}, p;
        if (g_avatar.unit) BodyNodeWorld(0, &me, NULL);
        bool list = cmd[0] == 'e', found = false;
        sscanf(arg, "%llx %f", &want, &m);
        float within = list && m > 1.2f ? m : 25;
        for (uint32_t i = 0; i < 4096 && !found; i++)
        {
            const auto& s = g_spawned[(g_spawnedN - 1 - i) & 4095];
            if (!s.entity || (!list && s.resource != want) || !EntityAt(s.entity, &p) || (list && Len(p - me) > within)) continue;
            LOG("lab: %016llx (entity %08x) at %.1f %.1f %.1f, %.1f m away", (unsigned long long)s.resource, s.entity, (double)p.x, (double)p.y, (double)p.z, (double)Len(p - me));
            if (list) continue;
            found = true;
            g_goto = p;
            g_gotoNear = m;
            g_gotoUntil = NowSeconds() + 25;
        }
    }
    else if (!strcmp(cmd, "later"))
    {
        int ms = 0, n = 0;
        sscanf(arg, "%d %n", &ms, &n);
        for (auto& l : g_later) if (l.at <= 0) { snprintf(l.line, sizeof l.line, "%s", arg + n); l.at = NowSeconds() + ms / 1000.0; break; }
    }
    else if (!strcmp(cmd, "up")) { sscanf(arg, "%f %f", &g_cfg.mountedUp, &g_cfg.mechUp); LOG("lab: the eye %.2f over the gunner, %.2f over the pilot", (double)g_cfg.mountedUp, (double)g_cfg.mechUp); }
    else if (!strcmp(cmd, "goto"))
    {
        float x = g_beacon.x, y = g_beacon.y, m = 1.0f;
        int n = sscanf(arg, "%f %f %f", &x, &y, &m);
        if (n == 1) { m = x; x = g_beacon.x; }
        g_goto = {x, y, 0};
        g_gotoNear = m;
        V3 me = g_goto;
        if (g_avatar.unit) BodyNodeWorld(0, &me, NULL);
        g_gotoUntil = NowSeconds() + 20 + sqrtf((me.x - x) * (me.x - x) + (me.y - y) * (me.y - y)) / 2;
        LOG("lab: goes to %.1f %.1f", (double)x, (double)y);
    }
    else if (!strcmp(cmd, "drive"))
    {
        sscanf(arg, "%f %f", &g_driveTo.x, &g_driveTo.y);
        g_driveUntil = NowSeconds() + 180;
        LOG("lab: drives to %.0f %.0f", (double)g_driveTo.x, (double)g_driveTo.y);
    }
    else if (!strcmp(cmd, "tp") || !strcmp(cmd, "tpr"))
    {
        float x = 0, y = 0, up = 25;
        V3 me = {0, 0, 0};
        sscanf(arg, "%f %f %f", &x, &y, &up);
        if (g_avatar.unit) BodyNodeWorld(0, &me, NULL);
        if (cmd[2]) { x += me.x; y += me.y; }
        LOG("lab: jump to %.1f %.1f, %.0f m up: %s", (double)x, (double)y, (double)up, Jump({x, y, me.z + up}) ? "done" : "NOT FOUND");
    }
    else if (!strcmp(cmd, "loaded"))
    {
        uintptr_t world = 0, table = 0;
        uint64_t r = 0;
        HfFn_CanGetResource have = hf_fn_CanGetResource(g_mod);
        g_hf->read(g_hf->module_base("game.dll", NULL) + 0x346BF98, &world, 8);
        g_hf->read(world + 0xF127A0, &table, 8);
        for (uint32_t k = 0; k < 150 && table && have; k++)
            if (!g_hf->read(table + k * 16, &r, 8) && r && (have(0xE0A48D0BE9A7453Full, r) & 1)) LOG("lab: loaded: %016llx", (unsigned long long)r);
    }
    else if (!strcmp(cmd, "mapstate"))
    {
        /* the objectives (ObjectiveManager: +0x24 count, +0x50 descriptors, +0x60 instances of 0x1078, +0x68 records of 0x64) */
        uintptr_t om = (uintptr_t)hf_global_ObjectiveManager(g_mod), list = 0, inst = 0, net = 0;
        uint32_t n = 0;
        if (om) { g_hf->read(om + 0x24, &n, 4); g_hf->read(om + 0x50, &list, 8); g_hf->read(om + 0x60, &inst, 8); g_hf->read(om + 0x68, &net, 8); }
        for (uint32_t i = 0; i < n && i < 32; i++)
        {
            uintptr_t d = 0;
            uint64_t res = 0;
            uint32_t e = 0, st[12] = {};
            uint8_t rec[0x64] = {};
            V3 p = {0, 0, 0};
            g_hf->read(list + i * 8ull, &d, 8);
            if (d) { g_hf->read(d, &res, 8); g_hf->read(d + 8, &e, 4); }
            EntityAt(e, &p);
            g_hf->read(inst + i * 0x1078ull + 0x1018, st, sizeof st);
            g_hf->read(net + i * 0x64ull, rec, sizeof rec);
            char hex[0x64 * 2 + 1];
            for (int k = 0; k < 0x64; k++) snprintf(hex + k * 2, 3, "%02x", rec[k]);
            LOG("lab: objective %u: %016llx entity %08x at %.0f %.0f; +1018.. %x %x %x %x %x %x %x %x %x %x %x %x; record %s", i, (unsigned long long)res, e,
                (double)p.x, (double)p.y, st[0], st[1], st[2], st[3], st[4], st[5], st[6], st[7], st[8], st[9], st[10], st[11], hex);
        }
        /* the outposts (GuardForces: +0xC count, +0x48 records of 0x2B8: +0x2A8 size, +0x2AB active) */
        uintptr_t gf = (uintptr_t)hf_global_GuardForces(g_mod), recs = 0;
        uint32_t m = 0;
        if (gf) { g_hf->read(gf + 0xC, &m, 4); g_hf->read(gf + 0x48, &recs, 8); }
        for (uint32_t i = 0; i < m && i < 64; i++)
        {
            static uint8_t r[0x2B8];
            if (g_hf->read(recs + i * 0x2B8ull, r, sizeof r)) break;
            char where[400] = "";
            for (int o = 0; o + 12 <= 0x2A8 && strlen(where) < 340; o += 4)
            {
                float v[3];
                memcpy(v, r + o, 12);
                if (fabsf(v[0]) > 5 && fabsf(v[0]) < 1100 && fabsf(v[1]) > 5 && fabsf(v[1]) < 1100 && fabsf(v[2]) < 200 && v[0] == v[0] && v[1] == v[1])
                    snprintf(where + strlen(where), sizeof where - strlen(where), " +%x(%.0f %.0f %.0f)", o, (double)v[0], (double)v[1], (double)v[2]);
            }
            LOG("lab: outpost %u: size %u, active %u, bytes %02x %02x %02x %02x; places:%s", i, r[0x2A8], r[0x2AB], r[0x2A8], r[0x2A9], r[0x2AA], r[0x2AB], where);
        }
    }
    else if (!strcmp(cmd, "stations"))
    {
        uintptr_t game = g_hf->module_base("game.dll", NULL), manager = 0, list = 0, instances = 0, world = 0, table = 0;
        uint32_t n = 0;
        V3 me = {0, 0, 0};
        if (g_avatar.unit) BodyNodeWorld(0, &me, NULL);
        g_hf->read(game + 0x3326700, &manager, 8);
        g_hf->read(manager + 0x20, &n, 4);
        g_hf->read(manager + 0x48, &list, 8);
        g_hf->read(manager + 0x58, &instances, 8);
        g_hf->read(game + 0x346BF98, &world, 8);
        g_hf->read(world + 0xF127A0, &table, 8);
        for (uint32_t i = 0; i < n && i < 256; i++)
        {
            uintptr_t d = 0;
            uint64_t resource = 0;
            uint32_t entity = 0, who = 0, now = 0;
            V3 p = {0, 0, 0};
            char types[80] = "";
            g_hf->read(list + i * 8, &d, 8);
            g_hf->read(d, &resource, 8);
            g_hf->read(d + 8, &entity, 4);
            g_hf->read(instances + (uintptr_t)i * 0x1470 + 0x1458, &who, 4);
            g_hf->read(instances + (uintptr_t)i * 0x1470 + 0x404, &now, 4);
            EntityAt(entity, &p);
            for (uint32_t k = 0; k < 150 && table; k++)
            {
                uint64_t r = 0;
                uint32_t at = 0, type = 0;
                g_hf->read(table + k * 16, &r, 8);
                if (r != resource) continue;
                g_hf->read(table + k * 16 + 8, &at, 4);
                for (uint32_t t = 0; t < 16 && !g_hf->read(table + 0x960 + at * 0x28B8ull + t * 0x278, &type, 4) && type; t++) snprintf(types + strlen(types), sizeof types - strlen(types), " %u", type);
                break;
            }
            LOG("lab: station %016llx (entity %08x) at %.1f %.1f %.1f, %.0f m away; taken by %08x; at %u of%s", (unsigned long long)resource, entity, (double)p.x, (double)p.y, (double)p.z,
                (double)Len(p - me), who, now, types);
        }
    }
    else if (!strcmp(cmd, "trace"))
    {
        uintptr_t world = (uintptr_t)g_eng.mainWorld(), particles = 0, table = 0, create = 0;
        if (!g_createParticles && world && !g_hf->read(world + 0x230888, &particles, 8) && particles && !g_hf->read(particles, &table, 8) && !g_hf->read(table + 8, &create, 8))
            LOG("lab: particles created by %llx: hooked %d, queued: %d %d", (unsigned long long)(create - g_hf->module_base("helldivers2.exe", NULL)),
                g_hf->hook_ex(g_mod, create, (void*)TraceParticles, (void**)&g_createParticles, 0),
                g_hf->hook_ex(g_mod, g_hf->module_base("helldivers2.exe", NULL) + 0x337D60, (void*)TraceQueue0, (void**)&g_queueParticles[0], -1),
                g_hf->hook_ex(g_mod, g_hf->module_base("helldivers2.exe", NULL) + 0x337FC0, (void*)TraceQueue1, (void**)&g_queueParticles[1], 0));
         g_traceUntil = NowSeconds() + atof(arg); LOG("lab: trace for %s s; the held gun's unit %08x", arg, WeaponsUnitOf(g_heldEntity)); }
    else if (!strcmp(cmd, "push"))
    {
        float v[3] = {0, 0, 0};
        sscanf(arg, "%f %f %f", &v[0], &v[1], &v[2]);
        LOG("lab: push: %d", g_hf->add_velocity(g_mod, v));
    }
    else if (!strcmp(cmd, "boom"))
    {
        /* boom <type> <m ahead> <m right> <m up>: an explosion out there */
        unsigned type = 0;
        float a = 60, r = 0, u = 2;
        sscanf(arg, "%u %f %f %f", &type, &a, &r, &u);
        V3 me;
        M3 rot;
        if (!g_avatar.unit || !BodyNodeWorld(0, &me, &rot)) return;
        V3 p = me + rot.r[1] * a + rot.r[0] * r;
        float at[3] = {p.x, p.y, p.z + u};
        int got = g_hf->spawn_explosion ? g_hf->spawn_explosion(g_mod, type, at) : -1;
        LOG("lab: explosion %u at %.1f %.1f %.1f: %d", type, (double)at[0], (double)at[1], (double)at[2], got);
    }
    else if (!strcmp(cmd, "spawn"))
    {
        unsigned long long res = 0;
        float ahead = 3, up = 0;
        sscanf(arg, "%llx %f %f", &res, &ahead, &up);
        V3 me;
        M3 rot;
        HfFn_RequestEntitySpawn request = hf_fn_RequestEntitySpawn(g_mod);
        static uint8_t context[0x8A0];
        HfFn_CanGetResource have = hf_fn_CanGetResource(g_mod);
        if (!have || !(have(0xE0A48D0BE9A7453Full, res) & 1)) LOG("lab: spawn %016llx: no unit of that name is loaded", res);
        struct { uint32_t one, net; float pose[16]; void* context; uint64_t rest; } s = {1, 0x7FFF, {}, context, 0};
        static_assert(sizeof s == 0x58, "");
        if (request && res && g_avatar.unit && BodyNodeWorld(0, &me, &rot))
        {
            V3 at = me + rot.r[1] * ahead + V3{0, 0, up}, r = rot.r[0] * -1.0f, f = rot.r[1] * -1.0f;
            const float pose[16] = {r.x, r.y, r.z, 0, f.x, f.y, f.z, 0, 0, 0, 1, 0, at.x, at.y, at.z, 1};
            memcpy(s.pose, pose, sizeof pose);
            uint32_t made = 0;
            request(&made, res, &s);
            LOG("lab: spawn %016llx %.1f m ahead: entity %08x", res, (double)ahead, made);
        }
    }
    else if (!strcmp(cmd, "pad"))
    {
        float lx = 0, ly = 0, lt = 0, rt = 0;
        int buttons = 0, ms = 500;
        sscanf(arg, "%f %f %f %f %x %d", &lx, &ly, &lt, &rt, &buttons, &ms);
        g_rawPad = PadState();
        g_rawPad.lx = (int16_t)(lx * 32767); g_rawPad.ly = (int16_t)(ly * 32767);
        g_rawPad.lt = (uint8_t)(lt * 255); g_rawPad.rt = (uint8_t)(rt * 255);
        g_rawPad.buttons = (WORD)buttons;
        g_rawPadUntil = NowSeconds() + ms / 1000.0;
    }
    else if (!strcmp(cmd, "car") || !strcmp(cmd, "tocar"))
    {
        Ride v;
        V3 me = {0, 0, 0}, head = {0, 0, 0};
        if (g_avatar.unit) BodyNodeWorld(0, &me, NULL);
        if (g_avatar.unit && g_avatar.head >= 0) BodyNodeWorld(g_avatar.head, &head, NULL);
        if (!WeaponsVehicleAt(me, 150, &v)) LOG("lab: car: none");
        else
        {
            V3 d = me - v.at, h = head - v.at;
            LOG("lab: car: at %.2f %.2f %.2f, heading %.0f deg; you at %.2f %.2f %.2f in it, your head at %.2f %.2f %.2f; %s%s", (double)v.at.x, (double)v.at.y, (double)v.at.z,
                (double)(atan2f(v.rot.r[1].y, v.rot.r[1].x) / kDeg), (double)Dot(d, v.rot.r[0]), (double)Dot(d, v.rot.r[1]), (double)Dot(d, v.rot.r[2]),
                (double)Dot(h, v.rot.r[0]), (double)Dot(h, v.rot.r[1]), (double)Dot(h, v.rot.r[2]), g_ride.what == RIDE_CAR ? "in the car" : g_ride.what ? "at a gun or in a mech" : "on foot",
                g_ride.driver ? ", at the wheel" : "");
            if (cmd[0] == 't')
            {
                float x = -1.75f, y = 0.4f, m = 0.35f;
                sscanf(arg, "%f %f %f", &x, &y, &m);
                g_goto = v.at + v.rot.r[0] * x + v.rot.r[1] * y;
                g_gotoNear = m;
                g_gotoUntil = NowSeconds() + 20;
            }
        }
    }
    else if (!strcmp(cmd, "vitals"))
    {
        int h = -1, m = -1;
        float left = -1;
        bool hk = VitalsHealth(g_avatar.entity, &h, &m), tk = VitalsMissionLeft(&left);
        LOG("lab: vitals: health %s %d / %d (entity %08x); mission time %s %.0f s", hk ? "read" : "not read", h, m, g_avatar.entity, tk ? "read" : "not read", (double)left);
    }
    else if (!strcmp(cmd, "marktest"))
    {
        char p[MAX_PATH];
        snprintf(p, sizeof p, "%ls/marktest.csv", g_labDir);
        XrMarkTest(atoi(arg) > 0 ? atoi(arg) : 200, p);
    }
    else if (!strcmp(cmd, "fakehz")) XrFakeSetRate(atoi(arg));
    else if (!strcmp(cmd, "headset")) XrFakeHeadset(atoi(arg) != 0);
    else if (!strcmp(cmd, "fakeroll")) XrFakeRoll((float)atof(arg));
    else if (!strcmp(cmd, "fakehead")) { float d = 0, hz = 0.5f; sscanf(arg, "%f %f", &d, &hz); XrFakeHead(d, hz); }
    else if (!strcmp(cmd, "window"))
    {
        int w = 0, h = 0;
        sscanf(arg, "%d %d", &w, &h);
        if (w > 200 && h > 200) LabWindowSize(w, h);
    }
    else if (!strcmp(cmd, "maxfps")) { g_cfg.maxFps = (float)atof(arg); LOG("lab: frame rate cap %.0f (unlocked)", (double)g_cfg.maxFps); }
    else if (!strcmp(cmd, "lock")) { g_cfg.frameLock = atoi(arg) ? 1 : 0; LOG("lab: frame lock %d", g_cfg.frameLock); }
    else if (!strcmp(cmd, "upscalers")) LabUpscalers();
    else if (!strcmp(cmd, "injure"))
    {
        /* injure <limb 0 head .. 5> <damage>: a hit on the local Helldiver (a death: the flat screen until it lands) */
        int limb = 0, damage = 0;
        sscanf(arg, "%d %d", &limb, &damage);
        int r = g_hf->size >= offsetof(HfApi, injure) + sizeof g_hf->injure && g_hf->injure ? g_hf->injure(g_mod, (uint32_t)limb, damage) : -1;
        LOG("lab: injure limb %d by %d: %d", limb, damage, r);
    }
    else LOG("lab: unknown command");
}

/* goto: the left stick toward the place, as the play space faces */
/* drive: at the wheel, to the place: gas and steering, back and round when something is in the way */
static bool Drive(InputState* in)
{
    double now = NowSeconds();
    if (now > g_driveUntil || g_ride.what != RIDE_CAR || !g_ride.driver) return false;
    static V3 from;
    static double at, backUntil;
    static float side = 1;
    V3 d = {g_driveTo.x - g_ride.at.x, g_driveTo.y - g_ride.at.y, 0}, f = g_ride.rot.r[1], r = g_ride.rot.r[0];
    float off = atan2f(Dot(d, r), Dot(d, f)); /* right of the car's front */
    HandState& L = in->hand[0];
    HandState& R = in->hand[1];
    if (Len(d) < 12) { L.trigger = 1; if (Len(g_ride.at - from) < 0.1f && now - at > 0.5) { g_driveUntil = 0; LOG("lab: drive: there, %.0f m from it", (double)Len(d)); } if (now - at > 1) { from = g_ride.at; at = now; } return true; }
    if (now - at > 2)
    {
        if (now - at < 4 && Len(g_ride.at - from) < 1.5f && now > backUntil) { backUntil = now + 2.2; side = -side; }
        from = g_ride.at;
        at = now;
    }
    if (now < backUntil) { L.trigger = 1; L.stick = {side, 0}; return true; }
    if (now < backUntil + 1.2) off = -side * 0.5f;
    L.stick = {Clampf(off / 0.6f, -1, 1), 0};
    R.trigger = fabsf(off) > 0.7f ? 0.45f : 0.75f;
    return true;
}

static void Goto(HandState& L)
{
    if (NowSeconds() > g_gotoUntil) return;
    V3 p;
    if (!g_avatar.unit || !BodyNodeWorld(0, &p, NULL)) return;
    V3 d = {g_goto.x - p.x, g_goto.y - p.y, 0}, a = GameAhead();
    a = Norm({a.x, a.y, 0}, {1, 0, 0});
    if (Len(d) < g_gotoNear) { g_gotoUntil = 0; LOG("lab: there (%.1f m from it)", (double)Len(d)); return; }
    d = Norm(d);
    /* something in the way: aside for a moment, left and right in turn, for longer each time; over it where the game climbs */
    static V3 from;
    static double at, asideUntil;
    static float side = 1;
    static int times;
    double now = NowSeconds();
    if (now - at > 1.2)
    {
        if (now - at < 2 && Len(p - from) < 0.35f) { side = -side; times++; asideUntil = now + 0.8 + 0.5 * (times % 6); InputTap(g_cfg.keyClimb, 400); }
        else if (now > asideUntil + 3) times = 0;
        from = p;
        at = now;
    }
    if (now < asideUntil) d = Norm(V3{-d.y, d.x, 0} * side + d * 0.2f);
    L.stick = {d.x * a.y - d.y * a.x, d.x * a.x + d.y * a.y};
}

/* The made-up controllers' buttons (commands btn / hand / presskey); a value lasts until its time, then goes back. */
static float Timed(float v, double until) { return NowSeconds() < until ? v : 0.0f; }

/* presskey: the right hand put where the pointer's tip (7 cm out along its ray, as game.cpp has it) is over the key:
 * 4 cm above it for 0.8 s, 1.5 cm into it until 1.6 s, then back up. slidekey: pushed in by 1.2 s, then 0.5 cm over the
 * pad (under the keys' faces) it slides to the second key in 0.4 s and stays until 2.2 s. */
static void PressMotion(HandState& R, Q rq)
{
    if (g_labPress < 0) return;
    double t = NowSeconds() - g_labPressAt;
    V3 centre, normal, to, toNormal;
    bool ok = StratKeyFrame(g_labPress, &centre, &normal);
    bool slide = ok && g_labSlideTo >= 0 && StratKeyFrame(g_labSlideTo, &to, &toNormal);
    if (!ok || t > 3.0)
    {
        LOG("lab: key press %s", ok ? "done" : "stopped (no keys up)");
        g_labPress = g_labSlideTo = -1;
        return;
    }
    if (slide && t > 1.2) centre = Lerp(centre, to, Clampf((float)((t - 1.2) / 0.4), 0, 1));
    float height = t < 0.8 ? 0.04f : t < 1.2 ? -0.015f : slide && t < 2.2 ? 0.005f : t < 1.6 ? -0.015f : 0.05f;
    V3 hand = centre + normal * height - QRot(rq, {0, 0, -1}) * 0.07f;
    R.grip = {{rq.x, rq.y, rq.z, rq.w}, {hand.x, hand.y, hand.z}};
    R.aim = R.grip;
}

/* The made-up input: the head at the local origin looking ahead, hands per the pose. */
bool LabInput(InputState* out)
{
    *out = InputState();
    out->valid = true;
    Q look = QAxisAngle({1, 0, 0}, -g_labLook * kDeg); /* about +X: negative pitches the view down */
    out->head.orientation = {look.x, look.y, look.z, look.w};
    out->head.position = {g_labHeadAt.x, g_labHeadAt.y, g_labHeadAt.z};
    out->eyesValid = true;
    for (int e = 0; e < 2; e++)
    {
        out->eye[e] = out->head;
        out->eye[e].position.x = g_labHeadAt.x + (e ? 0.032f : -0.032f);
        /* (a Quest 3's: 54 degrees outwards, 40 inwards, 44 up, 55 down - or, "fakefov 0", a symmetric one, as up to 0.38) */
        out->eyeFov[e] = g_labEven ? XrFovf{-0.85f, 0.85f, 0.8f, -0.8f} : XrFovf{(e ? -40 : -54) * kDeg, (e ? 54 : 40) * kDeg, 44 * kDeg, -55 * kDeg};
    }
    V3 right = {0.22f, -0.28f, -0.42f}, left = {-0.18f, -0.30f, -0.40f};
    Q rq = QAxisAngle({1, 0, 0}, 0.0f), lq = rq;
    double t = NowSeconds();
    switch (g_labPose)
    {
    case 1: right = {0.25f, 0.25f, -0.30f}; rq = QAxisAngle({1, 0, 0}, 1.0f); break;                 /* raised high, pointing up */
    case 2: right = {0.55f, -0.15f, -0.15f}; left = {-0.55f, -0.15f, -0.15f}; break;                 /* both wide to the sides */
    case 3: right = {0.20f + 0.15f * (float)cos(t * 2), -0.20f + 0.15f * (float)sin(t * 2), -0.40f}; break; /* circling */
    case 4:
        /* checking the wrist pad: the left forearm across the chest, the back of the hand up (grip +X up, the fist's -Z
         * to the right); the right fingertip just above the pad */
        left = {0.02f, -0.30f, -0.34f};
        lq = QMul(QAxisAngle({0, 1, 0}, -90 * kDeg), QAxisAngle({0, 0, 1}, 90 * kDeg));
        right = {0.10f, -0.20f, -0.36f};
        rq = QAxisAngle({1, 0, 0}, -60 * kDeg);
        break;
    }
    for (int h = 0; h < 2; h++)
    {
        HandState& hs = out->hand[h];
        hs.valid = true;
        V3 p = h ? right : left;
        Q q = h ? rq : lq;
        if (g_labHand[h].set) { p = g_labHand[h].p; q = g_labHand[h].q; }
        if (h == 1 && g_chopFrom > 0)
        {
            struct At { V3 p; float pitch; };
            const At rest = {p, 0}, up = {{0.26f, 0.15f, -0.12f}, 50}, down = {{0.18f, -0.38f, -0.50f}, -70};
            float s = (float)(t - g_chopFrom);
            const At &a = s < 0.5f ? rest : s < 0.5f + g_chopS ? up : down, &b = s < 0.5f ? up : s < 0.5f + g_chopS ? down : rest;
            float k = Clampf(s < 0.5f ? s / 0.5f : s < 0.5f + g_chopS ? (s - 0.5f) / g_chopS : (s - 0.5f - g_chopS) / 0.6f, 0, 1);
            p = Lerp(a.p, b.p, k);
            q = QAxisAngle({1, 0, 0}, (a.pitch + (b.pitch - a.pitch) * k) * kDeg);
            if (s > 1.1f + g_chopS) g_chopFrom = 0;
        }
        if (h == 1 && g_gunAmp > 0) q = QMul(QAxisAngle({0, 1, 0}, g_gunAmp * kDeg * (float)sin(2 * 3.14159265 * g_gunHz * NowSeconds())), q);
        hs.grip = {{q.x, q.y, q.z, q.w}, {p.x, p.y, p.z}};
        hs.aim = hs.grip;
        const LabButtons& bt = g_labBtn[h];
        hs.trigger = Again(bt.pullAgainAt) ? 1 : Timed(bt.trigger, bt.triggerUntil);
        hs.squeeze = Timed(bt.grip, bt.gripUntil);
        hs.button1 = (bt.a && NowSeconds() < bt.aUntil) || Again(bt.aAgainAt);
        hs.button2 = (bt.b && NowSeconds() < bt.bUntil) || Again(bt.bAgainAt);
        hs.stickClick = bt.click && NowSeconds() < bt.clickUntil;
        hs.menu = bt.menu && NowSeconds() < bt.menuUntil;
        hs.stick = {Timed(bt.sx, bt.stickUntil), Timed(bt.sy, bt.stickUntil)};
        if (h == 1) PressMotion(hs, q);
        else Goto(hs);
        if (h == 0 && (g_swingFrom > 0 || Len(g_swingOffset) > 0))
        {
            /* the hand stays where the swing ended (until the next swing or hand command) */
            double tt = NowSeconds();
            if (g_swingFrom > 0 && tt < g_swingUntil) g_swingOffset = V3{0.25f, 0.45f, -0.75f} * (float)((tt - g_swingFrom) * 4.0 / 0.9);
            else if (g_swingFrom > 0) { g_labBtn[0].triggerUntil = g_labBtn[0].gripUntil = g_labBtn[0].aUntil = 0; g_swingFrom = 0; LOG("lab: the swing let go"); }
            p = p + g_swingOffset;
            hs.grip.position = {p.x, p.y, p.z};
            hs.aim = hs.grip;
        }
        /* the velocity from the made-up motion */
        static V3 last[2];
        static double lastAt[2];
        V3 now = ToV(hs.grip.position);
        double dt = NowSeconds() - lastAt[h];
        if (lastAt[h] > 0 && dt > 0.001 && dt < 0.2) hs.gripVelocity = (now - last[h]) * (float)(1.0 / dt);
        last[h] = now;
        lastAt[h] = NowSeconds();
    }
    Drive(out);
    return true;
}
