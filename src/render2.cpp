/* How the engine renders (research tools, lab only; what came of them: eyes.cpp).
 *
 *   luado     runs a line of Lua in the game's state (the engine's API is stingray.*; its result to the log)
 *   openmenu  opens one of the game's menus by hand
 *   (start)   the game's viewports as it makes them: which template, for which world
 *   rtcat     the engine's colour targets of a size, as it makes them
 *   timeline  the order of the frame's steps across the threads (game, recording, present), to timeline.csv
 *   dumptex   catalogued textures as raw files, for numbers instead of pictures (the clouds' depth: eyes.cpp)
 *   rwtrace   the GPU work around the back buffers and those targets: barriers, targets bound, copies, the state and
 *             draws while a back buffer is bound, the lists as they go to the queues */
#include "common.h"

static uintptr_t GameBase() { static uintptr_t b; if (!b) b = (uintptr_t)GetModuleHandleW(L"helldivers2.exe"); return b; }

static void LuaAnswer(bool ok, const char* result) { LOG("lab: Lua %s: %s", ok ? "returned" : "failed", result); }
void Render2Lua(const char* code) { if (!LuaRun(code, LuaAnswer)) LOG("lab: Lua not run"); }

/* ---- lab: the game's viewports as it makes them (CreateViewport +0x76B40: engine, world, template id) ---- */
typedef void* (*CvFn)(void*, void*, uint32_t);
static CvFn g_cv;
static volatile LONG g_cvLogs;
static void* CvDetour(void* engine, void* world, uint32_t tmpl)
{
    void* v = g_cv(engine, world, tmpl);
    if (InterlockedIncrement(&g_cvLogs) <= 40)
        LOG("render: viewport %p made for world %p from template %08x (engine %p), called from %p", v, world, tmpl, engine, __builtin_return_address(0));
    return v;
}

/* ---- lab "openmenu N": a menu presenter opened by hand (14 the loadout), with the manager the game last opened one
 * with ---- */
static HfFn_OpenMenuPresenter g_open;
static void* g_menuManager;
static uint64_t OpenDetour(void* manager, int32_t presenter, void* arg)
{
    g_menuManager = manager;
    LOG("lab: the game opens presenter %d (manager %p, %p), called from %p", presenter, manager, arg, __builtin_return_address(0));
    return g_open(manager, presenter, arg);
}
void Render2OpenMenu(int presenter)
{
    if (!g_open || !g_menuManager) { LOG("lab: open a menu in the game first"); return; }
    LOG("lab: presenter %d opened by hand: %llx", presenter, (unsigned long long)g_open(g_menuManager, presenter, NULL));
}

void Render2Install()
{
    if (!LabActive()) return;
    if (hf_hook_OpenMenuPresenter(g_mod, OpenDetour, &g_open, 0)) LOG("lab: OpenMenuPresenter not hooked");
    if (g_hf->hook_ex(g_mod, GameBase() + 0x76B40, (void*)CvDetour, (void**)&g_cv, 0)) LOG("render: CreateViewport not hooked");
    else LOG("render: the game's viewports followed as they are made (lab)");
}

/* ---- lab "rtcat W H": the engine's colour targets of that size (0 0: every size), as it makes them (resize the window to
 * have them made again) - placed in its heaps (the mod's are committed), no depth ---- */
typedef HRESULT(STDMETHODCALLTYPE* CprFn)(ID3D12Device*, ID3D12Heap*, UINT64, const D3D12_RESOURCE_DESC*, D3D12_RESOURCE_STATES, const D3D12_CLEAR_VALUE*,
                                         REFIID, void**);
static CprFn g_cpr;
static volatile LONG g_watch;
static uint32_t g_catW, g_catH;
static ID3D12Resource* volatile g_cat[4096];
static volatile LONG g_catN;

static HRESULT STDMETHODCALLTYPE CprDetour(ID3D12Device* dev, ID3D12Heap* heap, UINT64 off, const D3D12_RESOURCE_DESC* d, D3D12_RESOURCE_STATES s,
                                           const D3D12_CLEAR_VALUE* cv, REFIID riid, void** out)
{
    HRESULT hr = g_cpr(dev, heap, off, d, s, cv, riid, out);
    if (g_watch && SUCCEEDED(hr) && d && out && d->Dimension != D3D12_RESOURCE_DIMENSION_BUFFER &&
        (!g_catW || (d->Width == g_catW && d->Height == g_catH)) && (d->Flags & (D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET | D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS)))
    {
        LONG i = InterlockedIncrement(&g_catN) - 1;
        LOG("render: texture %llux%ux%u, format %d, flags %x, mips %u, state %x: %p (cat%ld)", (unsigned long long)d->Width, d->Height,
            d->DepthOrArraySize, (int)d->Format, (unsigned)d->Flags, d->MipLevels, (unsigned)s, *out, i);
        if (i < 4096) g_cat[i] = (ID3D12Resource*)*out;
    }
    return hr;
}

