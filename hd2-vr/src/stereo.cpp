/* Stereo from one picture (stereo=1). The game renders one view, from between your eyes; each eye's picture is made from
 * it and the game's own depth buffer: every pixel moved sideways by how near it is - half your eyes' distance over its
 * distance, in the picture's scale - the way that eye sees it. The game renders once, at its full frame rate, and its
 * TAA / DLSS see one steady camera; the two eyes cost a few small GPU passes.
 *
 * The depth: DLSS gets the scene's depth buffer every frame (NGX's EvaluateFeature, its "Depth" parameter). That call
 * is hooked, and just before DLSS runs a compute pass on the game's own command list copies the depth into a texture of
 * ours (DLSS needs it readable by shaders then, so reading it is safe; DLSS sets its own GPU state after, as it always
 * does). At the present that copy goes beside the frame's colour copy (xr.cpp's CaptureFrame), so each frame carries
 * its own depth.
 *
 * The eyes (the frame thread, per new frame): every pixel of the picture is put where each eye sees it - the nearest
 * one wins where two land on the same pixel (what is in front hides what is behind), with the exact place in the
 * picture it came from kept, so the resolve samples there and the picture stays sharp. Where an eye sees around a near
 * edge - background the middle view never saw - the background beside it is stretched over. Thin near things (a gun's
 * barrel) survive: every pixel is moved, none searched for.
 *
 * The parameter map's layout (the NGX SDK's NVSDK_NGX_Parameter: eight Set overloads, eight Get, Reset; MSVC puts
 * overloaded virtuals in reverse order): the driver's _nvngx.dll 621.40, disassembled - slots 0-7 the setters, 8
 * Get(void**), 9 Get(ID3D12Resource**) (the same function), 10 the D3D11 one, 11 Get(int*), 12 Get(unsigned*), 13
 * Get(double*), 14 Get(float*), 15 Get(unsigned long long*), 16 Reset. Only getters are called, and only when the map's
 * methods lie in _nvngx.dll and the resource it gives is a D3D12 one. */
#include "common.h"
#include <d3dcommon.h>

/* ---- the D3D12 objects (made with the session, used by the game's DLSS thread, the render thread and the frame thread) */

static SRWLOCK g_lock = SRWLOCK_INIT;
static ID3D12Device* g_dev;
static ID3D12RootSignature* g_root;      /* one for every pass: constants, two SRV tables, a UAV table, a linear sampler */
static ID3D12PipelineState *g_grabPso, *g_clearPso, *g_splatPso, *g_resolvePso, *g_halfPso;
static DXGI_FORMAT g_resolveFormat, g_halfFormat;
static ID3DBlob *g_vsCode, *g_psCode, *g_halfCode;
static ID3D12DescriptorHeap *g_heap, *g_rtvHeap;
static UINT g_inc, g_rtvInc;
/* the shader-visible heap: the game's depth (a ring, one a DLSS run), the stage, each capture's colour and depth, the
 * splat buffer as a UAV and an SRV, each capture's colour for its half-size picture */
enum { H_GAME_DEPTH = 0, H_STAGE = 8, H_CAPTURE = 9, H_SPLAT_UAV = 17, H_SPLAT_SRV = 18, H_HALF = 19, H_COUNT = 23 };

static ID3D12Resource* g_stage;          /* the depth DLSS got last (R32_FLOAT, render size); rests in COPY_SOURCE */
static uint32_t g_stageW, g_stageH;
static volatile LONG g_stageSerial;      /* depth grabs recorded */
static LONG g_copiedSerial;              /* the grab last copied beside a frame */
static ID3D12Resource* g_slotDepth[4];   /* each capture slot's depth; rests in PIXEL_SHADER_RESOURCE */
static uint32_t g_slotW[4], g_slotH[4];
static ID3D12Resource* g_splat;          /* the eyes' landing buffer: W x H x 2 of packed (shift, source x); rests as UAV */
static uint32_t g_splatW, g_splatH;
static uint32_t g_warps;
static uint32_t g_clock;                 /* ticks once a depth grab and once an eyes' pass (the graveyard's time) */
struct Grave { ID3D12Resource* r; uint32_t at; };
static Grave g_grave[8];                 /* resources replaced while the GPU may still use them: released 16 ticks later */

/* GPU time of the eyes (timestamps around them) */
static ID3D12QueryHeap* g_queries;
static ID3D12Resource* g_queryBuf;
static UINT64* g_queryMem;
static UINT64 g_tsFreq;
static double g_gpuMsSum;
static uint32_t g_gpuMsN;

/* what was seen (logs) */
static volatile LONG g_evals, g_grabs, g_copies, g_warpsDone, g_noDepth;
static volatile LONG g_inverted = -1;    /* DLSS's DepthInverted flag at its creation (-1 not seen) */
static volatile LONG g_createW, g_createH;
static volatile LONG g_ngxBad;
/* lab: the order on the game's queue (StereoOrderTest) */
static ID3D12CommandQueue* g_gameQueue;
static volatile LONG g_orderLeft;
static void* volatile g_grabList;
static volatile LONG g_grabListSerial;
static int g_dilate = 2;                 /* near edges taken this many depth texels out to either side (see the splat) */

static D3D12_CPU_DESCRIPTOR_HANDLE Cpu(UINT i) { D3D12_CPU_DESCRIPTOR_HANDLE h = g_heap->GetCPUDescriptorHandleForHeapStart(); h.ptr += (SIZE_T)i * g_inc; return h; }
static D3D12_GPU_DESCRIPTOR_HANDLE Gpu(UINT i) { D3D12_GPU_DESCRIPTOR_HANDLE h = g_heap->GetGPUDescriptorHandleForHeapStart(); h.ptr += (UINT64)i * g_inc; return h; }
static D3D12_CPU_DESCRIPTOR_HANDLE Rtv(UINT i) { D3D12_CPU_DESCRIPTOR_HANDLE h = g_rtvHeap->GetCPUDescriptorHandleForHeapStart(); h.ptr += (SIZE_T)i * g_rtvInc; return h; }

static void Bury(ID3D12Resource* r)
{
    if (!r) return;
    for (Grave& g : g_grave)
        if (!g.r) { g.r = r; g.at = g_clock; return; }
    r->Release(); /* (eight replaced at once: never - sizes change a few times a session) */
}
static void Sweep()
{
    for (Grave& g : g_grave)
        if (g.r && g_clock - g.at > 16) { g.r->Release(); g.r = NULL; }
}

static ID3D12Resource* Texture(uint32_t w, uint32_t h, uint16_t layers, DXGI_FORMAT f, D3D12_RESOURCE_FLAGS flags, D3D12_RESOURCE_STATES state)
{
    D3D12_HEAP_PROPERTIES heap = {D3D12_HEAP_TYPE_DEFAULT, D3D12_CPU_PAGE_PROPERTY_UNKNOWN, D3D12_MEMORY_POOL_UNKNOWN, 0, 0};
    D3D12_RESOURCE_DESC d = {};
    d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    d.Width = w;
    d.Height = h;
    d.DepthOrArraySize = layers;
    d.MipLevels = 1;
    d.Format = f;
    d.SampleDesc.Count = 1;
    d.Flags = flags;
    ID3D12Resource* r = NULL;
    if (FAILED(g_dev->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &d, state, NULL, __uuidof(ID3D12Resource), (void**)&r))) return NULL;
    return r;
}

static void Srv(ID3D12Resource* r, DXGI_FORMAT f, UINT index, bool array = false)
{
    D3D12_SHADER_RESOURCE_VIEW_DESC v = {};
    v.Format = f;
    v.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    if (array)
    {
        v.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2DARRAY;
        v.Texture2DArray.MipLevels = 1;
        v.Texture2DArray.ArraySize = 2;
    }
    else
    {
        v.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        v.Texture2D.MipLevels = 1;
    }
    g_dev->CreateShaderResourceView(r, &v, Cpu(index));
}

