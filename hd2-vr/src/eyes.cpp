/* Both eyes drawn by the game (stereo = 1).
 *
 * The engine (a Stingray fork) draws a world through a camera into a viewport with one call (helldivers2.exe+0x318150,
 * from game.dll): it posts the renderer a message with the camera's id, and the render thread draws from its own copy
 * of that camera, synced by the world's update. So a second camera is the way to a second point of view: a second
 * instance of the VR camera's unit, at the right eye (game.cpp places both before the world's update). The VR camera's
 * view is drawn twice a frame: through the right eye's camera first, then through the VR camera, at the left eye.
 *
 * Both draws go through the same render targets: the scene, DLSS into one HDR texture, then - once a frame, after all
 * the views - one composite draw (the game's tonemap, colour grading and HUD) from that texture into the back buffer.
 * So the right eye's HDR is copied off DLSS's output as the left eye's DLSS run starts, and right after the game's
 * composite draw the same draw is issued again into the right eye's own picture, with the right eye's HDR put in DLSS's
 * output for it (the left eye's put back after). xr.cpp takes the back buffer as the left eye and that picture as the
 * right.
 *
 * The same second view serves the menus: there the VR camera stays where the game has it, its picture - the war table, the
 * loadout, with all of the game's own screen - goes to a flat screen, and the second camera, at your head, draws the ship
 * around it; its composite is made without the HUD's layer (hud.cpp).
 *
 * Each eye has its own DLSS: a second feature made beside the game's, run for the right eye. The engine's motion vectors
 * follow each camera's own last frame (lab: zero for both, the eyes 3 m apart and still), so one shared history would
 * blend each eye with the other's last picture. */
#include "common.h"

static uintptr_t Exe() { static uintptr_t b; if (!b) b = (uintptr_t)GetModuleHandleW(L"helldivers2.exe"); return b; }

/* ---- the game thread: the right eye's camera, the two draws ---- */

struct Right
{
    uint32_t unit;     /* a second instance of the VR camera's unit, in `world` */
    uintptr_t camera;  /* its camera object */
    void* world;
    uint32_t frames;   /* frames since it was made */
    double retryAt;    /* (a failed spawn: not again before) */
};
static Right g_right;      /* in the game's main world (the ship, a mission) */
static Right g_far;        /* in a scene's own world (0.35.1: the jump between planets draws a space world of its own) - so the
                            * main world's stays made for play */
static Right* g_drawWith;  /* this frame's, as EyesFrame chose it */
static bool g_both;                /* this frame's VR view: both eyes (decided anew each frame) */
static ID3D12Resource* g_cloudsShared; /* (below: the clouds) a texture of theirs that other passes write too; only compared */
static volatile LONG g_bothSeen;   /* the last VR view sent to the renderer was drawn for both eyes */
static volatile LONG g_turnSeen;   /* ... for one eye, by turns */
static volatile LONG g_turnApart;  /* ... each eye's view reaching its own way (trimmed) */
static bool g_labOwnClouds;        /* (lab: the clouds by turns each eye's own with whole views too, as up to 0.40) */
void EyesLabClouds(bool own) { g_labOwnClouds = own; LOG("lab: the clouds by turns: %s", own ? "each eye's own (0.40)" : "the game's, with whole views"); }
static EyeCam g_turn;              /* the view about to be drawn */
static volatile LONG g_statDraws;  /* frames drawn for both eyes */
static volatile LONG g_waiting;    /* ... since the headset last got a right eye */
static double g_offUntil;          /* no right eye came (no DLSS): one picture until then */
static volatile LONG g_fails;      /* ... how many times since the last right eye */

/* The right eye's camera, made in the world when wanted; used from 10 frames on (the renderer learns of a camera from
 * the game thread's messages: drawn through in the frame it was made, the game crashed). */
static bool RightCamera(Right& r, void* world)
{
    void* unit = r.unit && r.world == world ? g_eng.unitFromHandle(r.unit) : NULL;
    if (unit)
    {
        if (!r.camera && (r.camera = GameFindCameraObject(unit)) != 0)
            LOG("eyes: the right eye's camera object %llx%s", (unsigned long long)r.camera, &r == &g_far ? " (in a scene's own world)" : "");
        return r.camera && ++r.frames > 10;
    }
    double now = NowSeconds();
    if (r.world == world && now < r.retryAt) return false;
    r = {};
    r.world = world;
    r.retryAt = now + 2.0;
    uint32_t vr = GameCameraUnit();
    HfFn_UnitResourceName name = hf_fn_UnitResourceName(g_mod);
    if (!name) name = (HfFn_UnitResourceName)(Exe() + 0x1FC120); /* (not resolved by its name: its known place) */
    HfFn_WorldSpawnUnit spawn = hf_fn_WorldSpawnUnit(g_mod);
    if (!vr || !spawn) return false;
    uint64_t resource = name(vr), none = 0;
    /* (the title's and the films' worlds: only a copy of the camera unit the ship and the missions have - known to be made
     * without harm in the launch's world - not of whatever other camera leads the view there) */
    uint32_t state = GameState();
    if (resource != 0x465f4895f3dc98d1ull && state != HF_STATE_SHIP && state != HF_STATE_MISSION)
    {
        static int logs;
        if (logs++ < 6) LOG("eyes: no second camera in game state %u: its camera unit is of resource %016llx, not the VR camera's", state, (unsigned long long)resource);
        return false;
    }
    static const float identity[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    void* made = spawn(world, &resource, &none, identity, 0, 0, 1, 0);
    if (made) g_hf->read((uintptr_t)made + 8, &r.unit, 4);
    LOG("eyes: the right eye's camera: unit %08x made from the VR camera's resource %016llx%s", r.unit, (unsigned long long)resource,
        &r == &g_far ? ", in a scene's own world" : "");
    return false;
}

static bool g_drewBoth, g_sceneWant;
static struct { double off, was; uint32_t n; float most; } g_sceneOff; /* a scene: how far the eye was from the game's camera as drawn; as it was up to 0.41, a frame behind */
void EyesIdle()
{
    /* (a frame whose VR view was not drawn at all - the launch's film - is not drawn for both eyes either) */
    if (!g_drewBoth) InterlockedExchange(&g_bothSeen, 0);
    if (g_turn.eye < 0) InterlockedExchange(&g_turnSeen, 0);
    g_both = g_drewBoth = false;
    if (!g_sceneWant && g_sceneOff.n > 5)
        LOG("scene: the eye was %.2f m off the game's camera on average (at most %.2f) in %u frames; a frame behind it would have been %.2f", g_sceneOff.off / g_sceneOff.n, (double)g_sceneOff.most, g_sceneOff.n, g_sceneOff.was / g_sceneOff.n);
    if (!g_sceneWant) g_sceneOff = {};
}

static uint32_t g_presents;
static volatile LONG g_ranAt;      /* the present DLSS last ran for */

void EyesPrepare(void* world) { if (world) RightCamera(g_right, world); }

bool EyesFrame(void* world, bool want, bool play, uint32_t* unit, uintptr_t* camera)
{
    /* 90 frames drawn twice without one right eye: what it is made from is not there. One picture then, tried again soon.
     * DLSS not running at all is the game's display settings gone wrong (a change in its options can leave a window
     * smaller than it draws its world, which DLSS refuses): they are set again. */
    double now = NowSeconds();
    if (g_waiting > 90)
    {
        bool dlss = (LONG)g_presents - g_ranAt < 60;
        InterlockedExchange(&g_waiting, 0);
        LONG fails = InterlockedIncrement(&g_fails);
        g_offUntil = now + (fails < 4 ? 3 : 20);
        if (fails < 12)
            LOG("eyes: 90 frames drawn for both eyes and no right eye came (%s %s): one picture for both (mono) for %d s", StereoUpscaler(), dlss ? "runs" : "does NOT run", fails < 4 ? 3 : 20);
        if (!dlss && play) GraphicsRepair();
    }
    Right& r = world == (void*)g_eng.mainWorld() ? g_right : g_far;
    g_both = want && world && now >= g_offUntil && RightCamera(r, world);
    g_drawWith = g_both ? &r : NULL;
    *unit = g_both ? r.unit : 0;
    *camera = g_both ? r.camera : 0;
    return g_both;
}

/* ---- which frame the renderer is at ----
 *
 * The game thread sends the renderer a frame's views (the right eye's, then the left's; or the one), the renderer runs
 * DLSS for them in that order and presents the frame. The runs say which frame a present shows, and so which head pose its
 * picture was drawn with. The clock does not: the renderer is mostly done before the game thread's next step ends, and now
 * and then not. (Up to 0.25 the pose was chosen by comparing the picture's sideways shift with the head's turns. A headset
 * session had it wrong 14 times, for 1 to 45 s each: the whole view swam with the head.) */
struct Posted { uint32_t serial; bool both; int eye; EyeCam cam; }; /* the pose's push (xr.cpp); eye: the one it is drawn for, by turns */
void EyesTurn(const EyeCam& cam) { g_turn = cam; }
static Posted g_posted[64];
static volatile LONG g_postedN;                /* frames sent so far */
static SRWLOCK g_frameLock = SRWLOCK_INIT;
static LONG g_frame = -1;                      /* the frame last run */
static int g_runs;                             /* its runs since the last present */

static void Post(bool both)
{
    LONG n = g_postedN;
    uint32_t serial = XrNextPushSerial() - 1;
    if (n && g_posted[(n - 1) & 63].serial == serial) return;
    g_posted[n & 63] = {serial, both, both ? -1 : g_turn.eye, g_turn};
    InterlockedIncrement(&g_postedN);
}
/* a run of the game's DLSS: the frame's first or second; 0 not one of the VR view's */
static int NextRun(bool* both)
{
    int k = 0;
    AcquireSRWLockExclusive(&g_frameLock);
    LONG newest = g_postedN - 1;
    if (!g_runs)
    {
        static int behind;
        LONG next = g_frame + 1;
        behind = next < newest ? behind + 1 : 0;
        if (g_frame < 0 || newest - next > 2 || behind > 30) { next = newest; behind = 0; } /* (frames that never ran) */
        if (next <= newest) g_frame = next;
        else newest = -1;
    }
    if (newest >= 0 && g_runs < (g_posted[g_frame & 63].both ? 2 : 1)) { k = ++g_runs; *both = g_posted[g_frame & 63].both; }
    ReleaseSRWLockExclusive(&g_frameLock);
    if (k) InterlockedExchange(&g_ranAt, (LONG)g_presents);
    return k;
}
bool EyesShown(uint32_t* serial)
{
    AcquireSRWLockShared(&g_frameLock);
    bool ok = g_runs > 0;
    if (ok) *serial = g_posted[g_frame & 63].serial;
    ReleaseSRWLockShared(&g_frameLock);
    return ok;
}
/* after the frame's run k: the view the next one is of (rate.cpp) */
static int ViewAfter(int k, bool both)
{
    AcquireSRWLockShared(&g_frameLock);
    const Posted& now = g_posted[g_frame & 63];
    bool known = g_frame + 1 < g_postedN;
    const Posted& next = g_posted[(g_frame + 1) & 63];
    int v = both && k == 1 ? 0 : known ? (next.both ? 1 : next.eye >= 0 ? next.eye : 2) : both ? 1 : now.eye >= 0 ? now.cam.next : 2;
    ReleaseSRWLockShared(&g_frameLock);
    return v;
}
static void FramePresented()
{
    AcquireSRWLockExclusive(&g_frameLock);
    if (!g_runs && g_frame >= 0 && g_frame + 1 < g_postedN) g_frame++; /* (shown without a run) */
    g_runs = 0;
    ReleaseSRWLockExclusive(&g_frameLock);
}

typedef void* (*RenderWorldFn)(void*, void*, void*, void*, void*, void*, void*, void*);
static RenderWorldFn g_renderWorld;
static volatile LONG g_renderLogs = 1000;

/* a camera object's world matrix this moment (its unit's scene graph: camera +0x18 -> +0x28, node +0x20, 64 bytes a node) */
bool CameraWorldPose(uintptr_t camera, float m[16])
{
    uintptr_t sg = 0, mats = 0;
    int32_t node = -1;
    if (!camera || (camera & 7) || g_hf->read(camera + 0x18, &sg, 8) || !sg || g_hf->read(sg + 0x28, &mats, 8) || !mats || g_hf->read(camera + 0x20, &node, 4) ||
        node < 0 || node > 4096 || g_hf->read(mats + (uintptr_t)node * 64, m, 64)) return false;
    for (int i = 0; i < 16; i++) if (!(m[i] > -1e7f && m[i] < 1e7f)) return false;
    return fabsf(m[15] - 1) < 0.01f && fabsf(m[3]) < 0.01f && fabsf(m[7]) < 0.01f && fabsf(m[11]) < 0.01f;
}

/* ---- scenes (0.34.1): the main picture drawn through a camera of the game's own ----
 * A cutscene - the launch, the glide back to the ship, the extraction - draws the main world through its own scripted camera,
 * not the one the mod steers. Each render call in the main world through a camera that is neither the mod's nor the second
 * one is noted with that camera's pose (the main viewport's first); while the game thread wants it (EyesSceneWant: a scene
 * shown around you), the second camera is drawn with that call too, as with the VR camera's. The destroyer's jump between
 * planets draws a world of its own instead - space, the destroyer, the planet - from the main view's very call, the ship's
 * world not drawn at all meanwhile (the 0.35.1 lab): a scene too, its second camera made in that world (g_far). */
static void* g_mainViewport;            /* the viewport the VR camera's main view goes through */
static void* g_mainCaller;              /* ... and where in the engine that call comes from (the lab: one place; an idle camera at
                                         * the world's origin renders the main world too, from another, through another viewport) */
static bool g_mainCallerLearned;        /* ... seen with the VR camera's own call (else the known place, below) */

/* The main view's call site in this build of the game (the 0.34.1 labs: game.dll+0xAB7B00, the VR camera's and the scenes';
 * an idle camera's +0xAB78F4): known before the VR camera first draws, so that a scene drawn before it - the ship's flight in
 * as the game starts - is one too. Only if a call stands just before it. */
static void* KnownMainCaller()
{
    static void* known;
    static bool asked;
    if (asked) return known;
    asked = true;
    uintptr_t game = strcmp(g_hf->build_id(), "25480438") ? 0 : g_hf->module_base("game.dll", NULL);
    uint8_t b[8] = {};
    if (!game || g_hf->read(game + 0xAB7B00 - 8, b, 8)) { LOG("eyes: the main view's call site is learned from the VR camera's first view (another game build)"); return NULL; }
    /* E8 rel32; FF 15 [rip]; FF 90-97 [reg+disp32]; FF 50-57 [reg+disp8]; FF 10-17 [reg]; FF D0-D7 reg */
    bool call = b[3] == 0xE8 || (b[2] == 0xFF && (b[3] == 0x15 || (b[3] & 0xF8) == 0x90)) || (b[5] == 0xFF && (b[6] & 0xF8) == 0x50) ||
        (b[6] == 0xFF && ((b[7] & 0xF8) == 0x10 || (b[7] & 0xF8) == 0xD0));
    LOG("eyes: the main view's call site game.dll+0xab7b00: %s (the bytes before it %02x %02x %02x %02x %02x %02x %02x %02x)", call ? "a call before it: known from the start" :
        "NO call before it: learned from the VR camera's first view", b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7]);
    known = call ? (void*)(game + 0xAB7B00) : NULL;
    return known;
}

