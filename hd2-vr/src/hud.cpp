/* The HUD in VR (hud= in hd2vr.ini; F1 the next way).
 *
 * The game draws its HUD into a layer of its own, the size of the picture, and the composite (eyes.cpp) lays it over the
 * view. In a headset that puts it at the edges of a 100 degree picture - where the lenses blur, and half of it out of sight -
 * and at the same place in both eyes, so it looks endlessly far away, through your own hands.
 *
 * All of it but what belongs to a place in the world (markers, names, what E picks up) stands along the top and the bottom:
 * health, stims, grenades and magazines, the compass, the objectives, stamina, hints; on the ship its name, your level and
 * the orders. So those two bands are taken off the layer just before the composite, as they are, and shown again as six quads
 * of their own (xr.cpp): on a helmet's visor (hud=0), an arm's length away in the middle of the view, coming a little after
 * the head as a thing with weight does; or beside the map on the left forearm (hud=1). hud=2 leaves the HUD to the game.
 * Nothing of it is made by the mod: what the game adds - a vehicle's armour, a new weapon's gauge - is there too.
 *
 * At the war table (HUD_WHOLE, 0.37) the whole layer is lifted instead - the game's cards, the planet's and the mission's,
 * its pointer and its prompts, all see-through where it drew nothing - and shown as a sheet of its own standing over the
 * table (xr.cpp: in the menus' screen, in place of the game's picture), the real globe through it: no window.
 *
 * With 3D on each eye has a picture of its own reach (HUD_OVER, 0.39): the middle of the left eye's is not the middle of the right
 * one's, and one layer laid over both would stand double. So all of it is taken off, and what lies between the bands - the
 * markers, the names, the hits - stands once over the view, far away, where the game drew it (xr.cpp).
 *
 * On the gun itself: its rounds, or its heat, from the game's own numbers (weapons.cpp). */
#include "common.h"
#include "draw.h"

/* ---- the layer (the render thread's recording threads) ----
 *
 * It is drawn with four samples a pixel, and the composite's shader reads them as they are. A copy cannot: the GPU's runtime ends
 * the game for it (0.28's first session). So it is resolved into a plain picture first, and the bands are taken from that. */

static const float kBand = 0.17f;       /* each band's height, of the picture's */
enum { P_TOP_LEFT, P_TOP, P_TOP_RIGHT, P_BOTTOM_LEFT, P_BOTTOM, P_BOTTOM_RIGHT, PARTS };
static const struct { float x0, x1; bool bottom; const char* name; } kParts[PARTS] = {
    {0, 0.30f, false, "top left"}, {0.30f, 0.70f, false, "top"}, {0.70f, 1, false, "top right"},
    {0, 0.30f, true, "bottom left"}, {0.30f, 0.70f, true, "bottom"}, {0.70f, 1, true, "bottom right"}};

static volatile LONG g_mode;            /* HUD_LEAVE, HUD_LIFT, HUD_HIDE, HUD_WHOLE, HUD_OVER */
void HudLayer(int mode) { InterlockedExchange(&g_mode, mode); }
int HudLayerMode() { return g_mode; }

/* the two bands, one above the other */
static int BandRows(int h) { return (int)lroundf((float)h * kBand); }
void HudBandsSize(int w, int h, int* bw, int* bh) { *bw = w; *bh = 2 * BandRows(h); }

static SRWLOCK g_lock = SRWLOCK_INIT;
static ID3D12Resource* g_bands;         /* (rests in COPY_SOURCE) */
static ID3D12Resource* g_flat;          /* the layer resolved, if it has more than one sample (rests in COPY_SOURCE) */
static int g_layerW, g_layerH;          /* the layer they were taken from */
static UINT g_samples;
static ID3D12DescriptorHeap* g_rtv;
static volatile LONG g_lifted;          /* this present's frame */
static ID3D12Resource* g_whole;         /* HUD_WHOLE, HUD_OVER: the whole layer, resolved (rests in COPY_SOURCE); made when first wanted */
static volatile LONG g_wholeLifted;     /* ... this present's frame */
static volatile LONG g_wipeList;        /* the stratagem list too, down the left side (below the band) */
static struct { ID3D12Resource* r; uint32_t at; } g_old[8]; /* let go once the GPU is done with them */
static uint32_t g_presents;

/* A look at what was lifted, now and then, for the log - and the first one before anything is shown: a layer that is not
 * see-through where it is empty (another build of the game) is left as it is. */