static void Uav(ID3D12Resource* r, DXGI_FORMAT f, UINT index, bool array = false)
{
    D3D12_UNORDERED_ACCESS_VIEW_DESC v = {};
    v.Format = f;
    if (array)
    {
        v.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2DARRAY;
        v.Texture2DArray.ArraySize = 2;
    }
    else v.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
    g_dev->CreateUnorderedAccessView(r, NULL, &v, Cpu(index));
}

static D3D12_RESOURCE_BARRIER Transition(ID3D12Resource* r, D3D12_RESOURCE_STATES from, D3D12_RESOURCE_STATES to)
{
    D3D12_RESOURCE_BARRIER b;
    Barrier(r, from, to, &b);
    return b;
}
static D3D12_RESOURCE_BARRIER UavBarrier(ID3D12Resource* r)
{
    D3D12_RESOURCE_BARRIER b = {};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
    b.UAV.pResource = r;
    return b;
}

/* ---- the shaders (compiled at the session's start: d3dcompiler_47.dll, which Windows has) ---- */

static const char* kGrab = R"(
Texture2D<float> depth : register(t0);
RWTexture2D<float> stage : register(u0);
cbuffer C : register(b0) { float4 c0; };          /* base x, y, width, height */
[numthreads(8, 8, 1)] void main(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= (uint)c0.z || id.y >= (uint)c0.w) return;
    stage[id.xy] = depth.Load(int3(id.xy + uint2(c0.xy), 0));
})";

static const char* kClear = R"(
RWTexture2DArray<uint> splat : register(u0);
cbuffer C : register(b0) { float4 c0; };          /* width, height */
[numthreads(16, 16, 1)] void main(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= (uint)c0.x || id.y >= (uint)c0.y) return;
    splat[uint3(id.xy, 0)] = 0;
    splat[uint3(id.xy, 1)] = 0;
})";

/* Each pixel of the picture to both eyes. Packed: bit 31 set (0 is "nothing landed"), the shift in eighths of a pixel
 * (11 bits: up to 255 px) above the source's x in 256ths of a pixel (20 bits): the largest wins, so the nearest. */
static const char* kSplat = R"(
Texture2D<float> depth : register(t1);
RWTexture2DArray<uint> splat : register(u0);
cbuffer C : register(b0) { float4 c0; float4 c1; float4 c2; };
/* c0: width, height, depth width, depth height; c1: shift numerator k (pixels x metres), near, far, reversed;
   c2: the nearest distance taken (metres), the edge dilation (depth texels to either side; 0 none) */
float LinearZ(float d)
{
    float n = c1.y, f = c1.z;
    if (c1.w > 0.5) return f > n ? n * f / (n + d * (f - n)) : n / max(d, 1e-8);
    return n * f / max(f - d * (f - n), 1e-8);
}
void Put(int x, uint y, uint eye, float shift, float source, float width)
{
    if (x < 0 || x >= (int)width) return;
    uint q = (uint)min(shift * 8.0 + 0.5, 2047.0);
    uint s = (uint)clamp(source * 256.0, 0.0, 1048575.0);
    InterlockedMax(splat[uint3(x, y, eye)], 0x80000000u | (q << 20) | s);
}
[numthreads(16, 16, 1)] void main(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= (uint)c0.x || id.y >= (uint)c0.y) return;
    int2 dp = int2((id.x + 0.5) * c0.z / c0.x, (id.y + 0.5) * c0.w / c0.y);
    /* c2.y: the depth texels this many to either side (and one up and down) taken too, the nearest kept - an edge's
       pixels, and the trail DLSS's history leaves behind a moving hand, go with the near side instead of staying at
       the background's depth (seen apart, in each eye elsewhere: the ghost outline around a moving hand or gun) */
    float z = LinearZ(depth.Load(int3(dp, 0)));
    int rx = (int)c2.y;
    if (rx > 0)
    {
        int2 hi = int2(c0.zw) - 1;
        [loop] for (int dy = -1; dy <= 1; dy++)
            [loop] for (int dx = -rx; dx <= rx; dx++)
                z = min(z, LinearZ(depth.Load(int3(clamp(dp + int2(dx, dy), int2(0, 0), hi), 0))));
    }
    z = max(z, c2.x);
    float shift = c1.x / z;
    float x = id.x + 0.5;
    int left = (int)floor(x + shift), right = (int)floor(x - shift);
    Put(left, id.y, 0, shift, left + 0.5 - shift, c0.x);
    Put(right, id.y, 1, shift, right + 0.5 + shift, c0.x);
})";

static const char* kResolveVs = R"(
float4 main(uint id : SV_VertexID) : SV_Position
{
    float2 p = float2((id << 1) & 2, id & 2);
    return float4(p * float2(2, -2) + float2(-1, 1), 0, 1);
})";

/* An eye's pixel: the source's colour where it came from. Nothing landed - the eye sees around a near edge, background
 * the middle view never saw: the farther of the nearest landed pixels each side is that background, and the picture is
 * continued from it mirrored, away from the near edge, softer the deeper into the gap - like background out of focus
 * beside what you look at. (The lab's first try stretched the edge's pixel over the gap: streaks; the second mirrored
 * it sharp: a sharp beam beside a hand came back as a ghostly double.) */
static const char* kResolvePs = R"(
Texture2D<float4> color : register(t0);
Texture2DArray<uint> splat : register(t1);
SamplerState lin : register(s0);
cbuffer C : register(b0) { float4 c0; };          /* width, height, eye, hole search radius */
float4 main(float4 pos : SV_Position) : SV_Target
{
    int2 p = int2(pos.xy);
    uint eye = (uint)c0.z;
    uint v = splat.Load(int4(p, eye, 0));
    float xs = pos.x;
    if (v != 0) xs = (v & 0xFFFFF) / 256.0;
    else
    {
        uint l = 0, r = 0;
        int al = 0, ar = 0, radius = (int)c0.w;
        [loop] for (int a = 1; a <= radius && (l == 0 || r == 0); a++)
        {
            if (l == 0 && p.x - a >= 0) { l = splat.Load(int4(p.x - a, p.y, eye, 0)); al = a; }
            if (r == 0 && p.x + a < (int)c0.x) { r = splat.Load(int4(p.x + a, p.y, eye, 0)); ar = a; }
        }
        bool left = l != 0 && (r == 0 || (l >> 20) <= (r >> 20));
        uint pick = left ? l : r;
        if (pick != 0)
        {
            int a = left ? al : ar;
            float from = (pick & 0xFFFFF) / 256.0;
            float base = left ? from - (a - 1) : from + (a - 1), blur = 1.0 + 0.35 * a;
            float4 sum = 0;
            [unroll] for (int j = -1; j <= 1; j++)
                [unroll] for (int i = -1; i <= 1; i++)
                    sum += color.SampleLevel(lin, float2(base + i * blur, pos.y + j * blur) / c0.xy, 0);
            return sum / 9.0;
        }
    }
    return color.SampleLevel(lin, float2(xs, pos.y) / c0.xy, 0);
})";

/* half the size: between four pixels, so each counts the same */
static const char* kHalfPs = R"(
Texture2D<float4> color : register(t0);
SamplerState lin : register(s0);
cbuffer C : register(b0) { float4 c0; };          /* width, height of the half */
float4 main(float4 pos : SV_Position) : SV_Target { return float4(color.SampleLevel(lin, pos.xy / c0.xy, 0).rgb, 1); })";

