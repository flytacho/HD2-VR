/* Stereo from one picture (stereo=2), and from two drawn by turns (stereo=3, "fast"; the second half of this file). Of the first: the
 * game renders one view, from between your eyes; each eye's picture is made from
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

/* each eye's last picture of its own (stereo=3), its depth and where it was drawn from; rest as shader resources */
struct Past { ID3D12Resource *color = NULL, *depth = NULL; uint32_t w = 0, h = 0, dw = 0, dh = 0, serial = 0; double time = -10; V3 right{}, up{}, ahead{}, at{}; Span span; float zNear = 0, zFar = 0; NearBodies bodies; };
static Past g_past[2];
/* (0.42) Each eye's last picture with your gun, hands and arms taken out of it and the land behind them put in, as it was last seen there: what
 * the made eye shows beside a gun that has moved on. The gun's last place hid it in the picture before, and it was guessed then - a blur
 * beside the gun, another every frame. Colour, and distance (2: never seen). Two of each, by turns the old one and the new. */
struct Plate { ID3D12Resource *color[2] = {NULL, NULL}, *depth[2] = {NULL, NULL}; int at = 0; uint32_t w = 0, h = 0, dw = 0, dh = 0; double time = -10; };
static Plate g_plate[2];
static ID3D12Resource* g_look;           /* where in the old plate each place hidden now is looked up (render size, shares of it; below 0: not there); rests as UAV */
static uint32_t g_lookW, g_lookH;
static ID3D12PipelineState *g_plateDepthPso, *g_plateColorPso;
static ID3DBlob* g_plateCode;
static DXGI_FORMAT g_plateFormat;

/* ---- the D3D12 objects (made with the session, used by the game's DLSS thread, the render thread and the frame thread) */

static SRWLOCK g_lock = SRWLOCK_INIT;
static ID3D12Device* g_dev;
static ID3D12RootSignature* g_root;      /* one for every pass: constants, two SRV tables, a UAV table, a linear sampler */
static ID3D12RootSignature* g_turnRoot;  /* the eyes by turns: constants, a table of five inputs, one of an output */
static ID3D12PipelineState *g_motionPso, *g_cloudPso;
static ID3D12Resource* g_bodyBuf;        /* the bodies' constants (Bodies), a ring; mapped */
static uint8_t* g_bodyMem;
bool g_labTruth;
static ID3D12Resource *g_truthStage, *g_truthSlot[4]; /* lab: the right eye's own depth, of a frame drawn for both; beside each capture (both rest in COPY_SOURCE) */
static ID3D12Resource* g_cloud;          /* the clouds' movement (a quarter of the render size each way); rests as a shader resource of both kinds */
static uint32_t g_cloudW, g_cloudH;
static ID3D12Resource* g_motion;         /* the eye's own motion vectors (render size); rests as a shader resource of both kinds */
static uint32_t g_motionW, g_motionH;
static DXGI_FORMAT g_motionFormat;
static ID3D12PipelineState *g_turnNearPso, *g_turnSplatPso, *g_turnPso, *g_tonePso;
static ID3D12Resource* g_near;           /* the nearest distance around each depth texel (metres; render size); rests as UAV */
static uint32_t g_nearW, g_nearH;
static ID3DBlob *g_turnCode, *g_toneCode;
static DXGI_FORMAT g_turnFormat, g_toneFormat;
static ID3D12PipelineState *g_grabPso, *g_clearPso, *g_splatPso, *g_resolvePso, *g_halfPso, *g_probePso;
/* the surface probe: its counts (a GPU buffer) and their copies (four, read back three probes later) */
static ID3D12Resource *g_probeBuf, *g_probeRead;
static const uint32_t* g_probeMem;
static volatile LONG g_probeSerial, g_probeWanted;
static float g_probeNear = 0.04f, g_probeFar = 5000;
static DXGI_FORMAT g_resolveFormat, g_halfFormat;
static ID3DBlob *g_vsCode, *g_psCode, *g_halfCode;
static ID3D12DescriptorHeap *g_heap, *g_rtvHeap;
static UINT g_inc, g_rtvInc;
/* the shader-visible heap: the game's depth (a ring, one a DLSS run), the stage, each capture's colour and depth, the
 * splat buffer as a UAV and an SRV, each capture's colour for its half-size picture */
enum { H_GAME_DEPTH = 0, H_STAGE = 8, H_CAPTURE = 9, H_SPLAT_UAV = 17, H_SPLAT_SRV = 18, H_HALF = 19, H_PROBE_DEPTH = 23, H_PROBE_UAV = 24,
       H_TURN = 25 /* eight times seven sets of seven inputs and an output: the made eye's three passes, two plates' two each */, H_TONE = H_TURN + 8 * 7 * 8, H_MOTION = H_TONE + 4 /* eight sets of five and one */, H_CLOUD = H_MOTION + 8 * 6 /* five and one */, H_COUNT = H_CLOUD + 6 + 4 };

static ID3D12Resource* g_stage;          /* the depth DLSS got last (R32_FLOAT, render size); rests in COPY_SOURCE */
static uint32_t g_stageW, g_stageH;
static volatile LONG g_stageSerial;      /* depth grabs recorded */
static bool g_stageTold;                 /* ... what moves is told in it (by its sign); beside each capture: */
static bool g_slotTold[4];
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

/* The eye in a surface (0.34.1): over the middle of the view (its middle 60% each way, 32 x 24 points) how many points of
 * the game's depth lie within c2.x metres of the eye and within c2.y, the nearest, and the sky's. One group; its thread 0
 * writes the counts and the probe's serial. */
static const char* kProbe = R"(
Texture2D<float> depth : register(t0);
RWBuffer<uint> probe : register(u0);
cbuffer C : register(b0) { float4 c0; float4 c1; float4 c2; };   /* c0: base x, y, width, height; c1: near, far, reversed, serial; c2: near metres, very near */
groupshared uint g_near, g_very, g_min, g_sky;
float LinearZ(float d)
{
    float n = c1.x, f = c1.y;
    if (c1.z > 0.5) return f > n ? n * f / (n + d * (f - n)) : n / max(d, 1e-8);
    return n * f / max(f - d * (f - n), 1e-8);
}
[numthreads(32, 24, 1)] void main(uint3 t : SV_GroupThreadID)
{
    uint i = t.y * 32 + t.x;
    if (i == 0) { g_near = 0; g_very = 0; g_min = 0x7F7FFFFF; g_sky = 0; }
    GroupMemoryBarrierWithGroupSync();
    float2 at = c0.xy + c0.zw * (0.2 + 0.6 * (float2(t.xy) + 0.5) / float2(32, 24));
    float d = depth.Load(int3(int2(at), 0));
    bool sky = c1.z > 0.5 ? d <= 0.0 : d >= 1.0;
    if (sky) InterlockedAdd(g_sky, 1);
    else
    {
        float z = LinearZ(d);
        if (z < c2.x) InterlockedAdd(g_near, 1);
        if (z < c2.y) InterlockedAdd(g_very, 1);
        InterlockedMin(g_min, asuint(max(z, 0.0)));
    }
    GroupMemoryBarrierWithGroupSync();
    if (i == 0) { probe[0] = g_near; probe[1] = g_very; probe[2] = g_min; probe[3] = (uint)c1.w; probe[4] = g_sky; }
})";

/* half the size: between four pixels, so each counts the same - alpha too (the war table's sheet is see-through; the
 * opaque screen's quad ignores it) */
static const char* kHalfPs = R"(
Texture2D<float4> color : register(t0);
SamplerState lin : register(s0);
cbuffer C : register(b0) { float4 c0; };          /* width, height of the half */
float4 main(float4 pos : SV_Position) : SV_Target { return color.SampleLevel(lin, pos.xy / c0.xy, 0); })";

/* ---- the eyes by turns (stereo=3, 0.39) ----
 *
 * The game draws one eye a frame, the left, the right, the left: half the work of drawing both. The other eye's picture is made from
 * it as above - each pixel moved by how near it is, the way the other eye sees it, between two pictures that may each reach another
 * way to its sides - but what that eye sees past a near edge, and the drawn one does not, need not be guessed: the eye was drawn
 * itself one frame ago, and its last picture and depth are kept. Such a hole is looked up there, as far away as the background beside
 * it; what is found must come to lie where it was looked for (its own depth says), else it is looked up again at the depth found, and
 * at the last the background is continued as before. So is what lies further out than the drawn eye's picture reaches: each eye sees
 * some 15 degrees further to its own side than the other (trim_views), and has that from its own turns alone. Where both pictures agree, a share of the eye's own last one is taken too: it
 * was sharp, and the eye does not flicker between its own pictures and made ones. And where nothing moved but you - the engine's motion
 * vectors say it - the other eye's own last picture is taken whole, turned as your head turned since.
 *
 * The constants of both passes: */
/* (0.42) Your gun, hands and arms (common.h NearBody): they move all the time, each eye has a picture of them of its own every second frame, and
 * the one made in between showed them as the other eye does - hollow where only this eye sees their side, softer, lit a little otherwise:
 * seventeen times a second, the flicker of every user's fast 3D. The mod knows how each of them moved, so this eye's own last picture of
 * them is moved just as much, and stands where the thing stands now. Their lines and movement, for both passes: */
#define BODY_CONSTANTS \
    "cbuffer N : register(b1) {\n" \
    " float4 na[8], nb[8];        /* each one's line in the view now: its ends, its thickness (0: not there) */\n" \
    " float4 n0[8], n1[8], n2[8]; /* from the view now to the eye's own last one, moved as the thing moved */\n" \
    " float4 m0[8], m1[8], m2[8]; /* (kMotion) ... to the last picture's */\n" \
    "};\n" \
    "float Gap(float3 v, float3 a, float3 b) { float3 ab = b - a; return length(v - a - ab * saturate(dot(v - a, ab) / max(dot(ab, ab), 1e-6))); }\n" \
    "/* the one a point of the view now belongs to: -1 none */\n" \
    "int BodyAt(float3 v) { int best = -1; float least = 1; [unroll] for (int i = 0; i < 8; i++) if (na[i].w > 0) { float g = Gap(v, na[i].xyz, nb[i].xyz) / na[i].w; if (g < least) { least = g; best = i; } } return best; }\n"
#define TURN_CONSTANTS \
    "cbuffer C : register(b0) {\n" \
    " float4 size;    /* the pictures' width, height, the depth's */\n" \
    " float4 optics;  /* near, far, reversed, the nearest distance taken */\n" \
    " float4 from;    /* the drawn eye's reach: left, right, down, up (tangents) */\n" \
    " float4 to;      /* the other's */\n" \
    " float4 move;    /* how far to the right the other eye is (metres), edges taken out this many depth texels, its last picture is there, how far a hole is searched */\n" \
    " float4 r0, r1, r2; /* from its view now to its view then */\n" \
    " float4 then;    /* its reach then */\n" \
    " float4 tune;    /* the share of its last picture, how soon a difference ends it, what moved is told, lab: show how */\n" \
    "};\n" \
    "/* (a depth below 0: the thing there moved by itself since the last frame - kMotion) */\n" \
    "float LinearZ(float d) {\n" \
    " float n = optics.x, f = optics.y; d = abs(d);\n" \
    " if (optics.z > 0.5) return f > n ? n * f / (n + d * (f - n)) : n / max(d, 1e-8);\n" \
    " return n * f / max(f - d * (f - n), 1e-8); }\n" \
    "float PerMetre() { return abs(move.x) * size.x / (to.x + to.y); }  /* pixels a point one metre away moves */\n"

/* the distance of the nearest thing at or beside each depth texel: edges taken out to both sides, as the splat above does it */
static const char* kTurnNear = TURN_CONSTANTS R"(
Texture2D<float> depth : register(t2);
RWTexture2D<float> nearest : register(u0);
[numthreads(16, 16, 1)] void main(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= (uint)size.z || id.y >= (uint)size.w) return;
    int2 p = int2(id.xy), hi = int2(size.zw) - 1;
    float z = LinearZ(depth.Load(int3(p, 0)));
    int rx = (int)move.y;
    [loop] for (int dx = 1; dx <= rx; dx++)
        z = min(z, min(LinearZ(depth.Load(int3(max(p.x - dx, 0), p.y, 0))), LinearZ(depth.Load(int3(min(p.x + dx, hi.x), p.y, 0)))));
    if (rx > 0) z = min(z, min(LinearZ(depth.Load(int3(p.x, max(p.y - 1, 0), 0))), LinearZ(depth.Load(int3(p.x, min(p.y + 1, hi.y), 0)))));
    nearest[id.xy] = max(z, optics.w);
})";

/* Packed as the splat above, the shift in quarters of a pixel. */
static const char* kTurnSplat = TURN_CONSTANTS R"(
Texture2D<float> nearest : register(t2);
RWTexture2DArray<uint> splat : register(u0);
[numthreads(16, 16, 1)] void main(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= (uint)size.x || id.y >= (uint)size.y) return;
    float z = nearest.Load(int3((id.xy + 0.5) * size.zw / size.xy, 0));
    float x = id.x + 0.5, across = x / size.x * (from.x + from.y) - from.x - move.x / z;
    float there = (across + to.x) / (to.x + to.y) * size.x;
    int at = (int)floor(there);
    if (at < 0 || at >= (int)size.x) return;
    uint q = (uint)min(PerMetre() / z * 4.0 + 0.5, 2047.0), s = (uint)clamp((x + at + 0.5 - there) * 256.0, 0.0, 1048575.0);
    InterlockedMax(splat[uint3(at, id.y, 0)], 0x80000000u | (q << 20) | s);
})";

static const char* kTurnPs = TURN_CONSTANTS BODY_CONSTANTS R"(
Texture2D<float4> color : register(t0);
Texture2DArray<uint> splat : register(t1);
Texture2D<float> depth : register(t2);
Texture2D<float4> past : register(t3);
Texture2D<float> pastDepth : register(t4);
Texture2D<float4> plate : register(t5);       /* ... and without your gun and arms, the land behind them */
Texture2D<float> plateDepth : register(t6);
SamplerState lin : register(s0);

/* the other eye's last picture for a point of its view now: what is seen there, how far away that is now and where; whether it moved by itself */
static bool stirred;
static float2 thenAt; /* ... and its place in that picture */
float3 With(int i, float4 v) { return float3(dot(n0[i], v), dot(n1[i], v), dot(n2[i], v)); }
/* this eye's last picture between its pixels, as sharp as it was (Catmull-Rom, five looks) */
float4 PastSharp(float2 uv)
{
    float2 at = uv * size.xy, m = floor(at - 0.5) + 0.5, f = at - m, f2 = f * f, f3 = f2 * f;
    float2 a = -0.5 * f3 + f2 - 0.5 * f, b = 1.5 * f3 - 2.5 * f2 + 1, c = -1.5 * f3 + 2 * f2 + 0.5 * f, d = 0.5 * f3 - 0.5 * f2, s = b + c;
    float2 p0 = (m - 1) / size.xy, p1 = (m + c / s) / size.xy, p3 = (m + 2) / size.xy;
    float4 v = past.SampleLevel(lin, float2(p1.x, p0.y), 0) * s.x * a.y + past.SampleLevel(lin, float2(p0.x, p1.y), 0) * a.x * s.y + past.SampleLevel(lin, p1, 0) * s.x * s.y +
        past.SampleLevel(lin, float2(p3.x, p1.y), 0) * d.x * s.y + past.SampleLevel(lin, float2(p1.x, p3.y), 0) * s.x * d.y;
    return max(v / (s.x * a.y + a.x * s.y + s.x * s.y + d.x * s.y + s.x * d.y), 0);
}
/* one of your own things in this eye's last picture: looked up for a point of the view now at that distance, where the thing had it then; what
 * was there, how far away that is now (the thing's movement undone) and where */