static ID3D12Resource* g_lookBuf;
static D3D12_PLACED_SUBRESOURCE_FOOTPRINT g_lookFp;
static UINT64 g_lookSize;
static volatile LONG g_lookState;       /* 0 none, 1 wanted, 2 copied */
static uint32_t g_lookAt;
static double g_nextLook;
static volatile LONG g_trust;           /* 0 not looked yet, 1 see-through, -1 not */
static volatile LONG g_picture;         /* (F12) the next look goes to a file too */
void HudLookNow() { g_nextLook = 0; InterlockedExchange(&g_picture, 1); }
bool HudSeeThrough() { return g_trust >= 0; }
bool HudTrusted() { return g_trust == 1; }
bool HudListUp() { return g_wipeList != 0; }
float HudBand() { return kBand; }

static void Later(ID3D12Resource* r)
{
    if (!r) return;
    for (auto& o : g_old)
        if (!o.r) { o.r = r; o.at = g_presents; return; }
}
static ID3D12Resource* Make(D3D12_HEAP_TYPE type, const D3D12_RESOURCE_DESC& d, D3D12_RESOURCE_STATES state)
{
    ID3D12Device* dev = XrDevice();
    D3D12_HEAP_PROPERTIES heap = {type, D3D12_CPU_PAGE_PROPERTY_UNKNOWN, D3D12_MEMORY_POOL_UNKNOWN, 0, 0};
    ID3D12Resource* r = NULL;
    if (!dev || FAILED(dev->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &d, state, NULL, __uuidof(ID3D12Resource), (void**)&r))) return NULL;
    return r;
}
/* HUD_WHOLE, HUD_OVER: the whole layer's copy, made when first wanted (20 MB) */
static void MakeWhole(int w, int h)
{
    if ((g_mode != HUD_WHOLE && g_mode != HUD_OVER) || g_whole) return;
    D3D12_RESOURCE_DESC d = {};
    d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    d.Width = (UINT64)w; d.Height = (UINT)h; d.DepthOrArraySize = 1; d.MipLevels = 1;
    d.Format = DXGI_FORMAT_R8G8B8A8_TYPELESS;
    d.SampleDesc.Count = 1;
    g_whole = Make(D3D12_HEAP_TYPE_DEFAULT, d, D3D12_RESOURCE_STATE_COPY_SOURCE);
    LOG("hud: the whole layer %dx%d for %s: %s", w, h, g_mode == HUD_OVER ? "the view's middle" : "the war table's sheet", g_whole ? "ok" : "NOT made");
}
static bool Ready(const D3D12_RESOURCE_DESC& layer)
{
    ID3D12Device* dev = XrDevice();
    if (!dev) return false;
    if (!g_rtv)
    {
        D3D12_DESCRIPTOR_HEAP_DESC hd = {D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 1, D3D12_DESCRIPTOR_HEAP_FLAG_NONE, 0};
        if (FAILED(dev->CreateDescriptorHeap(&hd, __uuidof(ID3D12DescriptorHeap), (void**)&g_rtv))) { g_rtv = NULL; return false; }
    }
    int w = (int)layer.Width, h = (int)layer.Height, bw, bh;
    if (g_bands && g_layerW == w && g_layerH == h && g_samples == layer.SampleDesc.Count)
    {
        MakeWhole(w, h);
        return g_samples == 1 || g_flat;
    }
    HudBandsSize(w, h, &bw, &bh);
    Later(g_bands);
    Later(g_lookBuf);
    Later(g_flat);
    Later(g_whole);
    g_flat = NULL;
    g_whole = NULL;
    D3D12_RESOURCE_DESC d = {};
    d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    d.Width = (UINT64)bw; d.Height = (UINT)bh; d.DepthOrArraySize = 1; d.MipLevels = 1;
    d.Format = DXGI_FORMAT_R8G8B8A8_TYPELESS;
    d.SampleDesc.Count = 1;
    g_bands = Make(D3D12_HEAP_TYPE_DEFAULT, d, D3D12_RESOURCE_STATE_COPY_SOURCE);
    g_samples = layer.SampleDesc.Count;
    if (g_samples > 1)
    {
        D3D12_RESOURCE_DESC flat = d;
        flat.Height = (UINT)h;
        g_flat = Make(D3D12_HEAP_TYPE_DEFAULT, flat, D3D12_RESOURCE_STATE_COPY_SOURCE);
    }
    dev->GetCopyableFootprints(&d, 0, 1, 0, &g_lookFp, NULL, NULL, &g_lookSize);
    D3D12_RESOURCE_DESC b = {};
    b.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    b.Width = g_lookSize; b.Height = 1; b.DepthOrArraySize = 1; b.MipLevels = 1; b.SampleDesc.Count = 1;
    b.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    g_lookBuf = Make(D3D12_HEAP_TYPE_READBACK, b, D3D12_RESOURCE_STATE_COPY_DEST);
    g_layerW = w;
    g_layerH = h;
    InterlockedExchange(&g_lookState, 0);
    g_nextLook = 0;
    bool ok = g_bands && (g_samples == 1 || g_flat);
    if (ok) MakeWhole(w, h);
    LOG("hud: the game's HUD layer %dx%d, %u sample(s) a pixel, its bands %dx%d: %s", w, h, g_samples, bw, bh, ok ? "ok" : "NOT made");
    return ok;
}