typedef HRESULT(WINAPI* CompileFn)(LPCVOID, SIZE_T, LPCSTR, const void*, void*, LPCSTR, LPCSTR, UINT, UINT, ID3DBlob**, ID3DBlob**);
static ID3DBlob* Compile(const char* src, const char* target, const char* what)
{
    static CompileFn compile;
    if (!compile)
    {
        HMODULE m = LoadLibraryW(L"d3dcompiler_47.dll");
        compile = m ? (CompileFn)GetProcAddress(m, "D3DCompile") : NULL;
        if (!compile) { LOG("stereo: d3dcompiler_47.dll not found: mono"); return NULL; }
    }
    ID3DBlob *code = NULL, *err = NULL;
    HRESULT hr = compile(src, strlen(src), what, NULL, NULL, "main", target, 1u << 15 /* optimisation level 3 */, 0, &code, &err);
    if (FAILED(hr)) LOG("stereo: the %s shader did not compile (%08lx): %s", what, (unsigned long)hr, err ? (const char*)err->GetBufferPointer() : "");
    if (err) err->Release();
    return SUCCEEDED(hr) ? code : NULL;
}

static ID3D12PipelineState* ComputePso(const char* src, const char* what)
{
    ID3DBlob* cs = Compile(src, "cs_5_0", what);
    if (!cs) return NULL;
    D3D12_COMPUTE_PIPELINE_STATE_DESC d = {};
    d.pRootSignature = g_root;
    d.CS = {cs->GetBufferPointer(), cs->GetBufferSize()};
    ID3D12PipelineState* pso = NULL;
    if (FAILED(g_dev->CreateComputePipelineState(&d, __uuidof(ID3D12PipelineState), (void**)&pso))) { LOG("stereo: the %s pass could not be made", what); pso = NULL; }
    cs->Release();
    return pso;
}

static bool MakeRoot()
{
    D3D12_DESCRIPTOR_RANGE ranges[3] = {};
    ranges[0] = {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 0, 0, D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND};
    ranges[1] = {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 1, 0, D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND};
    ranges[2] = {D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 1, 0, 0, D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND};
    D3D12_ROOT_PARAMETER params[4] = {};
    params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    params[0].Constants = {0, 0, 12};
    for (int i = 0; i < 3; i++)
    {
        params[1 + i].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        params[1 + i].DescriptorTable = {1, &ranges[i]};
    }
    D3D12_STATIC_SAMPLER_DESC s = {};
    s.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
    s.AddressU = s.AddressV = s.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    s.MaxLOD = D3D12_FLOAT32_MAX;
    s.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    D3D12_ROOT_SIGNATURE_DESC d = {4, params, 1, &s, D3D12_ROOT_SIGNATURE_FLAG_NONE};
    typedef HRESULT(WINAPI * SerializeFn)(const D3D12_ROOT_SIGNATURE_DESC*, D3D_ROOT_SIGNATURE_VERSION, ID3DBlob**, ID3DBlob**);
    HMODULE m = GetModuleHandleW(L"d3d12.dll");
    SerializeFn serialize = m ? (SerializeFn)GetProcAddress(m, "D3D12SerializeRootSignature") : NULL;
    ID3DBlob *blob = NULL, *err = NULL;
    if (!serialize || FAILED(serialize(&d, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &err)))
    {
        LOG("stereo: the root signature could not be made%s%s", err ? ": " : "", err ? (const char*)err->GetBufferPointer() : "");
        if (err) err->Release();
        return false;
    }
    HRESULT hr = g_dev->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), __uuidof(ID3D12RootSignature), (void**)&g_root);
    blob->Release();
    return SUCCEEDED(hr);
}

static void FreeAll()
{
    for (Grave& g : g_grave) if (g.r) { g.r->Release(); g.r = NULL; }
    ID3D12Resource** res[] = {&g_stage, &g_slotDepth[0], &g_slotDepth[1], &g_slotDepth[2], &g_slotDepth[3], &g_splat, &g_queryBuf};
    for (ID3D12Resource** r : res) if (*r) { (*r)->Release(); *r = NULL; }
    ID3D12PipelineState** psos[] = {&g_grabPso, &g_clearPso, &g_splatPso, &g_resolvePso, &g_halfPso};
    for (ID3D12PipelineState** p : psos) if (*p) { (*p)->Release(); *p = NULL; }
    if (g_root) g_root->Release();
    if (g_heap) g_heap->Release();
    if (g_rtvHeap) g_rtvHeap->Release();
    if (g_queries) g_queries->Release();
    if (g_vsCode) g_vsCode->Release();
    if (g_psCode) g_psCode->Release();
    if (g_halfCode) g_halfCode->Release();
    g_root = NULL; g_heap = g_rtvHeap = NULL; g_queries = NULL; g_vsCode = g_psCode = g_halfCode = NULL;
    g_gameQueue = NULL;
    g_queryMem = NULL;
    g_stageW = g_stageH = g_splatW = g_splatH = 0;
    for (int i = 0; i < 4; i++) g_slotW[i] = g_slotH[i] = 0;
    g_resolveFormat = g_halfFormat = DXGI_FORMAT_UNKNOWN;
    g_dev = NULL;
}

bool StereoInit(ID3D12Device* dev, ID3D12CommandQueue* queue)
{
    AcquireSRWLockExclusive(&g_lock);
    g_dev = dev;
    g_gameQueue = queue;
    bool ok = MakeRoot();
    D3D12_DESCRIPTOR_HEAP_DESC hd = {D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, H_COUNT, D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0};
    D3D12_DESCRIPTOR_HEAP_DESC rd = {D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 3, D3D12_DESCRIPTOR_HEAP_FLAG_NONE, 0};
    ok = ok && SUCCEEDED(dev->CreateDescriptorHeap(&hd, __uuidof(ID3D12DescriptorHeap), (void**)&g_heap)) &&
        SUCCEEDED(dev->CreateDescriptorHeap(&rd, __uuidof(ID3D12DescriptorHeap), (void**)&g_rtvHeap));
    if (ok)
    {
        g_inc = dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
        g_rtvInc = dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
        g_grabPso = ComputePso(kGrab, "depth grab");
        g_clearPso = ComputePso(kClear, "clear");
        g_splatPso = ComputePso(kSplat, "splat");
        g_vsCode = Compile(kResolveVs, "vs_5_0", "resolve vs");
        g_psCode = Compile(kResolvePs, "ps_5_0", "resolve ps");
        g_halfCode = Compile(kHalfPs, "ps_5_0", "half ps");
        ok = g_grabPso && g_clearPso && g_splatPso && g_vsCode && g_psCode && g_halfCode;
    }
    if (ok)
    {
        /* timestamps: 8 frames' begin and end, read 3 frames later */
        D3D12_QUERY_HEAP_DESC qd = {D3D12_QUERY_HEAP_TYPE_TIMESTAMP, 16, 0};
        D3D12_HEAP_PROPERTIES rb = {D3D12_HEAP_TYPE_READBACK, D3D12_CPU_PAGE_PROPERTY_UNKNOWN, D3D12_MEMORY_POOL_UNKNOWN, 0, 0};
        D3D12_RESOURCE_DESC bd = {};
        bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        bd.Width = 16 * 8;
        bd.Height = 1; bd.DepthOrArraySize = 1; bd.MipLevels = 1; bd.SampleDesc.Count = 1;
        bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        if (FAILED(dev->CreateQueryHeap(&qd, __uuidof(ID3D12QueryHeap), (void**)&g_queries)) ||
            FAILED(dev->CreateCommittedResource(&rb, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_COPY_DEST, NULL, __uuidof(ID3D12Resource), (void**)&g_queryBuf)) ||
            FAILED(g_queryBuf->Map(0, NULL, (void**)&g_queryMem)) || FAILED(queue->GetTimestampFrequency(&g_tsFreq)))
            g_queryMem = NULL;
    }
    if (!ok) { LOG("stereo: its GPU passes could not be made: mono"); FreeAll(); }
    else LOG("stereo: GPU passes ready (depth grab, splat, resolve)%s", g_queryMem ? "; timed" : "");
    ReleaseSRWLockExclusive(&g_lock);
    return ok;
}