bool ThenWith(int i, float2 p, float z, out float2 uv, out float zNow, out float2 pNow)
{
    zNow = 0; pNow = -100;
    float3 o = With(i, float4((p.x / size.x * (to.x + to.y) - to.x) * z, (to.w - p.y / size.y * (to.z + to.w)) * z, -z, 1));
    float2 t = o.xy / max(-o.z, 0.02);
    uv = float2((t.x + then.x) / (then.x + then.y), (then.w - t.y) / (then.z + then.w));
    if (o.z > -0.02 || any(uv < 0.002) || any(uv > 0.998)) return false;
    float zo = LinearZ(pastDepth.Load(int3(int2(uv * size.zw), 0)));
    float3 w = float3(t * zo, -zo) - float3(n0[i].w, n1[i].w, n2[i].w), n = n0[i].xyz * w.x + n1[i].xyz * w.y + n2[i].xyz * w.z;
    if (n.z > -0.02) return false;
    zNow = -n.z;
    pNow = float2((n.x / zNow + to.x) / (to.x + to.y) * size.x, (to.w - n.y / zNow) / (to.z + to.w) * size.y);
    return true;
}
bool Then(float2 p, float z, out float4 c, out float zNow, out float2 pNow)
{
    c = 0; zNow = 0; pNow = -100;
    float4 v = float4((p.x / size.x * (to.x + to.y) - to.x) * z, (to.w - p.y / size.y * (to.z + to.w)) * z, -z, 1);
    float3 o = float3(dot(r0, v), dot(r1, v), dot(r2, v));
    if (o.z > -0.02) return false;
    float2 t = o.xy / -o.z, uv = float2((t.x + then.x) / (then.x + then.y), (then.w - t.y) / (then.z + then.w));
    if (any(uv < 0.002) || any(uv > 0.998)) return false;
    float dThen = plateDepth.Load(int3(int2(uv * size.zw), 0)), zo = LinearZ(dThen);
    if (dThen > 1.5) return false; /* (behind your gun as long as anyone remembers) */
    stirred = dThen < 0;
    thenAt = uv * size.xy;
    /* that point, from its view then back to its view now (the turn undone) */
    float3 w = float3(t * zo, -zo) - float3(r0.w, r1.w, r2.w);
    float3 n = float3(r0.x * w.x + r1.x * w.y + r2.x * w.z, r0.y * w.x + r1.y * w.y + r2.y * w.z, r0.z * w.x + r1.z * w.y + r2.z * w.z);
    if (n.z > -0.02) return false;
    zNow = -n.z;
    pNow = float2((n.x / zNow + to.x) / (to.x + to.y) * size.x, (to.w - n.y / zNow) / (to.z + to.w) * size.y);
    c = plate.SampleLevel(lin, uv, 0);
    return true;
}
/* between pixels sideways, sharp (Catmull-Rom), kept within what lies beside */
float4 Sharp(float x, float y)
{
    float f = x - 0.5, i = floor(f); f -= i;
    int2 p = int2((int)i, (int)y); int hi = (int)size.x - 1;
    float4 a = color.Load(int3(clamp(p.x - 1, 0, hi), p.y, 0)), b = color.Load(int3(clamp(p.x, 0, hi), p.y, 0)), c = color.Load(int3(clamp(p.x + 1, 0, hi), p.y, 0)), d = color.Load(int3(clamp(p.x + 2, 0, hi), p.y, 0));
    float4 v = b + 0.5 * f * (c - a + f * (2 * a - 5 * b + 4 * c - d + f * (3 * (b - c) + d - a)));
    return clamp(v, min(b, c), max(b, c));
}
/* something at that distance in this eye's view there: out of the drawn picture's reach, on its side? */
bool Beyond(float x, float z)
{
    float t = x / size.x * (to.x + to.y) - to.x, reach = move.x > 0 ? from.y : -from.x;
    return (t + move.x / z - reach) * sign(move.x) > -0.02;
}
/* the thing seen there in the drawn picture moved by itself (it, or what is right beside it) */
bool Moving(float x, float y)
{
    int2 q = int2(float2(x, y) * size.zw / size.xy), hi = int2(size.zw) - 1;
    float least = 1;
    [unroll] for (int j = -1; j <= 1; j++)
        [unroll] for (int i = -1; i <= 1; i++) least = min(least, depth.Load(int3(clamp(q + int2(i, j), int2(0, 0), hi), 0)));
    return least < 0;
}
float ZAt(float x, float y) { return LinearZ(depth.Load(int3(int2(float2(x, y) * size.zw / size.xy), 0))); }
/* Something far with one thing close at hand all around it: a scope's lens - it has no depth of its own, so its darkness counts as the land
 * behind it. In the drawn picture, or in this eye's last one. */
bool Lens(float2 at, bool last)
{
    float2 one = size.zw / size.xy;
    float lo = 1e6, hi = 0;
    [loop] for (int side = 0; side < 4; side++)
    {
        float2 way = side == 0 ? float2(-1, 0) : side == 1 ? float2(1, 0) : side == 2 ? float2(0, -1) : float2(0, 1);
        float met = 1e6;
        [loop] for (float a = 8; a < 400 && met > 1.2; a += 16) /* (by 16 pixels: a gun's tube is wider) */
        {
            float2 q = at + way * a;
            if (any(q < 0) || any(q >= size.xy)) break;
            met = LinearZ(last ? pastDepth.Load(int3(int2(q * one), 0)) : depth.Load(int3(int2(q * one), 0)));
        }
        if (met > 1.2) return false;
        lo = min(lo, met); hi = max(hi, met);
    }
    return hi - lo < 0.25;
}
float4 main(float4 pos : SV_Position) : SV_Target
{
    int2 p = int2(pos.xy);
    uint v = splat.Load(int4(p, 0, 0));
    bool landed = v != 0;       /* something of the drawn picture is seen here */
    float xs = pos.x, z = 10.0; /* ... from there across; how far away (nothing landed: the background beside the gap) */
    float near_ = 0.0;          /* in a gap: how far the thing at its edge is - the background is looked for, never it again */
    float4 c = 0;
    if (landed) xs = (v & 0xFFFFF) / 256.0;
    else
    {
        uint l = 0, r = 0;
        /* (out past the drawn picture's side, even for the land far off: nothing of it can land here, and nothing is looked for - the
         * whole outer strip of the made eye looked 400 pixels to either side, two thirds of the pass's time: the 0.39 lab) */
        int al = 0, ar = 0, radius = Beyond(pos.x, 1e4) ? 0 : (int)move.w;
        [loop] for (int a = 1; a <= radius && (l == 0 || r == 0); a += a < 32 ? 1 : 4) /* (past 32, by fours: what is found there is blurred anyway) */
        {
            if (l == 0 && p.x - a >= 0) { l = splat.Load(int4(p.x - a, p.y, 0, 0)); al = a; }
            if (r == 0 && p.x + a < (int)size.x) { r = splat.Load(int4(p.x + a, p.y, 0, 0)); ar = a; }
        }
        float ql = ((l >> 20) & 2047) * 0.25, qr = ((r >> 20) & 2047) * 0.25;
        if (l != 0 && r != 0 && al + ar <= 4 && abs(ql - qr) < 2.0)
        {
            /* a surface seen aslant, drawn out */
            xs = lerp((l & 0xFFFFF) / 256.0, (r & 0xFFFFF) / 256.0, al / (float)(al + ar));
            landed = true;
        }
        else if (l != 0 || r != 0)
        {
            /* past a near edge, or the picture's own: the farther side is the background, continued away from the edge, softer the deeper */
            bool left = l != 0 && (r == 0 || ql <= qr);
            float sx = ((left ? l : r) & 0xFFFFF) / 256.0;
            int a = left ? al : ar;
            float base = left ? sx - (a - 1) : sx + (a - 1), blur = 1.0 + 0.35 * a;
            [unroll] for (int j = -1; j <= 1; j++)
                [unroll] for (int i = -1; i <= 1; i++)
                    c += color.SampleLevel(lin, float2(base + i * blur, pos.y + j * blur) / size.xy, 0) / 9.0;
            z = ZAt(sx, pos.y);
            if (l != 0 && r != 0) near_ = abs(ql - qr) > 2.0 ? PerMetre() / max(ql, qr) : 0.001;
        }
        else c = color.SampleLevel(lin, pos.xy / size.xy, 0);
    }
    if (landed) { z = ZAt(xs, pos.y); c = Sharp(xs, pos.y); }
    if (move.z < 0.5) return float4(c.rgb, 1);
    if (tune.w > 3.5) return tune.w > 4.5 ? float4(saturate(plateDepth.Load(int3(int2(pos.xy * size.zw / size.xy), 0)) - float3(2, 3, 4)), 1) : float4(plate.Load(int3(int2(pos.xy), 0)).rgb, 1);

    /* your own gun, hands and arms */
    {
        float3 ray = float3(pos.x / size.x * (to.x + to.y) - to.x, to.w - pos.y / size.y * (to.z + to.w), -1);
        float rr = dot(ray, ray), nearest = 1e6; float2 from_ = 0;
        [loop] for (int k = 0; k < 8; k++)
        {
            if (na[k].w <= 0) continue;
            /* does this pixel's ray come by it, and how far out */
            float3 a = na[k].xyz, ab = nb[k].xyz - a;
            float B = dot(ray, ab), C = max(dot(ab, ab), 1e-6), den = rr * C - B * B, at = den > 1e-7 ? saturate((B * dot(ray, a) - rr * dot(ab, a)) / den) : 0.5;
            float3 q = a + ab * at;
            float s = dot(ray, q) / rr, r = na[k].w;
            if (s < 0.03 || length(ray * s - q) > r * 1.1) continue;
            float zk = landed && Gap(ray * z, a, a + ab) < r * 1.1 ? z : max(s - r * 0.4, 0.05), off = 1e6, hit = 0; float2 uv, at_ = 0;
            [loop] for (int i = 0; i < 8 && off > 0.6; i++)
            {
                float zc; float2 pc;
                if (i == 4) zk = s; /* (past its edge at the first guess: from the middle of it) */
                if (!ThenWith(k, pos.xy, zk, uv, zc, pc)) break;
                float e = max(abs(pc.x - pos.x), abs(pc.y - pos.y));
                if (e < off && Gap(ray * zc, a, a + ab) < r * 1.15) { off = e; hit = zc; at_ = uv; }
                zk = clamp(zc, max(s - r * 1.5, 0.04), s + r * 1.5);
            }
            if (off > 1.5 || hit >= nearest) continue;
            /* (the drawn eye looks through where it would be: fingers that opened, a magazine taken out - but the gun's plates are drawn one side only) */
            float xq = ((pos.x / size.x * (to.x + to.y) - to.x) + move.x / hit + from.x) / (from.x + from.y) * size.x;
            if (k > 0 && xq > 1.0 && xq < size.x - 1.0 && ZAt(xq, pos.y) > hit * 1.04 + 0.015) continue;
            nearest = hit; from_ = at_;
        }
        if (nearest < 1e5 && (!landed || nearest < z * 1.02 + 0.01))
        {
            float4 b = PastSharp(from_);
            float keep = 1;
            if (landed && abs(nearest - z) < 0.02 * z + 0.01)
            {
                /* (lit anew - a shot's flash, an explosion: as the drawn eye has it now) */
                float3 d = abs(sqrt(saturate(c.rgb)) - sqrt(saturate(b.rgb)));
                keep = 1 - saturate((max(d.r, max(d.g, d.b)) - 0.12) / 0.15);
            }
            if (tune.w > 0.5) return float4(1, keep, nearest, 1);
            return float4(lerp(c.rgb, b.rgb, keep), 1);
        }
    }

    /* Something near can lie before what landed here and yet outside the drawn picture - an arm at its edge: the nearer a thing is, the
     * further the two eyes have it apart. (the first lab: the background through the arm) */
    float zn, off = 1e6, zo = z; float2 pn, oldAt = 0; float4 o, old = 0; bool moved = false;
    if (Beyond(pos.x, 0.25) && Then(pos.xy, 0.5, o, zn, pn) && Then(pos.xy, clamp(zn, 0.1, max(z, 0.1)), o, zn, pn) && (zn < z * 0.85 || !landed) &&
        abs(pn.x - pos.x) < 4.0 && abs(pn.y - pos.y) < 4.0 && Beyond(pos.x, zn)) return float4(o.rgb, 1);

    /* this eye's own last picture here: looked up at the distance known, and again at the one found, until it lies where it was looked for */
    float t = z;
    [loop] for (int i = 0; i < 4 && off > 1.0; i++)
    {
        if (!Then(pos.xy, t, o, zn, pn)) break;
        float e = max(abs(pn.x - pos.x), abs(pn.y - pos.y));
        bool edge = zn < near_ * 1.15 && !Beyond(pos.x, zn);
        if (edge)
        {
            /* (the near thing itself, which has moved on - unless the drawn eye could not see this of it: a gun's side) */
            float xq = ((pos.x / size.x * (to.x + to.y) - to.x) + move.x / zn + from.x) / (from.x + from.y) * size.x;
            edge = xq < 1.0 || xq > size.x - 1.0 || ZAt(xq, pos.y) > zn * 0.985;
        }
        if (!edge && e < off) { off = e; old = o; zo = zn; moved = stirred; oldAt = thenAt; }
        t = edge ? max(t * 1.5, near_ * 1.5) : zn;
    }
    if (off < 1e5)
    {
        /* Is that still there? The drawn eye says, where it sees the same point: at the same distance still, and not a thing that moves - then
         * this eye's own picture of it is right, also where the made one cannot be: what is see-through or glows has no depth to be moved
         * by (a scope's glass, smoke, a hologram's letters). Where the drawn eye does not reach, or something hides it, there is nothing
         * better. What moves is made from the drawn picture, at its place now. */
        float xe = ((pos.x / size.x * (to.x + to.y) - to.x) + move.x / zo + from.x) / (from.x + from.y) * size.x;
        float share = 0.0, ze = 0;
        if (xe < 1.0 || xe > size.x - 1.0) share = off < (landed ? 2.0 : 1e4) ? 1.0 : 0.0;
        else if (off < 1.5)
        {
            ze = ZAt(xe, pos.y);
            bool there = abs(ze - zo) < 0.03 * zo + 0.02;
            if (!landed) share = there || ze < zo ? 1.0 : 0.0; /* (a gap: what is made there is only a guess) */
            /* (land that the drawn eye sees past a thing close at hand, and this eye does not: the side of a gun you aim, hidden from the other) */
            else if (zo < z * 0.85 && ze < zo * 0.985) share = 1.0;
            /* (your own gun, seen by both eyes: a plate of it drawn one side only - the other eye looks through it, into the gun) */
            else if (zo < 1.2 && z < 1.5 && ze < 1.5 && ze > zo) share = 1.0;
            else
            {
                float3 d = abs(sqrt(saturate(c.rgb)) - sqrt(saturate(old.rgb)));
                if (there && tune.z > 0.5 && (!Moving(xe, pos.y) || (!moved && abs(ze - zo) < 0.004 * zo + 0.005))) share = 1.0;
                /* (a gun's lens moves with the gun, but lies as far away as the land behind it) */
                else if (max(d.r, max(d.g, d.b)) > 0.08 && z > 1.5 && zo > 1.5 && !(tune.z > 0.5 && Moving(xs, pos.y)) && (Lens(float2(xs, pos.y), false) || Lens(oldAt, true))) share = 1.0;
                /* (and the gun you aim: land seen through a gap in it, where this eye saw the gun's own side - drawn one side only) */
                else if (max(d.r, max(d.g, d.b)) > 0.08 && zo < 1.2 && z > 1.5 && !moved && !(tune.z > 0.5 && Moving(xs, pos.y)) && Lens(float2(xs, pos.y), false)) share = 1.0;
                /* (both: never where something moves by itself - a bug's claws close by are no gun) */
            }
        }
        else if (!landed && off < 3.0) share = 0.7;
        if (landed && off < 1.0 && abs(zo - z) < 0.02 * z + 0.02)
        {
            float3 d = abs(sqrt(saturate(c.rgb)) - sqrt(saturate(old.rgb)));
            share = max(share, tune.x * saturate(1.0 - max(d.r, max(d.g, d.b)) * tune.y));
        }
        /* Far off the two eyes see the same, and what glows or is seen through there - a lamp's glow, smoke, an explosion, lightning, the
         * clouds - stands before land that does not move: "still there" says nothing of it, and this eye showed it a frame old beside the
         * other's of now, the eyes changing places each frame (the users: "lights in the background, lightning, the sky, they get bugged").
         * So where the two pictures differ there, the one drawn now. */
        if (landed && tune.z > 0.5 && xe >= 1.0 && xe <= size.x - 1.0)
        {
            /* (over a patch, not a pixel: a leaf's edge that shimmers is no glow) */
            float3 ca = 0, oa = 0;
            [unroll] for (int q = 0; q < 4; q++)
            {
                float2 w = float2(q & 1 ? 5.0 : -5.0, q & 2 ? 5.0 : -5.0);
                ca += color.SampleLevel(lin, (float2(xs, pos.y) + w) / size.xy, 0).rgb;
                oa += plate.SampleLevel(lin, (oldAt + w) / size.xy, 0).rgb;
            }
            float3 d = abs(sqrt(saturate(ca / 4)) - sqrt(saturate(oa / 4)));
            share *= 1.0 - saturate((min(z, zo) - 12.0) / 13.0) * saturate((max(d.r, max(d.g, d.b)) - 0.02) / 0.02);
        }
        /* towards the drawn picture's edge over into the eye's own last one, which goes on there: no seam */
        if (landed && off < 8.0) share = max(share, 1.0 - min(xs, size.x - xs) / 48.0);
        c = lerp(c, old, share);
        if (tune.w > 2.5) return float4(Lens(float2(xs, pos.y), false), tune.z, zo < 1.2, 1);
        if (tune.w > 1.5) return float4(z / 40.0, zo / 40.0, ze / 40.0, 1);
        if (tune.w > 0.5) return float4(landed, share, saturate(off / 4.0), 1);
    }
    else if (!landed && near_ == 0.0)
    {
        /* out where the head just turned to, seen by neither picture: the last one's edge goes on */
        float4 w = float4((pos.x / size.x * (to.x + to.y) - to.x) * 10.0, (to.w - pos.y / size.y * (to.z + to.w)) * 10.0, -10.0, 1);
        float3 q = float3(dot(r0, w), dot(r1, w), dot(r2, w));
        float2 e = q.xy / max(-q.z, 0.1), uv = float2((e.x + then.x) / (then.x + then.y), (then.w - e.y) / (then.z + then.w));
        c = plate.SampleLevel(lin, clamp(uv, 0.004, 0.996), 0);
    }
    return float4(c.rgb, 1);
})";