static const D3D12_RESOURCE_STATES kRead = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
static void Wipe(ID3D12GraphicsCommandList* l, ID3D12Resource* layer, const D3D12_RECT* rects, UINT n)
{
    D3D12_RENDER_TARGET_VIEW_DESC v = {};
    v.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    v.ViewDimension = g_samples > 1 ? D3D12_RTV_DIMENSION_TEXTURE2DMS : D3D12_RTV_DIMENSION_TEXTURE2D;
    D3D12_CPU_DESCRIPTOR_HANDLE h = g_rtv->GetCPUDescriptorHandleForHeapStart();
    XrDevice()->CreateRenderTargetView(layer, &v, h);
    static const float none[4] = {0, 0, 0, 0};
    l->ClearRenderTargetView(h, none, n, rects);
}

/* On the game's list, just before its composite: the bands copied off the layer (a shader resource there) and wiped from it. */
void HudLift(ID3D12GraphicsCommandList* l, ID3D12Resource* layer, HudBarriersFn barriers)
{
    const D3D12_RESOURCE_STATES CS = D3D12_RESOURCE_STATE_COPY_SOURCE, CD = D3D12_RESOURCE_STATE_COPY_DEST, RT = D3D12_RESOURCE_STATE_RENDER_TARGET;
    AcquireSRWLockExclusive(&g_lock);
    D3D12_RESOURCE_DESC d = layer->GetDesc();
    if (Ready(d))
    {
        bool show = g_trust == 1;
        int w = g_layerW, h = g_layerH, rows = BandRows(h);
        D3D12_RESOURCE_BARRIER b[2];
        ID3D12Resource* plain = layer;
        D3D12_RESOURCE_STATES was = CS; /* the layer's, once copied */
        if (g_samples > 1)
        {
            plain = g_flat;
            was = D3D12_RESOURCE_STATE_RESOLVE_SOURCE;
            Barrier(layer, kRead, was, &b[0]);
            Barrier(g_flat, CS, D3D12_RESOURCE_STATE_RESOLVE_DEST, &b[1]);
            barriers(l, 2, b);
            l->ResolveSubresource(g_flat, 0, layer, 0, DXGI_FORMAT_R8G8B8A8_UNORM);
            Barrier(g_flat, D3D12_RESOURCE_STATE_RESOLVE_DEST, CS, &b[0]);
        }
        else Barrier(layer, kRead, CS, &b[0]);
        if (g_mode == HUD_WHOLE)
        {
            /* the whole layer as it is (nothing wiped: the game's own picture of the table is not shown) */
            if (g_whole)
            {
                Barrier(g_whole, CS, CD, &b[1]);
                barriers(l, 2, b);
                l->CopyResource(g_whole, plain);
                Barrier(layer, was, kRead, &b[0]);
                Barrier(g_whole, CD, CS, &b[1]);
                barriers(l, 2, b);
                InterlockedExchange(&g_wholeLifted, 1);
            }
            else
            {
                barriers(l, 1, b);
                Barrier(layer, was, kRead, &b[0]);
                barriers(l, 1, b);
            }
            ReleaseSRWLockExclusive(&g_lock);
            return;
        }
        Barrier(g_bands, CS, CD, &b[1]);
        barriers(l, 2, b);
        D3D12_TEXTURE_COPY_LOCATION to = {}, from = {};
        to.pResource = g_bands; to.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        from.pResource = plain; from.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        D3D12_BOX top = {0, 0, 0, (UINT)w, (UINT)rows, 1}, bottom = {0, (UINT)(h - rows), 0, (UINT)w, (UINT)h, 1};
        l->CopyTextureRegion(&to, 0, 0, 0, &from, &top);
        l->CopyTextureRegion(&to, 0, (UINT)rows, 0, &from, &bottom);
        bool over = g_mode == HUD_OVER && show && g_whole;
        if (over)
        {
            D3D12_RESOURCE_BARRIER w0;
            Barrier(g_whole, CS, CD, &w0);
            barriers(l, 1, &w0);
            l->CopyResource(g_whole, plain);
            Barrier(g_whole, CD, CS, &w0);
            barriers(l, 1, &w0);
        }
        Barrier(layer, was, show ? RT : kRead, &b[0]);
        Barrier(g_bands, CD, CS, &b[1]);
        barriers(l, 2, b);
        if (g_lookState == 1 && g_lookBuf)
        {
            D3D12_TEXTURE_COPY_LOCATION buf = {}, bands = {};
            buf.pResource = g_lookBuf; buf.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT; buf.PlacedFootprint = g_lookFp;
            bands.pResource = g_bands; bands.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
            l->CopyTextureRegion(&buf, 0, 0, 0, &bands, NULL);
            g_lookAt = g_presents;
            InterlockedExchange(&g_lookState, 2);
        }
        if (show)
        {
            D3D12_RECT rects[3] = {{0, 0, w, rows}, {0, h - rows, w, h}, {0, rows, (LONG)((float)w * kParts[P_TOP_LEFT].x1), (LONG)((float)h * 0.75f)}};
            Wipe(l, layer, over ? NULL : rects, over ? 0 : g_wipeList ? 3 : 2);
            if (over) InterlockedExchange(&g_wholeLifted, 1);
            Barrier(layer, RT, kRead, &b[0]);
            barriers(l, 1, b);
            InterlockedExchange(&g_lifted, 1);
        }
    }
    ReleaseSRWLockExclusive(&g_lock);
}