void Render2Catalog(int w, int h)
{
    ID3D12Device* dev = XrDevice();
    if (!dev) return;
    if (!g_cpr && g_hf->hook_ex(g_mod, (uintptr_t)(*(void***)dev)[29], (void*)CprDetour, (void**)&g_cpr, 0)) { LOG("render: CreatePlacedResource not hooked"); return; }
    g_catW = (uint32_t)w;
    g_catH = (uint32_t)h;
    InterlockedExchange(&g_catN, 0);
    InterlockedExchange(&g_watch, 1);
    LOG("render: the engine's colour targets of %dx%d catalogued as made", w, h);
}

/* ---- lab "rwtrace <presents>" (the first call hooks D3D12; resize the window after it, so the render target views
 * are known): the GPU work around the back buffers and the catalogued textures - barriers, render targets bound,
 * copies, and the state and draws of a list while it has a back buffer bound - the lists as they go to the queues ---- */
typedef void(STDMETHODCALLTYPE* RtvFn)(ID3D12Device*, ID3D12Resource*, const D3D12_RENDER_TARGET_VIEW_DESC*, D3D12_CPU_DESCRIPTOR_HANDLE);
typedef void(STDMETHODCALLTYPE* OmFn)(ID3D12GraphicsCommandList*, UINT, const D3D12_CPU_DESCRIPTOR_HANDLE*, BOOL, const D3D12_CPU_DESCRIPTOR_HANDLE*);
typedef void(STDMETHODCALLTYPE* RbFn)(ID3D12GraphicsCommandList*, UINT, const D3D12_RESOURCE_BARRIER*);
typedef void(STDMETHODCALLTYPE* CrFn)(ID3D12GraphicsCommandList*, ID3D12Resource*, ID3D12Resource*);
typedef void(STDMETHODCALLTYPE* CtrFn)(ID3D12GraphicsCommandList*, const D3D12_TEXTURE_COPY_LOCATION*, UINT, UINT, UINT, const D3D12_TEXTURE_COPY_LOCATION*,
                                       const D3D12_BOX*);
typedef void(STDMETHODCALLTYPE* EclFn)(ID3D12CommandQueue*, UINT, ID3D12CommandList* const*);
typedef void(STDMETHODCALLTYPE* DiFn)(ID3D12GraphicsCommandList*, UINT, UINT, UINT, UINT);
typedef void(STDMETHODCALLTYPE* DiiFn)(ID3D12GraphicsCommandList*, UINT, UINT, UINT, INT, UINT);
typedef void(STDMETHODCALLTYPE* PsoFn)(ID3D12GraphicsCommandList*, ID3D12PipelineState*);
typedef void(STDMETHODCALLTYPE* RsFn)(ID3D12GraphicsCommandList*, ID3D12RootSignature*);
typedef void(STDMETHODCALLTYPE* TblFn)(ID3D12GraphicsCommandList*, UINT, D3D12_GPU_DESCRIPTOR_HANDLE);
typedef void(STDMETHODCALLTYPE* K32Fn)(ID3D12GraphicsCommandList*, UINT, UINT, const void*, UINT);
typedef void(STDMETHODCALLTYPE* VaFn)(ID3D12GraphicsCommandList*, UINT, D3D12_GPU_VIRTUAL_ADDRESS);
static RtvFn g_rtv;
static OmFn g_om;
static RbFn g_rb;
static CrFn g_cr;
static CtrFn g_ctr;
static EclFn g_ecl;
static DiFn g_di;
static DiiFn g_dii;
static PsoFn g_pso;
static RsFn g_rs;
static TblFn g_tbl;
static K32Fn g_k32;
static VaFn g_cbv, g_srv;
static volatile LONG g_trace;
static UINT g_rtvInc;
static ID3D12Resource* g_bb[4];
static ID3D12GraphicsCommandList* volatile g_bbList; /* the list that bound a back buffer, while bound */
static SRWLOCK g_rtvLock = SRWLOCK_INIT;
static struct { SIZE_T h; ID3D12Resource* r; } g_rtvMap[8192];

