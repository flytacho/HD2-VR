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

static struct
{
    uint32_t unit;     /* a second instance of the VR camera's unit, in `world` */
    uintptr_t camera;  /* its camera object */
    void* world;
    uint32_t frames;   /* frames since it was made */
    double retryAt;    /* (a failed spawn: not again before) */
} g_right;
static bool g_both;                /* this frame's VR view: both eyes (decided anew each frame) */
static ID3D12Resource* g_cloudsShared; /* (below: the clouds) a texture of theirs that other passes write too; only compared */
static volatile LONG g_bothSeen;   /* the last VR view sent to the renderer was drawn for both eyes */
static volatile LONG g_statDraws;  /* frames drawn for both eyes */
static volatile LONG g_waiting;    /* ... since the headset last got a right eye */
static double g_offUntil;          /* no right eye came (no DLSS): one picture until then */
static volatile LONG g_fails;      /* ... how many times since the last right eye */

/* The right eye's camera, made in the world when wanted; used from 10 frames on (the renderer learns of a camera from
 * the game thread's messages: drawn through in the frame it was made, the game crashed). */
static bool RightCamera(void* world)
{
    void* unit = g_right.unit && g_right.world == world ? g_eng.unitFromHandle(g_right.unit) : NULL;
    if (unit)
    {
        if (!g_right.camera && (g_right.camera = GameFindCameraObject(unit)) != 0)
            LOG("eyes: the right eye's camera object %llx", (unsigned long long)g_right.camera);
        return g_right.camera && ++g_right.frames > 10;
    }
    double now = NowSeconds();
    if (g_right.world == world && now < g_right.retryAt) return false;
    g_right = {};
    g_right.world = world;
    g_right.retryAt = now + 2.0;
    uint32_t vr = GameCameraUnit();
    HfFn_UnitResourceName name = hf_fn_UnitResourceName(g_mod);
    if (!name) name = (HfFn_UnitResourceName)(Exe() + 0x1FC120); /* (not resolved by its name: its known place) */
    HfFn_WorldSpawnUnit spawn = hf_fn_WorldSpawnUnit(g_mod);
    if (!vr || !spawn) return false;
    uint64_t resource = name(vr), none = 0;
    static const float identity[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    void* made = spawn(world, &resource, &none, identity, 0, 0, 1, 0);
    if (made) g_hf->read((uintptr_t)made + 8, &g_right.unit, 4);
    LOG("eyes: the right eye's camera: unit %08x made from the VR camera's resource %016llx", g_right.unit, (unsigned long long)resource);
    return false;
}

static bool g_drewBoth;
void EyesIdle()
{
    /* (a frame whose VR view was not drawn at all - the launch's film - is not drawn for both eyes either) */
    if (!g_drewBoth) InterlockedExchange(&g_bothSeen, 0);
    g_both = g_drewBoth = false;
}

static uint32_t g_presents;
static volatile LONG g_ranAt;      /* the present DLSS last ran for */

void EyesPrepare(void* world) { if (world) RightCamera(world); }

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
            LOG("eyes: 90 frames drawn for both eyes and no right eye came (DLSS %s): one picture for both (mono) for %d s", dlss ? "runs" : "does NOT run", fails < 4 ? 3 : 20);
        if (!dlss && play) GraphicsRepair();
    }
    g_both = want && world && now >= g_offUntil && RightCamera(world);
    *unit = g_both ? g_right.unit : 0;
    *camera = g_both ? g_right.camera : 0;
    return g_both;
}

/* ---- which frame the renderer is at ----
 *
 * The game thread sends the renderer a frame's views (the right eye's, then the left's; or the one), the renderer runs
 * DLSS for them in that order and presents the frame. The runs say which frame a present shows, and so which head pose its
 * picture was drawn with. The clock does not: the renderer is mostly done before the game thread's next step ends, and now
 * and then not. (Up to 0.25 the pose was chosen by comparing the picture's sideways shift with the head's turns. A headset
 * session had it wrong 14 times, for 1 to 45 s each: the whole view swam with the head.) */
struct Posted { uint32_t serial; bool both; }; /* the pose's push (xr.cpp) */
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
    g_posted[n & 63] = {serial, both};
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

