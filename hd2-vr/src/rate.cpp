/* Fixed foveated rendering (foveation=, 0.39): the headset's lenses are sharp in their middle and soft at their edges, so the edges of
 * each eye's picture need not be drawn as finely. The GPU shades them coarser by itself - one colour for two by two pixels, further
 * out for four by four (D3D12's variable rate shading, tier 2: NVIDIA RTX and GTX 16, AMD RX 6000 and newer) - while edges of things
 * and the depth stay as fine as ever, and DLSS builds its picture from it as always.
 *
 * The mod gives the GPU a small map of the picture, a byte for each 16 x 16 pixels, and says when it counts: while the game draws the
 * things of its world - their colour, their normals and more at once, over a depth buffer, as big as the size it draws at - and at no
 * other time: the light laid on them, smoke, the sky, the HUD, shadows are left alone (the light in blocks was the first lab's: every
 * outline a staircase). (The game has its own use of the same thing, off since 0.35: it shades
 * what it takes for plain coarser wherever that is, in the middle of the view too - blocky smoke.)
 *
 * Both eyes' views go one after the other through the same lists and threads, each with its own middle: the map is changed between
 * them on the GPU's own time, at the runs of DLSS (as the clouds' last pictures are: eyes.cpp). */
#include "common.h"

/* how far from straight ahead (degrees) the picture is shaded in 2 x 2 and in 4 x 4 pixels, each level */
/* (0.39 first had light from 34 degrees: a user on a Quest 3 saw its circle, and the edges flickering outside it - a Quest 3's lenses are
 * sharp far out, and coarse shading moves with DLSS's jitter. Now light is only the outermost edge.) */
static const struct { float two, four; } kLevels[FOVEA_COUNT] = {{0, 0}, {44, 90}, {38, 90}, {32, 90}};

static SRWLOCK g_lock = SRWLOCK_INIT;
static ID3D12Resource* volatile g_map;      /* the map the GPU reads (rests as a shading rate source) */
static ID3D12Resource* g_maps;              /* the three it is filled from: the left eye's, the right one's, both eyes' (an upload buffer) */
static uint8_t* g_mem;
static UINT g_mapW, g_mapH, g_pitch, g_tile;
static bool g_four;                         /* the GPU knows 4 x 4 */
static volatile LONG g_state;               /* 0 not asked, 1 the GPU can, -1 not */
static volatile LONG g_on;                  /* this frame's view is play's, and a level is chosen */
static int g_renderW, g_renderH;            /* the size the game draws its world at */
static int g_madeLevel;
static Span g_span[3], g_made[3];           /* each view's reach; as the maps were made */
static bool g_fresh;                        /* the map holds nothing yet */
static volatile LONG g_statSet;
static int g_least = 3;                     /* a pass that draws things writes so many targets at once (colour, normal, ...) */
static struct { ID3D12Resource* r; uint32_t at; } g_old[8];
static uint32_t g_presents;

typedef void(STDMETHODCALLTYPE* ViewportsFn)(ID3D12GraphicsCommandList*, UINT, const D3D12_VIEWPORT*);
static ViewportsFn g_viewports;
typedef void(STDMETHODCALLTYPE* RateFn)(ID3D12GraphicsCommandList5*, D3D12_SHADING_RATE, const D3D12_SHADING_RATE_COMBINER*);
typedef void(STDMETHODCALLTYPE* MapFn)(ID3D12GraphicsCommandList5*, ID3D12Resource*);
static RateFn g_setRate;
static MapFn g_setMap;
static volatile LONG g_statGameRate, g_statGameMap, g_statNext;
static const D3D12_SHADING_RATE_COMBINER kByMap[2] = {D3D12_SHADING_RATE_COMBINER_PASSTHROUGH, D3D12_SHADING_RATE_COMBINER_OVERRIDE},
                                         kPlain[2] = {D3D12_SHADING_RATE_COMBINER_PASSTHROUGH, D3D12_SHADING_RATE_COMBINER_PASSTHROUGH};
static thread_local struct { ID3D12GraphicsCommandList* list; int w, h, targets; bool depth; int on; } t_rate; /* on: -1 not known */