/* Each camera that draws the main world, once (with its place in the engine): what the title, the films and the menus draw
 * through, in every log. */
static void Census(void* camera, void* viewport, void* caller, bool own)
{
    static struct { void* camera; void* caller; } seen[48];
    static int n;
    for (int i = 0; i < n; i++)
        if (seen[i].camera == camera && seen[i].caller == caller) return;
    if (n >= 48) return;
    /* (four cameras a call site at most: the war table's mission cards make a new one each, from one place) */
    int same = 0;
    for (int i = 0; i < n; i++) same += seen[i].caller == caller;
    if (same >= 4) return;
    seen[n++] = {camera, caller};
    float m[16] = {};
    bool posed = CameraWorldPose((uintptr_t)camera, m);
    float optics[4] = {};
    g_hf->read((uintptr_t)camera + 0x28, optics, 16);
    static uintptr_t game;
    if (!game) game = g_hf->module_base("game.dll", NULL);
    uintptr_t at = (uintptr_t)caller;
    const char* kind = (uintptr_t)camera == GameCameraObject() ? " (the VR camera)" : (uintptr_t)camera == GameVrCameraObject() ? " (the VR camera unit's)" :
        (uintptr_t)camera == g_right.camera || (uintptr_t)camera == g_far.camera ? " (the second camera)" : "";
    LOG("eyes: the %s world drawn through camera %p%s from game.dll+0x%llx, viewport %p, game state %u: %s %.1f %.1f %.1f facing %.0f deg, near %.3f far %.0f fov %.1f",
        own ? "main" : "scene's own", camera, kind, game && at > game ? (unsigned long long)(at - game) : (unsigned long long)at, viewport, GameState(), posed ? "at" : "its pose NOT read",
        (double)m[12], (double)m[13], (double)m[14], (double)(atan2f(m[5], m[4]) / kDeg), (double)optics[0], (double)optics[1], (double)(optics[3] / kDeg));
}
static struct SceneSeen { uintptr_t camera; void* viewport; void* world; float pose[16]; double at, since; bool posed; } g_sceneMain, g_sceneAny;
static uintptr_t g_sceneFollow;         /* the camera the game thread follows: our second one is drawn with its calls */
uintptr_t EyesSceneCamera(float pose[16], bool* mainViewport, void** world)
{
    double now = NowSeconds();
    const SceneSeen& s = now - g_sceneMain.at < 0.2 ? g_sceneMain : g_sceneAny;
    if (now - s.at >= 0.2 || !s.camera || !s.posed) return 0;
    /* (a world of its own only once it has been drawn for half a second: our camera is made in it then) */
    if (s.world != g_eng.mainWorld() && now - s.since < 0.5) return 0;
    memcpy(pose, s.pose, 64);
    *mainViewport = &s == &g_sceneMain;
    *world = s.world;
    return s.camera;
}
static float g_sceneUsed[16];
void EyesSceneUsed(const float pose[16]) { memcpy(g_sceneUsed, pose, sizeof g_sceneUsed); }
void EyesSceneWant(bool want, uintptr_t camera) { g_sceneWant = want; g_sceneFollow = want ? camera : 0; }