/* (the game's queue drained first: a frame of its own may still hold a depth grab of ours) */
void StereoRelease(ID3D12CommandQueue* queue)
{
    AcquireSRWLockExclusive(&g_lock);
    ID3D12Fence* fence = NULL;
    HANDLE ev = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (g_dev && ev && SUCCEEDED(g_dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, __uuidof(ID3D12Fence), (void**)&fence)) && SUCCEEDED(queue->Signal(fence, 1)) &&
        SUCCEEDED(fence->SetEventOnCompletion(1, ev)))
        WaitForSingleObject(ev, 2000);
    if (fence) fence->Release();
    if (ev) CloseHandle(ev);
    FreeAll();
    ReleaseSRWLockExclusive(&g_lock);
}

/* ---- NGX: the game's DLSS - the depth it gets (stereo=2); each eye's own (stereo=1, eyes.cpp) ---- */

enum { NGX_GET_RESOURCE = 9, NGX_GET_INT = 11, NGX_GET_UINT = 12, NGX_GET_FLOAT = 14 };
typedef int (*NgxEvalFn)(ID3D12GraphicsCommandList*, const void*, const void*, void*);
typedef int (*NgxCreateFn)(ID3D12GraphicsCommandList*, int, void*, void**);
typedef int (*NgxReleaseFn)(void*);
static NgxEvalFn g_ngxEval;
static NgxCreateFn g_ngxCreate;
static NgxReleaseFn g_ngxRelease;
static HMODULE g_ngx;

static HMODULE ModuleOf(const void* p)
{
    HMODULE m = NULL;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCWSTR)p, &m);
    return m;
}

/* a getter of the parameter map: its method in _nvngx.dll, called with the name; true when it answered (1 = success) */
static bool NgxGet(const void* params, int slot, const char* name, void* out)
{
    uintptr_t vt = 0, fn = 0;
    if (!params || g_hf->read((uintptr_t)params, &vt, 8) || !vt || ModuleOf((void*)vt) != g_ngx) return false;
    if (g_hf->read(vt + 8 * (uintptr_t)slot, &fn, 8) || !fn || ModuleOf((void*)fn) != g_ngx) return false;
    return ((int (*)(const void*, const char*, void*))fn)(params, name, out) == 1;
}

/* the object a D3D12 resource: its methods in D3D12's own module */
static bool IsD3d12Resource(void* p)
{
    uintptr_t vt = 0;
    wchar_t name[MAX_PATH] = L"";
    if (!p || g_hf->read((uintptr_t)p, &vt, 8) || !vt) return false;
    HMODULE m = ModuleOf((void*)vt);
    if (!m || !GetModuleFileNameW(m, name, MAX_PATH)) return false;
    for (wchar_t* c = name; *c; c++) if (*c >= L'A' && *c <= L'Z') *c += 32;
    return wcsstr(name, L"d3d12") != NULL;
}

static DXGI_FORMAT DepthView(DXGI_FORMAT f)
{
    switch (f)
    {
    case DXGI_FORMAT_R32_TYPELESS: case DXGI_FORMAT_D32_FLOAT: case DXGI_FORMAT_R32_FLOAT: return DXGI_FORMAT_R32_FLOAT;
    case DXGI_FORMAT_R32G8X24_TYPELESS: case DXGI_FORMAT_D32_FLOAT_S8X24_UINT: return DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS;
    case DXGI_FORMAT_R24G8_TYPELESS: case DXGI_FORMAT_D24_UNORM_S8_UINT: return DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
    case DXGI_FORMAT_R16_TYPELESS: case DXGI_FORMAT_D16_UNORM: case DXGI_FORMAT_R16_UNORM: return DXGI_FORMAT_R16_UNORM;
    default: return DXGI_FORMAT_UNKNOWN;
    }
}