static void MapRtv(SIZE_T h, ID3D12Resource* r)
{
    AcquireSRWLockExclusive(&g_rtvLock);
    size_t i = (h >> 5) & 8191;
    for (int n = 0; n < 8192; n++, i = (i + 1) & 8191)
        if (!g_rtvMap[i].h || g_rtvMap[i].h == h) { g_rtvMap[i].h = h; g_rtvMap[i].r = r; break; }
    ReleaseSRWLockExclusive(&g_rtvLock);
}
static ID3D12Resource* RtvResource(SIZE_T h)
{
    ID3D12Resource* r = NULL;
    AcquireSRWLockShared(&g_rtvLock);
    size_t i = (h >> 5) & 8191;
    for (int n = 0; n < 8192 && g_rtvMap[i].h; n++, i = (i + 1) & 8191)
        if (g_rtvMap[i].h == h) { r = g_rtvMap[i].r; break; }
    ReleaseSRWLockShared(&g_rtvLock);
    return r;
}
static const char* Named(ID3D12Resource* r, char* buf)
{
    if (!r) return NULL;
    for (int i = 0; i < 4; i++) if (g_bb[i] == r) { sprintf(buf, "backbuffer%d", i); return buf; }
    for (LONG i = (g_catN < 4096 ? g_catN : 4096) - 1; i >= 0; i--) if (g_cat[i] == r) /* (the newest at that address) */ { sprintf(buf, "cat%ld", i); return buf; }
    return NULL;
}
/* ---- lab "timeline <presents>": what happened when, on which thread ---- */
struct TimeNote { LONG64 at; DWORD thread; char kind; uint32_t a, b; const void* p; };
enum { NOTES = 1 << 16 };
static TimeNote* g_notes;
static volatile LONG g_noteN, g_noteLeft;
static char g_notePath[MAX_PATH];
void Render2Note(char kind, uint32_t a, uint32_t b, const void* p)
{
    if (g_noteLeft <= 0) return;
    LONG i = InterlockedIncrement(&g_noteN) - 1;
    if (i >= NOTES) return;
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    g_notes[i] = {t.QuadPart, GetCurrentThreadId(), kind, a, b, p};
    if (kind != 'P' || InterlockedDecrement(&g_noteLeft) > 0) return;
    FILE* f = fopen(g_notePath, "w");
    LARGE_INTEGER q;
    QueryPerformanceFrequency(&q);
    LONG n = g_noteN < NOTES ? g_noteN : NOTES;
    if (f) fprintf(f, "ms,thread,kind,a,b,p\n");
    for (LONG k = 0; f && k < n; k++)
        fprintf(f, "%.3f,%lu,%c,%u,%u,%p\n", 1000.0 * (double)(g_notes[k].at - g_notes[0].at) / (double)q.QuadPart, g_notes[k].thread, g_notes[k].kind, g_notes[k].a, g_notes[k].b, g_notes[k].p);
    if (f) fclose(f);
    LOG("lab: timeline written (%ld notes)", n);
}

static bool OnBb(ID3D12GraphicsCommandList* l) { return g_trace > 0 && g_bbList == l; }

