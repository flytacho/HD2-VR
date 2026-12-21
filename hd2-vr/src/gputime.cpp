/* Lab "gputime <presents>": what the GPU spends a frame on. A timestamp before and after each compute pass, at each change of the targets
 * drawn into, at each run of DLSS and at each list's end; read back, put in order and written to gputime.csv (milliseconds, what, its size or
 * number of draws, its pipeline, its targets). "gputime 0" only follows the render target views from then on (resize the window after it: they
 * are known by how they are made). Nothing of it runs but in the lab, once asked for. */
#include "common.h"

struct Mark { char kind; uint32_t a, b, c; void *pso, *list; D3D12_RESOURCE_DESC target; };
static const UINT MARKS = 24576;
static ID3D12QueryHeap* g_heap;
static ID3D12Resource* g_buf;
static Mark* g_marks;
static volatile LONG g_n, g_on, g_left;
static thread_local struct { ID3D12GraphicsCommandList* list; uint32_t draws; void* pso; } t_g;

static struct { SIZE_T at; D3D12_RESOURCE_DESC d; } g_views[4096];
static SRWLOCK g_viewLock = SRWLOCK_INIT;
static void Know(SIZE_T at, ID3D12Resource* r)
{
    if (!at || !r) return;
    D3D12_RESOURCE_DESC d = r->GetDesc();
    AcquireSRWLockExclusive(&g_viewLock);
    for (uint32_t i = 0, k = (uint32_t)(at >> 3); i < 64; i++) { auto& v = g_views[(k + i) & 4095]; if (!v.at || v.at == at) { v.at = at; v.d = d; break; } }
    ReleaseSRWLockExclusive(&g_viewLock);
}
static D3D12_RESOURCE_DESC Of(SIZE_T at)
{
    D3D12_RESOURCE_DESC d = {};
    AcquireSRWLockShared(&g_viewLock);
    for (uint32_t i = 0, k = (uint32_t)(at >> 3); i < 64; i++) { auto& v = g_views[(k + i) & 4095]; if (v.at == at) { d = v.d; break; } if (!v.at) break; }
    ReleaseSRWLockShared(&g_viewLock);
    return d;
}
typedef void(STDMETHODCALLTYPE* RtvFn)(ID3D12Device*, ID3D12Resource*, const D3D12_RENDER_TARGET_VIEW_DESC*, D3D12_CPU_DESCRIPTOR_HANDLE);
typedef void(STDMETHODCALLTYPE* DsvFn)(ID3D12Device*, ID3D12Resource*, const D3D12_DEPTH_STENCIL_VIEW_DESC*, D3D12_CPU_DESCRIPTOR_HANDLE);
typedef HRESULT(STDMETHODCALLTYPE* CloseFn)(ID3D12GraphicsCommandList*);
static RtvFn g_rtv;
static DsvFn g_dsv;
static CloseFn g_close;
static void STDMETHODCALLTYPE RtvDetour(ID3D12Device* d, ID3D12Resource* r, const D3D12_RENDER_TARGET_VIEW_DESC* v, D3D12_CPU_DESCRIPTOR_HANDLE h) { Know(h.ptr, r); g_rtv(d, r, v, h); }
static void STDMETHODCALLTYPE DsvDetour(ID3D12Device* d, ID3D12Resource* r, const D3D12_DEPTH_STENCIL_VIEW_DESC* v, D3D12_CPU_DESCRIPTOR_HANDLE h) { Know(h.ptr, r); g_dsv(d, r, v, h); }

static void Put(ID3D12GraphicsCommandList* l, char kind, uint32_t a, uint32_t b, uint32_t c, const D3D12_RESOURCE_DESC* target)
{
    D3D12_COMMAND_LIST_TYPE t = l->GetType();
    if (t != D3D12_COMMAND_LIST_TYPE_DIRECT && t != D3D12_COMMAND_LIST_TYPE_COMPUTE) return;
    LONG i = InterlockedIncrement(&g_n) - 1;
    if (i >= (LONG)MARKS) return;
    Mark m = {kind, a, b, c, t_g.list == l ? t_g.pso : NULL, l, {}};
    if (target) m.target = *target;
    g_marks[i] = m;
    l->EndQuery(g_heap, D3D12_QUERY_TYPE_TIMESTAMP, (UINT)i);
}
static void At(ID3D12GraphicsCommandList* l) { if (t_g.list != l) t_g = {l, 0, NULL}; }
void GpuPso(ID3D12GraphicsCommandList* l, void* pso) { if (!g_on) return; At(l); t_g.pso = pso; }
void GpuDraw(ID3D12GraphicsCommandList* l) { if (!g_on) return; At(l); t_g.draws++; }
void GpuTargets(ID3D12GraphicsCommandList* l, UINT n, const D3D12_CPU_DESCRIPTOR_HANDLE* rt, const D3D12_CPU_DESCRIPTOR_HANDLE* depth)
{
    if (!g_on) return;
    At(l);
    D3D12_RESOURCE_DESC d = n && rt ? Of(rt[0].ptr) : depth ? Of(depth->ptr) : D3D12_RESOURCE_DESC();
    Put(l, 't', n, depth != NULL, t_g.draws, &d);
    t_g.draws = 0;
}
void GpuDispatch(ID3D12GraphicsCommandList* l, bool after, UINT x, UINT y, UINT z) { if (!g_on) return; At(l); Put(l, after ? 'C' : 'c', x, y, z, NULL); }
void GpuRun(ID3D12GraphicsCommandList* l, int run) { if (!g_on) return; At(l); Put(l, 'D', (uint32_t)run, 0, 0, NULL); }
static HRESULT STDMETHODCALLTYPE CloseDetour(ID3D12GraphicsCommandList* l)
{
    if (g_on) { At(l); Put(l, 'e', 0, 0, t_g.draws, NULL); t_g = {}; }
    return g_close(l);
}