/* render-world(world, camera object, viewport, clear colour (optional), shading environment, ...) */
static void* RenderWorldDetour(void* world, void* camera, void* viewport, void* a4, void* env, void* a6, void* a7, void* a8)
{
    bool mainWorld = world == g_eng.mainWorld();
    bool vr = mainWorld && (uintptr_t)camera == GameCameraObject();
    void* caller = __builtin_return_address(0);
    if (!g_mainCaller) g_mainCaller = KnownMainCaller();
    if (camera && (mainWorld || (g_mainCaller && caller == g_mainCaller))) Census(camera, viewport, caller, mainWorld);
    if (vr)
    {
        Render2Note('V', g_both, 0, NULL);
        g_mainViewport = viewport;
        if (!g_mainCallerLearned && g_mainCaller && caller != g_mainCaller) LOG("eyes: the VR camera's view comes from %p, not the known place %p", caller, g_mainCaller);
        g_mainCaller = caller;
        g_mainCallerLearned = true;
    }
    else if (camera && (uintptr_t)camera != g_right.camera && (uintptr_t)camera != g_far.camera && (uintptr_t)camera != GameVrCameraObject() &&
        g_mainCaller && (caller == g_mainCaller || (mainWorld && viewport == g_mainViewport)))
    {
        SceneSeen& s = mainWorld && viewport == g_mainViewport ? g_sceneMain : g_sceneAny;
        static uintptr_t told;
        if (s.camera != (uintptr_t)camera || s.world != world) s.since = NowSeconds();
        if (s.camera != (uintptr_t)camera && told != (uintptr_t)camera)
        {
            told = (uintptr_t)camera;
            LOG("scene: the game draws %s through its own camera %p (viewport %p; the VR camera's %p)", mainWorld ? "its main world" : "a world of its own", camera,
                viewport, g_mainViewport);
        }
        if (g_sceneWant && (uintptr_t)camera == g_sceneFollow && s.camera == (uintptr_t)camera && s.posed)
        {
            float m[16];
            if (CameraWorldPose((uintptr_t)camera, m))
            {
                float off = Len({m[12] - g_sceneUsed[12], m[13] - g_sceneUsed[13], m[14] - g_sceneUsed[14]}), was = Len({m[12] - s.pose[12], m[13] - s.pose[13], m[14] - s.pose[14]});
                if (was < 100) { g_sceneOff.off += off; g_sceneOff.was += was; g_sceneOff.most = fmaxf(g_sceneOff.most, off); g_sceneOff.n++; }
            }
        }
        else if (!g_sceneWant && g_sceneOff.n)
        {
            if (g_sceneOff.n > 5) LOG("scene: the eye was %.2f m off the game's camera on average (at most %.2f) in %u frames; a frame behind it would have been %.2f", g_sceneOff.off / g_sceneOff.n, (double)g_sceneOff.most, g_sceneOff.n, g_sceneOff.was / g_sceneOff.n);
            g_sceneOff = {};
        }
        s.camera = (uintptr_t)camera;
        s.viewport = viewport;
        s.world = world;
        /* (a camera left at the world's origin, unturned, is an idle one) */
        s.posed = CameraWorldPose((uintptr_t)camera, s.pose) && !(fabsf(s.pose[12]) + fabsf(s.pose[13]) + fabsf(s.pose[14]) < 0.01f && s.pose[0] > 0.999f && s.pose[5] > 0.999f);
        s.at = NowSeconds();
    }
    /* a scene shown around you: the second camera drawn first, as for the VR camera (the right eye's slot carries it) */
    bool scene = !vr && g_sceneWant && (uintptr_t)camera == g_sceneFollow && g_sceneFollow;
    if (scene) vr = true;
    if (g_renderLogs < 16 && InterlockedIncrement(&g_renderLogs) <= 16)
    {
        float m[16] = {};
        bool posed = CameraWorldPose((uintptr_t)camera, m);
        float optics[4] = {};
        g_hf->read((uintptr_t)camera + 0x28, optics, 16);
        LOG("eyes: render: world %p (main %p), camera %p%s, viewport %p, env %p; called from %p; its pose %s %.2f %.2f %.2f (rows %.2f %.2f %.2f / %.2f %.2f %.2f / %.2f %.2f %.2f), near %.3f far %.0f fov %.1f",
            world, g_eng.mainWorld(), camera, (uintptr_t)camera == GameCameraObject() ? " (the VR camera)" : (uintptr_t)camera == g_right.camera || (uintptr_t)camera == g_far.camera ?
            " (the second camera)" : vr ? " (the scene's)" : "", viewport, env,
            __builtin_return_address(0), posed ? "at" : "NOT READ", (double)m[12], (double)m[13], (double)m[14], (double)m[0], (double)m[1], (double)m[2],
            (double)m[4], (double)m[5], (double)m[6], (double)m[8], (double)m[9], (double)m[10], (double)optics[0], (double)optics[1], (double)(optics[3] / kDeg));
    }
    if (vr)
    {
        Right* r = g_drawWith;
        bool both = g_both && r && r->camera && r->world == world && g_eng.unitFromHandle(r->unit);
        g_drewBoth = both;
        InterlockedExchange(&g_bothSeen, both ? 1 : 0);
        InterlockedExchange(&g_turnSeen, !both && g_turn.eye >= 0 ? 1 : 0);
        InterlockedExchange(&g_turnApart, g_turn.apart ? 1 : 0);
        Post(both);
        if (both)
        {
            g_renderWorld(world, (void*)r->camera, viewport, a4, env, a6, a7, a8);
            InterlockedIncrement(&g_statDraws);
            InterlockedIncrement(&g_waiting);
        }
    }
    return g_renderWorld(world, camera, viewport, a4, env, a6, a7, a8);
}

void EyesInstall()
{
    if (g_hf->hook_ex(g_mod, Exe() + 0x318150, (void*)RenderWorldDetour, (void**)&g_renderWorld, 0)) LOG("eyes: the engine's render-world NOT hooked: mono");
}
void EyesLogRenders() { InterlockedExchange(&g_renderLogs, 0); }

/* ---- the render thread: each eye's DLSS; the right eye's HDR ---- */

typedef int (*NgxCreateFn)(ID3D12GraphicsCommandList*, int, void*, void**);
typedef int (*NgxReleaseFn)(void*);
static void* volatile g_gameDlss;   /* the game's DLSS feature */
static void* volatile g_rightDlss;  /* the right eye's */
static volatile LONG g_statNoHud, g_statAgain, g_statRuns, g_statOwn, g_statKept, g_statReplays, g_statShown, g_statClouds;

static SRWLOCK g_texLock = SRWLOCK_INIT;
static ID3D12Resource* g_rightHdr;  /* the right eye's HDR (rests in COPY_SOURCE) */
static ID3D12Resource* g_leftHdr;   /* the left eye's, kept while the right eye's is composed (rests in COPY_SOURCE) */
static ID3D12Resource* g_picture;   /* the right eye's composed picture (rests in COPY_SOURCE) */
static ID3D12DescriptorHeap* g_rtv;
static ID3D12Resource* g_hdr;          /* DLSS's output: the game's HDR texture (not kept: gone with the game's DLSS feature) */
static volatile LONG g_keptFrame;      /* the right eye's HDR kept this frame (since the last present) */
static volatile LONG g_composed;       /* ... and composed */
static ID3D12Resource* volatile g_hud; /* the game's HUD layer, as last seen made readable for the composite (0.44: kept - a reference
                                        * of the mod's, let go 8 frames after another is seen - so no texture the game makes after
                                        * it lets this one go can take its address) ... */
static volatile LONG g_hudAt = -10;    /* ... at this present */
static volatile LONG g_hudDone;        /* its bands taken off this frame */

/* barriers of ours on the game's lists: past the mod's own watch on them (below) - it takes the lock ours are made under */
typedef void(STDMETHODCALLTYPE* BarrierFn)(ID3D12GraphicsCommandList*, UINT, const D3D12_RESOURCE_BARRIER*);
static BarrierFn g_barrier;
static void Barriers(ID3D12GraphicsCommandList* l, UINT n, const D3D12_RESOURCE_BARRIER* b)
{
    if (g_barrier) g_barrier(l, n, b);
    else l->ResourceBarrier(n, b);
}

static struct { ID3D12Resource* r; uint32_t at; } g_grave[32];
static void Bury(ID3D12Resource* r)
{
    if (!r) return;
    for (auto& g : g_grave)
        if (!g.r) { g.r = r; g.at = g_presents; return; }
    r->Release(); /* (full: the oldest are long done) */
}

static ID3D12Resource* Texture(UINT64 w, UINT h, DXGI_FORMAT f, D3D12_RESOURCE_FLAGS flags)
{
    ID3D12Device* dev = XrDevice();
    D3D12_HEAP_PROPERTIES heap = {D3D12_HEAP_TYPE_DEFAULT, D3D12_CPU_PAGE_PROPERTY_UNKNOWN, D3D12_MEMORY_POOL_UNKNOWN, 0, 0};
    D3D12_RESOURCE_DESC d = {};
    d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    d.Width = w;
    d.Height = h;
    d.DepthOrArraySize = 1;
    d.MipLevels = 1;
    d.Format = f;
    d.SampleDesc.Count = 1;
    d.Flags = flags;
    ID3D12Resource* r = NULL;
    if (!dev || FAILED(dev->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &d, D3D12_RESOURCE_STATE_COPY_SOURCE, NULL, __uuidof(ID3D12Resource), (void**)&r)))
        return NULL;
    return r;
}
static bool Fits(ID3D12Resource* r, const D3D12_RESOURCE_DESC& want)
{
    if (!r) return false;
    D3D12_RESOURCE_DESC d = r->GetDesc();
    return d.Width == want.Width && d.Height == want.Height && d.Format == want.Format;
}

static DXGI_FORMAT Typeless(DXGI_FORMAT f)
{
    switch (f)
    {
    case DXGI_FORMAT_R8G8B8A8_UNORM: case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB: return DXGI_FORMAT_R8G8B8A8_TYPELESS;
    case DXGI_FORMAT_B8G8R8A8_UNORM: case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB: return DXGI_FORMAT_B8G8R8A8_TYPELESS;
    case DXGI_FORMAT_R10G10B10A2_UNORM: return DXGI_FORMAT_R10G10B10A2_TYPELESS;
    case DXGI_FORMAT_R16G16B16A16_FLOAT: return DXGI_FORMAT_R16G16B16A16_TYPELESS;
    default: return f;
    }
}

/* ---- what a recording thread is at ----
 *
 * The game records a frame's lists on a dozen threads at once. Two of its passes are followed: the composite draw and the
 * clouds' resolve (both below). Each starts as its output is made writable, but that barrier and the pass can be in two
 * lists, on two threads: in a mission now and then, with more to draw in up to a fifth of the frames. So the barrier only
 * teaches the pass's pipeline, and from then on the pipeline tells it. (0.24-0.25 took the first draw or dispatch after the
 * barrier: a split frame had no right eye or the other eye's clouds, and the barrier left open was taken for the next
 * frame's, over another pass.) */