/* the whole layer wiped: the view around a menu's screen is drawn without the menu (eyes.cpp) */
void HudHide(ID3D12GraphicsCommandList* l, ID3D12Resource* layer, HudBarriersFn barriers)
{
    AcquireSRWLockExclusive(&g_lock);
    D3D12_RESOURCE_DESC d = layer->GetDesc();
    if (Ready(d))
    {
        D3D12_RESOURCE_BARRIER b;
        Barrier(layer, kRead, D3D12_RESOURCE_STATE_RENDER_TARGET, &b);
        barriers(l, 1, &b);
        Wipe(l, layer, NULL, 0);
        Barrier(layer, D3D12_RESOURCE_STATE_RENDER_TARGET, kRead, &b);
        barriers(l, 1, &b);
    }
    ReleaseSRWLockExclusive(&g_lock);
}

/* ---- the render thread at a present ---- */

ID3D12Resource* HudBands(int w, int h) { return g_lifted && g_layerW == w && g_layerH == h ? g_bands : NULL; }
ID3D12Resource* HudWhole(int w, int h) { return g_wholeLifted && g_layerW == w && g_layerH == h ? g_whole : NULL; }

/* what is where on the layer, as it was copied a few presents ago */
static void Look()
{
    const uint8_t* m = NULL;
    D3D12_RANGE all = {0, (SIZE_T)g_lookSize};
    g_nextLook = NowSeconds() + 5;
    if (!g_lookBuf || FAILED(g_lookBuf->Map(0, &all, (void**)&m))) return;
    int w = g_layerW, h = g_layerH, rows = BandRows(h);
    uint32_t seen = 0, covered = 0;
    char s[512];
    int k = 0;
    for (int p = 0; p < PARTS; p++)
    {
        int x0 = w, x1 = -1, y0 = h, y1 = -1, from = (int)(kParts[p].x0 * (float)w), to = (int)(kParts[p].x1 * (float)w);
        for (int y = 0; y < rows; y += 3)
        {
            const uint32_t* row = (const uint32_t*)(m + (size_t)(y + (kParts[p].bottom ? rows : 0)) * g_lookFp.Footprint.RowPitch);
            for (int x = from; x < to; x += 3)
            {
                seen++;
                if ((row[x] >> 24) < 40) continue;
                covered++;
                if (x < x0) x0 = x;
                if (x > x1) x1 = x;
                if (y < y0) y0 = y;
                if (y > y1) y1 = y;
            }
        }
        if (x1 < 0) continue;
        int at = kParts[p].bottom ? h - rows : 0;
        k += snprintf(s + k, sizeof s - (size_t)k, "%s %s %.0f-%.0f%% across, %.0f-%.0f%% down", k ? ";" : "", kParts[p].name, 100.0 * x0 / w, 100.0 * x1 / w,
            100.0 * (y0 + at) / h, 100.0 * (y1 + at) / h);
    }
    if (InterlockedExchange(&g_picture, 0))
    {
        static int made;
        PictureWrite("hud", m, w, 2 * rows, (int)g_lookFp.Footprint.RowPitch, ++made);
    }
    D3D12_RANGE none = {0, 0};
    g_lookBuf->Unmap(0, &none);
    float share = seen ? (float)covered / (float)seen : 0;
    LONG trust = share < 0.85f ? 1 : -1;
    static int logs;
    if (trust != g_trust || logs++ < 24) LOG("hud: %.0f%% of the bands drawn on (game state %u):%s", (double)(share * 100), GameState(), k ? s : " nothing");
    if (trust < 0 && g_trust >= 0) LOG("hud: not see-through (or the screen is faded out): the game's own HUD for now");
    InterlockedExchange(&g_trust, trust);
    g_nextLook = NowSeconds() + (trust < 0 ? 5 : 45);
}