static void STDMETHODCALLTYPE RtvDetour(ID3D12Device* d, ID3D12Resource* r, const D3D12_RENDER_TARGET_VIEW_DESC* desc, D3D12_CPU_DESCRIPTOR_HANDLE h)
{
    g_rtv(d, r, desc, h);
    MapRtv(h.ptr, r);
}
static void STDMETHODCALLTYPE OmDetour(ID3D12GraphicsCommandList* l, UINT n, const D3D12_CPU_DESCRIPTOR_HANDLE* rts, BOOL single, const D3D12_CPU_DESCRIPTOR_HANDLE* ds)
{
    if (g_trace > 0)
    {
        bool bb = false;
        for (UINT i = 0; rts && i < n; i++)
        {
            char b[32];
            const char* name = Named(RtvResource(single ? rts[0].ptr + (SIZE_T)i * g_rtvInc : rts[i].ptr), b);
            if (name) LOG("trace: list %p: %s bound as render target %u of %u (depth %s)", (void*)l, name, i, n, ds ? "too" : "none");
            if (name && !strncmp(name, "back", 4)) bb = true;
        }
        if (bb) g_bbList = l;
        else if (g_bbList == l) g_bbList = NULL;
    }
    g_om(l, n, rts, single, ds);
}
static void STDMETHODCALLTYPE RbDetour(ID3D12GraphicsCommandList* l, UINT n, const D3D12_RESOURCE_BARRIER* b)
{
    if (g_trace > 0)
        for (UINT i = 0; i < n; i++)
        {
            char buf[32];
            const char* name = b[i].Type == D3D12_RESOURCE_BARRIER_TYPE_TRANSITION ? Named(b[i].Transition.pResource, buf) : NULL;
            if (name) LOG("trace: list %p: %s %x -> %x (%u of %u)", (void*)l, name, (unsigned)b[i].Transition.StateBefore, (unsigned)b[i].Transition.StateAfter, i + 1, n);
            if (b[i].Type == D3D12_RESOURCE_BARRIER_TYPE_UAV) LOG("trace: list %p: %s written before read (%u of %u)", (void*)l, b[i].UAV.pResource ? Named(b[i].UAV.pResource, buf) ? buf : "another" : "everything", i + 1, n);
            if (b[i].Type == D3D12_RESOURCE_BARRIER_TYPE_ALIASING) LOG("trace: list %p: aliasing %s (%u of %u)", (void*)l, Named(b[i].Aliasing.pResourceAfter, buf) ? buf : "another", i + 1, n);
        }
    g_rb(l, n, b);
}
static void STDMETHODCALLTYPE CrDetour(ID3D12GraphicsCommandList* l, ID3D12Resource* dst, ID3D12Resource* src)
{
    char a[32], b[32];
    if (g_trace > 0 && (Named(dst, a) || Named(src, b)))
        LOG("trace: list %p: copy %s -> %s", (void*)l, Named(src, b) ? b : "?", Named(dst, a) ? a : "?");
    g_cr(l, dst, src);
}
static void STDMETHODCALLTYPE CtrDetour(ID3D12GraphicsCommandList* l, const D3D12_TEXTURE_COPY_LOCATION* dst, UINT x, UINT y, UINT z,
                                       const D3D12_TEXTURE_COPY_LOCATION* src, const D3D12_BOX* box)
{
    char a[32], b[32];
    if (g_trace > 0 && dst && src && (Named(dst->pResource, a) || Named(src->pResource, b)))
        LOG("trace: list %p: region copy %s -> %s", (void*)l, Named(src->pResource, b) ? b : "?", Named(dst->pResource, a) ? a : "?");
    g_ctr(l, dst, x, y, z, src, box);
}
static void STDMETHODCALLTYPE EclDetour(ID3D12CommandQueue* q, UINT n, ID3D12CommandList* const* lists)
{
    for (UINT i = 0; g_noteLeft > 0 && i < n; i++) Render2Note('Q', i, n, lists[i]);
    if (g_trace > 0)
    {
        char s[600];
        int k = snprintf(s, sizeof s, "trace: queue %p (type %d) runs %u lists:", (void*)q, (int)q->GetDesc().Type, n);
        for (UINT i = 0; i < n && k < (int)sizeof s - 20; i++) k += snprintf(s + k, sizeof s - (size_t)k, " %p", (void*)lists[i]);
        LOG("%s", s);
    }
    g_ecl(q, n, lists);
}
static void STDMETHODCALLTYPE DiDetour(ID3D12GraphicsCommandList* l, UINT v, UINT inst, UINT sv, UINT si)
{
    if (OnBb(l)) LOG("trace: list %p: draw %u vertices x %u (from %u, %u)", (void*)l, v, inst, sv, si);
    g_di(l, v, inst, sv, si);
}
static void STDMETHODCALLTYPE DiiDetour(ID3D12GraphicsCommandList* l, UINT ic, UINT inst, UINT si, INT bv, UINT sinst)
{
    if (OnBb(l)) LOG("trace: list %p: indexed draw %u x %u", (void*)l, ic, inst);
    g_dii(l, ic, inst, si, bv, sinst);
}
static void STDMETHODCALLTYPE PsoDetour(ID3D12GraphicsCommandList* l, ID3D12PipelineState* p)
{
    if (OnBb(l)) LOG("trace: list %p: pipeline %p", (void*)l, (void*)p);
    g_pso(l, p);
}
static void STDMETHODCALLTYPE RsDetour(ID3D12GraphicsCommandList* l, ID3D12RootSignature* r)
{
    if (OnBb(l)) LOG("trace: list %p: root signature %p", (void*)l, (void*)r);
    g_rs(l, r);
}
static void STDMETHODCALLTYPE TblDetour(ID3D12GraphicsCommandList* l, UINT i, D3D12_GPU_DESCRIPTOR_HANDLE h)
{
    if (OnBb(l)) LOG("trace: list %p: table %u = %llx", (void*)l, i, (unsigned long long)h.ptr);
    g_tbl(l, i, h);
}
static void STDMETHODCALLTYPE K32Detour(ID3D12GraphicsCommandList* l, UINT i, UINT n, const void* d, UINT off)
{
    if (OnBb(l)) LOG("trace: list %p: %u constants into %u at %u", (void*)l, n, i, off);
    g_k32(l, i, n, d, off);
}
static void STDMETHODCALLTYPE CbvDetour(ID3D12GraphicsCommandList* l, UINT i, D3D12_GPU_VIRTUAL_ADDRESS a)
{
    if (OnBb(l)) LOG("trace: list %p: constant buffer %u = %llx", (void*)l, i, (unsigned long long)a);
    g_cbv(l, i, a);
}
static void STDMETHODCALLTYPE SrvDetour(ID3D12GraphicsCommandList* l, UINT i, D3D12_GPU_VIRTUAL_ADDRESS a)
{
    if (OnBb(l)) LOG("trace: list %p: buffer view %u = %llx", (void*)l, i, (unsigned long long)a);
    g_srv(l, i, a);
}