enum { ARG_NONE, ARG_TABLE, ARG_CBV, ARG_SRV, ARG_UAV, ARG_CONSTANTS };
static thread_local struct
{
    ID3D12GraphicsCommandList* list;
    ID3D12PipelineState* pso;
    /* drawing: what is bound (n 0: nothing, or with a depth) */
    bool bb;                  /* the back buffer was made a render target, nothing bound since ... */
    bool first;               /* ... and these are the first targets after it, nothing drawn yet */
    UINT n;
    BOOL single;
    D3D12_CPU_DESCRIPTOR_HANDLE targets[8];
    /* computing: the heap and the first table */
    SIZE_T cpu;
    UINT64 gpu, table;
    ID3D12Resource* small;    /* (looking for the clouds) the small colour, made writable ... */
    UINT64 smallW;
    bool drawn;               /* ... and readable again: the resolve is next */
    ID3D12Resource* big[8];   /* textures lately made writable */
    uint32_t bigs;
    bool resolve;             /* (known) the result made writable: the resolve is next */
    /* everything a compute pass is given, to give it back after one of the mod's (the clouds, below) */
    ID3D12DescriptorHeap* heaps[2];
    UINT heapN;
    ID3D12RootSignature* root;
    struct Arg { uint8_t kind, n; UINT64 v; uint32_t c[16]; } args[24];
    bool more;                /* (more than that: no pass of the mod's goes in) */
} t_rec;
static void At(ID3D12GraphicsCommandList* l)
{
    if (t_rec.list == l) return;
    memset(&t_rec, 0, sizeof t_rec);
    t_rec.list = l;
}

static SRWLOCK g_compLock = SRWLOCK_INIT;
static ID3D12PipelineState* g_compPso[4];  /* the composite's pipelines, and the back buffers' views it draws into */
static SIZE_T g_compRtv[8];
static uint32_t g_compPsos, g_compRtvs;
static void ForgetClouds();
static void ForgetComposite()
{
    AcquireSRWLockExclusive(&g_compLock);
    memset(g_compPso, 0, sizeof g_compPso);
    memset(g_compRtv, 0, sizeof g_compRtv);
    ReleaseSRWLockExclusive(&g_compLock);
}

static void Settle(const char* why);
/* (0.44) The upscaler's handles: DLSS's features, or FSR's contexts (stereo.cpp) - one pair at a time, the game's and the right eye's */
void EyesUpscalerMade(void* game, void* own, const char* who)
{
    void* old = InterlockedExchangePointer((void* volatile*)&g_rightDlss, NULL);
    if (old) LOG("eyes: the right eye's own upscaler was still there as the game made its %s again", who);
    g_gameDlss = game;
    g_rightDlss = own;
    LOG("eyes: the right eye's own %s made beside the game's (%p): %p", who, game, own);
    Settle("the game made its upscaler");
}
void* EyesUpscalerTwin(void* game) { return game && game == g_gameDlss ? g_rightDlss : NULL; }

void EyesDlssMade(int (*create)(ID3D12GraphicsCommandList*, int, void*, void**), ID3D12GraphicsCommandList* list, int feature, void* params, void* handle)
{
    if (feature != 1 || !handle || !create) return; /* (1: super sampling) */
    void* own = NULL;
    int r = create(list, feature, params, &own);
    if (r != 1) LOG("eyes: the right eye's own DLSS NOT made (result %x)", (unsigned)r);
    EyesUpscalerMade(handle, r == 1 ? own : NULL, "DLSS");
}

void EyesDlssReleased(int (*release)(void*), void* handle)
{
    void* own = EyesUpscalerReleased(handle, "DLSS");
    if (own && release) release(own);
}

void* EyesUpscalerReleased(void* handle, const char* who)
{
    if (!handle || handle != g_gameDlss) return NULL;
    g_gameDlss = NULL;
    /* the engine makes its textures again: none of the old ones is to be touched */
    ForgetComposite();
    AcquireSRWLockExclusive(&g_texLock);
    g_cloudsShared = NULL;
    ForgetClouds();
    g_hdr = NULL;
    if (g_hud) Bury(g_hud);
    g_hud = NULL;
    ReleaseSRWLockExclusive(&g_texLock);
    void* own = InterlockedExchangePointer((void* volatile*)&g_rightDlss, NULL);
    LOG("eyes: the game let its %s go; the right eye's too", who);
    Settle("the game let its upscaler go");
    return own;
}

/* the right eye's HDR off the upscaler's output (in `was` for a run: DLSS's in UNORDERED_ACCESS, FSR's as the game tells it), on the
 * game's list before the left eye's run */
static void KeepRight(ID3D12GraphicsCommandList* list, ID3D12Resource* out, D3D12_RESOURCE_STATES was)
{
    D3D12_RESOURCE_DESC d = out->GetDesc();
    D3D12_RESOURCE_DESC want = d;
    want.Format = Typeless(d.Format);
    AcquireSRWLockExclusive(&g_texLock);
    if (!Fits(g_rightHdr, want))
    {
        Bury(g_rightHdr);
        Bury(g_leftHdr);
        g_rightHdr = Texture(d.Width, d.Height, want.Format, D3D12_RESOURCE_FLAG_NONE);
        g_leftHdr = Texture(d.Width, d.Height, want.Format, D3D12_RESOURCE_FLAG_NONE);
        LOG("eyes: the eyes' HDR %llux%u, format %d: %s", (unsigned long long)d.Width, d.Height, (int)want.Format, g_rightHdr && g_leftHdr ? "ok" : "NOT made");
    }
    if (g_rightHdr && g_leftHdr && d.MipLevels == 1)
    {
        D3D12_RESOURCE_BARRIER b[2];
        bool move = was != D3D12_RESOURCE_STATE_COPY_SOURCE;
        Barrier(g_rightHdr, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COPY_DEST, &b[0]);
        Barrier(out, was, D3D12_RESOURCE_STATE_COPY_SOURCE, &b[1]);
        Barriers(list, move ? 2 : 1, b);
        list->CopyResource(g_rightHdr, out);
        Barrier(g_rightHdr, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COPY_SOURCE, &b[0]);
        Barrier(out, D3D12_RESOURCE_STATE_COPY_SOURCE, was, &b[1]);
        Barriers(list, move ? 2 : 1, b);
        g_hdr = out;
        InterlockedExchange(&g_keptFrame, 1);
        InterlockedIncrement(&g_statKept);
    }
    ReleaseSRWLockExclusive(&g_texLock);
}

static bool OwnClouds() { return g_bothSeen || (g_turnSeen && (g_turnApart || g_labOwnClouds)); }

/* ---- the render thread: each eye's own clouds ----
 *
 * The game's volumetric clouds build each picture on the last one, turned as that camera turned since its last frame. Two
 * views a frame share that last picture, so each eye built on the other's of the same moment, turned by a whole frame of
 * head movement: smeared, doubled clouds as soon as the head turns (the 0.24 headset test; the lab, a turning head).
 *
 * The pass (traced): a small picture is drawn - colour RGBA16 float, depth R16 (0 near .. 1 none: plain, not float - read as
 * float, up to 0.25, the clouds came out near: in front of trees and rocks, without the haze over them), movement RG16 - then
 * one compute pass resolves it to full size from it and from the last full-size colour and depth (its first table's
 * inputs 2 and 4), and another copies
 * the result into those for the next frame. Here the resolve reads the mod's own textures instead (its descriptors, just
 * before it is dispatched), and between the two views - the right eye's DLSS run, the left eye's - what one eye resolved is
 * put aside and the other eye's last put into them. Which view a recording thread is at needs no telling: the order is the
 * GPU's.
 *
 * So it is at the highest cloud quality, which graphics.cpp sets: the result is a texture of the clouds' own, written once a
 * view. Below it the result is half the size, in a texture the engine also gives to other passes (written three times a
 * view), and theirs were overwritten with it: a milky sky, the trees with a halo (the lab, factory settings). Seen written
 * that often, it is left to the game.
 *
 * The eyes drawn by turns (stereo=3) have their own last clouds the same way. But the movement the game gives the resolve (its first
 * table's input 3: from where a pixel's direction was in the last picture to where it is, as shares of the picture) leads to the other
 * eye's picture, so that is the mod's then too, to this eye's own last one: without it what lies beyond the other eye's reach was a band
 * of another brightness, and streaks came off its edge as the head turned (the 0.39 lab).
 *
 * Only with trimmed views, though (0.41). Whole ones look the same way in both eyes, and clouds are too far off for the eyes' 6 cm: the
 * game's own last picture - the other eye's, a frame ago - is as good as one's own, and nothing need be told. Their own needed to be told
 * which frame the pass about to be recorded is of (CloudView), and that came out wrong for 2 in 100, at hitches, when the head has turned
 * furthest. Built on their last picture for a second and more, one eye's clouds then stood off to the side of the other's, smeared, in
 * blocks (the user: "the sky looks blocky ... sometimes for a second and then gets corrected"; the lab: in 20 to 50 of 100 pictures while
 * the head turned with hitches in it, none since). */
static struct
{
    ID3D12Resource* result;   /* the game's full-size colour [0] and depth [1] (a reference of ours) */
    ID3D12Resource* last;     /* what the resolve reads for its last picture (rests as a shader resource) */
    ID3D12Resource* kept[2];  /* each eye's last (they rest in COPY_SOURCE) */
} g_clouds[2];
static volatile LONG g_cloudsKnown;   /* both found, and the mod's textures made */
static volatile LONG g_cloudsSeen;    /* the present the pass was last seen at */
static uint32_t g_cloudsKept[2];      /* the present each eye's were kept at */
static volatile LONG g_cloudsLast;    /* the present `last` was filled at */
static volatile LONG g_cloudsWrites;  /* the result made writable, in the last 30 presents */
static const D3D12_RESOURCE_STATES kShader = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;

static ID3D12PipelineState* volatile g_cloudPso; /* the resolve's pipeline, sure once seen three times in a row */
static volatile LONG g_cloudVotes;