static void At(ID3D12GraphicsCommandList* l)
{
    if (t_rate.list == l) return;
    t_rate = {l, 0, 0, 0, false, -1};
}
void RateReset(ID3D12GraphicsCommandList* l) { t_rate = {l, 0, 0, 0, false, 0}; } /* (a list begins at full rate) */

static void Update(ID3D12GraphicsCommandList* l)
{
    int want = g_on && g_map && t_rate.targets >= g_least && t_rate.depth && abs(t_rate.w - g_renderW) <= 1 && abs(t_rate.h - g_renderH) <= 1;
    if (want == t_rate.on || (!want && t_rate.on < 0 && !g_on)) return;
    t_rate.on = want;
    ID3D12GraphicsCommandList5* five = (ID3D12GraphicsCommandList5*)l; /* (one object: checked as the map was made) */
    g_setRate(five, D3D12_SHADING_RATE_1X1, want ? kByMap : kPlain);
    g_setMap(five, want ? (ID3D12Resource*)g_map : NULL);
    if (want) InterlockedIncrement(&g_statSet);
}
static volatile LONG g_labSee, g_seen[9][2]; /* lab: passes of the world's size by their targets, without and with a depth */
/* eyes.cpp, as a list binds its targets */
void RateTargets(ID3D12GraphicsCommandList* l, UINT n, bool depth)
{
    if (g_state <= 0) return;
    At(l);
    t_rate.targets = (int)n;
    t_rate.depth = depth;
    Update(l);
    if (g_labSee && g_on && abs(t_rate.w - g_renderW) <= 1) InterlockedIncrement(&g_seen[n < 9 ? n : 8][depth]);
}
static void STDMETHODCALLTYPE ViewportsDetour(ID3D12GraphicsCommandList* l, UINT n, const D3D12_VIEWPORT* v)
{
    g_viewports(l, n, v);
    if (g_state <= 0 || !n || !v) return;
    At(l);
    t_rate.w = (int)lroundf(v[0].Width);
    t_rate.h = (int)lroundf(v[0].Height);
    Update(l);
}

/* the engine sets rates too, its own use of them off or not: while the map counts, it stays */
static void STDMETHODCALLTYPE RateDetour(ID3D12GraphicsCommandList5* l, D3D12_SHADING_RATE rate, const D3D12_SHADING_RATE_COMBINER* how)
{
    InterlockedIncrement(&g_statGameRate);
    if (t_rate.list == l && t_rate.on == 1) g_setRate(l, D3D12_SHADING_RATE_1X1, kByMap);
    else g_setRate(l, rate, how);
}
static void STDMETHODCALLTYPE MapDetour(ID3D12GraphicsCommandList5* l, ID3D12Resource* map)
{
    InterlockedIncrement(&g_statGameMap);
    if (t_rate.list == l && t_rate.on == 1) return;
    g_setMap(l, map);
}

static void Later(ID3D12Resource* r)
{
    if (!r) return;
    for (auto& o : g_old)
        if (!o.r) { o.r = r; o.at = g_presents; return; }
}

static bool Ask()
{
    if (g_state) return g_state > 0;
    ID3D12Device* dev = XrDevice();
    if (!dev) return false;
    InterlockedExchange(&g_state, -1);
    D3D12_FEATURE_DATA_D3D12_OPTIONS6 o = {};
    if (FAILED(dev->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS6, &o, sizeof o)) || o.VariableShadingRateTier < D3D12_VARIABLE_SHADING_RATE_TIER_2 || !o.ShadingRateImageTileSize)
    { LOG("foveation: this graphics card cannot shade a picture's parts at rates of their own (tier %d): off", (int)o.VariableShadingRateTier); return false; }
    g_tile = o.ShadingRateImageTileSize;
    g_four = o.AdditionalShadingRatesSupported != FALSE;
    ID3D12CommandAllocator* alloc = NULL;
    ID3D12GraphicsCommandList* list = NULL;
    ID3D12GraphicsCommandList5* five = NULL;
    bool ok = SUCCEEDED(dev->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, __uuidof(ID3D12CommandAllocator), (void**)&alloc)) &&
        SUCCEEDED(dev->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, alloc, NULL, __uuidof(ID3D12GraphicsCommandList), (void**)&list)) &&
        SUCCEEDED(list->QueryInterface(__uuidof(ID3D12GraphicsCommandList5), (void**)&five)) && (void*)five == (void*)list &&
        !g_hf->hook_ex(g_mod, (uintptr_t)(*(void***)list)[77], (void*)RateDetour, (void**)&g_setRate, 0) &&
        !g_hf->hook_ex(g_mod, (uintptr_t)(*(void***)list)[78], (void*)MapDetour, (void**)&g_setMap, 0) &&
        !g_hf->hook_ex(g_mod, (uintptr_t)(*(void***)list)[21], (void*)ViewportsDetour, (void**)&g_viewports, 0);
    if (five) five->Release();
    if (list) { list->Close(); list->Release(); }
    if (alloc) alloc->Release();
    LOG("foveation: %s (maps of %u x %u pixels a byte%s)", ok ? "the graphics card can" : "its calls could not be followed: off", g_tile, g_tile, g_four ? ", up to 4 x 4" : ", up to 2 x 2");
    if (ok) InterlockedExchange(&g_state, 1);
    return ok;
}