/* the textures a compute pass reads and writes: every descriptor of the game's followed from its making to the heap the
 * pass binds */
typedef void(STDMETHODCALLTYPE* MkSrvFn)(ID3D12Device*, ID3D12Resource*, const D3D12_SHADER_RESOURCE_VIEW_DESC*, D3D12_CPU_DESCRIPTOR_HANDLE);
typedef void(STDMETHODCALLTYPE* MkUavFn)(ID3D12Device*, ID3D12Resource*, ID3D12Resource*, const D3D12_UNORDERED_ACCESS_VIEW_DESC*, D3D12_CPU_DESCRIPTOR_HANDLE);
typedef void(STDMETHODCALLTYPE* CdFn)(ID3D12Device*, UINT, const D3D12_CPU_DESCRIPTOR_HANDLE*, const UINT*, UINT, const D3D12_CPU_DESCRIPTOR_HANDLE*, const UINT*, D3D12_DESCRIPTOR_HEAP_TYPE);
typedef void(STDMETHODCALLTYPE* CdsFn)(ID3D12Device*, UINT, D3D12_CPU_DESCRIPTOR_HANDLE, D3D12_CPU_DESCRIPTOR_HANDLE, D3D12_DESCRIPTOR_HEAP_TYPE);
typedef void(STDMETHODCALLTYPE* HeapsFn)(ID3D12GraphicsCommandList*, UINT, ID3D12DescriptorHeap* const*);
typedef void(STDMETHODCALLTYPE* DispFn)(ID3D12GraphicsCommandList*, UINT, UINT, UINT);
static MkSrvFn g_mkSrv;
static MkUavFn g_mkUav;
static CdFn g_cd;
static CdsFn g_cds;
static HeapsFn g_heaps;
static DispFn g_disp;
static TblFn g_ctbl;
static UINT g_viewInc;
enum { VIEWS = 1 << 21 };
static struct { SIZE_T h; ID3D12Resource* r; } *g_views;
static SRWLOCK g_viewLock = SRWLOCK_INIT;
static void PutView(SIZE_T h, ID3D12Resource* r)
{
    size_t i = (h / 32) * 2654435761u % VIEWS;
    for (int n = 0; n < 64; n++, i = (i + 1) % VIEWS) if (!g_views[i].h || g_views[i].h == h) { g_views[i].h = h; g_views[i].r = r; return; }
}
static ID3D12Resource* GetView(SIZE_T h)
{
    size_t i = (h / 32) * 2654435761u % VIEWS;
    for (int n = 0; n < 64 && g_views[i].h; n++, i = (i + 1) % VIEWS) if (g_views[i].h == h) return g_views[i].r;
    return NULL;
}
static void STDMETHODCALLTYPE MkSrvDetour(ID3D12Device* d, ID3D12Resource* r, const D3D12_SHADER_RESOURCE_VIEW_DESC* v, D3D12_CPU_DESCRIPTOR_HANDLE h)
{
    g_mkSrv(d, r, v, h);
    AcquireSRWLockExclusive(&g_viewLock); PutView(h.ptr, r); ReleaseSRWLockExclusive(&g_viewLock);
}
static void STDMETHODCALLTYPE MkUavDetour(ID3D12Device* d, ID3D12Resource* r, ID3D12Resource* c, const D3D12_UNORDERED_ACCESS_VIEW_DESC* v, D3D12_CPU_DESCRIPTOR_HANDLE h)
{
    g_mkUav(d, r, c, v, h);
    AcquireSRWLockExclusive(&g_viewLock); PutView(h.ptr, r); ReleaseSRWLockExclusive(&g_viewLock);
}
static void STDMETHODCALLTYPE CdsDetour(ID3D12Device* d, UINT n, D3D12_CPU_DESCRIPTOR_HANDLE to, D3D12_CPU_DESCRIPTOR_HANDLE from, D3D12_DESCRIPTOR_HEAP_TYPE t)
{
    g_cds(d, n, to, from, t);
    if (t != D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV) return;
    AcquireSRWLockExclusive(&g_viewLock);
    for (UINT i = 0; i < n; i++) PutView(to.ptr + (SIZE_T)i * g_viewInc, GetView(from.ptr + (SIZE_T)i * g_viewInc));
    ReleaseSRWLockExclusive(&g_viewLock);
}
static void STDMETHODCALLTYPE CdDetour(ID3D12Device* d, UINT nt, const D3D12_CPU_DESCRIPTOR_HANDLE* to, const UINT* ts, UINT nf, const D3D12_CPU_DESCRIPTOR_HANDLE* from, const UINT* fs, D3D12_DESCRIPTOR_HEAP_TYPE t)
{
    g_cd(d, nt, to, ts, nf, from, fs, t);
    if (t != D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV) return;
    AcquireSRWLockExclusive(&g_viewLock);
    UINT f = 0, fi = 0;
    for (UINT a = 0; a < nt; a++)
        for (UINT i = 0; i < (ts ? ts[a] : 1) && f < nf; i++)
        {
            PutView(to[a].ptr + (SIZE_T)i * g_viewInc, GetView(from[f].ptr + (SIZE_T)fi * g_viewInc));
            if (++fi >= (fs ? fs[f] : 1)) { f++; fi = 0; }
        }
    ReleaseSRWLockExclusive(&g_viewLock);
}
/* each recording thread's own list: its shader-visible heap and compute tables */
static thread_local struct { ID3D12GraphicsCommandList* l; SIZE_T cpu; UINT64 gpu; UINT64 t[16]; } t_cs;
static void STDMETHODCALLTYPE HeapsDetour(ID3D12GraphicsCommandList* l, UINT n, ID3D12DescriptorHeap* const* h)
{
    g_heaps(l, n, h);
    for (UINT i = 0; i < n; i++)
        if (h[i] && h[i]->GetDesc().Type == D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV)
        { memset(&t_cs, 0, sizeof t_cs); t_cs.l = l; t_cs.cpu = h[i]->GetCPUDescriptorHandleForHeapStart().ptr; t_cs.gpu = h[i]->GetGPUDescriptorHandleForHeapStart().ptr; }
}
static void STDMETHODCALLTYPE CtblDetour(ID3D12GraphicsCommandList* l, UINT i, D3D12_GPU_DESCRIPTOR_HANDLE h)
{
    if (t_cs.l == l && i < 16) t_cs.t[i] = h.ptr;
    g_ctbl(l, i, h);
}
static void STDMETHODCALLTYPE DispDetour(ID3D12GraphicsCommandList* l, UINT x, UINT y, UINT z)
{
    if (g_trace > 0 && t_cs.l == l)
    {
        char s[1200];
        int k = snprintf(s, sizeof s, "trace: list %p: dispatch %ux%ux%u", (void*)l, x, y, z);
        AcquireSRWLockShared(&g_viewLock);
        for (int i = 0; i < 16; i++)
        {
            if (!t_cs.t[i]) continue;
            k += snprintf(s + k, sizeof s - (size_t)k, " |%d:", i);
            for (int j = 0; j < 24 && k < (int)sizeof s - 40; j++)
            {
                char b[32];
                const char* name = Named(GetView(t_cs.cpu + (SIZE_T)(t_cs.t[i] - t_cs.gpu) + (SIZE_T)j * g_viewInc), b);
                if (name) k += snprintf(s + k, sizeof s - (size_t)k, " %d=%s", j, name);
            }
        }
        ReleaseSRWLockShared(&g_viewLock);
        LOG("%s", s);
    }
    g_disp(l, x, y, z);
}