void GpuTime(int presents)
{
    ID3D12Device* dev = XrDevice();
    if (!dev) return;
    if (!g_heap)
    {
        D3D12_QUERY_HEAP_DESC qd = {D3D12_QUERY_HEAP_TYPE_TIMESTAMP, MARKS, 0};
        D3D12_HEAP_PROPERTIES rb = {D3D12_HEAP_TYPE_READBACK, D3D12_CPU_PAGE_PROPERTY_UNKNOWN, D3D12_MEMORY_POOL_UNKNOWN, 0, 0};
        D3D12_RESOURCE_DESC bd = {};
        bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        bd.Width = MARKS * 8; bd.Height = 1; bd.DepthOrArraySize = 1; bd.MipLevels = 1; bd.SampleDesc.Count = 1;
        bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        ID3D12CommandAllocator* al = NULL;
        ID3D12GraphicsCommandList* li = NULL;
        bool ok = SUCCEEDED(dev->CreateQueryHeap(&qd, __uuidof(ID3D12QueryHeap), (void**)&g_heap)) &&
            SUCCEEDED(dev->CreateCommittedResource(&rb, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_COPY_DEST, NULL, __uuidof(ID3D12Resource), (void**)&g_buf)) &&
            SUCCEEDED(dev->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, __uuidof(ID3D12CommandAllocator), (void**)&al)) &&
            SUCCEEDED(dev->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, al, NULL, __uuidof(ID3D12GraphicsCommandList), (void**)&li)) &&
            !g_hf->hook_ex(g_mod, (uintptr_t)(*(void***)li)[9], (void*)CloseDetour, (void**)&g_close, 0) &&
            !g_hf->hook_ex(g_mod, (uintptr_t)(*(void***)dev)[20], (void*)RtvDetour, (void**)&g_rtv, 0) &&
            !g_hf->hook_ex(g_mod, (uintptr_t)(*(void***)dev)[21], (void*)DsvDetour, (void**)&g_dsv, 0);
        if (li) { li->Close(); li->Release(); }
        if (al) al->Release();
        g_marks = (Mark*)calloc(MARKS, sizeof(Mark));
        LOG("lab: gputime: %s", ok ? "following lists and views" : "NOT possible");
        if (!ok) { g_heap = NULL; return; }
    }
    if (presents <= 0 || g_on) return;
    g_n = 0;
    InterlockedExchange(&g_left, presents + 1);
}
/* the render thread at each present */
void GpuPresent()
{
    if (!g_left) return;
    LONG left = g_left;
    if (!g_on) { InterlockedExchange(&g_on, 1); return; } /* (from this present on) */
    Mark p = {'P', 0, 0, 0, NULL, NULL, {}};
    (void)p;
    if ((left = InterlockedDecrement(&g_left)) > 0) return;
    InterlockedExchange(&g_on, 0);
    ID3D12Device* dev = XrDevice();
    ID3D12CommandQueue* q = XrGameQueue();
    UINT n = (UINT)(g_n < (LONG)MARKS ? g_n : (LONG)MARKS);
    ID3D12CommandAllocator* al = NULL;
    ID3D12GraphicsCommandList* li = NULL;
    ID3D12Fence* f = NULL;
    UINT64 freq = 0, *m = NULL;
    Sleep(60); /* (lists still being recorded end, and go) */
    if (!n || !q || FAILED(dev->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, __uuidof(ID3D12CommandAllocator), (void**)&al)) ||
        FAILED(dev->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, al, NULL, __uuidof(ID3D12GraphicsCommandList), (void**)&li)) ||
        FAILED(dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, __uuidof(ID3D12Fence), (void**)&f)) || FAILED(q->GetTimestampFrequency(&freq))) { LOG("lab: gputime: nothing to read"); return; }
    li->ResolveQueryData(g_heap, D3D12_QUERY_TYPE_TIMESTAMP, 0, n, g_buf, 0);
    li->Close();
    ID3D12CommandList* lists[] = {li};
    q->ExecuteCommandLists(1, lists);
    q->Signal(f, 1);
    for (int i = 0; i < 2000 && f->GetCompletedValue() < 1; i++) Sleep(1);
    wchar_t path[MAX_PATH];
    swprintf(path, MAX_PATH, L"%ls\\gputime.csv", LabDir());
    FILE* out = _wfopen(path, L"w");
    if (out && SUCCEEDED(g_buf->Map(0, NULL, (void**)&m)))
    {
        UINT64 first = ~0ull;
        for (UINT i = 0; i < n; i++) if (m[i] && m[i] < first) first = m[i];
        for (UINT i = 0; i < n; i++)
        {
            const Mark& k = g_marks[i];
            fprintf(out, "%.5f,%c,%u,%u,%u,%p,%p,%llu,%u,%d\n", m[i] ? (double)(m[i] - first) * 1000.0 / (double)freq : -1.0, k.kind, k.a, k.b, k.c, k.pso, k.list, (unsigned long long)k.target.Width, k.target.Height, (int)k.target.Format);
        }
        g_buf->Unmap(0, NULL);
    }
    if (out) fclose(out);
    LOG("lab: gputime: %u marks written%s", n, g_n > (LONG)MARKS ? " (more did not fit)" : "");
    f->Release(); li->Release(); al->Release();
}