static void Fill(int view, int level)
{
    const Span& s = g_span[view];
    float two = tanf(kLevels[level].two * kDeg), four = tanf(Clampf(kLevels[level].four, 0, 89) * kDeg);
    for (UINT y = 0; y < g_mapH; y++)
        for (UINT x = 0; x < g_mapW; x++)
        {
            float tx = fminf(((float)x + 0.5f) * (float)g_tile / (float)g_renderW, 1) * (s.l + s.r) - s.l, ty = s.t - fminf(((float)y + 0.5f) * (float)g_tile / (float)g_renderH, 1) * (s.t + s.b);
            float r = sqrtf(tx * tx + ty * ty);
            g_mem[(size_t)view * g_pitch * g_mapH + (size_t)y * g_pitch + x] = (uint8_t)(r < two ? D3D12_SHADING_RATE_1X1 : r < four || !g_four ? D3D12_SHADING_RATE_2X2 : D3D12_SHADING_RATE_4X4);
        }
}

static bool Make()
{
    ID3D12Device* dev = XrDevice();
    UINT w = ((UINT)g_renderW + g_tile - 1) / g_tile, h = ((UINT)g_renderH + g_tile - 1) / g_tile, pitch = (w + 255) & ~255u;
    Later(g_map);
    Later(g_maps);
    g_map = g_maps = NULL;
    g_mem = NULL;
    D3D12_HEAP_PROPERTIES heap = {D3D12_HEAP_TYPE_DEFAULT, D3D12_CPU_PAGE_PROPERTY_UNKNOWN, D3D12_MEMORY_POOL_UNKNOWN, 0, 0}, up = heap;
    up.Type = D3D12_HEAP_TYPE_UPLOAD;
    D3D12_RESOURCE_DESC d = {};
    d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    d.Width = w; d.Height = h; d.DepthOrArraySize = 1; d.MipLevels = 1;
    d.Format = DXGI_FORMAT_R8_UINT;
    d.SampleDesc.Count = 1;
    D3D12_RESOURCE_DESC b = {};
    b.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    b.Width = (UINT64)pitch * h * 3; b.Height = 1; b.DepthOrArraySize = 1; b.MipLevels = 1; b.SampleDesc.Count = 1;
    b.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    ID3D12Resource* map = NULL;
    if (FAILED(dev->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &d, D3D12_RESOURCE_STATE_COPY_DEST, NULL, __uuidof(ID3D12Resource), (void**)&map)) ||
        FAILED(dev->CreateCommittedResource(&up, D3D12_HEAP_FLAG_NONE, &b, D3D12_RESOURCE_STATE_GENERIC_READ, NULL, __uuidof(ID3D12Resource), (void**)&g_maps)) ||
        FAILED(g_maps->Map(0, NULL, (void**)&g_mem)))
    {
        if (map) map->Release();
        if (g_maps) g_maps->Release();
        g_maps = NULL;
        g_mem = NULL;
        InterlockedExchange(&g_state, -1);
        LOG("foveation: its maps could not be made: off");
        return false;
    }
    g_mapW = w; g_mapH = h; g_pitch = pitch;
    for (int v = 0; v < 3; v++) { Fill(v, g_cfg.foveation); g_made[v] = g_span[v]; }
    g_madeLevel = g_cfg.foveation;
    g_fresh = true;
    g_map = map;
    LOG("foveation: level %d: maps %ux%u for a world drawn at %dx%d (left eye's middle at %.0f%% across, %.0f%% down)", g_madeLevel, w, h, g_renderW, g_renderH,
        (double)(100 * g_span[0].l / (g_span[0].l + g_span[0].r)), (double)(100 * g_span[0].t / (g_span[0].t + g_span[0].b)));
    return true;
}