/* A drawn eye's plate: its picture, and where your gun, hands or arms are (and three pixels around: the picture's edges are soft) the land
 * the plate before it had there. First the distances and where in that plate each place is; then the colours. The constants are the made
 * eye's, for this eye: "to" its reach, "then" the old plate's, r its turn since. */
static const char* kPlateDepth = TURN_CONSTANTS BODY_CONSTANTS R"(
Texture2D<float> depth : register(t2);
Texture2D<float> plateDepth : register(t6);
RWTexture2D<float> made : register(u0);
RWTexture2D<float2> look : register(u1);
float3 At(float2 p, float z) { return float3((p.x / size.z * (to.x + to.y) - to.x) * z, (to.w - p.y / size.w * (to.z + to.w)) * z, -z); }
bool Mine(int2 q)
{
    q = clamp(q, int2(0, 0), int2(size.zw) - 1);
    float z = LinearZ(depth.Load(int3(q, 0)));
    return z < 1.6 && BodyAt(At(q + 0.5, z)) >= 0;
}
float Raw(float z) { float n = optics.x, f = optics.y; return optics.z > 0.5 ? (f > n ? n * (f - z) / (z * (f - n)) : n / z) : f * (z - n) / (z * (f - n)); }
[numthreads(8, 8, 1)] void main(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= (uint)size.z || id.y >= (uint)size.w) return;
    int2 p = int2(id.xy);
    if (!Mine(p) && !Mine(p + int2(3, 0)) && !Mine(p - int2(3, 0)) && !Mine(p + int2(0, 3)) && !Mine(p - int2(0, 3))) { made[id.xy] = depth.Load(int3(p, 0)); look[id.xy] = -2; return; }
    float why = 2; made[id.xy] = 2; look[id.xy] = -1; /* (why not, for the lab: 2 no plate before it, 3 turned away, 4 past its edge, 5 never seen, 6 not where it was looked for) */
    if (move.z < 0.5) return;
    float t = 8, off = 1e6, hit = 0; float2 best = 0;
    why = 6;
    [loop] for (int i = 0; i < 4 && off > 0.75; i++)
    {
        float4 v = float4(At(id.xy + 0.5, t), 1);
        float3 o = float3(dot(r0, v), dot(r1, v), dot(r2, v));
        if (o.z > -0.02) { why = 3; break; }
        float2 s = o.xy / -o.z, uv = float2((s.x + then.x) / (then.x + then.y), (then.w - s.y) / (then.z + then.w));
        if (any(uv < 0.001) || any(uv > 0.999)) { why = 4; break; }
        float d = plateDepth.Load(int3(int2(uv * size.zw), 0)), zo = LinearZ(d);
        if (d > 1.5) { why = 5; break; }
        float3 w = float3(s * zo, -zo) - float3(r0.w, r1.w, r2.w), n = r0.xyz * w.x + r1.xyz * w.y + r2.xyz * w.z;
        if (n.z > -0.02) break;
        float2 q = float2((n.x / -n.z + to.x) / (to.x + to.y) * size.z, (to.w - n.y / -n.z) / (to.z + to.w) * size.w);
        float e = max(abs(q.x - id.x - 0.5), abs(q.y - id.y - 0.5));
        if (e < off) { off = e; hit = -n.z; best = uv; }
        t = -n.z;
    }
    made[id.xy] = why;
    if (off < 2.5) { made[id.xy] = max(Raw(hit), 1e-7); look[id.xy] = best; }
})";
static const char* kPlateColor = TURN_CONSTANTS R"(
Texture2D<float4> color : register(t0);
Texture2D<float2> look : register(t3);
Texture2D<float4> plate : register(t5);
SamplerState lin : register(s0);
float4 main(float4 pos : SV_Position) : SV_Target
{
    float2 q = pos.xy / size.xy * size.zw, at = floor(q);
    float2 uv = look.Load(int3(int2(at), 0));
    if (uv.x < -0.5) return float4(color.Load(int3(int2(pos.xy), 0)).rgb, 1);
    uv += (q - at - 0.5) / size.zw;
    /* (as sharp as it was: it is looked up again and again as long as the gun is before it) */
    float2 a_ = uv * size.xy, m = floor(a_ - 0.5) + 0.5, f = a_ - m, f2 = f * f, f3 = f2 * f;
    float2 a = -0.5 * f3 + f2 - 0.5 * f, b = 1.5 * f3 - 2.5 * f2 + 1, c = -1.5 * f3 + 2 * f2 + 0.5 * f, d = 0.5 * f3 - 0.5 * f2, s = b + c;
    float2 p0 = (m - 1) / size.xy, p1 = (m + c / s) / size.xy, p3 = (m + 2) / size.xy;
    float4 v = plate.SampleLevel(lin, float2(p1.x, p0.y), 0) * s.x * a.y + plate.SampleLevel(lin, float2(p0.x, p1.y), 0) * a.x * s.y + plate.SampleLevel(lin, p1, 0) * s.x * s.y +
        plate.SampleLevel(lin, float2(p3.x, p1.y), 0) * d.x * s.y + plate.SampleLevel(lin, float2(p1.x, p3.y), 0) * s.x * d.y;
    return float4(saturate(v.rgb / (s.x * a.y + a.x * s.y + s.x * s.y + d.x * s.y + s.x * d.y)), 1);
})";

/* The eyes by turns: motion vectors to the eye's own last picture, from the engine's to the last picture drawn, the other eye's. What the
 * camera's own move makes of a still point is known for both, from its depth; what the engine's vector has beyond that is the thing's own
 * movement, over one frame - over two, twice that. */
static const char* kMotion = BODY_CONSTANTS R"(
Texture2D<float> depth : register(t0);
Texture2D<float2> given : register(t1);
RWTexture2D<float2> made : register(u0);
RWTexture2D<float> stage : register(u1);  /* the depth kept for the eyes' pass: below 0 where the thing itself moved */
cbuffer C : register(b0)
{
    float4 size;    /* the render size, the vectors' scale to pixels */
    float4 optics;  /* near, far, reversed, how: 0 this, 1 the engine's as they are, 2 a still world's to the last picture */
    float4 now, other, own; /* the views' reach: left, right, down, up */
    float4 o0, o1, o2;      /* from this view to the last picture's */
    float4 p0, p1, p2;      /* ... to the eye's own last */
    float4 base;            /* where the depth and the vectors begin in their textures */
};
float LinearZ(float d)
{
    float n = optics.x, f = optics.y;
    if (optics.z > 0.5) return f > n ? n * f / (n + d * (f - n)) : n / max(d, 1e-8);
    return n * f / max(f - d * (f - n), 1e-8);
}
float2 To(float4 v, float4 a, float4 b, float4 c, float4 s)
{
    float3 p = float3(dot(a, v), dot(b, v), dot(c, v));
    float w = max(-p.z, 1e-3);
    return float2((p.x / w + s.x) / (s.x + s.y), (s.w - p.y / w) / (s.z + s.w)) * size.xy;
}
/* (0.42) A scope's lens has no distance of its own: the land's behind it counts, and so it neither moved with the gun nor stood where the gun
 * is - the other eye's dark lens lay beside the scope, at the horizon. Something far, close by your gun's line and with the gun on all four
 * sides of it, is as far away as they are. 0: no lens. */
float Glass(int2 q, float3 ray)
{
    if (na[0].w <= 0) return 0;
    float3 a = na[0].xyz, ab = nb[0].xyz - a;
    float rr = dot(ray, ray), B = dot(ray, ab), C = max(dot(ab, ab), 1e-6), den = rr * C - B * B, k = den > 1e-7 ? saturate((B * dot(ray, a) - rr * dot(ab, a)) / den) : 0.5;
    float3 at = a + ab * k;
    float s = dot(ray, at) / rr;
    if (s < 0.03 || length(ray * s - at) > na[0].w * 1.05) return 0;
    float lo = 1e6, hi = 0;
    [loop] for (int side = 0; side < 4; side++)
    {
        int2 way = side == 0 ? int2(-1, 0) : side == 1 ? int2(1, 0) : side == 2 ? int2(0, -1) : int2(0, 1);
        float met = 1e6;
        [loop] for (int n = 4; n < 240 && met > 1.2; n += n < 16 ? 4 : 10)
        {
            int2 o = q + way * n;
            if (any(o < 0) || any(o >= int2(size.xy))) break;
            met = LinearZ(depth.Load(int3(o + int2(base.xy), 0)));
        }
        if (met > 1.2) return 0;
        lo = min(lo, met); hi = max(hi, met);
    }
    return hi - lo < 0.45 ? lo : 0; /* (looked through from behind, the tube's far end shows too: the glass is at its near one) */
}
float Raw(float z) { float n = optics.x, f = optics.y; return optics.z > 0.5 ? (f > n ? n * (f - z) / (z * (f - n)) : n / z) : f * (z - n) / (z * (f - n)); }
[numthreads(8, 8, 1)] void main(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= (uint)size.x || id.y >= (uint)size.y) return;
    float2 g = given.Load(int3(id.xy + uint2(base.zw), 0));
    if (optics.w > 0.5 && optics.w < 1.5) { made[id.xy] = g; return; }
    float d = depth.Load(int3(id.xy + uint2(base.xy), 0)), z = LinearZ(d);
    if (z > 1.6 && optics.w < 0.5)
    {
        float2 r = float2((id.x + 0.5) / size.x * (now.x + now.y) - now.x, now.w - (id.y + 0.5) / size.y * (now.z + now.w));
        float lens = Glass(int2(id.xy), float3(r, -1));
        if (lens > 0)
        {
            float4 w = float4(r * lens, -lens, 1);
            stage[id.xy] = -max(Raw(lens), 1e-7);
            made[id.xy] = (To(w, n0[0], n1[0], n2[0], own) - id.xy - 0.5) / size.zw;
            return;
        }
    }
    float2 p = id.xy + 0.5, t = float2(p.x / size.x * (now.x + now.y) - now.x, now.w - p.y / size.y * (now.z + now.w));
    float4 v = float4(t * z, -z, 1);
    float2 still = To(v, o0, o1, o2, other) - p;
    if (optics.w > 1.5) { made[id.xy] = still / size.zw; return; }
    float2 moved = g * size.zw - still;
    float far_ = length(moved);
    if (optics.w < 0.5) stage[id.xy] = far_ > 0.8 ? -max(d, 1e-7) : d;
    moved *= saturate((far_ - 0.35) / 0.65); /* (rounding is no movement) */
    if (z < 1.6 && optics.w < 0.5)
    {
        /* your own gun, hand or arm: its movement is known, from here to the last picture and to the eye's own. What the engine says beyond
         * that (fingers, a magazine) is over one frame: over two, twice that */
        int i = BodyAt(v.xyz);
        if (i >= 0)
        {
            float2 rest = g * size.zw - (To(v, m0[i], m1[i], m2[i], other) - p);
            float l = length(rest);
            if (l < far_ + 1.0)
            {
                rest *= saturate((l - 0.5) / 0.75);
                made[id.xy] = (To(v, n0[i], n1[i], n2[i], own) - p + 2.0 * rest) / size.zw;
                return;
            }
        }
    }
    made[id.xy] = (To(v, p0, p1, p2, own) - p + 2.0 * moved) / size.zw;
})";

/* ... the clouds': far off, so by the turn alone; from its place then to its place now, as shares of the picture */
static const char* kCloud = R"(
RWTexture2D<float2> made : register(u0);
cbuffer C : register(b0) { float4 size; float4 now; float4 own; float4 p0, p1, p2; };
[numthreads(8, 8, 1)] void main(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= (uint)size.x || id.y >= (uint)size.y) return;
    float2 at = (id.xy + 0.5) / size.xy;
    float3 v = float3(at.x * (now.x + now.y) - now.x, now.w - at.y * (now.z + now.w), -1), p = float3(dot(p0.xyz, v), dot(p1.xyz, v), dot(p2.xyz, v));
    float w = max(-p.z, 1e-3);
    made[id.xy] = at - float2((p.x / w + own.x) / (own.x + own.y), (own.w - p.y / w) / (own.z + own.w));
})";

/* An HDR picture (PQ in Rec. 2020, or linear with 1 = 80 nits) as a plain one: what the game calls paper white stays white, what is
 * brighter is drawn in. */
static const char* kTonePs = R"(
Texture2D<float4> color : register(t0);
SamplerState lin : register(s0);
cbuffer C : register(b0) { float4 c0; };          /* width, height, PQ */
float4 main(float4 pos : SV_Position) : SV_Target
{
    float3 c = color.Load(int3(int2(pos.xy), 0)).rgb;
    if (c0.z > 0.5)
    {
        float3 e = pow(saturate(c), 1.0 / 78.84375), n = pow(max(e - 0.8359375, 0.0) / (18.8515625 - 18.6875 * e), 1.0 / 0.1593017578125) * 10000.0 / 203.0;
        c = float3(dot(n, float3(1.6605, -0.5876, -0.0728)), dot(n, float3(-0.1246, 1.1329, -0.0083)), dot(n, float3(-0.0182, -0.1006, 1.1187)));
    }
    else c *= 80.0 / 203.0;
    c = max(c, 0.0);
    c = c < 0.7 ? c : 0.7 + 0.3 * (1.0 - exp(-(c - 0.7) / 0.3));
    return float4(c, 1);
})";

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

static ID3D12PipelineState* ComputePso(const char* src, const char* what, ID3D12RootSignature* root)
{
    ID3DBlob* cs = Compile(src, "cs_5_0", what);
    if (!cs) return NULL;
    D3D12_COMPUTE_PIPELINE_STATE_DESC d = {};
    d.pRootSignature = root;
    d.CS = {cs->GetBufferPointer(), cs->GetBufferSize()};
    ID3D12PipelineState* pso = NULL;
    if (FAILED(g_dev->CreateComputePipelineState(&d, __uuidof(ID3D12PipelineState), (void**)&pso))) { LOG("stereo: the %s pass could not be made", what); pso = NULL; }
    cs->Release();
    return pso;
}

/* constants, then a table for each range */
static bool MakeRoot(ID3D12RootSignature** root, UINT constants, const D3D12_DESCRIPTOR_RANGE* ranges, UINT n)
{
    D3D12_ROOT_PARAMETER params[5] = {};
    params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    params[0].Constants = {0, 0, constants};
    for (UINT i = 0; i < n; i++)
    {
        params[1 + i].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        params[1 + i].DescriptorTable = {1, &ranges[i]};
    }
    params[1 + n].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV; /* (b1: the bodies) */
    params[1 + n].Descriptor = {1, 0};
    D3D12_STATIC_SAMPLER_DESC s = {};
    s.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
    s.AddressU = s.AddressV = s.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    s.MaxLOD = D3D12_FLOAT32_MAX;
    s.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    D3D12_ROOT_SIGNATURE_DESC d = {2 + n, params, 1, &s, D3D12_ROOT_SIGNATURE_FLAG_NONE};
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
    HRESULT hr = g_dev->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), __uuidof(ID3D12RootSignature), (void**)root);
    blob->Release();
    return SUCCEEDED(hr);
}