/* ---- lab "dumptex cat state, ...": catalogued textures as raw files, copied on the game's list just before a DLSS run ---- */
static struct { ID3D12Resource* t; ID3D12Resource* buf; D3D12_RESOURCE_STATES state; D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp; int cat; } g_dump[8];
static volatile LONG g_dumpAsk, g_dumpWait;
static wchar_t g_dumpDir[MAX_PATH];
void Render2Dump(const char* arg, const wchar_t* dir)
{
    ID3D12Device* dev = XrDevice();
    wcscpy(g_dumpDir, dir);
    int cat, state, used = 0, n = 0;
    for (; dev && n < 8 && sscanf(arg, " %d %x%n", &cat, &state, &used) == 2; arg += used, n++)
    {
        auto& d = g_dump[n];
        if (cat < 0 || cat >= 4096 || !g_cat[cat]) break;
        d.t = g_cat[cat];
        d.cat = cat;
        d.state = (D3D12_RESOURCE_STATES)state;
        D3D12_RESOURCE_DESC td = d.t->GetDesc();
        UINT64 size = 0;
        dev->GetCopyableFootprints(&td, 0, 1, 0, &d.fp, NULL, NULL, &size);
        D3D12_HEAP_PROPERTIES heap = {D3D12_HEAP_TYPE_READBACK, D3D12_CPU_PAGE_PROPERTY_UNKNOWN, D3D12_MEMORY_POOL_UNKNOWN, 0, 0};
        D3D12_RESOURCE_DESC b = {};
        b.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        b.Width = size; b.Height = 1; b.DepthOrArraySize = 1; b.MipLevels = 1; b.SampleDesc.Count = 1;
        b.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        if (FAILED(dev->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &b, D3D12_RESOURCE_STATE_COPY_DEST, NULL, __uuidof(ID3D12Resource), (void**)&d.buf))) break;
    }
    for (int i = n; i < 8; i++) g_dump[i].t = NULL;
    LOG("lab: dump of %d textures", n);
    InterlockedExchange(&g_dumpAsk, n);
}
void Render2DumpAt(ID3D12GraphicsCommandList* l)
{
    if (!g_dumpAsk || !InterlockedExchange(&g_dumpAsk, 0)) return;
    for (auto& d : g_dump)
    {
        if (!d.t) continue;
        D3D12_RESOURCE_BARRIER b;
        Barrier(d.t, d.state, D3D12_RESOURCE_STATE_COPY_SOURCE, &b);
        l->ResourceBarrier(1, &b);
        D3D12_TEXTURE_COPY_LOCATION to = {}, from = {};
        to.pResource = d.buf; to.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT; to.PlacedFootprint = d.fp;
        from.pResource = d.t; from.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        l->CopyTextureRegion(&to, 0, 0, 0, &from, NULL);
        Barrier(d.t, D3D12_RESOURCE_STATE_COPY_SOURCE, d.state, &b);
        l->ResourceBarrier(1, &b);
    }
    InterlockedExchange(&g_dumpWait, 12);
}
static void DumpWrite()
{
    if (g_dumpWait <= 0 || InterlockedDecrement(&g_dumpWait)) return;
    for (auto& d : g_dump)
    {
        if (!d.t || !d.buf) continue;
        void* m = NULL;
        if (SUCCEEDED(d.buf->Map(0, NULL, &m)))
        {
            wchar_t p[MAX_PATH];
            swprintf(p, MAX_PATH, L"%ls\\tex-cat%d-%ux%u-pitch%u-f%d.bin", g_dumpDir, d.cat, d.fp.Footprint.Width, d.fp.Footprint.Height, d.fp.Footprint.RowPitch, (int)d.fp.Footprint.Format);
            FILE* f = _wfopen(p, L"wb");
            if (f) { fwrite(m, 1, (size_t)d.fp.Footprint.RowPitch * d.fp.Footprint.Height, f); fclose(f); }
            d.buf->Unmap(0, NULL);
        }
        d.buf->Release();
        d.buf = NULL;
    }
    LOG("lab: dump written");
}