/* render-world(world, camera object, viewport, clear colour (optional), shading environment, ...) */
static void* RenderWorldDetour(void* world, void* camera, void* viewport, void* a4, void* env, void* a6, void* a7, void* a8)
{
    bool vr = world == g_eng.mainWorld() && (uintptr_t)camera == GameCameraObject();
    if (vr) Render2Note('V', g_both, 0, NULL);
    if (g_renderLogs < 16 && InterlockedIncrement(&g_renderLogs) <= 16)
        LOG("eyes: render: world %p (main %p), camera %p%s, viewport %p, env %p; called from %p", world, g_eng.mainWorld(), camera,
            vr ? " (the VR camera)" : "", viewport, env, __builtin_return_address(0));
    if (vr)
    {
        bool both = g_both && g_right.camera && g_right.world == world && g_eng.unitFromHandle(g_right.unit);
        g_drewBoth = both;
        InterlockedExchange(&g_bothSeen, both ? 1 : 0);
        Post(both);
        if (both)
        {
            g_renderWorld(world, (void*)g_right.camera, viewport, a4, env, a6, a7, a8);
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
static ID3D12Resource* volatile g_hud; /* the game's HUD layer (not kept), as last seen made readable for the composite ... */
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

void EyesDlssMade(int (*create)(ID3D12GraphicsCommandList*, int, void*, void**), ID3D12GraphicsCommandList* list, int feature, void* params, void* handle)
{
    if (feature != 1 || !handle || !create) return; /* (1: super sampling) */
    void* old = InterlockedExchangePointer((void* volatile*)&g_rightDlss, NULL);
    if (old) LOG("eyes: the right eye's DLSS was still there as the game made its own again");
    void* own = NULL;
    int r = create(list, feature, params, &own);
    g_gameDlss = handle;
    g_rightDlss = r == 1 ? own : NULL;
    LOG("eyes: the right eye's own DLSS made beside the game's (%p): %p (result %x)", handle, own, (unsigned)r);
}

void EyesDlssReleased(int (*release)(void*), void* handle)
{
    if (!handle || handle != g_gameDlss) return;
    g_gameDlss = NULL;
    /* the engine makes its textures again: none of the old ones is to be touched */
    ForgetComposite();
    AcquireSRWLockExclusive(&g_texLock);
    g_cloudsShared = NULL;
    ForgetClouds();
    g_hdr = NULL;
    g_hud = NULL;
    ReleaseSRWLockExclusive(&g_texLock);
    void* own = InterlockedExchangePointer((void* volatile*)&g_rightDlss, NULL);
    if (own && release) release(own);
    LOG("eyes: the game let its DLSS go; the right eye's too");
}

/* the right eye's HDR off DLSS's output (in UNORDERED_ACCESS for a run), on the game's list before the left eye's run */
static void KeepRight(ID3D12GraphicsCommandList* list, ID3D12Resource* out)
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
        Barrier(out, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE, &b[0]);
        Barrier(g_rightHdr, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COPY_DEST, &b[1]);
        Barriers(list, 2, b);
        list->CopyResource(g_rightHdr, out);
        Barrier(out, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, &b[0]);
        Barrier(g_rightHdr, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COPY_SOURCE, &b[1]);
        Barriers(list, 2, b);
        g_hdr = out;
        InterlockedExchange(&g_keptFrame, 1);
        InterlockedIncrement(&g_statKept);
    }
    ReleaseSRWLockExclusive(&g_texLock);
}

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
 * that often, it is left to the game. */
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
    InterlockedIncrement(&g_statClouds);
}

/* between two views, on the game's list: what the eye `done` resolved put aside, the other eye's last put where the next
 * resolve reads it */
static void SwapClouds(ID3D12GraphicsCommandList* list, int done)
{
    const D3D12_RESOURCE_STATES CS = D3D12_RESOURCE_STATE_COPY_SOURCE, CD = D3D12_RESOURCE_STATE_COPY_DEST;
    AcquireSRWLockExclusive(&g_texLock);
    int next = 1 - done;
    if (g_cloudsKnown && (LONG)g_presents - g_cloudsSeen <= 1)
    {
        bool fresh = g_cloudsKept[next] && g_presents - g_cloudsKept[next] <= 2; /* (else: this eye's, for a start) */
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

void* EyesOnDlss(ID3D12GraphicsCommandList* list, void* handle, ID3D12Resource* output)
{
    if (!handle || handle != g_gameDlss || !list) return handle;
    bool both = false;
    int k = NextRun(&both);
    InterlockedIncrement(&g_statRuns);
    Render2TraceDlss(list, k);
    if (k == (both ? 2 : 1)) Render2DumpAt(list);
    Render2Note('D', (uint32_t)k, 0, list);
    if (!both) return handle;
    /* a frame drawn for both eyes runs the game's DLSS twice: the right eye's first (with its own), then the left's */
    void* own = g_rightDlss;
    if (k == 1) SwapClouds(list, 1);
    if (k == 1 && own) { InterlockedIncrement(&g_statOwn); return own; }
    if (k == 2 && output) { KeepRight(list, output); SwapClouds(list, 0); }
    return handle;
}

/* ---- the render thread: the composite drawn again for the right eye ---- */

typedef void(STDMETHODCALLTYPE* TargetsFn)(ID3D12GraphicsCommandList*, UINT, const D3D12_CPU_DESCRIPTOR_HANDLE*, BOOL, const D3D12_CPU_DESCRIPTOR_HANDLE*);
typedef void(STDMETHODCALLTYPE* DrawFn)(ID3D12GraphicsCommandList*, UINT, UINT, UINT, UINT);
typedef void(STDMETHODCALLTYPE* DispatchFn)(ID3D12GraphicsCommandList*, UINT, UINT, UINT);
typedef void(STDMETHODCALLTYPE* HeapsFn)(ID3D12GraphicsCommandList*, UINT, ID3D12DescriptorHeap* const*);
typedef void(STDMETHODCALLTYPE* TableFn)(ID3D12GraphicsCommandList*, UINT, D3D12_GPU_DESCRIPTOR_HANDLE);
static TargetsFn g_targets;
static DrawFn g_draw;
static DispatchFn g_dispatch;
static HeapsFn g_heaps;
static TableFn g_table;
typedef HRESULT(STDMETHODCALLTYPE* ResetFn)(ID3D12GraphicsCommandList*, ID3D12CommandAllocator*, ID3D12PipelineState*);
typedef void(STDMETHODCALLTYPE* PsoFn)(ID3D12GraphicsCommandList*, ID3D12PipelineState*);
static ResetFn g_reset;
static PsoFn g_setPso;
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
    return g_reset(l, a, p);
}
static void STDMETHODCALLTYPE PsoDetour(ID3D12GraphicsCommandList* l, ID3D12PipelineState* p)
{
    At(l);
    t_rec.pso = p;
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
            d.Width != g_bbDesc.Width || d.Height != g_bbDesc.Height || d.MipLevels != 1) continue;
        g_hud = b[i].Transition.pResource;
        InterlockedExchange(&g_hudAt, (LONG)g_presents);
        return;
    }
}
/* (NULL: not seen this frame or the last) */
static ID3D12Resource* HudNow() { return (LONG)g_presents - g_hudAt <= 1 ? g_hud : NULL; }