static volatile LONG g_statWant, g_statLifted;
void HudStats()
{
    LONG want = InterlockedExchange(&g_statWant, 0), lifted = InterlockedExchange(&g_statLifted, 0);
    if (want) LOG("hud: taken off the picture in %ld of %ld frames", lifted, want);
}

void HudPresented()
{
    g_presents++;
    bool lifts = g_mode == HUD_LIFT || g_mode == HUD_OVER;
    if (lifts && g_lookState == 0 && NowSeconds() >= g_nextLook) InterlockedExchange(&g_lookState, 1);
    if (g_lookState == 2 && g_presents - g_lookAt > 8)
    {
        AcquireSRWLockExclusive(&g_lock);
        Look();
        InterlockedExchange(&g_lookState, 0);
        ReleaseSRWLockExclusive(&g_lock);
    }
    if (lifts && g_trust == 1) { InterlockedIncrement(&g_statWant); if (g_lifted) InterlockedIncrement(&g_statLifted); }
    InterlockedExchange(&g_lifted, 0);
    InterlockedExchange(&g_wholeLifted, 0);
    for (auto& o : g_old)
        if (o.r && g_presents - o.at > 8) { o.r->Release(); o.r = NULL; }
}

/* ---- where the parts show (the frame thread, once a headset frame) ---- */

static void Quad(HudQuad* q, int layerW, int layerH, int part, float top, float bottom)
{
    /* (top, bottom: of the part's band, 0 its upper edge) */
    int rows = BandRows(layerH);
    q->x = (int)lroundf(kParts[part].x0 * (float)layerW);
    q->w = (int)lroundf(kParts[part].x1 * (float)layerW) - q->x;
    q->y = (kParts[part].bottom ? rows : 0) + (int)lroundf(top * (float)rows);
    q->h = (int)lroundf((bottom - top) * (float)rows);
}