static void FreeAll()
{
    for (Grave& g : g_grave) if (g.r) { g.r->Release(); g.r = NULL; }
    g_probeMem = NULL;
    ID3D12Resource** res[] = {&g_stage, &g_slotDepth[0], &g_slotDepth[1], &g_slotDepth[2], &g_slotDepth[3], &g_splat, &g_queryBuf, &g_probeBuf, &g_probeRead, &g_near, &g_motion, &g_cloud, &g_bodyBuf,
                              &g_truthStage, &g_truthSlot[0], &g_truthSlot[1], &g_truthSlot[2], &g_truthSlot[3]};
    for (ID3D12Resource** r : res) if (*r) { (*r)->Release(); *r = NULL; }
    ID3D12PipelineState** psos[] = {&g_grabPso, &g_clearPso, &g_splatPso, &g_resolvePso, &g_halfPso, &g_probePso, &g_motionPso, &g_cloudPso, &g_turnNearPso, &g_turnSplatPso, &g_turnPso, &g_tonePso, &g_plateDepthPso, &g_plateColorPso};
    for (ID3D12PipelineState** p : psos) if (*p) { (*p)->Release(); *p = NULL; }
    if (g_root) g_root->Release();
    if (g_turnRoot) g_turnRoot->Release();
    if (g_turnCode) g_turnCode->Release();
    if (g_toneCode) g_toneCode->Release();
    if (g_plateCode) g_plateCode->Release();
    g_turnRoot = NULL; g_turnCode = g_toneCode = g_plateCode = NULL;
    for (Plate& p : g_plate) { for (int i = 0; i < 2; i++) { if (p.color[i]) p.color[i]->Release(); if (p.depth[i]) p.depth[i]->Release(); } p = Plate(); }
    if (g_look) g_look->Release();
    g_look = NULL; g_lookW = g_lookH = 0;
    g_plateFormat = DXGI_FORMAT_UNKNOWN;
    for (Past& p : g_past) { if (p.color) p.color->Release(); if (p.depth) p.depth->Release(); p = Past(); }
    if (g_heap) g_heap->Release();
    if (g_rtvHeap) g_rtvHeap->Release();
    if (g_queries) g_queries->Release();
    if (g_vsCode) g_vsCode->Release();
    if (g_psCode) g_psCode->Release();
    if (g_halfCode) g_halfCode->Release();
    g_root = NULL; g_heap = g_rtvHeap = NULL; g_queries = NULL; g_vsCode = g_psCode = g_halfCode = NULL;
    g_gameQueue = NULL;
    g_queryMem = NULL;
    g_bodyMem = NULL;
    g_stageW = g_stageH = g_splatW = g_splatH = g_nearW = g_nearH = g_motionW = g_motionH = g_cloudW = g_cloudH = 0;
    for (int i = 0; i < 4; i++) g_slotW[i] = g_slotH[i] = 0;
    g_resolveFormat = g_halfFormat = g_turnFormat = g_toneFormat = DXGI_FORMAT_UNKNOWN;
    g_dev = NULL;
}