void Render2Timeline(int presents, const char* path)
{
    ID3D12CommandQueue* queue = XrGameQueue();
    if (!g_notes) g_notes = (TimeNote*)malloc(NOTES * sizeof *g_notes);
    if (!g_notes || !queue) return;
    if (!g_ecl && g_hf->hook_ex(g_mod, (uintptr_t)(*(void***)queue)[10], (void*)EclDetour, (void**)&g_ecl, 0)) LOG("lab: the queue not hooked");
    snprintf(g_notePath, sizeof g_notePath, "%s", path);
    InterlockedExchange(&g_noteN, 0);
    InterlockedExchange(&g_noteLeft, presents);
}

void Render2TraceDlss(ID3D12GraphicsCommandList* list, int run) { if (g_trace > 0) LOG("trace: list %p: DLSS run %d", (void*)list, run); }
void Render2TracePresent()
{
    DumpWrite();
    if (g_trace > 0 && InterlockedDecrement(&g_trace) >= 0) LOG("trace: present (%ld more)", g_trace);
}

void Render2Trace(int presents)
{
    ID3D12Device* dev = XrDevice();
    ID3D12CommandQueue* queue = XrGameQueue();
    if (!dev || !queue) return;
    for (int i = 0; i < 4; i++) g_bb[i] = XrBackBuffer(i);
    if (!g_rtv)
    {
        ID3D12CommandAllocator* alloc = NULL;
        ID3D12GraphicsCommandList* list = NULL;
        if (FAILED(dev->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, __uuidof(ID3D12CommandAllocator), (void**)&alloc)) ||
            FAILED(dev->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, alloc, NULL, __uuidof(ID3D12GraphicsCommandList), (void**)&list)))
        {
            if (alloc) alloc->Release();
            LOG("trace: no command list to hook from");
            return;
        }
        void** lv = *(void***)list;
        void** dv = *(void***)dev;
        void** qv = *(void***)queue;
        g_rtvInc = dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
        struct { int slot; void** vt; void* detour; void** original; } hooks[] = {
            {20, dv, (void*)RtvDetour, (void**)&g_rtv}, {46, lv, (void*)OmDetour, (void**)&g_om},   {26, lv, (void*)RbDetour, (void**)&g_rb},
            {17, lv, (void*)CrDetour, (void**)&g_cr},   {16, lv, (void*)CtrDetour, (void**)&g_ctr}, {10, qv, (void*)EclDetour, (void**)&g_ecl},
            {12, lv, (void*)DiDetour, (void**)&g_di},   {13, lv, (void*)DiiDetour, (void**)&g_dii}, {25, lv, (void*)PsoDetour, (void**)&g_pso},
            {30, lv, (void*)RsDetour, (void**)&g_rs},   {32, lv, (void*)TblDetour, (void**)&g_tbl}, {36, lv, (void*)K32Detour, (void**)&g_k32},
            {38, lv, (void*)CbvDetour, (void**)&g_cbv}, {40, lv, (void*)SrvDetour, (void**)&g_srv},
            {18, dv, (void*)MkSrvDetour, (void**)&g_mkSrv}, {19, dv, (void*)MkUavDetour, (void**)&g_mkUav}, {23, dv, (void*)CdDetour, (void**)&g_cd},
            {24, dv, (void*)CdsDetour, (void**)&g_cds}, {28, lv, (void*)HeapsDetour, (void**)&g_heaps}, {31, lv, (void*)CtblDetour, (void**)&g_ctbl},
            {14, lv, (void*)DispDetour, (void**)&g_disp}};
        g_viewInc = dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
        *(void**)&g_views = calloc(VIEWS, sizeof *g_views);
        if (!g_views) return;
        int bad = 0;
        for (auto& h : hooks) if (!*h.original) bad += g_hf->hook_ex(g_mod, (uintptr_t)h.vt[h.slot], h.detour, h.original, 0) ? 1 : 0;
        list->Release();
        alloc->Release();
        LOG("trace: D3D12 followed%s (render target views are named from now on: resize the window first)", bad ? " - NOT all hooked" : "");
        return;
    }
    InterlockedExchange(&g_trace, presents);
    LOG("trace: the next %d presents; back buffers %p %p %p", presents, (void*)g_bb[0], (void*)g_bb[1], (void*)g_bb[2]);
}