static void GrabDepth(ID3D12GraphicsCommandList* list, const void* params)
{
    InterlockedIncrement(&g_evals);
    AcquireSRWLockExclusive(&g_lock);
    static int logs;
    void* depth = NULL;
    if (!g_dev || !g_grabPso) { ReleaseSRWLockExclusive(&g_lock); return; }
    if (!NgxGet(params, NGX_GET_RESOURCE, "Depth", &depth) || !IsD3d12Resource(depth))
    {
        if (InterlockedIncrement(&g_ngxBad) == 1) LOG("stereo: DLSS's parameters gave no D3D12 depth (%p): mono", depth);
        ReleaseSRWLockExclusive(&g_lock);
        return;
    }
    ID3D12Resource* d = (ID3D12Resource*)depth;
    D3D12_RESOURCE_DESC desc = d->GetDesc();
    DXGI_FORMAT view = DepthView(desc.Format);
    unsigned w = 0, h = 0, bx = 0, by = 0;
    NgxGet(params, NGX_GET_UINT, "DLSS.Render.Subrect.Dimensions.Width", &w);
    NgxGet(params, NGX_GET_UINT, "DLSS.Render.Subrect.Dimensions.Height", &h);
    NgxGet(params, NGX_GET_UINT, "DLSS.Input.Depth.Subrect.Base.X", &bx);
    NgxGet(params, NGX_GET_UINT, "DLSS.Input.Depth.Subrect.Base.Y", &by);
    if (!w || !h) { w = g_createW > 0 ? (unsigned)g_createW : (unsigned)desc.Width; h = g_createH > 0 ? (unsigned)g_createH : desc.Height; }
    if (bx + w > desc.Width) { bx = 0; w = (unsigned)desc.Width; }
    if (by + h > desc.Height) { by = 0; h = desc.Height; }
    if (logs < 6 && (logs == 0 || w != g_stageW || h != g_stageH))
    {
        logs++;
        LOG("stereo: DLSS's depth %llux%u, DXGI format %d, flags %x; its render area %ux%u at %u,%u (the command list's type %d)",
            (unsigned long long)desc.Width, desc.Height, (int)desc.Format, (unsigned)desc.Flags, w, h, bx, by, (int)list->GetType());
    }
    if (view == DXGI_FORMAT_UNKNOWN || desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || desc.SampleDesc.Count != 1)
    {
        if (InterlockedIncrement(&g_ngxBad) == 1) LOG("stereo: DLSS's depth is in a form the mod does not read (format %d): mono", (int)desc.Format);
        ReleaseSRWLockExclusive(&g_lock);
        return;
    }
    LONG serial = g_stageSerial;
    g_clock++;
    if (!g_stage || g_stageW != w || g_stageH != h)
    {
        Bury(g_stage);
        g_stage = Texture(w, h, 1, DXGI_FORMAT_R32_FLOAT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
        g_stageW = g_stage ? w : 0;
        g_stageH = g_stage ? h : 0;
        if (g_stage) Uav(g_stage, DXGI_FORMAT_R32_FLOAT, H_STAGE);
    }
    Sweep();
    if (g_stage)
    {
        UINT ring = H_GAME_DEPTH + (UINT)(serial % 8);
        D3D12_SHADER_RESOURCE_VIEW_DESC v = {};
        v.Format = view;
        v.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        v.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        v.Texture2D.MipLevels = 1;
        g_dev->CreateShaderResourceView(d, &v, Cpu(ring));
        D3D12_RESOURCE_BARRIER b = Transition(g_stage, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        list->ResourceBarrier(1, &b);
        list->SetComputeRootSignature(g_root);
        list->SetDescriptorHeaps(1, &g_heap);
        list->SetPipelineState(g_grabPso);
        float c[4] = {(float)bx, (float)by, (float)w, (float)h};
        list->SetComputeRoot32BitConstants(0, 4, c, 0);
        list->SetComputeRootDescriptorTable(1, Gpu(ring));
        list->SetComputeRootDescriptorTable(2, Gpu(ring)); /* (unused by this pass; every table set) */
        list->SetComputeRootDescriptorTable(3, Gpu(H_STAGE));
        list->Dispatch((w + 7) / 8, (h + 7) / 8, 1);
        b = Transition(g_stage, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
        list->ResourceBarrier(1, &b);
        LONG grab = InterlockedIncrement(&g_stageSerial);
        InterlockedIncrement(&g_grabs);
        if (g_orderLeft > 0) { g_grabListSerial = grab; g_grabList = list; LOG("lab: order: depth grab %ld recorded", grab); }
    }
    ReleaseSRWLockExclusive(&g_lock);
}

/* lab (stereoorder <frames>): the order in which the game's list holding a depth grab and the copy beside a frame go
 * to the GPU queue - each copy must come after its own frame's grab, or the eyes get another frame's depth */
typedef void(STDMETHODCALLTYPE* EclFn)(ID3D12CommandQueue*, UINT, ID3D12CommandList* const*);
static EclFn g_ecl;
static void STDMETHODCALLTYPE EclDetour(ID3D12CommandQueue* q, UINT n, ID3D12CommandList* const* lists)
{
    void* gl = g_grabList;
    if (gl && g_orderLeft > 0)
        for (UINT i = 0; i < n; i++)
            if ((void*)lists[i] == gl)
            {
                g_grabList = NULL;
                LOG("lab: order: the game's list holding depth grab %ld goes to the GPU (%u lists)", g_grabListSerial, n);
                break;
            }
    g_ecl(q, n, lists);
}
void StereoOrderTest(int frames)
{
    if (!g_ecl && g_gameQueue)
    {
        void** vt = *(void***)g_gameQueue;
        if (g_hf->hook_ex(g_mod, (uintptr_t)vt[10], (void*)EclDetour, (void**)&g_ecl, 0)) { LOG("lab: order: ExecuteCommandLists not hooked"); return; }
    }
    InterlockedExchange(&g_orderLeft, frames);
    LOG("lab: order: following %d frames", frames);
}

/* lab ("dlsslog"): each DLSS run's colour, output and depth textures, a few frames' worth; the last runs' textures kept */
static volatile LONG g_ngxLogs = 1000;
static ID3D12Resource* g_ngxOut[2];
void StereoNgxLog() { InterlockedExchange(&g_ngxLogs, 0); }
ID3D12Resource* StereoNgxOutput(int index) { return index >= 0 && index < 2 ? g_ngxOut[index] : NULL; }

static int NgxEvalDetour(ID3D12GraphicsCommandList* list, const void* handle, const void* params, void* callback)
{
    if (g_ngxLogs < 40)
    {
        void *color = NULL, *out = NULL, *depth = NULL;
        NgxGet(params, NGX_GET_RESOURCE, "Color", &color);
        NgxGet(params, NGX_GET_RESOURCE, "Output", &out);
        NgxGet(params, NGX_GET_RESOURCE, "Depth", &depth);
        LONG n = InterlockedIncrement(&g_ngxLogs);
        D3D12_RESOURCE_DESC od = {};
        if (out && IsD3d12Resource(out)) od = ((ID3D12Resource*)out)->GetDesc();
        float jx = 9, jy = 9;
        NgxGet(params, NGX_GET_FLOAT, "Jitter.Offset.X", &jx);
        NgxGet(params, NGX_GET_FLOAT, "Jitter.Offset.Y", &jy);
        LOG("lab: DLSS run %ld: handle %p, colour %p, output %p (%llux%u format %d), depth %p, jitter %.4f %.4f", n, handle, color, out, (unsigned long long)od.Width,
            od.Height, (int)od.Format, depth, (double)jx, (double)jy);
        g_ngxOut[(n - 1) & 1] = (ID3D12Resource*)out;
    }
    if (g_cfg.stereo == 2 && list && params) GrabDepth(list, params);
    /* both eyes drawn by the game (eyes.cpp): the right eye's run gets its own DLSS; the left's keeps the right's HDR */
    void* out = NULL;
    if (!(NgxGet(params, NGX_GET_RESOURCE, "Output", &out) && IsD3d12Resource(out))) out = NULL;
    return g_ngxEval(list, EyesOnDlss(list, (void*)handle, (ID3D12Resource*)out), params, callback);
}

static int NgxCreateDetour(ID3D12GraphicsCommandList* list, int feature, void* params, void** handle)
{
    int r = g_ngxCreate(list, feature, params, handle);
    unsigned w = 0, h = 0, ow = 0, oh = 0;
    int flags = 0, quality = -1;
    bool got = NgxGet(params, NGX_GET_INT, "DLSS.Feature.Create.Flags", &flags);
    NgxGet(params, NGX_GET_UINT, "Width", &w);
    NgxGet(params, NGX_GET_UINT, "Height", &h);
    NgxGet(params, NGX_GET_UINT, "OutWidth", &ow);
    NgxGet(params, NGX_GET_UINT, "OutHeight", &oh);
    NgxGet(params, NGX_GET_INT, "PerfQualityValue", &quality);
    LOG("stereo: DLSS feature %d made (result %x): renders %ux%u, out %ux%u, quality %d, flags %x%s", feature, (unsigned)r, w, h, ow, oh, quality,
        (unsigned)flags, got ? ((flags & 8) ? " - depth reversed (near 1, far 0)" : " - depth near 0, far 1") : " (flags not read)");
    if (got) InterlockedExchange(&g_inverted, (flags & 8) ? 1 : 0);
    if (w && h) { InterlockedExchange(&g_createW, (LONG)w); InterlockedExchange(&g_createH, (LONG)h); }
    if (r == 1 && handle) EyesDlssMade(g_ngxCreate, list, feature, params, *handle);
    return r;
}

static int NgxReleaseDetour(void* handle)
{
    EyesDlssReleased(g_ngxRelease, handle);
    return g_ngxRelease(handle);
}

/* NGX's core loads with the game's DLSS: hooked once it is there (the render thread, each present until then) */
void StereoPoll()
{
    static bool done;
    static uint32_t calls;
    if (done || (calls++ % 30) != 0) return;
    HMODULE m = GetModuleHandleW(L"_nvngx.dll");
    if (!m) return;
    done = true;
    g_ngx = m;
    void* eval = (void*)GetProcAddress(m, "NVSDK_NGX_D3D12_EvaluateFeature");
    void* create = (void*)GetProcAddress(m, "NVSDK_NGX_D3D12_CreateFeature");
    void* release = (void*)GetProcAddress(m, "NVSDK_NGX_D3D12_ReleaseFeature");
    bool e = eval && !g_hf->hook_ex(g_mod, (uintptr_t)eval, (void*)NgxEvalDetour, (void**)&g_ngxEval, 0);
    bool c = create && !g_hf->hook_ex(g_mod, (uintptr_t)create, (void*)NgxCreateDetour, (void**)&g_ngxCreate, 0);
    bool r = release && !g_hf->hook_ex(g_mod, (uintptr_t)release, (void*)NgxReleaseDetour, (void**)&g_ngxRelease, 0);
    LOG("stereo: NGX's core found; DLSS's runs %s, its making %s, its release %s", e ? "followed" : "NOT hooked (mono)", c ? "followed" : "NOT hooked",
        r ? "followed" : "NOT hooked");
}

/* ---- the render thread: the depth beside a frame's colour copy ---- */

bool StereoCopyDepth(ID3D12GraphicsCommandList* list, int slot)
{
    AcquireSRWLockExclusive(&g_lock);
    LONG serial = g_stageSerial;
    bool ok = g_dev && g_stage && serial != g_copiedSerial && slot >= 0 && slot < 4;
    if (ok && (!g_slotDepth[slot] || g_slotW[slot] != g_stageW || g_slotH[slot] != g_stageH))
    {
        /* (this slot's last reader is done: xr.cpp picked it by its fence) */
        if (g_slotDepth[slot]) g_slotDepth[slot]->Release();
        g_slotDepth[slot] = Texture(g_stageW, g_stageH, 1, DXGI_FORMAT_R32_FLOAT, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        g_slotW[slot] = g_slotDepth[slot] ? g_stageW : 0;
        g_slotH[slot] = g_slotDepth[slot] ? g_stageH : 0;
        if (g_slotDepth[slot]) Srv(g_slotDepth[slot], DXGI_FORMAT_R32_FLOAT, H_CAPTURE + 2 * slot + 1);
    }
    ok = ok && g_slotDepth[slot];
    if (ok)
    {
        D3D12_RESOURCE_BARRIER b = Transition(g_slotDepth[slot], D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_DEST);
        list->ResourceBarrier(1, &b);
        list->CopyResource(g_slotDepth[slot], g_stage);
        b = Transition(g_slotDepth[slot], D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        list->ResourceBarrier(1, &b);
        g_copiedSerial = serial;
        InterlockedIncrement(&g_copies);
        if (g_orderLeft > 0) { LOG("lab: order: the copy of depth grab %ld beside a frame goes to the GPU", serial); InterlockedDecrement(&g_orderLeft); }
    }
    else InterlockedIncrement(&g_noDepth);
    ReleaseSRWLockExclusive(&g_lock);
    return ok;
}

/* ---- the frame thread: the two eyes ---- */

static bool EnsurePso(ID3D12PipelineState** pso, DXGI_FORMAT* made, ID3DBlob* ps, DXGI_FORMAT format)
{
    if (*pso && *made == format) return true;
    if (*pso) { (*pso)->Release(); *pso = NULL; }
    D3D12_GRAPHICS_PIPELINE_STATE_DESC d = {};
    d.pRootSignature = g_root;
    d.VS = {g_vsCode->GetBufferPointer(), g_vsCode->GetBufferSize()};
    d.PS = {ps->GetBufferPointer(), ps->GetBufferSize()};
    d.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    d.SampleMask = 0xFFFFFFFFu;
    d.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    d.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    d.RasterizerState.DepthClipEnable = TRUE;
    d.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    d.NumRenderTargets = 1;
    d.RTVFormats[0] = format;
    d.SampleDesc.Count = 1;
    if (FAILED(g_dev->CreateGraphicsPipelineState(&d, __uuidof(ID3D12PipelineState), (void**)pso))) { *pso = NULL; LOG("stereo: a pass could not be made for format %d", (int)format); return false; }
    *made = format;
    return true;
}

/* the eyes' pass four passes ago (the frame thread's three command allocators wait for theirs: that one is done) */
static void ReadTimes()
{
    if (!g_queryMem || g_warps < 5) return;
    uint32_t i = (g_warps - 4) % 8;
    UINT64 a = g_queryMem[2 * i], b = g_queryMem[2 * i + 1];
    if (b > a && g_tsFreq) { g_gpuMsSum += (double)(b - a) * 1000.0 / (double)g_tsFreq; g_gpuMsN++; }
}

/* lab: the next stereo frame's eyes and depth, read back */
static volatile LONG g_snapWanted;
static char g_snapPath[MAX_PATH];
static ID3D12Resource* g_snapBuf;
static D3D12_PLACED_SUBRESOURCE_FOOTPRINT g_snapFp[4];   /* the eyes, the depth, the middle picture */
static float g_snapNear, g_snapFar;
static bool g_snapPending;
void StereoRequestSnap(const char* path) { strncpy(g_snapPath, path, MAX_PATH - 1); InterlockedExchange(&g_snapWanted, 1); }

static void RecordSnap(ID3D12GraphicsCommandList* list, ID3D12Resource* const eye[2], ID3D12Resource* depth, const StereoWarpIn& in)
{
    ID3D12Resource* src[4] = {eye[0], eye[1], depth, in.color};
    UINT64 offset = 0;
    for (int i = 0; i < 4; i++)
    {
        D3D12_RESOURCE_DESC d = src[i]->GetDesc();
        UINT rows = 0;
        UINT64 rowSize = 0, total = 0;
        g_dev->GetCopyableFootprints(&d, 0, 1, offset, &g_snapFp[i], &rows, &rowSize, &total);
        offset = (offset + total + 511) & ~(UINT64)511;
    }
    if (g_snapBuf) g_snapBuf->Release();
    g_snapBuf = NULL;
    D3D12_HEAP_PROPERTIES rb = {D3D12_HEAP_TYPE_READBACK, D3D12_CPU_PAGE_PROPERTY_UNKNOWN, D3D12_MEMORY_POOL_UNKNOWN, 0, 0};
    D3D12_RESOURCE_DESC bd = {};
    bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    bd.Width = offset;
    bd.Height = 1; bd.DepthOrArraySize = 1; bd.MipLevels = 1; bd.SampleDesc.Count = 1;
    bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    if (FAILED(g_dev->CreateCommittedResource(&rb, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_COPY_DEST, NULL, __uuidof(ID3D12Resource), (void**)&g_snapBuf))) return;
    D3D12_RESOURCE_STATES rest[4] = {D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                                     D3D12_RESOURCE_STATE_COPY_SOURCE};
    for (int i = 0; i < 4; i++)
    {
        D3D12_RESOURCE_BARRIER b = Transition(src[i], rest[i], D3D12_RESOURCE_STATE_COPY_SOURCE);
        if (rest[i] != D3D12_RESOURCE_STATE_COPY_SOURCE) list->ResourceBarrier(1, &b);
        D3D12_TEXTURE_COPY_LOCATION dst = {}, s = {};
        dst.pResource = g_snapBuf;
        dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        dst.PlacedFootprint = g_snapFp[i];
        s.pResource = src[i];
        s.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        list->CopyTextureRegion(&dst, 0, 0, 0, &s, NULL);
        b = Transition(src[i], D3D12_RESOURCE_STATE_COPY_SOURCE, rest[i]);
        if (rest[i] != D3D12_RESOURCE_STATE_COPY_SOURCE) list->ResourceBarrier(1, &b);
    }
    g_snapNear = in.zNear;
    g_snapFar = in.zFar;
    g_snapPending = true;
}

static void WriteBmp(const char* path, int w, int h, const uint8_t* bgr)
{
    int stride = (w * 3 + 3) & ~3;
    uint32_t size = 54 + (uint32_t)stride * h;
    uint8_t hdr[54] = {'B', 'M'};
    memcpy(hdr + 2, &size, 4);
    uint32_t v = 54; memcpy(hdr + 10, &v, 4); v = 40; memcpy(hdr + 14, &v, 4);
    memcpy(hdr + 18, &w, 4); memcpy(hdr + 22, &h, 4);
    uint16_t planes = 1, bpp = 24; memcpy(hdr + 26, &planes, 2); memcpy(hdr + 28, &bpp, 2);
    FILE* f = fopen(path, "wb");
    if (!f) return;
    fwrite(hdr, 1, 54, f);
    static const uint8_t pad[4] = {0, 0, 0, 0};
    for (int y = h - 1; y >= 0; y--) { fwrite(bgr + (size_t)y * w * 3, 1, (size_t)w * 3, f); fwrite(pad, 1, (size_t)(stride - w * 3), f); }
    fclose(f);
}

static float Linear(float d, float n, float f, bool reversed)
{
    if (reversed) return f > n ? n * f / (n + d * (f - n)) : n / fmaxf(d, 1e-8f);
    return n * f / fmaxf(f - d * (f - n), 1e-8f);
}

/* After the frame's commands ran (xr.cpp waits on its fence for the lab's snapshot): the eyes side by side and as a
 * red-cyan picture, the depth as grey (near white), and the depth's numbers. */
static void FinishSnap(bool rgbOrder)
{
    g_snapPending = false;
    uint8_t* mem = NULL;
    if (!g_snapBuf || FAILED(g_snapBuf->Map(0, NULL, (void**)&mem))) return;
    int w = (int)g_snapFp[0].Footprint.Width / 2, h = (int)g_snapFp[0].Footprint.Height / 2;
    uint8_t* pair = (uint8_t*)malloc((size_t)w * 2 * h * 3);
    uint8_t* ana = (uint8_t*)malloc((size_t)w * h * 3);
    if (pair && ana)
    {
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++)
                for (int e = 0; e < 2; e++)
                {
                    const uint8_t* p = mem + g_snapFp[e].Offset + (size_t)(y * 2) * g_snapFp[e].Footprint.RowPitch + (size_t)(x * 2) * 4;
                    uint8_t r = p[rgbOrder ? 0 : 2], g = p[1], b = p[rgbOrder ? 2 : 0];
                    uint8_t* o = pair + ((size_t)y * w * 2 + (size_t)e * w + x) * 3;
                    o[0] = b; o[1] = g; o[2] = r;
                    uint8_t* a = ana + ((size_t)y * w + x) * 3;
                    uint8_t grey = (uint8_t)((r * 3 + g * 6 + b) / 10);
                    if (e == 0) a[2] = grey; else { a[0] = grey; a[1] = grey; }
                }
        char path[MAX_PATH];
        snprintf(path, MAX_PATH, "%s_eyes.bmp", g_snapPath);
        WriteBmp(path, w * 2, h, pair);
        snprintf(path, MAX_PATH, "%s_anaglyph.bmp", g_snapPath);
        WriteBmp(path, w, h, ana);
    }
    free(pair);
    free(ana);
    /* the depth */
    const D3D12_PLACED_SUBRESOURCE_FOOTPRINT& fp = g_snapFp[2];
    int dw = (int)fp.Footprint.Width, dh = (int)fp.Footprint.Height;
    bool reversed = g_inverted != 0;
    uint8_t* img = (uint8_t*)malloc((size_t)dw * dh * 3);
    float mn = 1e9f, mx = -1e9f;
    int zeros = 0, ones = 0;
    if (img)
    {
        for (int y = 0; y < dh; y++)
            for (int x = 0; x < dw; x++)
            {
                float d = *(const float*)(mem + fp.Offset + (size_t)y * fp.Footprint.RowPitch + (size_t)x * 4);
                mn = fminf(mn, d); mx = fmaxf(mx, d);
                zeros += d == 0.0f; ones += d == 1.0f;
                float z = Linear(d, g_snapNear, g_snapFar, reversed);
                float t = Clampf(1.0f - logf(fmaxf(z, 0.1f) / 0.1f) / logf(2000.0f), 0, 1); /* 0.1 m white .. 200 m black */
                uint8_t g = (uint8_t)(t * 255);
                uint8_t* o = img + ((size_t)y * dw + x) * 3;
                o[0] = o[1] = o[2] = g;
            }
        char path[MAX_PATH];
        snprintf(path, MAX_PATH, "%s_depth.bmp", g_snapPath);
        WriteBmp(path, dw, dh, img);
        free(img);
    }
    auto at = [&](float u, float v) {
        int x = (int)(u * (dw - 1)), y = (int)(v * (dh - 1));
        float d = *(const float*)(mem + fp.Offset + (size_t)y * fp.Footprint.RowPitch + (size_t)x * 4);
        return Linear(d, g_snapNear, g_snapFar, reversed);
    };
    /* the middle picture with what its depth says is near (under a metre) in red: off the hands, and the depth is not
     * that picture's */
    const D3D12_PLACED_SUBRESOURCE_FOOTPRINT& cf = g_snapFp[3];
    int cw = (int)cf.Footprint.Width, ch = (int)cf.Footprint.Height;
    uint8_t* ov = (uint8_t*)malloc((size_t)cw * ch * 3);
    if (ov)
    {
        for (int y = 0; y < ch; y++)
            for (int x = 0; x < cw; x++)
            {
                const uint8_t* p = mem + cf.Offset + (size_t)y * cf.Footprint.RowPitch + (size_t)x * 4;
                uint8_t r = p[rgbOrder ? 0 : 2], g = p[1], b = p[rgbOrder ? 2 : 0];
                bool nearPx = at((x + 0.5f) / cw, (y + 0.5f) / ch) < 1.0f;
                uint8_t* o = ov + ((size_t)y * cw + x) * 3;
                o[0] = nearPx ? b / 3 : b; o[1] = nearPx ? g / 3 : g; o[2] = nearPx ? (uint8_t)(128 + r / 2) : r;
            }
        char path[MAX_PATH];
        snprintf(path, MAX_PATH, "%s_overlay.bmp", g_snapPath);
        WriteBmp(path, cw, ch, ov);
        free(ov);
    }
    LOG("lab: stereo snapshot %s_*.bmp: depth %dx%d raw %.6f..%.6f (%.1f%% exactly 0, %.1f%% exactly 1), near %.3f far %.1f, %s; metres at the "
        "centre %.2f, left %.2f, right %.2f, top %.2f, bottom %.2f, lower right %.2f",
        g_snapPath, dw, dh, (double)mn, (double)mx, 100.0 * zeros / (dw * dh), 100.0 * ones / (dw * dh), (double)g_snapNear, (double)g_snapFar,
        reversed ? "read reversed" : "read near 0", (double)at(0.5f, 0.5f), (double)at(0.15f, 0.5f), (double)at(0.85f, 0.5f), (double)at(0.5f, 0.15f),
        (double)at(0.5f, 0.85f), (double)at(0.75f, 0.8f));
    D3D12_RANGE none = {0, 0};
    g_snapBuf->Unmap(0, &none);
    g_snapBuf->Release();
    g_snapBuf = NULL;
}

void StereoSetDilate(int texels) { g_dilate = texels < 0 ? 0 : texels > 6 ? 6 : texels; LOG("lab: stereo edges dilated %d depth texels", g_dilate); }
bool StereoSnapPending() { return g_snapPending; }
void StereoSnapDone(bool rgbOrder) { if (g_snapPending) FinishSnap(rgbOrder); }

bool StereoWarp(ID3D12GraphicsCommandList* list, const StereoWarpIn& in)
{
    AcquireSRWLockExclusive(&g_lock);
    int s = in.slot;
    bool ok = g_dev && g_splatPso && s >= 0 && s < 4 && g_slotDepth[s] && in.eye[0] && in.eye[1] && EnsurePso(&g_resolvePso, &g_resolveFormat, g_psCode, in.format);
    g_clock++;
    if (ok && (!g_splat || g_splatW != in.width || g_splatH != in.height))
    {
        Bury(g_splat);
        g_splat = Texture(in.width, in.height, 2, DXGI_FORMAT_R32_UINT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        g_splatW = g_splat ? in.width : 0;
        g_splatH = g_splat ? in.height : 0;
        if (g_splat) { Uav(g_splat, DXGI_FORMAT_R32_UINT, H_SPLAT_UAV, true); Srv(g_splat, DXGI_FORMAT_R32_UINT, H_SPLAT_SRV, true); }
    }
    ok = ok && g_splat;
    if (!ok) { ReleaseSRWLockExclusive(&g_lock); return false; }
    Sweep();
    Srv(in.color, in.format, H_CAPTURE + 2 * s);
    uint32_t q = g_warps % 8;
    if (g_queries) list->EndQuery(g_queries, D3D12_QUERY_TYPE_TIMESTAMP, 2 * q);

    float W = (float)in.width, H = (float)in.height;
    /* an eye's shift for a point z metres away: eyeHalf / z in the picture's own units (its half width is tan(half
     * horizontal fov)), in pixels: eyeHalf / z * (W / 2) / tanHalfH, and tanHalfH = tanHalfV * W / H */
    float k = in.eyeHalf * H / (2.0f * fmaxf(in.tanHalfV, 0.05f));
    bool reversed = g_inverted != 0; /* (not seen: reversed, as this game's is; the lab's snapshot tells) */
    ID3D12DescriptorHeap* heaps[] = {g_heap};
    list->SetDescriptorHeaps(1, heaps);
    list->SetComputeRootSignature(g_root);
    /* clear, then each pixel to both eyes */
    float cc[4] = {W, H, 0, 0};
    list->SetPipelineState(g_clearPso);
    list->SetComputeRoot32BitConstants(0, 4, cc, 0);
    list->SetComputeRootDescriptorTable(1, Gpu(H_CAPTURE + 2 * s + 1));
    list->SetComputeRootDescriptorTable(2, Gpu(H_CAPTURE + 2 * s + 1));
    list->SetComputeRootDescriptorTable(3, Gpu(H_SPLAT_UAV));
    list->Dispatch((in.width + 15) / 16, (in.height + 15) / 16, 1);
    D3D12_RESOURCE_BARRIER b = UavBarrier(g_splat);
    list->ResourceBarrier(1, &b);
    float sc[12] = {W, H, (float)g_slotW[s], (float)g_slotH[s], k, in.zNear, in.zFar, reversed ? 1.0f : 0.0f, fmaxf(in.nearest, 0.05f), (float)g_dilate, 0, 0};
    list->SetPipelineState(g_splatPso);
    list->SetComputeRoot32BitConstants(0, 12, sc, 0);
    list->Dispatch((in.width + 15) / 16, (in.height + 15) / 16, 1);
    /* resolve into each eye's image */
    D3D12_RESOURCE_BARRIER before[2] = {Transition(g_splat, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE),
                                        Transition(in.color, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE)};
    list->ResourceBarrier(2, before);
    list->SetGraphicsRootSignature(g_root);
    list->SetPipelineState(g_resolvePso);
    list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    D3D12_VIEWPORT vp = {0, 0, W, H, 0, 1};
    D3D12_RECT sr = {0, 0, (LONG)in.width, (LONG)in.height};
    list->RSSetViewports(1, &vp);
    list->RSSetScissorRects(1, &sr);
    list->SetGraphicsRootDescriptorTable(1, Gpu(H_CAPTURE + 2 * s));
    list->SetGraphicsRootDescriptorTable(2, Gpu(H_SPLAT_SRV));
    list->SetGraphicsRootDescriptorTable(3, Gpu(H_SPLAT_UAV));
    for (int e = 0; e < 2; e++)
    {
        D3D12_RENDER_TARGET_VIEW_DESC rv = {};
        rv.Format = in.format;
        rv.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
        g_dev->CreateRenderTargetView(in.eye[e], &rv, Rtv(e));
        D3D12_CPU_DESCRIPTOR_HANDLE rtv = Rtv(e);
        list->OMSetRenderTargets(1, &rtv, FALSE, NULL);
        float rc[4] = {W, H, (float)e, fminf(k / fmaxf(in.nearest, 0.05f) + 4.0f, 255.0f)};
        list->SetGraphicsRoot32BitConstants(0, 4, rc, 0);
        list->DrawInstanced(3, 1, 0, 0);
    }
    D3D12_RESOURCE_BARRIER after[2] = {Transition(g_splat, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS),
                                       Transition(in.color, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_SOURCE)};
    list->ResourceBarrier(2, after);
    if (g_queries)
    {
        list->EndQuery(g_queries, D3D12_QUERY_TYPE_TIMESTAMP, 2 * q + 1);
        list->ResolveQueryData(g_queries, D3D12_QUERY_TYPE_TIMESTAMP, 2 * q, 2, g_queryBuf, (UINT64)q * 16);
    }
    if (g_snapWanted && InterlockedExchange(&g_snapWanted, 0)) RecordSnap(list, in.eye, g_slotDepth[s], in);
    g_warps++;
    ReadTimes();
    InterlockedIncrement(&g_warpsDone);
    ReleaseSRWLockExclusive(&g_lock);
    return true;
}

/* The picture rests in COPY_SOURCE, the swapchain's image as a render target. */
bool StereoHalf(ID3D12GraphicsCommandList* list, int slot, ID3D12Resource* color, ID3D12Resource* image, DXGI_FORMAT format, uint32_t w, uint32_t h)
{
    AcquireSRWLockExclusive(&g_lock);
    bool ok = g_dev && g_halfCode && slot >= 0 && slot < 4 && EnsurePso(&g_halfPso, &g_halfFormat, g_halfCode, format);
    if (ok)
    {
        Srv(color, format, H_HALF + slot);
        D3D12_RENDER_TARGET_VIEW_DESC rv = {};
        rv.Format = format;
        rv.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
        rv.Texture2D.MipSlice = 1;
        g_dev->CreateRenderTargetView(image, &rv, Rtv(2));
        D3D12_RESOURCE_BARRIER b = Transition(color, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        list->ResourceBarrier(1, &b);
        ID3D12DescriptorHeap* heaps[] = {g_heap};
        list->SetDescriptorHeaps(1, heaps);
        list->SetGraphicsRootSignature(g_root);
        list->SetPipelineState(g_halfPso);
        list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        D3D12_VIEWPORT vp = {0, 0, (float)(w / 2), (float)(h / 2), 0, 1};
        D3D12_RECT sr = {0, 0, (LONG)(w / 2), (LONG)(h / 2)};
        list->RSSetViewports(1, &vp);
        list->RSSetScissorRects(1, &sr);
        list->SetGraphicsRootDescriptorTable(1, Gpu(H_HALF + slot));
        D3D12_CPU_DESCRIPTOR_HANDLE rtv = Rtv(2);
        list->OMSetRenderTargets(1, &rtv, FALSE, NULL);
        float c[4] = {vp.Width, vp.Height, 0, 0};
        list->SetGraphicsRoot32BitConstants(0, 4, c, 0);
        list->DrawInstanced(3, 1, 0, 0);
        b = Transition(color, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_SOURCE);
        list->ResourceBarrier(1, &b);
    }
    ReleaseSRWLockExclusive(&g_lock);
    return ok;
}

void StereoStats()
{
    LONG evals = InterlockedExchange(&g_evals, 0), grabs = InterlockedExchange(&g_grabs, 0), copies = InterlockedExchange(&g_copies, 0);
    LONG warps = InterlockedExchange(&g_warpsDone, 0), none = InterlockedExchange(&g_noDepth, 0);
    if (g_cfg.stereo != 2 || (!evals && !warps && !none)) return;
    char gpu[48] = "";
    if (g_gpuMsN) snprintf(gpu, sizeof gpu, "; the eyes took %.2f ms of GPU a frame", g_gpuMsSum / g_gpuMsN);
    g_gpuMsSum = 0;
    g_gpuMsN = 0;
    LOG("stereo: in 10 s DLSS ran %ld times, its depth taken %ld; %ld frames got their depth, %ld none; %ld frames went to the eyes as stereo%s",
        evals, grabs, copies, none, warps, gpu);
}