static void ForgetClouds()
{
    InterlockedExchange(&g_cloudsKnown, 0);
    InterlockedExchange(&g_cloudVotes, 0);
    for (auto& c : g_clouds) { Bury(c.result); Bury(c.last); Bury(c.kept[0]); Bury(c.kept[1]); c = {}; }
}
static void FoundClouds(ID3D12Resource* colour, ID3D12Resource* depth)
{
    if (colour == g_cloudsShared) return;
    AcquireSRWLockExclusive(&g_texLock);
    ForgetClouds();
    g_cloudsShared = NULL;
    InterlockedExchange(&g_cloudsWrites, 0);
    ID3D12Resource* t[2] = {colour, depth};
    bool ok = true;
    for (int i = 0; i < 2; i++)
    {
        D3D12_RESOURCE_DESC d = t[i]->GetDesc();
        t[i]->AddRef();
        g_clouds[i].result = t[i];
        g_clouds[i].last = Texture(d.Width, d.Height, d.Format, D3D12_RESOURCE_FLAG_NONE);
        for (auto& k : g_clouds[i].kept) { k = Texture(d.Width, d.Height, d.Format, D3D12_RESOURCE_FLAG_NONE); ok &= k != NULL; }
        ok &= g_clouds[i].last != NULL;
        static int logs;
        if (logs++ < 20) LOG("eyes: clouds: each eye its own %llux%u, format %d%s", (unsigned long long)d.Width, d.Height, (int)d.Format, ok ? "" : " - NOT made");
    }
    g_cloudsKept[0] = g_cloudsKept[1] = 0;
    InterlockedExchange(&g_cloudsLast, 0);
    InterlockedExchange(&g_cloudsSeen, (LONG)g_presents);
    InterlockedExchange(&g_cloudsKnown, ok);
    ReleaseSRWLockExclusive(&g_texLock);
}

static bool Into(const D3D12_RESOURCE_BARRIER& b, D3D12_RESOURCE_STATES to)
{
    return b.Type == D3D12_RESOURCE_BARRIER_TYPE_TRANSITION && b.Transition.pResource && b.Transition.StateAfter == to;
}
/* each barrier call of the game's while both eyes are drawn: is it the clouds'? */
static void SeeClouds(ID3D12GraphicsCommandList* l, UINT n, const D3D12_RESOURCE_BARRIER* b)
{
    const D3D12_RESOURCE_STATES UAV = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    At(l);
    bool known = g_cloudsKnown && (LONG)g_presents - g_cloudsSeen <= 30;
    if (known)
    {
        for (UINT i = 0; i < n; i++)
            if (Into(b[i], UAV) && b[i].Transition.pResource == g_clouds[0].result)
            {
                t_rec.resolve = true;
                InterlockedExchange(&g_cloudsSeen, (LONG)g_presents);
                InterlockedIncrement(&g_cloudsWrites);
            }
        return;
    }
    for (UINT i = 0; i < n; i++)
    {
        if (Into(b[i], kShader) && t_rec.small && b[i].Transition.pResource == t_rec.small) t_rec.drawn = true;
        if (!Into(b[i], UAV)) continue;
        D3D12_RESOURCE_DESC d = b[i].Transition.pResource->GetDesc();
        if (d.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || d.DepthOrArraySize != 1 || d.MipLevels != 1) continue;
        if (d.Format == DXGI_FORMAT_R16G16B16A16_TYPELESS || d.Format == DXGI_FORMAT_R16_TYPELESS) t_rec.big[t_rec.bigs++ % 8] = b[i].Transition.pResource;
        if (d.Format != DXGI_FORMAT_R16G16B16A16_TYPELESS || i + 2 >= n || !Into(b[i + 1], UAV) || !Into(b[i + 2], UAV)) continue;
        D3D12_RESOURCE_DESC e = b[i + 1].Transition.pResource->GetDesc(), m = b[i + 2].Transition.pResource->GetDesc();
        if (e.Format == DXGI_FORMAT_R16_TYPELESS && m.Format == DXGI_FORMAT_R16G16_TYPELESS && e.Width == d.Width && m.Width == d.Width && e.Height == d.Height && m.Height == d.Height)
        { t_rec.small = b[i].Transition.pResource; t_rec.smallW = d.Width; t_rec.drawn = false; }
    }
}

static volatile LONG g_statMoved;
/* the view the clouds being resolved are of, and that eye's own last */
static bool CloudView(EyeCam* now, EyeCam* own);
typedef void(STDMETHODCALLTYPE* HeapsFn)(ID3D12GraphicsCommandList*, UINT, ID3D12DescriptorHeap* const*);
typedef void(STDMETHODCALLTYPE* TableFn)(ID3D12GraphicsCommandList*, UINT, D3D12_GPU_DESCRIPTOR_HANDLE);
typedef void(STDMETHODCALLTYPE* PsoFn)(ID3D12GraphicsCommandList*, ID3D12PipelineState*);
typedef void(STDMETHODCALLTYPE* RootFn)(ID3D12GraphicsCommandList*, ID3D12RootSignature*);
typedef void(STDMETHODCALLTYPE* ViewFn)(ID3D12GraphicsCommandList*, UINT, D3D12_GPU_VIRTUAL_ADDRESS);
typedef void(STDMETHODCALLTYPE* ConstFn)(ID3D12GraphicsCommandList*, UINT, UINT, UINT);
typedef void(STDMETHODCALLTYPE* ConstsFn)(ID3D12GraphicsCommandList*, UINT, UINT, const void*, UINT);
static HeapsFn g_heaps;
static TableFn g_table;
static PsoFn g_setPso;
static RootFn g_root;
static ViewFn g_cbv, g_srv, g_uav;
static ConstFn g_const;
static ConstsFn g_consts;
/* the clouds' movement for that view, made by a pass of the mod's on the game's list, and the list given back as it was */
static ID3D12Resource* PutIn(ID3D12GraphicsCommandList* l, const EyeCam& now, const EyeCam& own)
{
    auto& r = t_rec;
    if (!r.root || !r.pso || !r.heapN || r.more || !g_heaps || !g_root || !g_clouds[0].result) return NULL;
    D3D12_RESOURCE_DESC d = g_clouds[0].result->GetDesc();
    ID3D12DescriptorHeap* back[2] = {r.heaps[0], r.heaps[1]};
    ID3D12RootSignature* root = r.root;
    ID3D12PipelineState* pso = r.pso;
    static thread_local decltype(t_rec.args) args;
    memcpy(args, r.args, sizeof args);
    UINT n = r.heapN;
    SIZE_T cpu = r.cpu;
    UINT64 gpu = r.gpu, table = r.table;
    ID3D12Resource* out = StereoCloudMotion(l, now, own, (uint32_t)((d.Width + 3) / 4), (d.Height + 3) / 4);
    /* (the mod's pass went through the same watched calls: the record is set right with the list) */
    g_heaps(l, n, back);
    g_root(l, root);
    g_setPso(l, pso);
    for (UINT i = 0; i < 24; i++)
    {
        const auto& a = args[i];
        switch (a.kind)
        {
        case ARG_TABLE: g_table(l, i, {a.v}); break;
        case ARG_CBV: g_cbv(l, i, a.v); break;
        case ARG_SRV: g_srv(l, i, a.v); break;
        case ARG_UAV: g_uav(l, i, a.v); break;
        case ARG_CONSTANTS: g_consts(l, i, a.n, a.c, 0); break;
        default: break;
        }
    }
    r.heaps[0] = back[0]; r.heaps[1] = back[1]; r.heapN = n; r.root = root; r.pso = pso; r.cpu = cpu; r.gpu = gpu; r.table = table;
    memcpy(r.args, args, sizeof args);
    return out;
}

/* the mod's own last picture for the resolve about to be dispatched on this list */
static void ResolveClouds(ID3D12GraphicsCommandList* l)
{
    if (t_rec.list != l) return;
    if (t_rec.drawn)
    {
        /* (looking for them) the resolve writes the newest full-size colour and depth of one size */
        t_rec.drawn = false;
        ID3D12Resource *colour = NULL, *depth = NULL;
        UINT64 w = 0;
        for (uint32_t k = 1; k <= 8 && k <= t_rec.bigs; k++)
        {
            ID3D12Resource* r = t_rec.big[(t_rec.bigs - k) % 8];
            D3D12_RESOURCE_DESC d = r->GetDesc();
            if (d.Width <= t_rec.smallW) continue;
            if (!colour && d.Format == DXGI_FORMAT_R16G16B16A16_TYPELESS && (!w || w == d.Width)) { colour = r; w = d.Width; }
            else if (!depth && d.Format == DXGI_FORMAT_R16_TYPELESS && (!w || w == d.Width)) { depth = r; w = d.Width; }
        }
        t_rec.small = NULL;
        if (colour && depth) FoundClouds(colour, depth);
        return;
    }
    if (!OwnClouds()) { t_rec.resolve = false; return; }
    if (t_rec.resolve)
    {
        t_rec.resolve = false;
        if (g_cloudVotes < 3)
        {
            if (t_rec.pso != g_cloudPso) { g_cloudPso = t_rec.pso; InterlockedExchange(&g_cloudVotes, 1); }
            else if (InterlockedIncrement(&g_cloudVotes) == 3) LOG("eyes: clouds: their resolve's pipeline %p", (void*)t_rec.pso);
        }
        else if (t_rec.pso != g_cloudPso) return;
    }
    else if (g_cloudVotes < 3 || t_rec.pso != g_cloudPso) return;
    ID3D12Device* dev = XrDevice();
    if (!dev || !g_cloudsKnown || !t_rec.table || !t_rec.gpu || !g_cloudsLast || (LONG)g_presents - g_cloudsLast > 2) return;
    static UINT inc;
    if (!inc) inc = dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    for (int i = 0; i < 2; i++)
    {
        D3D12_SHADER_RESOURCE_VIEW_DESC v = {};
        v.Format = i ? DXGI_FORMAT_R16_UNORM : DXGI_FORMAT_R16G16B16A16_FLOAT;
        v.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        v.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        v.Texture2D.MipLevels = 1;
        dev->CreateShaderResourceView(g_clouds[i].last, &v, {t_rec.cpu + (SIZE_T)(t_rec.table - t_rec.gpu) + (SIZE_T)(i ? 4 : 2) * inc});
    }
    if (g_turnSeen && !g_bothSeen)
    {
        EyeCam now, own;
        ID3D12Resource* moved = CloudView(&now, &own) ? PutIn(l, now, own) : NULL;
        if (moved)
        {
            D3D12_SHADER_RESOURCE_VIEW_DESC v = {};
            v.Format = DXGI_FORMAT_R16G16_FLOAT;
            v.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
            v.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
            v.Texture2D.MipLevels = 1;
            dev->CreateShaderResourceView(moved, &v, {t_rec.cpu + (SIZE_T)(t_rec.table - t_rec.gpu) + (SIZE_T)3 * inc});
            InterlockedIncrement(&g_statMoved);
        }
    }
    InterlockedIncrement(&g_statClouds);
}