bool StereoInit(ID3D12Device* dev, ID3D12CommandQueue* queue)
{
    AcquireSRWLockExclusive(&g_lock);
    g_dev = dev;
    g_gameQueue = queue;
    const D3D12_DESCRIPTOR_RANGE_TYPE SRV = D3D12_DESCRIPTOR_RANGE_TYPE_SRV, UAV = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
    const UINT NEXT = D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND;
    const D3D12_DESCRIPTOR_RANGE each[3] = {{SRV, 1, 0, 0, NEXT}, {SRV, 1, 1, 0, NEXT}, {UAV, 1, 0, 0, NEXT}}, turn[3] = {{SRV, 7, 0, 0, NEXT}, {UAV, 1, 0, 0, NEXT}, {UAV, 1, 1, 0, NEXT}};
    bool ok = MakeRoot(&g_root, 12, each, 3) && MakeRoot(&g_turnRoot, 48, turn, 3);
    D3D12_DESCRIPTOR_HEAP_DESC hd = {D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, H_COUNT, D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0};
    D3D12_DESCRIPTOR_HEAP_DESC rd = {D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 8, D3D12_DESCRIPTOR_HEAP_FLAG_NONE, 0};
    ok = ok && SUCCEEDED(dev->CreateDescriptorHeap(&hd, __uuidof(ID3D12DescriptorHeap), (void**)&g_heap)) &&
        SUCCEEDED(dev->CreateDescriptorHeap(&rd, __uuidof(ID3D12DescriptorHeap), (void**)&g_rtvHeap));
    if (ok)
    {
        g_inc = dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
        g_rtvInc = dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
        g_grabPso = ComputePso(kGrab, "depth grab", g_root);
        g_probePso = ComputePso(kProbe, "surface probe", g_root); /* (optional: without it no eye is found in a surface) */
        g_clearPso = ComputePso(kClear, "clear", g_root);
        g_splatPso = ComputePso(kSplat, "splat", g_root);
        g_vsCode = Compile(kResolveVs, "vs_5_0", "resolve vs");
        g_psCode = Compile(kResolvePs, "ps_5_0", "resolve ps");
        g_halfCode = Compile(kHalfPs, "ps_5_0", "half ps");
        ok = g_grabPso && g_clearPso && g_splatPso && g_vsCode && g_psCode && g_halfCode;
        g_motionPso = ComputePso(kMotion, "motion", g_turnRoot);
        g_cloudPso = ComputePso(kCloud, "cloud motion", g_turnRoot);
        g_turnNearPso = ComputePso(kTurnNear, "turn nearest", g_turnRoot);
        g_turnSplatPso = ComputePso(kTurnSplat, "turn splat", g_turnRoot);
        g_turnCode = Compile(kTurnPs, "ps_5_0", "turn ps");
        g_plateDepthPso = ComputePso(kPlateDepth, "plate depth", g_turnRoot);
        g_plateCode = Compile(kPlateColor, "ps_5_0", "plate ps");
        g_toneCode = Compile(kTonePs, "ps_5_0", "tone ps"); /* (optional, both: without them no fast 3D, no picture while the game draws in HDR) */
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
static const char* volatile g_upName = "DLSS"; /* the upscaler that ran last, for the log */
const char* StereoUpscaler() { return g_upName; }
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

/* (0.44) What an upscaler's run is given, as the passes below read it: DLSS's from NGX's parameter map, FSR's from its dispatch
 * description (the FSR part, further down) */
struct UpRun
{
    const char* who;                 /* "DLSS" or "FSR" */
    ID3D12Resource *depth, *motion;  /* (NULL: not given, or not a D3D12 resource) */
    unsigned w, h;                   /* the render area */
    unsigned dx, dy, mx, my;         /* where it starts in the depth, in the motion vectors */
    float sx, sy;                    /* the vectors' scale to pixels */
};
static UpRun NgxRun(const void* params)
{
    UpRun u = {"DLSS", NULL, NULL, 0, 0, 0, 0, 0, 0, 1, 1};
    void *d = NULL, *m = NULL;
    if (NgxGet(params, NGX_GET_RESOURCE, "Depth", &d) && IsD3d12Resource(d)) u.depth = (ID3D12Resource*)d;
    if (NgxGet(params, NGX_GET_RESOURCE, "MotionVectors", &m) && IsD3d12Resource(m)) u.motion = (ID3D12Resource*)m;
    NgxGet(params, NGX_GET_UINT, "DLSS.Render.Subrect.Dimensions.Width", &u.w);
    NgxGet(params, NGX_GET_UINT, "DLSS.Render.Subrect.Dimensions.Height", &u.h);
    NgxGet(params, NGX_GET_UINT, "DLSS.Input.Depth.Subrect.Base.X", &u.dx);
    NgxGet(params, NGX_GET_UINT, "DLSS.Input.Depth.Subrect.Base.Y", &u.dy);
    NgxGet(params, NGX_GET_UINT, "DLSS.Input.MV.Subrect.Base.X", &u.mx);
    NgxGet(params, NGX_GET_UINT, "DLSS.Input.MV.Subrect.Base.Y", &u.my);
    NgxGet(params, NGX_GET_FLOAT, "MV.Scale.X", &u.sx);
    NgxGet(params, NGX_GET_FLOAT, "MV.Scale.Y", &u.sy);
    return u;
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

static void GrabDepth(ID3D12GraphicsCommandList* list, const UpRun& u)
{
    InterlockedIncrement(&g_evals);
    AcquireSRWLockExclusive(&g_lock);
    static int logs;
    if (!g_dev || !g_grabPso) { ReleaseSRWLockExclusive(&g_lock); return; }
    if (!u.depth)
    {
        if (InterlockedIncrement(&g_ngxBad) == 1) LOG("stereo: %s's run gave no D3D12 depth: mono", u.who);
        ReleaseSRWLockExclusive(&g_lock);
        return;
    }
    ID3D12Resource* d = u.depth;
    D3D12_RESOURCE_DESC desc = d->GetDesc();
    DXGI_FORMAT view = DepthView(desc.Format);
    unsigned w = u.w, h = u.h, bx = u.dx, by = u.dy;
    if (!w || !h) { w = g_createW > 0 ? (unsigned)g_createW : (unsigned)desc.Width; h = g_createH > 0 ? (unsigned)g_createH : desc.Height; }
    if (bx + w > desc.Width) { bx = 0; w = (unsigned)desc.Width; }
    if (by + h > desc.Height) { by = 0; h = desc.Height; }
    if (logs < 6 && (logs == 0 || w != g_stageW || h != g_stageH))
    {
        logs++;
        LOG("stereo: %s's depth %llux%u, DXGI format %d, flags %x; its render area %ux%u at %u,%u (the command list's type %d)", u.who,
            (unsigned long long)desc.Width, desc.Height, (int)desc.Format, (unsigned)desc.Flags, w, h, bx, by, (int)list->GetType());
    }
    if (view == DXGI_FORMAT_UNKNOWN || desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || desc.SampleDesc.Count != 1)
    {
        if (InterlockedIncrement(&g_ngxBad) == 1) LOG("stereo: %s's depth is in a form the mod does not read (format %d): mono", u.who, (int)desc.Format);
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
        g_stageTold = false;
        LONG grab = InterlockedIncrement(&g_stageSerial);
        InterlockedIncrement(&g_grabs);
        if (g_orderLeft > 0) { g_grabListSerial = grab; g_grabList = list; LOG("lab: order: depth grab %ld recorded", grab); }
    }
    ReleaseSRWLockExclusive(&g_lock);
}

/* Each DLSS run while the game thread wants it (on foot in a mission): the probe over the depth DLSS gets, on the game's
 * list just before DLSS (as the depth grab: DLSS sets its own state after). */
void StereoProbeSet(bool want, float zNear, float zFar)
{
    InterlockedExchange(&g_probeWanted, want ? 1 : 0);
    if (zNear > 0.001f && zFar > zNear) { g_probeNear = zNear; g_probeFar = zFar; }
}
static void ProbeDepth(ID3D12GraphicsCommandList* list, const UpRun& run)
{
    if (!g_probeWanted || !g_probePso || !g_dev || !run.depth) return;
    ID3D12Resource* d = run.depth;
    D3D12_RESOURCE_DESC desc = d->GetDesc();
    DXGI_FORMAT view = DepthView(desc.Format);
    if (view == DXGI_FORMAT_UNKNOWN || desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || desc.SampleDesc.Count != 1) return;
    unsigned w = run.w, h = run.h, bx = run.dx, by = run.dy;
    if (!w || !h || bx + w > desc.Width || by + h > desc.Height) { bx = by = 0; w = (unsigned)desc.Width; h = desc.Height; }
    AcquireSRWLockExclusive(&g_lock);
    if (!g_probeBuf)
    {
        D3D12_HEAP_PROPERTIES heap = {D3D12_HEAP_TYPE_DEFAULT, D3D12_CPU_PAGE_PROPERTY_UNKNOWN, D3D12_MEMORY_POOL_UNKNOWN, 0, 0};
        D3D12_HEAP_PROPERTIES rb = {D3D12_HEAP_TYPE_READBACK, D3D12_CPU_PAGE_PROPERTY_UNKNOWN, D3D12_MEMORY_POOL_UNKNOWN, 0, 0};
        D3D12_RESOURCE_DESC bd = {};
        bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        bd.Width = 64;
        bd.Height = 1; bd.DepthOrArraySize = 1; bd.MipLevels = 1; bd.SampleDesc.Count = 1;
        bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        bd.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
        D3D12_RESOURCE_DESC rd = bd;
        rd.Width = 64 * 4;
        rd.Flags = D3D12_RESOURCE_FLAG_NONE;
        void* mem = NULL;
        if (FAILED(g_dev->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, NULL, __uuidof(ID3D12Resource), (void**)&g_probeBuf)) ||
            FAILED(g_dev->CreateCommittedResource(&rb, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_COPY_DEST, NULL, __uuidof(ID3D12Resource), (void**)&g_probeRead)) ||
            FAILED(g_probeRead->Map(0, NULL, &mem)))
        {
            if (g_probeBuf) { g_probeBuf->Release(); g_probeBuf = NULL; }
            if (g_probeRead) { g_probeRead->Release(); g_probeRead = NULL; }
            g_probePso->Release();
            g_probePso = NULL;
            LOG("stereo: the surface probe's buffers could not be made: no eye is found in a surface");
            ReleaseSRWLockExclusive(&g_lock);
            return;
        }
        g_probeMem = (const uint32_t*)mem;
        D3D12_UNORDERED_ACCESS_VIEW_DESC u = {};
        u.Format = DXGI_FORMAT_R32_UINT;
        u.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
        u.Buffer.NumElements = 16;
        g_dev->CreateUnorderedAccessView(g_probeBuf, NULL, &u, Cpu(H_PROBE_UAV));
        LOG("stereo: the surface probe is ready (the depth %s gets, %ux%u)", run.who, w, h);
    }
    D3D12_SHADER_RESOURCE_VIEW_DESC v = {};
    v.Format = view;
    v.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    v.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    v.Texture2D.MipLevels = 1;
    g_dev->CreateShaderResourceView(d, &v, Cpu(H_PROBE_DEPTH));
    LONG serial = InterlockedIncrement(&g_probeSerial);
    bool reversed = g_inverted != 0; /* (the game's is: -1 not seen yet) */
    float c[12] = {(float)bx, (float)by, (float)w, (float)h, g_probeNear, g_probeFar, reversed ? 1.0f : 0.0f, (float)serial, 0.09f, 0.05f, 0, 0};
    list->SetComputeRootSignature(g_root);
    list->SetDescriptorHeaps(1, &g_heap);
    list->SetPipelineState(g_probePso);
    list->SetComputeRoot32BitConstants(0, 12, c, 0);
    list->SetComputeRootDescriptorTable(1, Gpu(H_PROBE_DEPTH));
    list->SetComputeRootDescriptorTable(2, Gpu(H_PROBE_DEPTH)); /* (unused by this pass; every table set) */
    list->SetComputeRootDescriptorTable(3, Gpu(H_PROBE_UAV));
    list->Dispatch(1, 1, 1);
    D3D12_RESOURCE_BARRIER b = Transition(g_probeBuf, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
    list->ResourceBarrier(1, &b);
    list->CopyBufferRegion(g_probeRead, (UINT64)(serial % 4) * 64, g_probeBuf, 0, 64);
    b = Transition(g_probeBuf, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    list->ResourceBarrier(1, &b);
    ReleaseSRWLockExclusive(&g_lock);
}
/* the game thread: the probe of three DLSS runs ago, once (false: none new). cover: the share of the middle of the view
 * within 9 cm of the eye; veryNear: within 5 cm; nearest: metres */
bool StereoProbeRead(float* cover, float* veryNear, float* nearest)
{
    static LONG lastRead;
    LONG s = g_probeSerial - 3;
    if (s < 1 || !g_probeMem || s == lastRead) return false;
    const uint32_t* p = g_probeMem + (s % 4) * 16;
    if (p[3] != (uint32_t)s) return false;
    lastRead = s;
    uint32_t inside = 32 * 24 - p[4];
    *cover = (float)p[0] / (32.0f * 24.0f);
    *veryNear = (float)p[1] / (32.0f * 24.0f);
    float z;
    memcpy(&z, &p[2], 4);
    *nearest = inside ? z : 1e6f;
    return true;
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

/* a setter of the parameter map, the same way */
static bool NgxSet(void* params, int slot, const char* name, void* value)
{
    uintptr_t vt = 0, fn = 0;
    if (!params || g_hf->read((uintptr_t)params, &vt, 8) || !vt || ModuleOf((void*)vt) != g_ngx) return false;
    if (g_hf->read(vt + 8 * (uintptr_t)slot, &fn, 8) || !fn || ModuleOf((void*)fn) != g_ngx) return false;
    ((void (*)(void*, const char*, void*))fn)(params, name, value);
    return true;
}

/* the GPU's time for each run of DLSS (timestamps on the game's list, read eight runs later): the log's line of it */
static ID3D12QueryHeap* g_dlssQueries;
static ID3D12Resource* g_dlssBuf;
static UINT64* g_dlssMem;
static uint32_t g_dlssRuns;
static double g_dlssMs;
static uint32_t g_dlssMsN;
static int TimeBegin(ID3D12GraphicsCommandList* list)
{
    if (!list) return -1;
    if (!g_dlssMem && !g_dlssRuns && g_dev)
    {
        D3D12_QUERY_HEAP_DESC qd = {D3D12_QUERY_HEAP_TYPE_TIMESTAMP, 32, 0};
        D3D12_HEAP_PROPERTIES rb = {D3D12_HEAP_TYPE_READBACK, D3D12_CPU_PAGE_PROPERTY_UNKNOWN, D3D12_MEMORY_POOL_UNKNOWN, 0, 0};
        D3D12_RESOURCE_DESC bd = {};
        bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        bd.Width = 32 * 8; bd.Height = 1; bd.DepthOrArraySize = 1; bd.MipLevels = 1; bd.SampleDesc.Count = 1;
        bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        if (FAILED(g_dev->CreateQueryHeap(&qd, __uuidof(ID3D12QueryHeap), (void**)&g_dlssQueries)) ||
            FAILED(g_dev->CreateCommittedResource(&rb, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_COPY_DEST, NULL, __uuidof(ID3D12Resource), (void**)&g_dlssBuf)) ||
            FAILED(g_dlssBuf->Map(0, NULL, (void**)&g_dlssMem))) g_dlssMem = NULL;
    }
    if (!g_dlssMem) { g_dlssRuns = 1; return -1; }
    uint32_t i = g_dlssRuns++ % 16;
    UINT64 a = g_dlssMem[2 * i], b = g_dlssMem[2 * i + 1]; /* (sixteen runs ago: long done) */
    if (g_dlssRuns > 17 && b > a && g_tsFreq) { g_dlssMs += (double)(b - a) * 1000.0 / (double)g_tsFreq; g_dlssMsN++; }
    list->EndQuery(g_dlssQueries, D3D12_QUERY_TYPE_TIMESTAMP, 2 * i);
    return (int)i;
}
static void TimeEnd(ID3D12GraphicsCommandList* list, int i)
{
    if (i < 0) return;
    list->EndQuery(g_dlssQueries, D3D12_QUERY_TYPE_TIMESTAMP, 2 * i + 1);
    list->ResolveQueryData(g_dlssQueries, D3D12_QUERY_TYPE_TIMESTAMP, 2 * i, 2, g_dlssBuf, (UINT64)i * 16);
}
static int TimedRun(ID3D12GraphicsCommandList* list, const void* handle, const void* params, void* callback)
{
    int i = TimeBegin(list);
    int r = g_ngxEval(list, handle, params, callback);
    TimeEnd(list, i);
    return r;
}

static char g_motionPath[MAX_PATH];
static volatile LONG g_motionWanted, g_motionHow;
static struct { ID3D12Resource* buf; UINT64 at[3]; UINT pitch[3]; uint32_t w, h, left; DXGI_FORMAT format; } g_motionRead;
void StereoMotionDump(const char* path) { snprintf(g_motionPath, sizeof g_motionPath, "%s", path); InterlockedExchange(&g_motionWanted, 1); }

/* from view a's space (right, up, back) to view b's: three rows */
static void FromTo(const EyeCam& a, const EyeCam& b, float* m)
{
    V3 d = a.at - b.at, x[3] = {b.right, b.up, -b.ahead}, y[3] = {a.right, a.up, -a.ahead};
    for (int r = 0; r < 3; r++)
    {
        for (int c = 0; c < 3; c++) m[4 * r + c] = Dot(x[r], y[c]);
        m[4 * r + 3] = Dot(x[r], d);
    }
}

static DXGI_FORMAT MotionView(DXGI_FORMAT f)
{
    return f == DXGI_FORMAT_R16G16_TYPELESS || f == DXGI_FORMAT_R16G16_FLOAT ? DXGI_FORMAT_R16G16_FLOAT : f == DXGI_FORMAT_R32G32_TYPELESS || f == DXGI_FORMAT_R32G32_FLOAT ? DXGI_FORMAT_R32G32_FLOAT : DXGI_FORMAT_UNKNOWN;
}

/* ... and as a thing moved that was at `then` in view b and is at `now` in view a */
static void FromToWith(const EyeCam& a, const NearBody& now, const EyeCam& b, const NearBody& then, float* m)
{
    V3 x[3] = {b.right, b.up, -b.ahead}, y[3] = {a.right, a.up, -a.ahead};
    auto turned = [&](V3 v) { return VxM({Dot(v, now.rot.r[0]), Dot(v, now.rot.r[1]), Dot(v, now.rot.r[2])}, then.rot); };
    V3 d = then.at + turned(a.at - now.at) - b.at;
    for (int c = 0; c < 3; c++) { V3 w = turned(y[c]); for (int r = 0; r < 3; r++) m[4 * r + c] = Dot(x[r], w); }
    for (int r = 0; r < 3; r++) m[4 * r + 3] = Dot(x[r], d);
}
/* The bodies for one pass (BODY_CONSTANTS), in a ring of the GPU's own upload memory; its address. last: kMotion's second place. Under g_lock. */
static const UINT kBodySlot = 1024, kBodySlots = 32;
static bool g_bodiesOn = true;
void StereoLabBodies(bool on) { g_bodiesOn = on; LOG("lab: fast 3D: your gun and arms moved %s", on ? "as they moved" : "as the engine's vectors say (0.41)"); }
static D3D12_GPU_VIRTUAL_ADDRESS Bodies(const EyeCam& now, const EyeCam& own, const EyeCam* last)
{
    static uint32_t n;
    if (!g_bodyBuf)
    {
        D3D12_HEAP_PROPERTIES up = {D3D12_HEAP_TYPE_UPLOAD, D3D12_CPU_PAGE_PROPERTY_UNKNOWN, D3D12_MEMORY_POOL_UNKNOWN, 0, 0};
        D3D12_RESOURCE_DESC bd = {};
        bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        bd.Width = kBodySlot * kBodySlots; bd.Height = 1; bd.DepthOrArraySize = 1; bd.MipLevels = 1; bd.SampleDesc.Count = 1;
        bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        if (FAILED(g_dev->CreateCommittedResource(&up, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_GENERIC_READ, NULL, __uuidof(ID3D12Resource), (void**)&g_bodyBuf)) ||
            FAILED(g_bodyBuf->Map(0, NULL, (void**)&g_bodyMem))) { if (g_bodyBuf) g_bodyBuf->Release(); g_bodyBuf = NULL; g_bodyMem = NULL; return 0; }
    }
    uint32_t s = n++ % kBodySlots;
    float c[kBodySlot / 4] = {};
    float *na = c, *nb = c + 32, *t[3] = {c + 64, c + 96, c + 128}, *m[3] = {c + 160, c + 192, c + 224};
    for (int i = 0; i < NEAR_COUNT && g_bodiesOn; i++)
    {
        const NearBody &b = now.bodies.of[i], &o = own.bodies.of[i], &l = last ? last->bodies.of[i] : o;
        if (!b.id || b.id != o.id || b.id != l.id || Len(b.at - now.at) > 3 || Len(o.at - own.at) > 3) continue;
        V3 p = b.a - now.at, q = b.b - now.at;
        na[4 * i] = Dot(p, now.right); na[4 * i + 1] = Dot(p, now.up); na[4 * i + 2] = -Dot(p, now.ahead); na[4 * i + 3] = b.r;
        nb[4 * i] = Dot(q, now.right); nb[4 * i + 1] = Dot(q, now.up); nb[4 * i + 2] = -Dot(q, now.ahead);
        float r[12];
        FromToWith(now, b, own, o, r);
        for (int k = 0; k < 3; k++) memcpy(t[k] + 4 * i, r + 4 * k, 16);
        if (!last) continue;
        FromToWith(now, b, *last, l, r);
        for (int k = 0; k < 3; k++) memcpy(m[k] + 4 * i, r + 4 * k, 16);
    }
    memcpy(g_bodyMem + s * kBodySlot, c, sizeof c);
    return g_bodyBuf->GetGPUVirtualAddress() + s * kBodySlot;
}

/* The game's list, before one eye's run by turns: its own motion vectors made, and their texture given back (NULL: not made). how: kMotion's. */
static ID3D12Resource* OwnMotion(ID3D12GraphicsCommandList* list, const UpRun& u, const EyeCam& now, const EyeCam& before, const EyeCam& own, int how, float zNear, float zFar)
{
    if (!g_dev || !g_motionPso || !u.depth || !u.motion) return NULL;
    ID3D12Resource *d = u.depth, *m = u.motion;
    D3D12_RESOURCE_DESC dd = d->GetDesc(), md = m->GetDesc();
    DXGI_FORMAT dv = DepthView(dd.Format), mv = MotionView(md.Format);
    unsigned w = u.w, h = u.h, dx = u.dx, dy = u.dy, mx = u.mx, my = u.my;
    float sx = u.sx, sy = u.sy;
    if (!w || !h) { w = (unsigned)g_createW; h = (unsigned)g_createH; }
    static int logs;
    if (logs < 3)
    {
        logs++;
        LOG("stereo: %s's motion vectors %llux%u, format %d, scale %.3f %.3f, at %u,%u; its depth %llux%u, format %d; the render area %ux%u", u.who, (unsigned long long)md.Width, md.Height, (int)md.Format,
            (double)sx, (double)sy, mx, my, (unsigned long long)dd.Width, dd.Height, (int)dd.Format, w, h);
    }
    if (dv == DXGI_FORMAT_UNKNOWN || mv == DXGI_FORMAT_UNKNOWN || !w || !h || dx + w > dd.Width || dy + h > dd.Height || mx + w > md.Width || my + h > md.Height || fabsf(sx) < 1e-6f || fabsf(sy) < 1e-6f) return NULL;
    const D3D12_RESOURCE_STATES ANY = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    AcquireSRWLockExclusive(&g_lock);
    if (!g_motion || g_motionW != w || g_motionH != h || g_motionFormat != mv)
    {
        Bury(g_motion);
        g_motion = Texture(w, h, 1, mv, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, ANY);
        g_motionW = g_motion ? w : 0; g_motionH = g_motion ? h : 0; g_motionFormat = mv;
    }
    if (g_motion)
    {
        static uint32_t n;
        UINT set = H_MOTION + (n++ % 8) * 6;
        Srv(d, dv, set);
        Srv(m, mv, set + 1);
        for (UINT i = 2; i < 5; i++) Srv(m, mv, set + i);
        Uav(g_motion, mv, set + 5);
        bool stage = how == 0 && g_stage && g_stageW == w && g_stageH == h;
        float c[48] = {(float)w, (float)h, sx, sy, zNear, zFar, g_inverted != 0 ? 1.0f : 0.0f, (float)how,
            now.span.l, now.span.r, now.span.b, now.span.t, before.span.l, before.span.r, before.span.b, before.span.t, own.span.l, own.span.r, own.span.b, own.span.t};
        FromTo(now, before, c + 20);
        FromTo(now, own, c + 32);
        c[44] = (float)dx; c[45] = (float)dy; c[46] = (float)mx; c[47] = (float)my;
        if (how == 0 && !stage) { ReleaseSRWLockExclusive(&g_lock); return NULL; } /* (no depth kept: no eyes' pass either) */
        D3D12_GPU_VIRTUAL_ADDRESS bodies = Bodies(now, own, &before);
        if (!bodies) { ReleaseSRWLockExclusive(&g_lock); return NULL; }
        D3D12_RESOURCE_BARRIER b = Transition(g_motion, ANY, D3D12_RESOURCE_STATE_UNORDERED_ACCESS), sb = Transition(g_stage, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        list->ResourceBarrier(1, &b);
        if (g_stage) list->ResourceBarrier(1, &sb);
        list->SetComputeRootSignature(g_turnRoot);
        list->SetDescriptorHeaps(1, &g_heap);
        list->SetPipelineState(g_motionPso);
        list->SetComputeRoot32BitConstants(0, 48, c, 0);
        list->SetComputeRootDescriptorTable(1, Gpu(set));
        list->SetComputeRootDescriptorTable(2, Gpu(set + 5));
        list->SetComputeRootDescriptorTable(3, Gpu(H_STAGE));
        list->SetComputeRootConstantBufferView(4, bodies);
        list->Dispatch((w + 7) / 8, (h + 7) / 8, 1);
        b = Transition(g_motion, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, ANY);
        list->ResourceBarrier(1, &b);
        sb = Transition(g_stage, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
        if (g_stage) list->ResourceBarrier(1, &sb);
        if (how == 0) g_stageTold = true;
    }
    ID3D12Resource* out = g_motion;
    ReleaseSRWLockExclusive(&g_lock);
    return out;
}
ID3D12Resource* StereoCloudMotion(ID3D12GraphicsCommandList* list, const EyeCam& now, const EyeCam& own, uint32_t w, uint32_t h)
{
    const D3D12_RESOURCE_STATES ANY = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    AcquireSRWLockExclusive(&g_lock);
    ID3D12Resource* out = NULL;
    if (g_dev && g_cloudPso && w && h)
    {
        if (!g_cloud || g_cloudW != w || g_cloudH != h)
        {
            Bury(g_cloud);
            g_cloud = Texture(w, h, 1, DXGI_FORMAT_R16G16_FLOAT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, ANY);
            g_cloudW = g_cloud ? w : 0;
            g_cloudH = g_cloud ? h : 0;
            if (g_cloud) { Uav(g_cloud, DXGI_FORMAT_R16G16_FLOAT, H_CLOUD + 5); for (UINT i = 0; i < 5; i++) Srv(g_cloud, DXGI_FORMAT_R16G16_FLOAT, H_CLOUD + i); }
        }
        if (g_cloud)
        {
            float c[24] = {(float)w, (float)h, 0, 0, now.span.l, now.span.r, now.span.b, now.span.t, own.span.l, own.span.r, own.span.b, own.span.t};
            FromTo(now, own, c + 12);
            D3D12_RESOURCE_BARRIER b = Transition(g_cloud, ANY, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            list->ResourceBarrier(1, &b);
            list->SetDescriptorHeaps(1, &g_heap);
            list->SetComputeRootSignature(g_turnRoot);
            list->SetPipelineState(g_cloudPso);
            list->SetComputeRoot32BitConstants(0, 24, c, 0);
            list->SetComputeRootDescriptorTable(1, Gpu(H_CLOUD));
            list->SetComputeRootDescriptorTable(2, Gpu(H_CLOUD + 5));
            list->Dispatch((w + 7) / 8, (h + 7) / 8, 1);
            b = Transition(g_cloud, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, ANY);
            list->ResourceBarrier(1, &b);
            out = g_cloud;
        }
    }
    ReleaseSRWLockExclusive(&g_lock);
    return out;
}
/* lab: a pass's result into the readback buffer */
static void MotionKeep(ID3D12GraphicsCommandList* list, int i)
{
    auto& r = g_motionRead;
    const D3D12_RESOURCE_STATES ANY = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    D3D12_RESOURCE_DESC d = g_motion->GetDesc();
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp;
    UINT64 total = 0;
    g_dev->GetCopyableFootprints(&d, 0, 1, 0, &fp, NULL, NULL, &total);
    total = (total + 511) & ~(UINT64)511;
    if (i == 0)
    {
        D3D12_HEAP_PROPERTIES rb = {D3D12_HEAP_TYPE_READBACK, D3D12_CPU_PAGE_PROPERTY_UNKNOWN, D3D12_MEMORY_POOL_UNKNOWN, 0, 0};
        D3D12_RESOURCE_DESC bd = {};
        bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        bd.Width = total * 3; bd.Height = 1; bd.DepthOrArraySize = 1; bd.MipLevels = 1; bd.SampleDesc.Count = 1;
        bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        if (FAILED(g_dev->CreateCommittedResource(&rb, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_COPY_DEST, NULL, __uuidof(ID3D12Resource), (void**)&r.buf))) { r.buf = NULL; return; }
        r.w = g_motionW; r.h = g_motionH; r.format = g_motionFormat;
    }
    if (!r.buf) return;
    r.at[i] = total * (UINT64)i;
    r.pitch[i] = fp.Footprint.RowPitch;
    D3D12_RESOURCE_BARRIER b = Transition(g_motion, ANY, D3D12_RESOURCE_STATE_COPY_SOURCE);
    list->ResourceBarrier(1, &b);
    D3D12_TEXTURE_COPY_LOCATION to = {}, from = {};
    to.pResource = r.buf; to.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT; to.PlacedFootprint = fp; to.PlacedFootprint.Offset = r.at[i];
    from.pResource = g_motion; from.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    list->CopyTextureRegion(&to, 0, 0, 0, &from, NULL);
    b = Transition(g_motion, D3D12_RESOURCE_STATE_COPY_SOURCE, ANY);
    list->ResourceBarrier(1, &b);
}
static void MotionWrite()
{
    auto& r = g_motionRead;
    if (!r.buf || r.left == 0 || --r.left) return;
    uint8_t* m = NULL;
    if (SUCCEEDED(r.buf->Map(0, NULL, (void**)&m)))
    {
        FILE* f = fopen(g_motionPath, "wb");
        uint32_t head[4] = {r.w, r.h, (uint32_t)r.format, 3};
        UINT row = r.w * (r.format == DXGI_FORMAT_R32G32_FLOAT ? 8 : 4);
        if (f) fwrite(head, 4, 4, f);
        for (int i = 0; f && i < 3; i++) for (uint32_t y = 0; y < r.h; y++) fwrite(m + r.at[i] + (size_t)y * r.pitch[i], 1, row, f);
        if (f) fclose(f);
        r.buf->Unmap(0, NULL);
        LOG("lab: motion vectors written: %ux%u, format %d: the game's, a still world's, the eye's own", r.w, r.h, (int)r.format);
    }
    r.buf->Release();
    r.buf = NULL;
}

static float g_playNear = 0.04f, g_playFar = 5000;
void StereoPlanes(float zNear, float zFar) { if (zNear > 0.001f && zFar > zNear) { g_playNear = zNear; g_playFar = zFar; } }

/* lab "truth": a frame drawn for both eyes - the depth of each, what moved told in it as fast 3D has it */
static void TruthRun(ID3D12GraphicsCommandList* list, const UpRun& u)
{
    static EyeCam was[2];
    EyeCam now;
    int k = EyesBothRun(&now), e = k == 1 ? 1 : 0;
    if (!k) return;
    now.eye = e;
    now.at = now.at + now.right * ((e ? 1.0f : -1.0f) * XrEyeHalf() / g_cfg.worldScale);
    if (was[e].known) OwnMotion(list, u, now, was[e], was[e], 0, g_playNear, g_playFar);
    was[e] = now;
    was[e].known = true;
    if (!e) return;
    AcquireSRWLockExclusive(&g_lock);
    if (g_stage)
    {
        D3D12_RESOURCE_DESC d = g_truthStage ? g_truthStage->GetDesc() : D3D12_RESOURCE_DESC();
        if (!g_truthStage || d.Width != g_stageW || d.Height != g_stageH)
        {
            Bury(g_truthStage);
            g_truthStage = Texture(g_stageW, g_stageH, 1, DXGI_FORMAT_R32_FLOAT, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COPY_SOURCE);
        }
        if (g_truthStage)
        {
            D3D12_RESOURCE_BARRIER b = Transition(g_truthStage, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COPY_DEST);
            list->ResourceBarrier(1, &b);
            list->CopyResource(g_truthStage, g_stage);
            b = Transition(g_truthStage, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COPY_SOURCE);
            list->ResourceBarrier(1, &b);
        }
    }
    ReleaseSRWLockExclusive(&g_lock);
}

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
    UpRun u = NgxRun(params);
    g_upName = "DLSS";
    if ((g_cfg.stereo >= 2 || g_labTruth) && list && params) GrabDepth(list, u);
    if (list && params) ProbeDepth(list, u);
    /* both eyes drawn by the game (eyes.cpp): the right eye's run gets its own DLSS; the left's keeps the right's HDR */
    void* out = NULL;
    if (!(NgxGet(params, NGX_GET_RESOURCE, "Output", &out) && IsD3d12Resource(out))) out = NULL;
    void* run = EyesOnDlss(list, (void*)handle, (ID3D12Resource*)out, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    if (g_labTruth && list && params) TruthRun(list, u);
    EyeCam now, before, own;
    bool first = false;
    MotionWrite();
    if (!EyesTurnRun(&now, &before, &own, &first) || !list || !params) return TimedRun(list, run, params, callback);
    /* one eye by turns: its own vectors for this run alone, then the game's back where they were */
    if (g_motionWanted && InterlockedExchange(&g_motionWanted, 0) && !g_motionRead.buf)
    {
        auto say = [](const char* what, const EyeCam& c) { LOG("lab: motion: %s: eye %d at %.4f %.4f %.4f, right %.5f %.5f %.5f, up %.5f %.5f %.5f, ahead %.5f %.5f %.5f, reach %.4f %.4f %.4f %.4f", what, c.eye, (double)c.at.x, (double)c.at.y, (double)c.at.z,
            (double)c.right.x, (double)c.right.y, (double)c.right.z, (double)c.up.x, (double)c.up.y, (double)c.up.z, (double)c.ahead.x, (double)c.ahead.y, (double)c.ahead.z, (double)c.span.l, (double)c.span.r, (double)c.span.b, (double)c.span.t); };
        say("now", now); say("before", before); say("own", own);
        for (int i = 0; i < 3; i++)
            if (OwnMotion(list, u, now, before, own, i == 0 ? 1 : i == 1 ? 2 : 0, g_playNear, g_playFar)) MotionKeep(list, i);
        g_motionRead.left = 12;
    }
    ID3D12Resource* mine = OwnMotion(list, u, now, before, own, (int)g_motionHow, g_playNear, g_playFar);
    void* games = NULL;
    int reset = 0;
    NgxGet(params, NGX_GET_RESOURCE, "MotionVectors", &games);
    NgxGet(params, NGX_GET_INT, "Reset", &reset);
    bool set = mine && games && NgxSet((void*)params, 1, "MotionVectors", mine);
    unsigned mx = 0, my = 0;
    NgxGet(params, NGX_GET_UINT, "DLSS.Input.MV.Subrect.Base.X", &mx);
    NgxGet(params, NGX_GET_UINT, "DLSS.Input.MV.Subrect.Base.Y", &my);
    if (set && (mx || my)) { NgxSet((void*)params, 4, "DLSS.Input.MV.Subrect.Base.X", NULL); NgxSet((void*)params, 4, "DLSS.Input.MV.Subrect.Base.Y", NULL); }
    if (first && !reset) NgxSet((void*)params, 3, "Reset", (void*)(intptr_t)1);
    int r = TimedRun(list, run, params, callback);
    if (set) NgxSet((void*)params, 1, "MotionVectors", games);
    if (set && (mx || my)) { NgxSet((void*)params, 4, "DLSS.Input.MV.Subrect.Base.X", (void*)(uintptr_t)mx); NgxSet((void*)params, 4, "DLSS.Input.MV.Subrect.Base.Y", (void*)(uintptr_t)my); }
    if (first && !reset) NgxSet((void*)params, 3, "Reset", NULL);
    static bool told;
    if (!told) { told = true; LOG("stereo: the eyes by turns: each its own DLSS, its own motion vectors%s", set ? "" : " NOT made: the game's, to the other eye's picture"); }
    return r;
}

/* The DLSS model is the game's own: the 0.35.1 lab read its hint, K (11), the newest transformer model of its DLSS (310.5) -
 * the blocks in far smoke, fire and beams (the user's pictures of an Illuminate beam) are DLSS rebuilding them from the render
 * resolution, not an older model. (0.35.1 to 0.36.1 had dlss_preset= to hint another; it changed nothing, so it went.) The
 * hint's name for each quality level (NGX's PerfQualityValue: 0 performance ... 5 DLAA): */
static const char* const kPresetHint[6] = {"DLSS.Hint.Render.Preset.Performance", "DLSS.Hint.Render.Preset.Balanced", "DLSS.Hint.Render.Preset.Quality",
    "DLSS.Hint.Render.Preset.UltraPerformance", "DLSS.Hint.Render.Preset.UltraQuality", "DLSS.Hint.Render.Preset.DLAA"};

static int NgxCreateDetour(ID3D12GraphicsCommandList* list, int feature, void* params, void** handle)
{
    int r = g_ngxCreate(list, feature, params, handle);
    unsigned w = 0, h = 0, ow = 0, oh = 0, model = 0;
    int flags = 0, quality = -1;
    bool got = NgxGet(params, NGX_GET_INT, "DLSS.Feature.Create.Flags", &flags);
    NgxGet(params, NGX_GET_UINT, "Width", &w);
    NgxGet(params, NGX_GET_UINT, "Height", &h);
    NgxGet(params, NGX_GET_UINT, "OutWidth", &ow);
    NgxGet(params, NGX_GET_UINT, "OutHeight", &oh);
    NgxGet(params, NGX_GET_INT, "PerfQualityValue", &quality);
    if (quality >= 0 && quality < 6) NgxGet(params, NGX_GET_UINT, kPresetHint[quality], &model);
    LOG("stereo: DLSS feature %d made (result %x): renders %ux%u, out %ux%u, quality %d, model %u (11: K), flags %x%s", feature, (unsigned)r, w, h, ow, oh, quality,
        model, (unsigned)flags, got ? ((flags & 8) ? " - depth reversed (near 1, far 0)" : " - depth near 0, far 1") : " (flags not read)");
    if (got) InterlockedExchange(&g_inverted, (flags & 8) ? 1 : 0);
    if (w && h) { InterlockedExchange(&g_createW, (LONG)w); InterlockedExchange(&g_createH, (LONG)h); }
    if (r == 1 && handle) EyesDlssMade(g_ngxCreate, list, feature, params, *handle);
    return r;
}

bool StereoRenderSize(int* w, int* h) { *w = (int)g_createW; *h = (int)g_createH; return g_createW > 0 && g_createH > 0; }

static int NgxReleaseDetour(void* handle)
{
    EyesDlssReleased(g_ngxRelease, handle);
    return g_ngxRelease(handle);
}

/* ---- FSR (0.44): the game's own AMD FidelityFX upscaler - for cards without DLSS, and with it both eyes there too ----
 * The game links amd_fidelityfx_upscaler_dx12.dll (FSR 4.0.3; cards before RDNA 4 run its FSR 3.1) and talks to it through AMD's
 * public ffx-api: a context made by ffxCreateContext, run by ffxDispatch, every call given a chain of descriptions, each opening with
 * its type. Hooked as NGX's three calls are, each upscaling run takes the same steps as a DLSS run: the depth, the surface probe,
 * which eye it is for (eyes.cpp), the eyes by turns' own motion vectors. The right eye gets a context of its own, made with the
 * game's own description beside the game's, and told every setting the game tells its own. The layout is the ffx-api's (its
 * headers, MIT): only the dispatch's fields up to its reset are read or written, the same in FSR 3.1 and 4. */
enum : uint64_t { FFX_CREATE_UPSCALE = 0x00010000, FFX_DISPATCH_UPSCALE = 0x00010001 };
struct FfxHeader { uint64_t type; FfxHeader* next; };
struct FfxDims { uint32_t w, h; };
struct FfxRes { void* resource; uint32_t type, format, width, height, depth, mips, flags, usage, state; };
struct FfxCreateUpscale { FfxHeader header; uint32_t flags; FfxDims maxRender, maxUpscale; void* message; };
struct FfxDispatchUpscale
{
    FfxHeader header;
    void* list;
    FfxRes color, depth, motion, exposure, reactive, transparency, output;
    float jitterX, jitterY, motionScaleX, motionScaleY;
    FfxDims render, upscale;
    bool sharpen;
    float sharpness, frameMs, preExposure;
    bool reset;
};
static_assert(sizeof(FfxRes) == 48 && offsetof(FfxDispatchUpscale, output) == 312 && offsetof(FfxDispatchUpscale, reset) == 408, "the ffx-api's layout");
typedef uint32_t (*FfxCreateFn)(void**, FfxHeader*, const void*);
typedef uint32_t (*FfxDestroyFn)(void**, const void*);
typedef uint32_t (*FfxConfigureFn)(void**, const FfxHeader*);
typedef uint32_t (*FfxDispatchFn)(void**, const FfxHeader*);
static FfxCreateFn g_ffxCreate;
static FfxDestroyFn g_ffxDestroy;
static FfxConfigureFn g_ffxConfigure;
static FfxDispatchFn g_ffxDispatch;
static volatile LONG g_ffxLogs;

/* the D3D12 state an ffx-api state stands for (as its DX12 backend reads them) */
static D3D12_RESOURCE_STATES FfxState(uint32_t s)
{
    if (s == 0x14) return D3D12_RESOURCE_STATE_GENERIC_READ;
    UINT d = 0;
    if (s & 0x2) d |= D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    if (s & 0x4) d |= D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    if (s & 0x8) d |= D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    if (s & 0x10) d |= D3D12_RESOURCE_STATE_COPY_SOURCE;
    if (s & 0x20) d |= D3D12_RESOURCE_STATE_COPY_DEST;
    if (s & 0x40) d |= D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT;
    if (s & 0x100) d |= D3D12_RESOURCE_STATE_RENDER_TARGET;
    if (s & 0x200) d |= D3D12_RESOURCE_STATE_DEPTH_WRITE;
    return (D3D12_RESOURCE_STATES)d;
}

/* The right eye's context is made from the game's own description, but a description chain of its own: the game may hand FSR its
 * own allocator for GPU memory (the DX12 backend's allocation callbacks), made for one context - the right eye's then allocates
 * by itself. Each link is copied by its known size; a link of a kind not known here: no context for the right eye. */
static int g_ffxTwin = 2; /* lab: 0 none, 1 the game's chain as it is, 2 without the game's allocator */
void StereoLabFsrTwin(int how) { g_ffxTwin = how; LOG("lab: the right eye's FSR: %s (from the game's next making)", how == 0 ? "none" : how == 1 ? "the game's chain as it is" : "without the game's allocator"); }
static size_t FfxLinkSize(uint64_t type)
{
    switch (type)
    {
    case FFX_CREATE_UPSCALE: return sizeof(FfxCreateUpscale);
    case 0x00000002: return 24;   /* the DX12 backend: its device */
    case 0x00000005: return 24;   /* a version chosen (override) */
    case 0x0001000b: return 24;   /* the upscaler's header version */
    default: return 0;
    }
}
static uint32_t FfxCreateTwin(void** own, FfxHeader* desc, const void* mem)
{
    char text[160] = "";
    for (FfxHeader* h = desc; h; h = h->next) snprintf(text + strlen(text), sizeof text - strlen(text), "%s%llx", h == desc ? "" : " ", (unsigned long long)h->type);
    LOG("stereo: the game's FSR description chain: %s", text);
    if (g_ffxTwin == 0) return 1;
    if (g_ffxTwin == 1) return g_ffxCreate(own, desc, mem);
    alignas(16) char copies[8][64];
    FfxHeader* first = NULL;
    FfxHeader** tail = &first;
    int n = 0;
    for (FfxHeader* h = desc; h; h = h->next)
    {
        if (h->type == 0x00000003) continue; /* (the game's allocator: left out) */
        size_t size = FfxLinkSize(h->type);
        if (!size || size > sizeof copies[0] || n >= 8) { LOG("stereo: an FSR description of kind %llx the mod does not know: no context for the right eye", (unsigned long long)h->type); return 1; }
        memcpy(copies[n], h, size);
        FfxHeader* c = (FfxHeader*)copies[n++];
        c->next = NULL;
        *tail = c;
        tail = &c->next;
    }
    return first ? g_ffxCreate(own, first, mem) : 1;
}

static uint32_t FfxCreateDetour(void** ctx, FfxHeader* desc, const void* mem)
{
    uint32_t r = g_ffxCreate(ctx, desc, mem);
    if (r || !ctx || !*ctx || !desc || desc->type != FFX_CREATE_UPSCALE) return r;
    const FfxCreateUpscale* c = (const FfxCreateUpscale*)desc;
    LOG("stereo: the game's FSR made (%p): renders up to %ux%u, out %ux%u, flags %x%s", *ctx, c->maxRender.w, c->maxRender.h, c->maxUpscale.w, c->maxUpscale.h,
        c->flags, (c->flags & 8) ? " - depth reversed (near 1, far 0)" : " - depth near 0, far 1");
    InterlockedExchange(&g_inverted, (c->flags & 8) ? 1 : 0);
    if (c->maxRender.w && c->maxRender.h) { InterlockedExchange(&g_createW, (LONG)c->maxRender.w); InterlockedExchange(&g_createH, (LONG)c->maxRender.h); }
    void* own = NULL;
    uint32_t mine = FfxCreateTwin(&own, desc, mem);
    if (mine) LOG("stereo: the right eye's own FSR NOT made (result %u): one picture for both eyes", mine);
    EyesUpscalerMade(*ctx, mine ? NULL : own, "FSR");
    return r;
}

static uint32_t FfxDestroyDetour(void** ctx, const void* mem)
{
    void* own = ctx && *ctx ? EyesUpscalerReleased(*ctx, "FSR") : NULL;
    if (own) g_ffxDestroy(&own, mem);
    return g_ffxDestroy(ctx, mem);
}

/* (what the game sets in its context, the right eye's is set to too) */
static uint32_t FfxConfigureDetour(void** ctx, const FfxHeader* desc)
{
    uint32_t r = g_ffxConfigure(ctx, desc);
    void* own = ctx && *ctx ? EyesUpscalerTwin(*ctx) : NULL;
    if (own) g_ffxConfigure(&own, desc);
    return r;
}

static uint32_t FfxDispatchDetour(void** ctx, const FfxHeader* desc)
{
    if (!ctx || !*ctx || !desc || desc->type != FFX_DISPATCH_UPSCALE) return g_ffxDispatch(ctx, desc);
    FfxDispatchUpscale* d = (FfxDispatchUpscale*)desc; /* (the game's own description: what is changed in it is put back after the run) */
    g_upName = "FSR";
    ID3D12GraphicsCommandList* list = (ID3D12GraphicsCommandList*)d->list;
    bool direct = list && list->GetType() == D3D12_COMMAND_LIST_TYPE_DIRECT;
    ID3D12Resource* out = IsD3d12Resource(d->output.resource) ? (ID3D12Resource*)d->output.resource : NULL;
    if (g_ffxLogs < 4)
    {
        InterlockedIncrement(&g_ffxLogs);
        D3D12_RESOURCE_DESC od = out ? out->GetDesc() : D3D12_RESOURCE_DESC();
        LOG("stereo: an FSR run: context %p (%s), the list's type %d; renders %ux%u to %ux%u (output %llux%u, format %d, state %x); depth state %x, vectors state %x, "
            "scale %.2f %.2f; jitter %.3f %.3f; %.1f ms", *ctx, EyesUpscalerTwin(*ctx) ? "the game's - the right eye has its own" : "not one seen made", list ? (int)list->GetType() : -1,
            d->render.w, d->render.h, d->upscale.w, d->upscale.h, (unsigned long long)od.Width, od.Height, (int)od.Format, d->output.state, d->depth.state,
            d->motion.state, (double)d->motionScaleX, (double)d->motionScaleY, (double)d->jitterX, (double)d->jitterY, (double)d->frameMs);
    }
    if (!direct)
    {
        static bool told;
        if (!told) { told = true; LOG("stereo: FSR runs on a list of type %d, not the direct one: the mod leaves it alone (one picture for both eyes)", list ? (int)list->GetType() : -1); }
        return g_ffxDispatch(ctx, desc);
    }
    if (d->render.w && d->render.h && ((LONG)d->render.w != g_createW || (LONG)d->render.h != g_createH))
    {
        InterlockedExchange(&g_createW, (LONG)d->render.w);
        InterlockedExchange(&g_createH, (LONG)d->render.h);
    }
    UpRun u = {"FSR", IsD3d12Resource(d->depth.resource) ? (ID3D12Resource*)d->depth.resource : NULL,
        IsD3d12Resource(d->motion.resource) ? (ID3D12Resource*)d->motion.resource : NULL, d->render.w, d->render.h, 0, 0, 0, 0, d->motionScaleX, d->motionScaleY};
    if (g_cfg.stereo >= 2) GrabDepth(list, u);
    ProbeDepth(list, u);
    void* run = EyesOnDlss(list, *ctx, out, FfxState(d->output.state));
    EyeCam now, before, own;
    bool first = false;
    MotionWrite();
    if (!EyesTurnRun(&now, &before, &own, &first))
    {
        int t = TimeBegin(list);
        uint32_t r = g_ffxDispatch(&run, desc);
        TimeEnd(list, t);
        return r;
    }
    /* one eye by turns: its own vectors for this run alone, and the time since its own last run - two frames */
    ID3D12Resource* mine = OwnMotion(list, u, now, before, own, (int)g_motionHow, g_playNear, g_playFar);
    FfxRes games = d->motion;
    bool reset = d->reset;
    float ms = d->frameMs;
    if (mine)
    {
        D3D12_RESOURCE_DESC md = mine->GetDesc();
        d->motion.resource = mine;
        d->motion.width = (uint32_t)md.Width;
        d->motion.height = md.Height;
        d->motion.mips = 1;
        d->motion.state = 0xC; /* (read by pixel and compute shaders: as OwnMotion leaves it) */
    }
    if (first) d->reset = true;
    d->frameMs = ms * 2;
    int t = TimeBegin(list);
    uint32_t r = g_ffxDispatch(&run, desc);
    TimeEnd(list, t);
    d->motion = games;
    d->reset = reset;
    d->frameMs = ms;
    static bool told;
    if (!told) { told = true; LOG("stereo: the eyes by turns: each its own FSR, its own motion vectors%s", mine ? "" : " NOT made: the game's, to the other eye's picture"); }
    return r;
}

/* the game links the FSR library at its start: hooked at the first present that finds it */
static void FfxPoll()
{
    static bool done;
    if (done) return;
    HMODULE m = GetModuleHandleW(L"amd_fidelityfx_upscaler_dx12.dll");
    if (!m) return;
    done = true;
    void* create = (void*)GetProcAddress(m, "ffxCreateContext");
    void* destroy = (void*)GetProcAddress(m, "ffxDestroyContext");
    void* configure = (void*)GetProcAddress(m, "ffxConfigure");
    void* dispatch = (void*)GetProcAddress(m, "ffxDispatch");
    /* (the runs last: none is followed before its making and release are) */
    bool c = create && !g_hf->hook_ex(g_mod, (uintptr_t)create, (void*)FfxCreateDetour, (void**)&g_ffxCreate, 0);
    bool r = c && destroy && !g_hf->hook_ex(g_mod, (uintptr_t)destroy, (void*)FfxDestroyDetour, (void**)&g_ffxDestroy, 0);
    bool s = r && configure && !g_hf->hook_ex(g_mod, (uintptr_t)configure, (void*)FfxConfigureDetour, (void**)&g_ffxConfigure, 0);
    bool e = s && dispatch && !g_hf->hook_ex(g_mod, (uintptr_t)dispatch, (void*)FfxDispatchDetour, (void**)&g_ffxDispatch, 0);
    LOG("stereo: the game's FSR library found; its making %s, its release %s, its settings %s, its runs %s", c ? "followed" : "NOT hooked",
        r ? "followed" : "NOT hooked", s ? "followed" : "NOT hooked", e ? "followed" : "NOT hooked (one picture with FSR)");
}

/* NGX's core loads with the game's DLSS: hooked once it is there (the render thread, each present until then) */
void StereoPoll()
{
    static bool done;
    static uint32_t calls;
    if ((calls++ % 30) != 0) return;
    FfxPoll();
    if (done) return;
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
        g_slotTold[slot] = g_stageTold;
        if (g_labTruth && g_truthStage)
        {
            D3D12_RESOURCE_DESC d = g_truthStage->GetDesc(), o = g_truthSlot[slot] ? g_truthSlot[slot]->GetDesc() : D3D12_RESOURCE_DESC();
            if (!g_truthSlot[slot] || o.Width != d.Width || o.Height != d.Height)
            {
                Bury(g_truthSlot[slot]);
                g_truthSlot[slot] = Texture((uint32_t)d.Width, d.Height, 1, DXGI_FORMAT_R32_FLOAT, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COPY_SOURCE);
            }
            if (g_truthSlot[slot])
            {
                b = Transition(g_truthSlot[slot], D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COPY_DEST);
                list->ResourceBarrier(1, &b);
                list->CopyResource(g_truthSlot[slot], g_truthStage);
                b = Transition(g_truthSlot[slot], D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COPY_SOURCE);
                list->ResourceBarrier(1, &b);
            }
        }
        InterlockedIncrement(&g_copies);
        if (g_orderLeft > 0) { LOG("lab: order: the copy of depth grab %ld beside a frame goes to the GPU", serial); InterlockedDecrement(&g_orderLeft); }
    }
    else InterlockedIncrement(&g_noDepth);
    ReleaseSRWLockExclusive(&g_lock);
    return ok;
}

/* ---- the frame thread: the two eyes ---- */

static bool EnsurePso(ID3D12PipelineState** pso, DXGI_FORMAT* made, ID3DBlob* ps, DXGI_FORMAT format, ID3D12RootSignature* root)
{
    if (*pso && *made == format) return true;
    if (*pso) { (*pso)->Release(); *pso = NULL; }
    D3D12_GRAPHICS_PIPELINE_STATE_DESC d = {};
    d.pRootSignature = root;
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
    bool ok = g_dev && g_splatPso && s >= 0 && s < 4 && g_slotDepth[s] && in.eye[0] && in.eye[1] && EnsurePso(&g_resolvePso, &g_resolveFormat, g_psCode, in.format, g_root);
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

/* ---- the eyes by turns: one drawn, the other made ---- */

static float g_turnShare = 0.5f, g_turnEnd = 6, g_turnPast = 1;
static float g_turnShow;             /* lab: the made eye shows how it was made instead (1 where from, 2 the distances) */
void StereoTurnTune(int what, float value)
{
    if (what == 3) InterlockedExchange(&g_motionHow, (LONG)value);
    else if (what == 4) g_turnShow = value;
    else (what == 0 ? g_turnShare : what == 1 ? g_turnEnd : g_turnPast) = value;
    LOG("lab: the eyes by turns: the last picture's share %.2f, ended by a difference x %.1f, looked into %.0f", (double)g_turnShare, (double)g_turnEnd, (double)g_turnPast);
}

/* lab "shader": the made eye's shader anew, from a file */
void StereoLabShader(const wchar_t* path)
{
    FILE* f = _wfopen(path, L"rb");
    if (!f) { LOG("lab: no %ls", path); return; }
    static char text[65536];
    text[fread(text, 1, sizeof text - 1, f)] = 0;
    fclose(f);
    ID3DBlob* code = Compile(text, "ps_5_0", "turn ps (lab)");
    if (!code) return;
    AcquireSRWLockExclusive(&g_lock);
    g_turnCode = code; /* (the old ones stay: lab) */
    g_turnPso = NULL;
    g_turnFormat = DXGI_FORMAT_UNKNOWN;
    ReleaseSRWLockExclusive(&g_lock);
    LOG("lab: the made eye's shader taken from %ls", path);
}

static bool EnsurePast(Past& p, const StereoTurnIn& in, uint32_t dw, uint32_t dh, DXGI_FORMAT family)
{
    if (p.color && p.depth && p.w == in.width && p.h == in.height && p.dw == dw && p.dh == dh) return true;
    Bury(p.color);
    Bury(p.depth);
    p = Past();
    p.color = Texture(in.width, in.height, 1, family, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    p.depth = Texture(dw, dh, 1, DXGI_FORMAT_R32_FLOAT, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    if (!p.color || !p.depth) return false;
    p.w = in.width; p.h = in.height; p.dw = dw; p.dh = dh;
    return true;
}

/* An eye's plate anew from its picture just drawn (colour and depth: both readable by any shader now); p: its last picture's view, the old
 * plate's too. set: two descriptor sets of eight. Under g_lock; in.right ... the head's, at: the eye's. */
static void PlateFrom(ID3D12GraphicsCommandList* list, const StereoTurnIn& in, int e, ID3D12Resource* color, ID3D12Resource* depth, uint32_t dw, uint32_t dh, const Past& p, UINT set)
{
    const D3D12_RESOURCE_STATES ANY = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, UA = D3D12_RESOURCE_STATE_UNORDERED_ACCESS, RT = D3D12_RESOURCE_STATE_RENDER_TARGET;
    Plate& k = g_plate[e];
    DXGI_FORMAT family = color->GetDesc().Format;
    if (!g_plateDepthPso || !g_plateCode || !EnsurePso(&g_plateColorPso, &g_plateFormat, g_plateCode, in.format, g_turnRoot)) return;
    if (!k.color[0] || k.w != in.width || k.h != in.height || k.dw != dw || k.dh != dh)
    {
        for (int i = 0; i < 2; i++) { Bury(k.color[i]); Bury(k.depth[i]); }
        k = Plate();
        for (int i = 0; i < 2; i++)
        {
            k.color[i] = Texture(in.width, in.height, 1, family, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET, ANY);
            k.depth[i] = Texture(dw, dh, 1, DXGI_FORMAT_R32_FLOAT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, ANY);
        }
        if (!k.color[0] || !k.color[1] || !k.depth[0] || !k.depth[1]) { for (int i = 0; i < 2; i++) { Bury(k.color[i]); Bury(k.depth[i]); } k = Plate(); return; }
        k.w = in.width; k.h = in.height; k.dw = dw; k.dh = dh;
    }
    if (!g_look || g_lookW != dw || g_lookH != dh)
    {
        Bury(g_look);
        g_look = Texture(dw, dh, 1, DXGI_FORMAT_R32G32_FLOAT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, UA);
        g_lookW = g_look ? dw : 0; g_lookH = g_look ? dh : 0;
        if (!g_look) return;
    }
    double now = NowSeconds();
    bool old = k.time > 0 && now - k.time < 0.5 && p.time > 0;
    int o = k.at, n = 1 - o;
    EyeCam seen, was;
    seen.right = in.right; seen.up = in.up; seen.ahead = in.ahead; seen.at = in.at + in.right * (e ? in.eyeHalf : -in.eyeHalf); seen.bodies = in.bodies;
    was.right = p.right; was.up = p.up; was.ahead = p.ahead; was.at = p.at; was.bodies = in.bodies; /* (only where they are now counts here) */
    D3D12_GPU_VIRTUAL_ADDRESS bodies = Bodies(seen, was, NULL);
    if (!bodies) return;
    const Span& b = in.span[e];
    float c[40] = {(float)in.width, (float)in.height, (float)dw, (float)dh, in.zNear, in.zFar, g_inverted != 0 ? 1.0f : 0.0f, 0.08f, b.l, b.r, b.b, b.t, b.l, b.r, b.b, b.t, 0, 0, old ? 1.0f : 0.0f, 0};
    FromTo(seen, was, c + 20);
    c[32] = p.span.l; c[33] = p.span.r; c[34] = p.span.b; c[35] = p.span.t;
    for (UINT i = 0; i < 2; i++)
    {
        UINT at = set + 8 * i;
        Srv(color, in.format, at);
        Srv(color, in.format, at + 1);
        Srv(depth, DXGI_FORMAT_R32_FLOAT, at + 2);
        Srv(g_look, DXGI_FORMAT_R32G32_FLOAT, at + 3);
        Srv(depth, DXGI_FORMAT_R32_FLOAT, at + 4);
        Srv(k.color[o], in.format, at + 5);
        Srv(k.depth[o], DXGI_FORMAT_R32_FLOAT, at + 6);
    }
    Uav(k.depth[n], DXGI_FORMAT_R32_FLOAT, set + 7);
    Uav(g_look, DXGI_FORMAT_R32G32_FLOAT, set + 15);
    D3D12_RESOURCE_BARRIER x = Transition(k.depth[n], ANY, UA);
    list->ResourceBarrier(1, &x);
    list->SetComputeRootSignature(g_turnRoot);
    list->SetPipelineState(g_plateDepthPso);
    list->SetComputeRoot32BitConstants(0, 40, c, 0);
    list->SetComputeRootDescriptorTable(1, Gpu(set));
    list->SetComputeRootDescriptorTable(2, Gpu(set + 7));
    list->SetComputeRootDescriptorTable(3, Gpu(set + 15));
    list->SetComputeRootConstantBufferView(4, bodies);
    list->Dispatch((dw + 7) / 8, (dh + 7) / 8, 1);
    D3D12_RESOURCE_BARRIER y[3] = {Transition(k.depth[n], UA, ANY), Transition(g_look, UA, ANY), Transition(k.color[n], ANY, RT)};
    list->ResourceBarrier(3, y);
    D3D12_RENDER_TARGET_VIEW_DESC rv = {};
    rv.Format = in.format;
    rv.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
    g_dev->CreateRenderTargetView(k.color[n], &rv, Rtv(5 + e));
    D3D12_CPU_DESCRIPTOR_HANDLE rtv = Rtv(5 + e);
    D3D12_VIEWPORT vp = {0, 0, (float)in.width, (float)in.height, 0, 1};
    D3D12_RECT sr = {0, 0, (LONG)in.width, (LONG)in.height};
    list->SetGraphicsRootSignature(g_turnRoot);
    list->SetPipelineState(g_plateColorPso);
    list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    list->RSSetViewports(1, &vp);
    list->RSSetScissorRects(1, &sr);
    list->SetGraphicsRoot32BitConstants(0, 40, c, 0);
    list->SetGraphicsRootDescriptorTable(1, Gpu(set + 8));
    list->SetGraphicsRootDescriptorTable(2, Gpu(set + 7));
    list->SetGraphicsRootConstantBufferView(4, bodies);
    list->OMSetRenderTargets(1, &rtv, FALSE, NULL);
    list->DrawInstanced(3, 1, 0, 0);
    D3D12_RESOURCE_BARRIER z[2] = {Transition(k.color[n], RT, ANY), Transition(g_look, ANY, UA)};
    list->ResourceBarrier(2, z);
    k.at = n;
    k.time = now;
}

bool StereoTurn(ID3D12GraphicsCommandList* list, const StereoTurnIn& in)
{
    const D3D12_RESOURCE_STATES SRV = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, CS = D3D12_RESOURCE_STATE_COPY_SOURCE, CD = D3D12_RESOURCE_STATE_COPY_DEST, RT = D3D12_RESOURCE_STATE_RENDER_TARGET,
        ANY = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    AcquireSRWLockExclusive(&g_lock);
    int s = in.slot, e = in.drawn & 1, o = 1 - e;
    bool ok = g_dev && g_turnNearPso && g_turnSplatPso && g_turnCode && s >= 0 && s < 4 && g_slotDepth[s] && in.color && in.eye[0] && in.eye[1] &&
        EnsurePso(&g_turnPso, &g_turnFormat, g_turnCode, in.format, g_turnRoot);
    g_clock++;
    if (ok && (!g_splat || g_splatW != in.width || g_splatH != in.height))
    {
        Bury(g_splat);
        g_splat = Texture(in.width, in.height, 2, DXGI_FORMAT_R32_UINT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        g_splatW = g_splat ? in.width : 0;
        g_splatH = g_splat ? in.height : 0;
        if (g_splat) { Uav(g_splat, DXGI_FORMAT_R32_UINT, H_SPLAT_UAV, true); Srv(g_splat, DXGI_FORMAT_R32_UINT, H_SPLAT_SRV, true); }
    }
    if (ok && (!g_near || g_nearW != g_slotW[s] || g_nearH != g_slotH[s]))
    {
        Bury(g_near);
        g_near = Texture(g_slotW[s], g_slotH[s], 1, DXGI_FORMAT_R32_FLOAT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        g_nearW = g_near ? g_slotW[s] : 0;
        g_nearH = g_near ? g_slotH[s] : 0;
    }
    ok = ok && g_near;
    DXGI_FORMAT family = in.color ? in.color->GetDesc().Format : DXGI_FORMAT_UNKNOWN;
    ok = ok && g_splat && EnsurePast(g_past[0], in, g_slotW[s], g_slotH[s], family) && EnsurePast(g_past[1], in, g_slotW[s], g_slotH[s], family);
    if (!ok) { ReleaseSRWLockExclusive(&g_lock); return false; }
    Sweep();
    double now = NowSeconds();
    const Past& p = g_past[o];
    const Plate& land = g_plate[o];
    bool past = g_turnPast > 0.5f && p.time > 0 && now - p.time < 0.25 && land.color[0] && now - land.time < 0.25;
    float side = (o ? 2 : -2) * in.eyeHalf; /* the other eye from the drawn one, to the right */

    /* a set for each pass: the nearest distances, the splat, the other eye's picture */
    UINT set = H_TURN + (g_warps % 8) * 56;
    for (UINT i = 0; i < 3; i++)
    {
        UINT at = set + 8 * i;
        Srv(in.color, in.format, at);
        Srv(g_splat, DXGI_FORMAT_R32_UINT, at + 1, true);
        Srv(i == 1 ? g_near : g_slotDepth[s], DXGI_FORMAT_R32_FLOAT, at + 2);
        Srv(p.color, in.format, at + 3);
        Srv(p.depth, DXGI_FORMAT_R32_FLOAT, at + 4);
        Srv(land.color[0] ? land.color[land.at] : p.color, in.format, at + 5);
        Srv(land.depth[0] ? land.depth[land.at] : p.depth, DXGI_FORMAT_R32_FLOAT, at + 6);
        if (i) Uav(g_splat, DXGI_FORMAT_R32_UINT, at + 7, true);
        else Uav(g_near, DXGI_FORMAT_R32_FLOAT, at + 7);
    }

    uint32_t q = g_warps % 8;
    if (g_queries) list->EndQuery(g_queries, D3D12_QUERY_TYPE_TIMESTAMP, 2 * q);
    float W = (float)in.width, H = (float)in.height;
    const Span &a = in.span[e], &b = in.span[o];
    /* from the other eye's view now (right, up, back) to its view then */
    V3 at = in.at + in.right * (o ? in.eyeHalf : -in.eyeHalf), d = at - p.at;
    float perMetre = fabsf(side) * W / (b.l + b.r);
    EyeCam seen, was;
    seen.right = in.right; seen.up = in.up; seen.ahead = in.ahead; seen.at = at; seen.bodies = in.bodies;
    was.right = p.right; was.up = p.up; was.ahead = p.ahead; was.at = p.at; was.bodies = p.bodies;
    D3D12_GPU_VIRTUAL_ADDRESS bodies = Bodies(seen, was, NULL);
    if (!bodies) { ReleaseSRWLockExclusive(&g_lock); return false; }
    float c[40] = {W, H, (float)g_slotW[s], (float)g_slotH[s], in.zNear, in.zFar, g_inverted != 0 ? 1.0f : 0.0f, fmaxf(in.nearest * 0.5f, 0.08f),
        a.l, a.r, a.b, a.t, b.l, b.r, b.b, b.t, side, (float)g_dilate, past ? 1.0f : 0.0f, fminf(perMetre / fmaxf(in.nearest * 0.5f, 0.08f) + 4.0f, 400.0f),
        Dot(p.right, in.right), Dot(p.right, in.up), -Dot(p.right, in.ahead), Dot(p.right, d),
        Dot(p.up, in.right), Dot(p.up, in.up), -Dot(p.up, in.ahead), Dot(p.up, d),
        -Dot(p.ahead, in.right), -Dot(p.ahead, in.up), Dot(p.ahead, in.ahead), -Dot(p.ahead, d),
        p.span.l, p.span.r, p.span.b, p.span.t, g_turnShare, g_turnEnd, g_slotTold[s] ? 1.0f : 0.0f, g_turnShow};
    ID3D12DescriptorHeap* heaps[] = {g_heap};
    list->SetDescriptorHeaps(1, heaps);
    /* clear, then each pixel where the other eye sees it */
    float cc[4] = {W, H, 0, 0};
    list->SetComputeRootSignature(g_root);
    list->SetPipelineState(g_clearPso);
    list->SetComputeRoot32BitConstants(0, 4, cc, 0);
    list->SetComputeRootDescriptorTable(1, Gpu(set));
    list->SetComputeRootDescriptorTable(2, Gpu(set));
    list->SetComputeRootDescriptorTable(3, Gpu(set + 15));
    list->Dispatch((in.width + 15) / 16, (in.height + 15) / 16, 1);
    D3D12_RESOURCE_BARRIER read = Transition(g_slotDepth[s], SRV, ANY);
    list->ResourceBarrier(1, &read);
    list->SetComputeRootSignature(g_turnRoot);
    list->SetComputeRoot32BitConstants(0, 40, c, 0);
    list->SetPipelineState(g_turnNearPso);
    list->SetComputeRootDescriptorTable(1, Gpu(set));
    list->SetComputeRootDescriptorTable(2, Gpu(set + 7));
    list->Dispatch((g_nearW + 15) / 16, (g_nearH + 15) / 16, 1);
    D3D12_RESOURCE_BARRIER next[2] = {UavBarrier(g_splat), Transition(g_near, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE)};
    list->ResourceBarrier(2, next);
    list->SetPipelineState(g_turnSplatPso);
    list->SetComputeRootDescriptorTable(1, Gpu(set + 8));
    list->SetComputeRootDescriptorTable(2, Gpu(set + 15));
    list->Dispatch((in.width + 15) / 16, (in.height + 15) / 16, 1);
    D3D12_RESOURCE_BARRIER before[4] = {Transition(g_splat, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, SRV), Transition(in.color, CS, SRV), Transition(g_slotDepth[s], ANY, SRV),
        Transition(g_near, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS)};
    list->ResourceBarrier(4, before);
    list->SetGraphicsRootSignature(g_turnRoot);
    list->SetPipelineState(g_turnPso);
    list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    D3D12_VIEWPORT vp = {0, 0, W, H, 0, 1};
    D3D12_RECT sr = {0, 0, (LONG)in.width, (LONG)in.height};
    list->RSSetViewports(1, &vp);
    list->RSSetScissorRects(1, &sr);
    list->SetGraphicsRoot32BitConstants(0, 40, c, 0);
    list->SetGraphicsRootDescriptorTable(1, Gpu(set + 16));
    list->SetGraphicsRootDescriptorTable(2, Gpu(set + 23));
    list->SetGraphicsRootConstantBufferView(4, bodies);
    D3D12_RENDER_TARGET_VIEW_DESC rv = {};
    rv.Format = in.format;
    rv.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
    g_dev->CreateRenderTargetView(in.eye[o], &rv, Rtv(3));
    D3D12_CPU_DESCRIPTOR_HANDLE rtv = Rtv(3);
    list->OMSetRenderTargets(1, &rtv, FALSE, NULL);
    list->DrawInstanced(3, 1, 0, 0);
    /* the drawn eye's own picture, to the headset and kept for its next turn; and its plate */
    Past& k = g_past[e];
    {
        D3D12_RESOURCE_BARRIER x[2] = {Transition(in.color, SRV, ANY), Transition(g_slotDepth[s], SRV, ANY)};
        list->ResourceBarrier(2, x);
        PlateFrom(list, in, e, in.color, g_slotDepth[s], g_slotW[s], g_slotH[s], k, set + 24);
        D3D12_RESOURCE_BARRIER y[2] = {Transition(in.color, ANY, SRV), Transition(g_slotDepth[s], ANY, SRV)};
        list->ResourceBarrier(2, y);
    }
    D3D12_RESOURCE_BARRIER to[6] = {Transition(g_splat, SRV, D3D12_RESOURCE_STATE_UNORDERED_ACCESS), Transition(in.color, SRV, CS), Transition(g_slotDepth[s], SRV, CS),
        Transition(in.eye[e], RT, CD), Transition(k.color, SRV, CD), Transition(k.depth, SRV, CD)};
    list->ResourceBarrier(6, to);
    list->CopyResource(in.eye[e], in.color);
    list->CopyResource(k.color, in.color);
    list->CopyResource(k.depth, g_slotDepth[s]);
    D3D12_RESOURCE_BARRIER after[4] = {Transition(g_slotDepth[s], CS, SRV), Transition(in.eye[e], CD, RT), Transition(k.color, CD, SRV), Transition(k.depth, CD, SRV)};
    list->ResourceBarrier(4, after);
    k.serial = in.serial; k.time = now;
    k.right = in.right; k.up = in.up; k.ahead = in.ahead;
    k.at = in.at + in.right * (e ? in.eyeHalf : -in.eyeHalf);
    k.span = a;
    k.zNear = in.zNear; k.zFar = in.zFar;
    k.bodies = in.bodies;
    if (g_queries)
    {
        list->EndQuery(g_queries, D3D12_QUERY_TYPE_TIMESTAMP, 2 * q + 1);
        list->ResolveQueryData(g_queries, D3D12_QUERY_TYPE_TIMESTAMP, 2 * q, 2, g_queryBuf, (UINT64)q * 16);
    }
    if (g_snapWanted && InterlockedExchange(&g_snapWanted, 0))
    {
        StereoWarpIn snap;
        snap.color = in.color;
        snap.zNear = in.zNear;
        snap.zFar = in.zFar;
        RecordSnap(list, in.eye, g_slotDepth[s], snap);
    }
    g_warps++;
    ReadTimes();
    InterlockedIncrement(&g_warpsDone);
    ReleaseSRWLockExclusive(&g_lock);
    return true;
}

/* lab: the right eye made from the left one's picture and its own last, as fast 3D would - shown to the left eye; its own picture to the right
 * one, and kept for the next. What differs between the two is fast 3D's mistake, in the same frame. */
bool StereoTruth(ID3D12GraphicsCommandList* list, const StereoTurnIn& given, ID3D12Resource* right)
{
    StereoTurnIn in = given;
    in.drawn = 0;
    in.eye[0] = given.eye[1];
    in.eye[1] = given.eye[0];
    if (!right || !StereoTurn(list, in)) return false;
    const D3D12_RESOURCE_STATES SRV = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, CD = D3D12_RESOURCE_STATE_COPY_DEST, RT = D3D12_RESOURCE_STATE_RENDER_TARGET;
    AcquireSRWLockExclusive(&g_lock);
    Past& k = g_past[1];
    ID3D12Resource* depth = in.slot >= 0 && in.slot < 4 ? g_truthSlot[in.slot] : NULL;
    if (depth && k.color && k.depth && depth->GetDesc().Width == k.dw && depth->GetDesc().Height == k.dh)
    {
        const D3D12_RESOURCE_STATES ANY = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, CS = D3D12_RESOURCE_STATE_COPY_SOURCE;
        D3D12_RESOURCE_BARRIER x[2] = {Transition(right, CS, ANY), Transition(depth, CS, ANY)};
        list->ResourceBarrier(2, x);
        PlateFrom(list, in, 1, right, depth, k.dw, k.dh, k, H_TURN + ((g_warps + 7) % 8) * 56 + 40);
        D3D12_RESOURCE_BARRIER y[2] = {Transition(right, ANY, CS), Transition(depth, ANY, CS)};
        list->ResourceBarrier(2, y);
        D3D12_RESOURCE_BARRIER b[3] = {Transition(given.eye[1], RT, CD), Transition(k.color, SRV, CD), Transition(k.depth, SRV, CD)};
        list->ResourceBarrier(3, b);
        list->CopyResource(given.eye[1], right);
        list->CopyResource(k.color, right);
        list->CopyResource(k.depth, depth);
        D3D12_RESOURCE_BARRIER a[3] = {Transition(given.eye[1], CD, RT), Transition(k.color, CD, SRV), Transition(k.depth, CD, SRV)};
        list->ResourceBarrier(3, a);
        k.serial = in.serial; k.time = NowSeconds();
        k.right = in.right; k.up = in.up; k.ahead = in.ahead;
        k.at = in.at + in.right * in.eyeHalf;
        k.span = in.span[1];
        k.zNear = in.zNear; k.zFar = in.zFar;
        k.bodies = in.bodies;
    }
    ReleaseSRWLockExclusive(&g_lock);
    return true;
}

/* The picture rests in COPY_SOURCE, the swapchain's image as a render target. */
bool StereoTone(ID3D12GraphicsCommandList* list, int which, ID3D12Resource* from, DXGI_FORMAT hdr, ID3D12Resource* image, DXGI_FORMAT format, uint32_t w, uint32_t h)
{
    AcquireSRWLockExclusive(&g_lock);
    bool ok = g_dev && g_toneCode && from && image && EnsurePso(&g_tonePso, &g_toneFormat, g_toneCode, format, g_root);
    if (ok)
    {
        UINT at = H_TONE + (UINT)(which & 3);
        Srv(from, hdr, at);
        D3D12_RENDER_TARGET_VIEW_DESC rv = {};
        rv.Format = format;
        rv.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
        g_dev->CreateRenderTargetView(image, &rv, Rtv(4));
        D3D12_RESOURCE_BARRIER b = Transition(from, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        list->ResourceBarrier(1, &b);
        ID3D12DescriptorHeap* heaps[] = {g_heap};
        list->SetDescriptorHeaps(1, heaps);
        list->SetGraphicsRootSignature(g_root);
        list->SetPipelineState(g_tonePso);
        list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        D3D12_VIEWPORT vp = {0, 0, (float)w, (float)h, 0, 1};
        D3D12_RECT sr = {0, 0, (LONG)w, (LONG)h};
        list->RSSetViewports(1, &vp);
        list->RSSetScissorRects(1, &sr);
        for (UINT t = 1; t <= 2; t++) list->SetGraphicsRootDescriptorTable(t, Gpu(at));
        D3D12_CPU_DESCRIPTOR_HANDLE rtv = Rtv(4);
        list->OMSetRenderTargets(1, &rtv, FALSE, NULL);
        float c[4] = {vp.Width, vp.Height, hdr == DXGI_FORMAT_R10G10B10A2_UNORM ? 1.0f : 0.0f, 0};
        list->SetGraphicsRoot32BitConstants(0, 4, c, 0);
        list->DrawInstanced(3, 1, 0, 0);
        b = Transition(from, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_SOURCE);
        list->ResourceBarrier(1, &b);
    }
    ReleaseSRWLockExclusive(&g_lock);
    return ok;
}

/* The picture rests in COPY_SOURCE, the swapchain's image as a render target. */
bool StereoHalf(ID3D12GraphicsCommandList* list, int slot, ID3D12Resource* color, ID3D12Resource* image, DXGI_FORMAT format, uint32_t w, uint32_t h)
{
    AcquireSRWLockExclusive(&g_lock);
    bool ok = g_dev && g_halfCode && slot >= 0 && slot < 4 && EnsurePso(&g_halfPso, &g_halfFormat, g_halfCode, format, g_root);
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
    if (g_dlssMsN) LOG("stereo: %s took %.2f ms of GPU a run", g_upName, g_dlssMs / g_dlssMsN);
    g_dlssMs = 0;
    g_dlssMsN = 0;
    if (g_cfg.stereo < 2 || (!evals && !warps && !none)) return;
    char gpu[48] = "";
    if (g_gpuMsN) snprintf(gpu, sizeof gpu, "; the eyes took %.2f ms of GPU a frame", g_gpuMsSum / g_gpuMsN);
    g_gpuMsSum = 0;
    g_gpuMsN = 0;
    LOG("stereo: in 10 s DLSS ran %ld times, its depth taken %ld; %ld frames got their depth, %ld none; %ld frames went to the eyes as stereo%s",
        evals, grabs, copies, none, warps, gpu);
}