static void STDMETHODCALLTYPE BarrierDetour(ID3D12GraphicsCommandList* l, UINT n, const D3D12_RESOURCE_BARRIER* b)
{
    if ((g_bothSeen || HudLayerMode()) && b && n)
    {
        At(l);
        if (g_bothSeen) SeeClouds(l, n, b);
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
    g_targets(l, n, rts, single, ds);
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
        ID3D12Resource* hud = HudLayerMode() == HUD_HIDE ? HudNow() : NULL;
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
    int hud = HudLayerMode();
    bool composite = (g_bothSeen || hud) && t_rec.list == l && IsComposite();
    if (composite && hud == HUD_LIFT && !g_hudDone)
    {
        if (ID3D12Resource* layer = HudNow()) { if (!InterlockedExchange(&g_hudDone, 1)) HudLift(l, layer, Barriers); }
        else InterlockedIncrement(&g_statNoHud);
    }
    g_draw(l, v, inst, sv, si);
    if (!composite || !g_bothSeen) return;
    if (!g_composed) Compose(l, v, inst, sv, si);
    else InterlockedIncrement(&g_statAgain);
}

static void STDMETHODCALLTYPE DispatchDetour(ID3D12GraphicsCommandList* l, UINT x, UINT y, UINT z)
{
    if (g_bothSeen) ResolveClouds(l);
    g_dispatch(l, x, y, z);
}
static void STDMETHODCALLTYPE HeapsDetour(ID3D12GraphicsCommandList* l, UINT n, ID3D12DescriptorHeap* const* h)
{
    g_heaps(l, n, h);
    for (UINT i = 0; i < n; i++)
        if (h[i] && h[i]->GetDesc().Type == D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV)
        {
            At(l);
            t_rec.cpu = h[i]->GetCPUDescriptorHandleForHeapStart().ptr;
            t_rec.gpu = h[i]->GetGPUDescriptorHandleForHeapStart().ptr;
        }
}
static void STDMETHODCALLTYPE TableDetour(ID3D12GraphicsCommandList* l, UINT i, D3D12_GPU_DESCRIPTOR_HANDLE h)
{
    if (i == 1 && t_rec.list == l) t_rec.table = h.ptr;
    g_table(l, i, h);
}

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
                    g_hf->hook_ex(g_mod, (uintptr_t)vt[31], (void*)TableDetour, (void**)&g_table, 0);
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
    if (changed) ForgetComposite();
    FramePresented();
    InterlockedExchange(&g_keptFrame, 0);
    InterlockedExchange(&g_composed, 0);
    InterlockedExchange(&g_hudDone, 0);
    HudPresented();
    for (auto& g : g_grave)
        if (g.r && g_presents - g.at > 8) { g.r->Release(); g.r = NULL; }
}

void EyesStats()
{
    HudStats();
    LONG noHud = InterlockedExchange(&g_statNoHud, 0);
    if (noHud) LOG("eyes: the HUD's layer not seen for %ld composites", noHud);
    LONG draws = InterlockedExchange(&g_statDraws, 0), runs = InterlockedExchange(&g_statRuns, 0), own = InterlockedExchange(&g_statOwn, 0);
    LONG clouds = InterlockedExchange(&g_statClouds, 0);
    LONG again = InterlockedExchange(&g_statAgain, 0);
    LONG kept = InterlockedExchange(&g_statKept, 0), composed = InterlockedExchange(&g_statReplays, 0), shown = InterlockedExchange(&g_statShown, 0);
    if (draws || shown)
        LOG("eyes: in 10 s %ld frames drawn for both eyes; DLSS ran %ld times (%ld the right eye's own); the right eye kept %ld, composed %ld (and %ld more draws like it), to the headset %ld; clouds resolved on each eye's own %ld times",
            draws, runs, own, kept, composed, again, shown, clouds);
}