/* between two views, on the game's list: what the eye `done` resolved put aside, the other eye's last put where the next
 * resolve reads it */
static void SwapClouds(ID3D12GraphicsCommandList* list, int done, int next)
{
    const D3D12_RESOURCE_STATES CS = D3D12_RESOURCE_STATE_COPY_SOURCE, CD = D3D12_RESOURCE_STATE_COPY_DEST;
    AcquireSRWLockExclusive(&g_texLock);
    if (next < 0) next = 1 - done;
    if (g_cloudsKnown && (LONG)g_presents - g_cloudsSeen <= 1)
    {
        bool fresh = next != done && g_cloudsKept[next] && g_presents - g_cloudsKept[next] <= 4; /* (else: this eye's, for a start - or its turn again) */
        D3D12_RESOURCE_STATES rest = g_cloudsLast ? kShader : CS;               /* (as made) */
        D3D12_RESOURCE_BARRIER b[6];
        for (int i = 0; i < 2; i++)
        {
            Barrier(g_clouds[i].result, kShader, CS, &b[3 * i]);
            Barrier(g_clouds[i].kept[done], CS, CD, &b[3 * i + 1]);
            Barrier(g_clouds[i].last, rest, CD, &b[3 * i + 2]);
        }
        Barriers(list, 6, b);
        for (int i = 0; i < 2; i++)
        {
            list->CopyResource(g_clouds[i].kept[done], g_clouds[i].result);
            list->CopyResource(g_clouds[i].last, fresh ? g_clouds[i].kept[next] : g_clouds[i].result);
        }
        for (int i = 0; i < 2; i++)
        {
            Barrier(g_clouds[i].result, CS, kShader, &b[3 * i]);
            Barrier(g_clouds[i].kept[done], CD, CS, &b[3 * i + 1]);
            Barrier(g_clouds[i].last, CD, kShader, &b[3 * i + 2]);
        }
        Barriers(list, 6, b);
        g_cloudsKept[done] = g_presents;
        InterlockedExchange(&g_cloudsLast, (LONG)g_presents);
    }
    ReleaseSRWLockExclusive(&g_texLock);
}

/* The eyes by turns (stereo=3), the render thread: each has a DLSS of its own, as with both drawn - the game's for the left, the mod's for
 * the right - and so its own last picture to build on: the other eye's reaches elsewhere, and what only this one sees had none (the 0.39
 * lab: a line at the other's edge, grain beyond it). The engine's motion vectors lead to the last picture drawn, the other eye's;
 * stereo.cpp turns them into ones to this eye's. */
static bool g_eachItsOwn = true;      /* (lab: off, one DLSS for both eyes' turns) */
void EyesLabOwn(bool on) { g_eachItsOwn = on; LOG("lab: the eyes by turns: %s", on ? "a DLSS each" : "one DLSS for both"); }
static EyeCam g_ranLast, g_ranOwn[2]; /* the last view DLSS ran for; each eye's */
static uint32_t g_ranN, g_ranOwnAt[2];
static int g_ranEye = -1;             /* this run's eye (-1 not by turns) */
static bool g_ranFirst;
static EyeCam g_ranNow, g_ranBefore, g_ranMine;
static void NoteRun(const EyeCam& cam, bool own)
{
    g_ranN++;
    int e = cam.eye;
    g_ranEye = own && e >= 0 && g_ranLast.known ? e : -1;
    if (g_ranEye >= 0)
    {
        g_ranFirst = !g_ranOwnAt[e] || g_ranN - g_ranOwnAt[e] > 8 || !g_ranOwn[e].known;
        g_ranNow = cam; g_ranBefore = g_ranLast; g_ranMine = g_ranFirst ? cam : g_ranOwn[e];
    }
    if (e >= 0 && own) { g_ranOwn[e] = cam; g_ranOwnAt[e] = g_ranN; }
    g_ranLast = cam;
}
static bool CloudView(EyeCam* now, EyeCam* own)
{
    AcquireSRWLockShared(&g_frameLock);
    LONG at = g_runs ? g_frame : g_frame + 1;
    bool ok = at >= 0 && at < g_postedN;
    if (ok) *now = g_posted[at & 63].cam;
    bool ran = g_runs > 0;
    ReleaseSRWLockShared(&g_frameLock);
    if (!ok || now->eye < 0 || !now->known) return false;
    *own = ran ? g_ranMine : g_ranOwn[now->eye];
    return own->known;
}
bool EyesTurnRun(EyeCam* now, EyeCam* before, EyeCam* own, bool* first)
{
    if (g_ranEye < 0) return false;
    *now = g_ranNow; *before = g_ranBefore; *own = g_ranMine; *first = g_ranFirst;
    g_ranEye = -1;
    return true;
}

static int g_bothRun;                 /* lab: the run just told, of a frame drawn for both eyes (1 the right one's, 2 the left one's) */
static EyeCam g_bothCam;
int EyesBothRun(EyeCam* middle) { int k = g_bothRun; if (k) *middle = g_bothCam; g_bothRun = 0; return k; }
void* EyesOnDlss(ID3D12GraphicsCommandList* list, void* handle, ID3D12Resource* output, D3D12_RESOURCE_STATES outputState)
{
    g_bothRun = 0;
    if (!handle || handle != g_gameDlss || !list) return handle;
    bool both = false;
    int k = NextRun(&both);
    GpuRun(list, k);
    InterlockedIncrement(&g_statRuns);
    Render2TraceDlss(list, k);
    if (k == (both ? 2 : 1)) Render2DumpAt(list);
    Render2Note('D', (uint32_t)k, 0, list);
    if (k) RateNext(list, ViewAfter(k, both));
    g_ranEye = -1;
    if (!both)
    {
        if (!k) return handle;
        AcquireSRWLockShared(&g_frameLock);
        EyeCam cam = g_posted[g_frame & 63].cam;
        ReleaseSRWLockShared(&g_frameLock);
        void* mine = g_rightDlss;
        if (cam.eye >= 0 && OwnClouds()) SwapClouds(list, cam.eye, cam.next);
        NoteRun(cam, mine && g_eachItsOwn);
        if (g_ranEye == 1 || (cam.eye == 1 && mine && g_eachItsOwn)) { InterlockedIncrement(&g_statOwn); return mine; }
        return handle;
    }
    g_ranLast = EyeCam();
    if (g_labTruth && k)
    {
        AcquireSRWLockShared(&g_frameLock);
        g_bothCam = g_posted[g_frame & 63].cam;
        ReleaseSRWLockShared(&g_frameLock);
        g_bothRun = k;
    }
    /* a frame drawn for both eyes runs the game's DLSS twice: the right eye's first (with its own), then the left's */
    void* own = g_rightDlss;
    if (k == 1) SwapClouds(list, 1, 0);
    if (k == 1 && own) { InterlockedIncrement(&g_statOwn); return own; }
    if (k == 2 && output) { KeepRight(list, output, outputState); SwapClouds(list, 0, 1); }
    return handle;
}

/* ---- the render thread: the composite drawn again for the right eye ---- */

typedef void(STDMETHODCALLTYPE* TargetsFn)(ID3D12GraphicsCommandList*, UINT, const D3D12_CPU_DESCRIPTOR_HANDLE*, BOOL, const D3D12_CPU_DESCRIPTOR_HANDLE*);
typedef void(STDMETHODCALLTYPE* DrawFn)(ID3D12GraphicsCommandList*, UINT, UINT, UINT, UINT);
typedef void(STDMETHODCALLTYPE* DispatchFn)(ID3D12GraphicsCommandList*, UINT, UINT, UINT);
static TargetsFn g_targets;
static DrawFn g_draw;
static DispatchFn g_dispatch;
typedef HRESULT(STDMETHODCALLTYPE* ResetFn)(ID3D12GraphicsCommandList*, ID3D12CommandAllocator*, ID3D12PipelineState*);
static ResetFn g_reset;
static volatile LONG g_hooked;
/* The game's back buffers, as of the last present: their addresses to know them by, and what they are. Never looked into
 * from a recording thread: after a resize of the window they are gone (the lab: a freed one's size and format made a
 * picture the GPU refused, and the game crashed). */
static ID3D12Resource* volatile g_bbs[4];
static D3D12_RESOURCE_DESC g_bbDesc;
static bool IsBackBuffer(ID3D12Resource* r) { return r && (r == g_bbs[0] || r == g_bbs[1] || r == g_bbs[2] || r == g_bbs[3]); }

static HRESULT STDMETHODCALLTYPE ResetDetour(ID3D12GraphicsCommandList* l, ID3D12CommandAllocator* a, ID3D12PipelineState* p)
{
    t_rec.list = NULL;
    At(l);
    t_rec.pso = p;
    GpuPso(l, p);
    RateReset(l);
    return g_reset(l, a, p);
}
static void STDMETHODCALLTYPE PsoDetour(ID3D12GraphicsCommandList* l, ID3D12PipelineState* p)
{
    At(l);
    t_rec.pso = p;
    GpuPso(l, p);
    g_setPso(l, p);
}

/* The HUD's layer: made readable by the call that makes the back buffer a render target (traced: the HDR, the layer and the
 * back buffer together) - 8 bits a colour, the back buffer's size. Known from then on, until the engine makes its textures again:
 * in a mission the two barriers are now and then in two calls (the lab: 29 of 351 frames, the HUD back at the picture's edges in
 * each). */