int HudQuads(const HudView& v, HudQuad* out)
{
    if (v.w <= 0 || v.h <= 0) return 0;
    int n = 0;
    /* the visor comes after the head: on its way 0.07 s, at most 5 degrees behind */
    static Q visor;
    static double last = -1;
    Q head = ToQ(v.head.orientation);
    float dt = last < 0 ? 1 : (float)(v.now - last);
    last = v.now;
    if (dt > 0.5f) visor = head;
    else
    {
        float k = 1 - expf(-fmaxf(dt, 0) / 0.07f), side = visor.x * head.x + visor.y * head.y + visor.z * head.z + visor.w * head.w < 0 ? -1.0f : 1.0f;
        visor = QNorm({visor.x * side + (head.x - visor.x * side) * k, visor.y * side + (head.y - visor.y * side) * k,
            visor.z * side + (head.z - visor.z * side) * k, visor.w * side + (head.w - visor.w * side) * k});
    }
    Q rel = QMul(QConj(head), visor); /* in the head's own space */
    if (rel.w < 0) rel = {-rel.x, -rel.y, -rel.z, -rel.w};
    float angle = 2 * acosf(Clampf(rel.w, -1, 1));
    if (angle > 5 * kDeg)
    {
        rel = QAxisAngle({rel.x, rel.y, rel.z}, 5 * kDeg);
        visor = QNorm(QMul(head, rel));
    }
    /* All in one plane across the view. Each part keeps its shape, drawn in: the outer corner it has in the picture goes to one
     * nearer the middle. The top middle (the compass) stands above the corners, the bottom middle (stamina, hints) above the two
     * beside it: they would meet there. Degrees to the side and up. */
    static const float kAt[PARTS][2] = {{-29, 18}, {0, 23}, {29, 18}, {-29, -26}, {0, -20}, {29, -26}};
    float scale = 0.72f * g_cfg.hudSize, d = g_cfg.hudDistance;
    for (int p = 0; p < PARTS; p++)
    {
        if (!(v.parts >> p & 1)) continue;
        HudQuad& q = out[n++];
        Quad(&q, v.w, v.h, p, 0, 1);
        float w = 2 * v.tanH * (kParts[p].x1 - kParts[p].x0) * scale, h = w * (float)q.h / (float)q.w;
        float ax = tanf(kAt[p][0] * g_cfg.hudSpread * kDeg), ay = tanf(kAt[p][1] * g_cfg.hudSpread * kDeg);
        float sx = p % 3 == 0 ? 0.5f : p % 3 == 1 ? 0 : -0.5f, sy = kParts[p].bottom ? 0.5f : -0.5f;
        V3 at = QRot(rel, V3{ax + sx * w, ay + sy * h, -1} * d);
        q.inView = true;
        q.pose = {{rel.x, rel.y, rel.z, rel.w}, {at.x, at.y, at.z}};
        q.sx = w * d;
        q.sy = h * d;
    }
    /* Beside the map: the compass over it, your health and what you carry under it, then the objectives - each part's drawn edge only. Held up
     * in front of you, flat. On the forearm (0.42) folded round it like the plates of a bracer, each leaning back from the one before: up to
     * 0.41 they stood in one tall sheet across the arm, 25 cm of it in the air. One that has turned away from you is not drawn. */
    if (v.parts >> 8 && v.panel)
    {
        bool fold = v.panelW < 0.3f;
        Q fq = ToQ(v.panelPose.orientation);
        V3 along = QRot(fq, {1, 0, 0}), over = QRot(fq, {0, 1, 0}), out_ = QRot(fq, {0, 0, 1}), eye = ToV(v.head.position), mid = ToV(v.panelPose.position);
        V3 edge[2] = {mid + over * (v.panelH * 0.5f + 0.003f), mid - over * (v.panelH * 0.5f + 0.003f)};
        static const struct { int part; float top, bottom; int side; float lean, wide; } kFold[] = {
            {P_TOP, 0, 0.42f, 0, 36, 1}, {P_BOTTOM_LEFT, 0.55f, 1, 1, 32, 1}, {P_TOP_RIGHT, 0, 0.8f, 1, 62, 0.86f}};
        for (auto& a : kFold)
        {
            if (!(v.parts >> (8 + a.part) & 1)) continue;
            HudQuad q;
            Quad(&q, v.w, v.h, a.part, a.top, a.bottom);
            q.sx = v.panelW * (fold ? a.wide : 1);
            q.sy = q.sx * (float)q.h / (float)q.w;
            float t = fold ? a.lean * kDeg : 0;
            V3 way = over * ((a.side ? -1.0f : 1.0f) * cosf(t)) - out_ * sinf(t), face = out_ * cosf(t) + over * ((a.side ? -1.0f : 1.0f) * sinf(t));
            V3 at = edge[a.side] + way * (q.sy * 0.5f);
            edge[a.side] = edge[a.side] + way * (q.sy + 0.003f);
            if (fold && Dot(face, Norm(eye - at)) < 0.15f) continue;
            q.inView = false;
            q.pose = Pose(along, Norm(Cross(face, along)), face, at);
            out[n++] = q;
        }
        return n;
    }
    return n;
}

/* ---- the gun's own counter ---- */

static uint32_t g_gunPx[kOverlayPx[OVL_GUN][0] * kOverlayPx[OVL_GUN][1]];

static void Rounded(Canvas& c, float x0, float y0, float x1, float y1, float r, uint32_t v)
{
    for (int y = (int)y0; y < (int)y1; y++)
        for (int x = (int)x0; x < (int)x1; x++)
        {
            float dx = fmaxf(fmaxf(x0 + r - ((float)x + 0.5f), ((float)x + 0.5f) - (x1 - r)), 0), dy = fmaxf(fmaxf(y0 + r - ((float)y + 0.5f), ((float)y + 0.5f) - (y1 - r)), 0);
            float in = r - sqrtf(dx * dx + dy * dy) + 0.5f;
            if (in > 0) Blend(c, x, y, v, in >= 1 ? 255u : (uint32_t)(in * 255));
        }
}