/* The game thread, each frame: play's views (the left eye's reach, the right one's, one picture's for both) or none of them. */
void RateFrame(bool play, const Span* left, const Span* right, const Span* both)
{
    bool want = play && g_cfg.foveation > 0 && g_cfg.foveation < FOVEA_COUNT && Ask();
    int w = 0, h = 0;
    want = want && StereoRenderSize(&w, &h);
    if (!want) { InterlockedExchange(&g_on, 0); return; }
    AcquireSRWLockExclusive(&g_lock);
    g_span[2] = *both;
    if (left && right) { g_span[0] = *left; g_span[1] = *right; }
    else if (!g_map) g_span[0] = g_span[1] = *both;
    auto off = [](const Span& a, const Span& b) { return fabsf(a.l - b.l) + fabsf(a.r - b.r) + fabsf(a.b - b.b) + fabsf(a.t - b.t) > 0.05f; };
    bool again = !g_map || w != g_renderW || h != g_renderH || g_madeLevel != g_cfg.foveation;
    for (int v = 0; v < 3; v++) again |= off(g_span[v], g_made[v]);
    if (again) { g_renderW = w; g_renderH = h; want = Make(); }
    ReleaseSRWLockExclusive(&g_lock);
    InterlockedExchange(&g_on, want ? 1 : 0);
}

/* A run of DLSS, on the game's list: the view after it is this one (0 the left eye's, 1 the right one's, 2 one for both). */
void RateNext(ID3D12GraphicsCommandList* l, int view)
{
    if (!g_on || g_state <= 0) return;
    AcquireSRWLockExclusive(&g_lock);
    if (g_map && g_maps)
    {
        InterlockedIncrement(&g_statNext);
        D3D12_RESOURCE_BARRIER b;
        if (!g_fresh) { Barrier(g_map, D3D12_RESOURCE_STATE_SHADING_RATE_SOURCE, D3D12_RESOURCE_STATE_COPY_DEST, &b); l->ResourceBarrier(1, &b); }
        g_fresh = false;
        D3D12_TEXTURE_COPY_LOCATION to = {}, from = {};
        to.pResource = g_map; to.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        from.pResource = g_maps; from.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        from.PlacedFootprint.Offset = (UINT64)view * g_pitch * g_mapH;
        from.PlacedFootprint.Footprint = {DXGI_FORMAT_R8_UINT, g_mapW, g_mapH, 1, g_pitch};
        l->CopyTextureRegion(&to, 0, 0, 0, &from, NULL);
        Barrier(g_map, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_SHADING_RATE_SOURCE, &b);
        l->ResourceBarrier(1, &b);
    }
    ReleaseSRWLockExclusive(&g_lock);
}

void RatePresented()
{
    g_presents++;
    for (auto& o : g_old)
        if (o.r && g_presents - o.at > 8) { o.r->Release(); o.r = NULL; }
}
void RateStats()
{
    LONG n = InterlockedExchange(&g_statSet, 0);
    LONG next = InterlockedExchange(&g_statNext, 0), rates = InterlockedExchange(&g_statGameRate, 0), maps = InterlockedExchange(&g_statGameMap, 0);
    if (n) LOG("foveation: level %d, the map bound %ld times in 10 s, filled %ld; the game set a rate of its own %ld times, a map %ld", g_cfg.foveation, n, next, rates, maps);
}
void RateLab(int least)
{
    g_least = least;
    InterlockedExchange(&g_labSee, 1);
    char s[300];
    int k = 0;
    for (int n = 0; n < 9; n++)
        for (int d = 0; d < 2; d++)
            if (LONG c = InterlockedExchange(&g_seen[n][d], 0)) k += snprintf(s + k, sizeof s - (size_t)k, " %d%s: %ld;", n, d ? " + depth" : "", c);
    LOG("lab: foveation: passes of %d targets and more; bound since the last time, by how many:%s", least, k ? s : " not counted yet");
}