static void SeeHud(UINT n, const D3D12_RESOURCE_BARRIER* b)
{
    for (UINT i = 0; i < n; i++)
    {
        if (!Into(b[i], kShader) || b[i].Transition.StateBefore != D3D12_RESOURCE_STATE_RENDER_TARGET) continue;
        D3D12_RESOURCE_DESC d = b[i].Transition.pResource->GetDesc();
        if (d.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || (d.Format != DXGI_FORMAT_R8G8B8A8_TYPELESS && d.Format != DXGI_FORMAT_R8G8B8A8_UNORM) ||
            d.Width != g_bbDesc.Width || d.Height != g_bbDesc.Height || d.MipLevels != 1 || d.Width < 256 || d.Height < 256 ||
            !(d.Flags & D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET)) continue;
        ID3D12Resource* r = b[i].Transition.pResource;
        if (r != g_hud)
        {
            AcquireSRWLockExclusive(&g_texLock);
            r->AddRef();
            if (g_hud) Bury(g_hud);
            g_hud = r;
            ReleaseSRWLockExclusive(&g_texLock);
        }
        InterlockedExchange(&g_hudAt, (LONG)g_presents);
        return;
    }
}
/* (0.44) For 30 frames after the back buffers change or the game makes or lets go its upscaler, the HUD's layer and the right eye's
 * composite are left alone: as the game switched from no upscaler or XeSS to FSR, the lab twice saw a layer of another size for a
 * frame (6x6, 1024x1072 with one sample a pixel) - and a wipe of it crashed the game. */
static volatile LONG g_calmUntil;
static bool Calm() { return (LONG)g_presents - g_calmUntil >= 0; }
static void Settle(const char* why)
{
    InterlockedExchange(&g_calmUntil, (LONG)g_presents + 30);
    LOG("eyes: %s: the HUD's layer and the right eye's composite left alone for 30 frames", why);
}
/* (NULL: not seen this frame or the last, not settled, or no longer the back buffer's size) */
static ID3D12Resource* HudNow()
{
    ID3D12Resource* h = (LONG)g_presents - g_hudAt <= 1 && Calm() ? g_hud : NULL;
    if (!h) return NULL;
    D3D12_RESOURCE_DESC d = h->GetDesc();
    return d.Width == g_bbDesc.Width && d.Height == g_bbDesc.Height ? h : NULL;
}

static void STDMETHODCALLTYPE BarrierDetour(ID3D12GraphicsCommandList* l, UINT n, const D3D12_RESOURCE_BARRIER* b)
{
    if ((g_bothSeen || HudLayerMode()) && b && n)
    {
        At(l);
        if (OwnClouds()) SeeClouds(l, n, b);
        for (UINT i = 0; i < n; i++)
        {
            if (b[i].Type != D3D12_RESOURCE_BARRIER_TYPE_TRANSITION) continue;
            if (b[i].Transition.pResource == g_hud && g_hud && Into(b[i], kShader)) InterlockedExchange(&g_hudAt, (LONG)g_presents);
            if (IsBackBuffer(b[i].Transition.pResource))
            {
                Render2Note('T', (uint32_t)b[i].Transition.StateBefore, (uint32_t)b[i].Transition.StateAfter, l);
                t_rec.bb = (b[i].Transition.StateAfter & D3D12_RESOURCE_STATE_RENDER_TARGET) != 0;
                if (t_rec.bb) SeeHud(n, b);
            }
        }
    }
    g_barrier(l, n, b);
}

static void STDMETHODCALLTYPE TargetsDetour(ID3D12GraphicsCommandList* l, UINT n, const D3D12_CPU_DESCRIPTOR_HANDLE* rts, BOOL single, const D3D12_CPU_DESCRIPTOR_HANDLE* ds)
{
    At(l);
    t_rec.n = rts && n <= 8 && !ds ? n : 0;
    t_rec.single = single;
    if (t_rec.n) memcpy(t_rec.targets, rts, (single ? 1 : n) * sizeof *rts);
    t_rec.first = t_rec.bb && t_rec.n;
    t_rec.bb = false;
    GpuTargets(l, rts ? n : 0, rts, ds);
    g_targets(l, n, rts, single, ds);
    RateTargets(l, rts ? n : 0, ds != NULL);
}

/* the draw about to be recorded: the composite? */
static bool IsComposite()
{
    if (!t_rec.n || !t_rec.pso) return false;
    SIZE_T rtv = t_rec.targets[0].ptr;
    bool pso = false, view = false, first = t_rec.first;
    t_rec.first = false;
    AcquireSRWLockShared(&g_compLock);
    for (auto p : g_compPso) pso |= p == t_rec.pso;
    for (auto v : g_compRtv) view |= v == rtv;
    ReleaseSRWLockShared(&g_compLock);
    if (!first || (pso && view)) return pso && view;
    AcquireSRWLockExclusive(&g_compLock);
    if (!pso) g_compPso[g_compPsos++ % 4] = t_rec.pso;
    if (!view) g_compRtv[g_compRtvs++ % 8] = rtv;
    ReleaseSRWLockExclusive(&g_compLock);
    static int logs;
    if (logs++ < 40) LOG("eyes: the composite: pipeline %p%s, target %llx%s", (void*)t_rec.pso, pso ? "" : " (new)", (unsigned long long)rtv, view ? "" : " (new)");
    return true;
}

static bool EnsurePicture()
{
    const D3D12_RESOURCE_DESC b = g_bbDesc;
    D3D12_RESOURCE_DESC want = b;
    want.Format = Typeless(b.Format);
    if (Fits(g_picture, want)) return true;
    Bury(g_picture);
    g_picture = Texture(b.Width, b.Height, want.Format, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET);
    ID3D12Device* dev = XrDevice();
    D3D12_DESCRIPTOR_HEAP_DESC hd = {D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 1, D3D12_DESCRIPTOR_HEAP_FLAG_NONE, 0};
    if (!g_rtv && dev && FAILED(dev->CreateDescriptorHeap(&hd, __uuidof(ID3D12DescriptorHeap), (void**)&g_rtv))) g_rtv = NULL;
    if (g_picture && g_rtv)
    {
        /* viewed as the back buffer is (the composite's pipeline writes that format) */
        D3D12_RENDER_TARGET_VIEW_DESC v = {};
        v.Format = b.Format;
        v.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
        dev->CreateRenderTargetView(g_picture, &v, g_rtv->GetCPUDescriptorHandleForHeapStart());
    }
    LOG("eyes: the right eye's picture %llux%u, format %d: %s", (unsigned long long)b.Width, b.Height, (int)b.Format, g_picture && g_rtv ? "ok" : "NOT made");
    return g_picture && g_rtv;
}

/* After the game's composite draw, on its list: the left eye's HDR kept, the right eye's put in DLSS's output, the
 * same draw into the right eye's picture, the left eye's HDR back. DLSS's output is a shader resource for the draw. */
static void Compose(ID3D12GraphicsCommandList* l, UINT v, UINT inst, UINT sv, UINT si)
{
    const D3D12_RESOURCE_STATES SRV = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    const D3D12_RESOURCE_STATES CS = D3D12_RESOURCE_STATE_COPY_SOURCE, CD = D3D12_RESOURCE_STATE_COPY_DEST, RT = D3D12_RESOURCE_STATE_RENDER_TARGET;
    AcquireSRWLockExclusive(&g_texLock);
    ID3D12Resource* hdr = g_hdr;
    if (hdr && g_rightHdr && g_leftHdr && g_bbDesc.Width && EnsurePicture())
    {
        D3D12_RESOURCE_BARRIER b[2];
        Barrier(hdr, SRV, CS, &b[0]);
        Barrier(g_leftHdr, CS, CD, &b[1]);
        Barriers(l, 2, b);
        l->CopyResource(g_leftHdr, hdr);
        Barrier(hdr, CS, CD, &b[0]);
        Barrier(g_leftHdr, CD, CS, &b[1]);
        Barriers(l, 2, b);
        l->CopyResource(hdr, g_rightHdr);
        Barrier(hdr, CD, SRV, &b[0]);
        Barrier(g_picture, CS, RT, &b[1]);
        Barriers(l, 2, b);
        int mode = HudLayerMode();
        ID3D12Resource* hud = mode == HUD_HIDE || mode == HUD_WHOLE ? HudNow() : NULL;
        if (hud) HudHide(l, hud, Barriers);
        D3D12_CPU_DESCRIPTOR_HANDLE rtv = g_rtv->GetCPUDescriptorHandleForHeapStart();
        g_targets(l, 1, &rtv, TRUE, NULL);
        g_draw(l, v, inst, sv, si);
        g_targets(l, t_rec.n, t_rec.targets, t_rec.single, NULL);
        Barrier(g_picture, RT, CS, &b[0]);
        Barrier(hdr, SRV, CD, &b[1]);
        Barriers(l, 2, b);
        l->CopyResource(hdr, g_leftHdr);
        Barrier(hdr, CD, SRV, &b[0]);
        Barriers(l, 1, b);
        Render2Note('C', 0, 0, l);
        InterlockedExchange(&g_composed, 1);
        InterlockedIncrement(&g_statReplays);
        static bool told;
        if (!told) { told = true; LOG("eyes: the game's composite drawn again for the right eye (%u vertices)", v); }
    }
    ReleaseSRWLockExclusive(&g_texLock);
}

static void STDMETHODCALLTYPE DrawDetour(ID3D12GraphicsCommandList* l, UINT v, UINT inst, UINT sv, UINT si)
{
    GpuDraw(l);
    int hud = HudLayerMode();
    bool composite = (g_bothSeen || hud) && t_rec.list == l && IsComposite();
    if (composite && (hud == HUD_LIFT || hud == HUD_WHOLE || hud == HUD_OVER) && !g_hudDone)
    {
        if (ID3D12Resource* layer = HudNow()) { if (!InterlockedExchange(&g_hudDone, 1)) HudLift(l, layer, Barriers); }
        else InterlockedIncrement(&g_statNoHud);
    }
    g_draw(l, v, inst, sv, si);
    if (!composite || !g_bothSeen) return;
    if (!g_composed && Calm()) Compose(l, v, inst, sv, si);
    else InterlockedIncrement(&g_statAgain);
}