/* ---- kills: the mission's count, and the combo - kills each less than 3.5 s after the last (the user: "can you add the
 * combokill counter to the arm pad or ammo?") ---- */
static int g_killsTotal, g_comboCount, g_comboBest;
static double g_lastKillAt = -10;
static const double kComboGap = 3.5;
void HudKill(int added, int total)
{
    if (added <= 0) return;
    double now = NowSeconds();
    if (total < g_killsTotal) g_comboBest = 0; /* (a new mission: its stats start again) */
    g_killsTotal = total;
    int was = g_comboCount;
    g_comboCount = now - g_lastKillAt < kComboGap ? g_comboCount + added : added;
    g_lastKillAt = now;
    if (g_comboCount > g_comboBest) g_comboBest = g_comboCount;
    if (g_comboCount / 5 > was / 5) XrHaptic(1, 0.35f, 0.05f); /* (every fifth in a row: a tap on the gun hand) */
    static int logs;
    if (g_comboCount >= 5 && g_comboCount / 5 > was / 5 && logs++ < 40) LOG("kills: a combo of %d (%d this mission, best combo %d)", g_comboCount, total, g_comboBest);
}
int HudCombo(float* left)
{
    double age = NowSeconds() - g_lastKillAt;
    if (g_comboCount < 2 || age >= kComboGap) { *left = 0; return 0; }
    *left = (float)(1 - age / kComboGap);
    return g_comboCount;
}
void HudKillStats(int* total, int* best)
{
    *total = GameState() == HF_STATE_MISSION ? g_killsTotal : 0;
    *best = g_comboBest;
}

static void DrawGun(const Ammo& a, bool blink, int combo, float comboLeft)
{
    Canvas c = {g_gunPx, kOverlayPx[OVL_GUN][0], kOverlayPx[OVL_GUN][1]};
    const uint32_t white = RGBA(244, 248, 250, 255), grey = RGBA(170, 182, 188, 255), yellow = RGBA(255, 228, 0, 255), amber = RGBA(255, 170, 40, 255),
        red = RGBA(255, 74, 52, 255);
    Clear(c, RGBA(0, 0, 0, 0));
    Rounded(c, 0, 0, (float)c.w, (float)c.h, 14, RGBA(8, 12, 16, 150));
    char big[16], small[16] = "", side[16] = "";
    float fill;
    uint32_t col;
    bool empty = false;
    if (a.kind == AMMO_HEAT)
    {
        fill = Clampf(a.heat, 0, 1);
        col = a.locked || fill > 0.85f ? red : fill > 0.6f ? amber : yellow;
        snprintf(big, sizeof big, "%d", (int)lroundf(fill * 100));
        snprintf(small, sizeof small, "%%");
        if (a.spare >= 0) snprintf(side, sizeof side, "X%d", a.spare);
        empty = a.locked;
    }
    else
    {
        fill = a.capacity > 0 ? Clampf((float)a.rounds / (float)a.capacity, 0, 1) : a.rounds > 0 ? 1 : 0;
        col = fill <= 0.12f ? red : fill <= 0.34f ? amber : yellow;
        snprintf(big, sizeof big, "%d", a.rounds);
        if (a.capacity > 0) snprintf(small, sizeof small, "/%d", a.capacity);
        snprintf(side, sizeof side, "X%d", a.spare);
        empty = a.rounds == 0;
    }
    const int cap = 58, base = 16 + cap;
    if (a.kind == AMMO_HEAT && a.locked)
    {
        if (blink) TextPx(c, 16, base - 34, "OVERHEAT", 34, red);
    }
    else
    {
        if (!empty || blink) TextPx(c, 16, 16, big, cap, empty || (fill <= 0.12f && a.kind != AMMO_HEAT) ? red : white);
        if (small[0]) TextPx(c, 16 + TextPxWidth(big, cap) + 6, base - 22, small, 22, grey);
    }
    if (side[0]) TextPx(c, c.w - 16 - TextPxWidth(side, 28), 16, side, 28, a.spare == 0 ? red : grey);
    if (empty && a.kind != AMMO_HEAT)
    {
        const char* say = a.spare > 0 ? "RELOAD" : "EMPTY";
        TextPx(c, c.w - 16 - TextPxWidth(say, 20), base - 20, say, 20, red);
    }
    /* how full */
    Rounded(c, 16, 92, (float)c.w - 16, 108, 5, RGBA(40, 48, 54, 220));
    if (fill > 0.01f) Rounded(c, 16, 92, 16 + fmaxf((float)(c.w - 32) * fill, 10), 108, 5, col);
    /* the combo, under it while it lasts: its count, and the time left to keep it going */
    if (combo >= 2)
    {
        char n[16];
        snprintf(n, sizeof n, "X%d", combo);
        uint32_t hot = combo >= 10 ? RGBA(255, 96, 60, 255) : combo >= 5 ? amber : yellow;
        TextPx(c, 16, 122, "COMBO", 22, grey);
        TextPx(c, c.w - 16 - TextPxWidth(n, 34), 116, n, 34, hot);
        Rounded(c, 16, 154, (float)c.w - 16, 160, 3, RGBA(40, 48, 54, 220));
        Rounded(c, 16, 154, 16 + fmaxf((float)(c.w - 32) * Clampf(comboLeft, 0, 1), 6), 160, 3, hot);
    }
}