static void STDMETHODCALLTYPE DispatchDetour(ID3D12GraphicsCommandList* l, UINT x, UINT y, UINT z)
{
    if (OwnClouds()) ResolveClouds(l);
    GpuDispatch(l, false, x, y, z);
    g_dispatch(l, x, y, z);
    GpuDispatch(l, true, x, y, z);
}
static void STDMETHODCALLTYPE HeapsDetour(ID3D12GraphicsCommandList* l, UINT n, ID3D12DescriptorHeap* const* h)
{
    g_heaps(l, n, h);
    At(l);
    t_rec.heapN = n <= 2 ? n : 0;
    for (UINT i = 0; i < n && i < 2; i++) t_rec.heaps[i] = h[i];
    for (UINT i = 0; i < n; i++)
        if (h[i] && h[i]->GetDesc().Type == D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV)
        {
            At(l);
            t_rec.cpu = h[i]->GetCPUDescriptorHandleForHeapStart().ptr;
            t_rec.gpu = h[i]->GetGPUDescriptorHandleForHeapStart().ptr;
        }
}
static void Given(UINT i, uint8_t kind, UINT64 v)
{
    if (i >= 24) { t_rec.more = true; return; }
    t_rec.args[i].kind = kind;
    t_rec.args[i].v = v;
}
static void STDMETHODCALLTYPE TableDetour(ID3D12GraphicsCommandList* l, UINT i, D3D12_GPU_DESCRIPTOR_HANDLE h)
{
    At(l);
    if (i == 1) t_rec.table = h.ptr;
    Given(i, ARG_TABLE, h.ptr);
    g_table(l, i, h);
}
static void STDMETHODCALLTYPE RootDetour(ID3D12GraphicsCommandList* l, ID3D12RootSignature* r)
{
    At(l);
    if (r != t_rec.root) { memset(t_rec.args, 0, sizeof t_rec.args); t_rec.more = false; } /* (another signature: nothing given holds) */
    t_rec.root = r;
    g_root(l, r);
}
static void STDMETHODCALLTYPE CbvDetour(ID3D12GraphicsCommandList* l, UINT i, D3D12_GPU_VIRTUAL_ADDRESS a) { At(l); Given(i, ARG_CBV, a); g_cbv(l, i, a); }
static void STDMETHODCALLTYPE SrvDetour(ID3D12GraphicsCommandList* l, UINT i, D3D12_GPU_VIRTUAL_ADDRESS a) { At(l); Given(i, ARG_SRV, a); g_srv(l, i, a); }
static void STDMETHODCALLTYPE UavDetour(ID3D12GraphicsCommandList* l, UINT i, D3D12_GPU_VIRTUAL_ADDRESS a) { At(l); Given(i, ARG_UAV, a); g_uav(l, i, a); }
static void Constants(UINT i, UINT n, const void* d, UINT off)
{
    if (i >= 24 || off + n > 16) { t_rec.more = true; return; }
    auto& a = t_rec.args[i];
    if (a.kind != ARG_CONSTANTS) { memset(&a, 0, sizeof a); a.kind = ARG_CONSTANTS; }
    memcpy(a.c + off, d, (size_t)n * 4);
    if (off + n > a.n) a.n = (uint8_t)(off + n);
}
static void STDMETHODCALLTYPE ConstDetour(ID3D12GraphicsCommandList* l, UINT i, UINT v, UINT off) { At(l); Constants(i, 1, &v, off); g_const(l, i, v, off); }
static void STDMETHODCALLTYPE ConstsDetour(ID3D12GraphicsCommandList* l, UINT i, UINT n, const void* d, UINT off) { At(l); Constants(i, n, d, off); g_consts(l, i, n, d, off); }

/* the list methods: from a list of the game's device (they are the runtime's, shared by all lists) */
static void HookLists()
{
    if (InterlockedExchange(&g_hooked, 1)) return;
    ID3D12Device* dev = XrDevice();
    ID3D12CommandAllocator* alloc = NULL;
    ID3D12GraphicsCommandList* list = NULL;
    if (!dev || FAILED(dev->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, __uuidof(ID3D12CommandAllocator), (void**)&alloc)) ||
        FAILED(dev->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, alloc, NULL, __uuidof(ID3D12GraphicsCommandList), (void**)&list)))
    {
        if (alloc) alloc->Release();
        LOG("eyes: no command list to hook D3D12 from: the right eye not composed");
        return;
    }
    void** vt = *(void***)list;
    bool bad = g_hf->hook_ex(g_mod, (uintptr_t)vt[26], (void*)BarrierDetour, (void**)&g_barrier, 0) ||
               g_hf->hook_ex(g_mod, (uintptr_t)vt[46], (void*)TargetsDetour, (void**)&g_targets, 0) ||
               g_hf->hook_ex(g_mod, (uintptr_t)vt[10], (void*)ResetDetour, (void**)&g_reset, 0) ||
               g_hf->hook_ex(g_mod, (uintptr_t)vt[25], (void*)PsoDetour, (void**)&g_setPso, 0) ||
               g_hf->hook_ex(g_mod, (uintptr_t)vt[12], (void*)DrawDetour, (void**)&g_draw, 0);
    bool noClouds = g_hf->hook_ex(g_mod, (uintptr_t)vt[14], (void*)DispatchDetour, (void**)&g_dispatch, 0) ||
                    g_hf->hook_ex(g_mod, (uintptr_t)vt[28], (void*)HeapsDetour, (void**)&g_heaps, 0) ||
                    g_hf->hook_ex(g_mod, (uintptr_t)vt[31], (void*)TableDetour, (void**)&g_table, 0) ||
                    g_hf->hook_ex(g_mod, (uintptr_t)vt[29], (void*)RootDetour, (void**)&g_root, 0) ||
                    g_hf->hook_ex(g_mod, (uintptr_t)vt[33], (void*)ConstDetour, (void**)&g_const, 0) ||
                    g_hf->hook_ex(g_mod, (uintptr_t)vt[35], (void*)ConstsDetour, (void**)&g_consts, 0) ||
                    g_hf->hook_ex(g_mod, (uintptr_t)vt[37], (void*)CbvDetour, (void**)&g_cbv, 0) ||
                    g_hf->hook_ex(g_mod, (uintptr_t)vt[39], (void*)SrvDetour, (void**)&g_srv, 0) ||
                    g_hf->hook_ex(g_mod, (uintptr_t)vt[41], (void*)UavDetour, (void**)&g_uav, 0);
    list->Release();
    alloc->Release();
    LOG("eyes: the game's composite followed%s%s", bad ? " - NOT all hooked: the right eye not composed" : "", noClouds ? "; its clouds NOT: they smear as the head turns" : "");
}

/* ---- the render thread at each present ---- */

ID3D12Resource* EyesPicture() { return g_picture; }

ID3D12Resource* EyesRight()
{
    /* this frame's: both its DLSS runs, the right eye's HDR kept, composed */
    bool ok = g_picture && g_runs == 2 && g_keptFrame && g_composed;
    if (!ok) return NULL;
    InterlockedIncrement(&g_statShown);
    InterlockedExchange(&g_waiting, 0);
    InterlockedExchange(&g_fails, 0);
    return g_picture;
}

void EyesPresented()
{
    g_presents++;
    if ((g_bothSeen || HudLayerMode()) && !g_hooked && XrDevice()) HookLists();
    if (g_presents % 30 == 0 && InterlockedExchange(&g_cloudsWrites, 0) > 30 * 2 + 15 && g_cloudsKnown)
    {
        AcquireSRWLockExclusive(&g_texLock);
        g_cloudsShared = g_clouds[0].result;
        ForgetClouds();
        ReleaseSRWLockExclusive(&g_texLock);
        LOG("eyes: clouds: other passes use their texture too (volumetric clouds below the highest quality): left to the game, they smear as the head turns");
    }
    bool changed = false;
    for (int i = 0; i < 4; i++) { ID3D12Resource* b = XrBackBuffer(i); changed |= b != g_bbs[i]; g_bbs[i] = b; }
    if (g_bbs[0])
    {
        D3D12_RESOURCE_DESC d = g_bbs[0]->GetDesc();
        changed |= d.Width != g_bbDesc.Width || d.Height != g_bbDesc.Height;
        g_bbDesc = d;
    }
    if (changed)
    {
        ForgetComposite();
        char why[64];
        snprintf(why, sizeof why, "the back buffers changed (%llux%u)", (unsigned long long)g_bbDesc.Width, g_bbDesc.Height);
        Settle(why);
    }
    FramePresented();
    InterlockedExchange(&g_keptFrame, 0);
    InterlockedExchange(&g_composed, 0);
    InterlockedExchange(&g_hudDone, 0);
    HudPresented();
    RatePresented();
    for (auto& g : g_grave)
        if (g.r && g_presents - g.at > 8) { g.r->Release(); g.r = NULL; }
}

void EyesStats()
{
    HudStats();
    RateStats();
    LONG noHud = InterlockedExchange(&g_statNoHud, 0);
    if (noHud) LOG("eyes: the HUD's layer not seen for %ld composites", noHud);
    LONG draws = InterlockedExchange(&g_statDraws, 0), runs = InterlockedExchange(&g_statRuns, 0), own = InterlockedExchange(&g_statOwn, 0);
    LONG clouds = InterlockedExchange(&g_statClouds, 0);
    LONG again = InterlockedExchange(&g_statAgain, 0);
    LONG kept = InterlockedExchange(&g_statKept, 0), composed = InterlockedExchange(&g_statReplays, 0), shown = InterlockedExchange(&g_statShown, 0);
    LONG moved = InterlockedExchange(&g_statMoved, 0);
    if (!draws && clouds) LOG("eyes: by turns: in 10 s %s ran %ld times (%ld the right eye's own); clouds resolved on each eye's own %ld times, %ld with its own movement", StereoUpscaler(), runs, own, clouds, moved);
    if (draws || shown)
        LOG("eyes: in 10 s %ld frames drawn for both eyes; %s ran %ld times (%ld the right eye's own); the right eye kept %ld, composed %ld (and %ld more draws like it), to the headset %ld; clouds resolved on each eye's own %ld times",
            draws, StereoUpscaler(), runs, own, kept, composed, again, shown, clouds);
}