/* the game thread, each frame of play: which parts show (its push takes it), and the gun's counter */
uint32_t HudTick(const HudInput& in)
{
    static Ammo a, drawn;
    static bool drawnBlink, have, counted;
    static int drawnCombo, drawnLeft;
    static double next;
    bool gun = in.gun && g_cfg.hud != HUD_GAME && g_cfg.gunCounter;
    if (gun && NowSeconds() >= next) { next = NowSeconds() + 0.05; counted = WeaponsHeldAmmo(&a); }
    if (!gun) counted = false;
    if (counted)
    {
        bool blink = (a.kind == AMMO_HEAT ? !a.locked : a.rounds > 0) || fmod(NowSeconds(), 0.5) < 0.3;
        float left;
        int combo = HudCombo(&left), leftStep = (int)(left * 40);
        if (!have || memcmp(&a, &drawn, sizeof a) || blink != drawnBlink || combo != drawnCombo || leftStep != drawnLeft)
        {
            have = true;
            drawn = a;
            drawnBlink = blink;
            drawnCombo = combo;
            drawnLeft = leftStep;
            DrawGun(a, blink, combo, left);
            XrSetOverlayImage(OVL_GUN, g_gunPx);
        }
        /* at the gun's left side, over the grip, turned to the eye: beside the sights' line, never in it */
        V3 at = in.grip + in.up * 0.055f + in.fwd * 0.03f - in.right * (Lefty() ? -0.06f : 0.06f);
        V3 facing = Norm(in.eye - at, -in.fwd), right = Norm(Cross(in.up, facing), in.right), up = Cross(facing, right);
        /* with one picture for both eyes the gun has no depth: the counter goes out along its own line, as much bigger as it is
         * further, to where both eyes see it at one place, too */
        float out = XrShowsStereo() ? 1 : fmaxf(20 / fmaxf(Len(at - in.eye), 0.05f), 1);
        XrSetOverlay(OVL_GUN, true, Pose(right, up, facing, in.eye + (at - in.eye) * out), 0.05f * out);
    }
    else XrSetOverlay(OVL_GUN, false, {}, 0);
    /* the stratagem list comes down at the top left while its menu is open: the codes float over the arm already */
    uint32_t all = (1u << PARTS) - 1;
    if (in.foot) all &= ~(1u << P_BOTTOM_RIGHT); /* (only the map key's name, over the gun) */
    InterlockedExchange(&g_wipeList, in.stratagems);
    if (in.stratagems) all &= ~(1u << P_TOP_LEFT);
    if (g_cfg.hud == HUD_VISOR) return all;
    if (g_cfg.hud == HUD_ARM) return all << 8;
    return 0;
}

void HudDump(const wchar_t* dir)
{
    /* lab: the counter's pictures */
    static const Ammo kShow[] = {{AMMO_MAGAZINE, 45, 45, 6, 0, false}, {AMMO_MAGAZINE, 12, 45, 2, 0, false}, {AMMO_MAGAZINE, 0, 45, 1, 0, false},
        {AMMO_ROUNDS, 7, 16, 44, 0, false}, {AMMO_HEAT, 0, 0, 3, 0.63f, false}, {AMMO_HEAT, 0, 0, 2, 1, true}};
    int i = 0;
    for (auto& a : kShow)
    {
        DrawGun(a, true, i == 1 ? 7 : 0, 0.6f);
        wchar_t p[MAX_PATH];
        swprintf(p, MAX_PATH, L"%ls/gun%d.bmp", dir, i++);
        SaveBmp(p, g_gunPx, kOverlayPx[OVL_GUN][0], kOverlayPx[OVL_GUN][1]);
    }
}
