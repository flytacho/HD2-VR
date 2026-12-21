/* A stand-in OpenXR runtime for the lab (lab.ini: fake_xr=1). No headset and no loader: the mod's own OpenXR calls are
 * answered here, so the frame loops, their threads, the copies and the pose pairing run as they would with a headset.
 *
 *   the head and hands   the lab's made-up input (LabInput: the commands hand, btn, presskey...)
 *   xrWaitFrame          paces to fake_xr_hz (lab.ini; the command fakehz), like a headset's display
 *   swapchains           D3D12 textures on the game's device
 *   xrEndFrame           counts the layers; with the mod's marktest on, reads back the middle of the submitted image
 *                        and writes it beside the pose's mark to lab\fakemark.csv - whether each image went out with the
 *                        pose it was rendered with. */
#include "common.h"

extern volatile LONG g_xrSubmitTag;

static LONG64 g_freq;
static XrTime NowNs()
{
    LARGE_INTEGER c;
    QueryPerformanceCounter(&c);
    if (!g_freq) { LARGE_INTEGER f; QueryPerformanceFrequency(&f); g_freq = f.QuadPart; }
    return (XrTime)((double)c.QuadPart * 1e9 / (double)g_freq);
}

static volatile LONG g_hz = 90;
/* lab: the stand-in head turns from side to side (fakehead <degrees> <hz>), with a jerk now and then */
static float g_headAmp, g_headHz, g_headRoll;
void XrFakeRoll(float deg) { g_headRoll = deg * kDeg; LOG("lab: the stand-in head tilted %.0f deg", (double)deg); }
void XrFakeHead(float deg, float hz) { g_headAmp = deg * kDeg; g_headHz = hz; LOG("lab: the stand-in head turns +-%.0f deg at %.2f Hz", (double)deg, (double)hz); }
static Q HeadTurn()
{
    Q roll = QAxisAngle({0, 0, 1}, g_headRoll);
    if (g_headAmp <= 0) return roll;
    double t = NowSeconds();
    float yaw = g_headAmp * (float)sin(2 * 3.14159265 * g_headHz * t);
    /* a jerk: every 1.7 s, 0.15 s of a faster turn */
    double ph = fmod(t, 1.7);
    if (ph < 0.15) yaw += g_headAmp * 0.6f * (float)sin(3.14159265 * ph / 0.15);
    return QMul(QAxisAngle({0, 1, 0}, yaw), roll);
}
void XrFakeSetRate(int hz) { InterlockedExchange(&g_hz, hz < 10 ? 10 : hz > 240 ? 240 : hz); LOG("lab: the stand-in headset runs at %d Hz", (int)g_hz); }

static ID3D12Device* g_dev;
static ID3D12CommandQueue* g_q;
struct FakeChain { bool used; ID3D12Resource* img[3]; uint32_t w, h; int64_t format; uint32_t next, acquired; int released; uint32_t count; };
static FakeChain g_chains[32];
static char g_paths[64][96];
static int g_pathCount;
static char g_actionName[32][64];
static int g_actionCount;
struct FakeSpace { int kind; int action; int hand; }; /* kind 0 local, 1 view, 2 action */
static FakeSpace g_spaces[32];
static int g_spaceCount;
static XrSessionState g_queued[8];
static int g_queuedCount;
static SRWLOCK g_lock = SRWLOCK_INIT;
static InputState g_in;
static double g_inAt;
static XrTime g_nextVsync;
static uint32_t g_frames, g_missed;

/* the made-up input, at most once every 3 ms (LabInput moves its key presses and velocities per call) */
static void Sample()
{
    AcquireSRWLockExclusive(&g_lock);
    double now = NowSeconds();
    if (now - g_inAt > 0.003)
    {
        LabInput(&g_in);
        Q turn = HeadTurn();
        Q hq = QMul(turn, ToQ(g_in.head.orientation));
        g_in.head.orientation = {hq.x, hq.y, hq.z, hq.w};
        for (int e = 0; e < 2; e++)
        {
            V3 p = QRot(turn, ToV(g_in.eye[e].position));
            Q eq = QMul(turn, ToQ(g_in.eye[e].orientation));
            g_in.eye[e].position = {p.x, p.y, p.z};
            g_in.eye[e].orientation = {eq.x, eq.y, eq.z, eq.w};
        }
        g_inAt = now;
    }
    ReleaseSRWLockExclusive(&g_lock);
}
static InputState Input()
{
    Sample();
    AcquireSRWLockShared(&g_lock);
    InputState in = g_in;
    ReleaseSRWLockShared(&g_lock);
    return in;
}

static int HandOfPath(XrPath p)
{
    if (p == 0 || p > (XrPath)g_pathCount) return -1;
    const char* s = g_paths[p - 1];
    return strstr(s, "/left") ? 0 : strstr(s, "/right") ? 1 : -1;
}

/* ---- instance ---- */

static XrResult XRAPI_CALL fEnumerateInstanceExtensionProperties(const char*, uint32_t cap, uint32_t* count, XrExtensionProperties* props)
{
    *count = 1;
    if (cap >= 1 && props) strcpy(props[0].extensionName, XR_KHR_D3D12_ENABLE_EXTENSION_NAME), props[0].extensionVersion = 1;
    return XR_SUCCESS;
}
/* lab.ini fake_meta=1 (or "fakemeta 1"): Meta's PC runtime - its name, and a projection layer's picture laid over the eye's own view whatever
 * field of view it says */
static bool g_asMeta;
void XrFakeMeta(bool on) { g_asMeta = on; LOG("lab: the stand-in %s", on ? "lays a picture over the eye's own view, as Meta's runtime does" : "shows a layer as it says"); }
static XrResult XRAPI_CALL fGetInstanceProperties(XrInstance, XrInstanceProperties* p)
{
    strcpy(p->runtimeName, g_asMeta ? "Oculus" : "Lab stand-in");
    p->runtimeVersion = XR_MAKE_VERSION(1, 0, 0);
    return XR_SUCCESS;
}
static XrResult XRAPI_CALL fCreateInstance(const XrInstanceCreateInfo*, XrInstance* out) { *out = (XrInstance)(uintptr_t)1; return XR_SUCCESS; }
static XrResult XRAPI_CALL fDestroyInstance(XrInstance) { g_actionCount = g_pathCount = 0; return XR_SUCCESS; }
static bool g_there = true, g_lost; /* connected; gone since the session was made (until a new one: nothing to draw) */
static XrResult XRAPI_CALL fGetSystem(XrInstance, const XrSystemGetInfo*, XrSystemId* out) { *out = g_there; return g_there ? XR_SUCCESS : XR_ERROR_FORM_FACTOR_UNAVAILABLE; }
static XrResult XRAPI_CALL fGetSystemProperties(XrInstance, XrSystemId, XrSystemProperties* p) { strcpy(p->systemName, "Lab stand-in headset"); return XR_SUCCESS; }
static XrResult XRAPI_CALL fResultToString(XrInstance, XrResult r, char buffer[XR_MAX_RESULT_STRING_SIZE]) { snprintf(buffer, XR_MAX_RESULT_STRING_SIZE, "XrResult %d", (int)r); return XR_SUCCESS; }
static XrResult XRAPI_CALL fGetD3D12GraphicsRequirementsKHR(XrInstance, XrSystemId, XrGraphicsRequirementsD3D12KHR* r)
{
    memset(&r->adapterLuid, 0, sizeof r->adapterLuid);
    r->minFeatureLevel = D3D_FEATURE_LEVEL_11_0;
    return XR_SUCCESS;
}
static XrResult XRAPI_CALL fStringToPath(XrInstance, const char* s, XrPath* out)
{
    for (int i = 0; i < g_pathCount; i++) if (!strcmp(g_paths[i], s)) { *out = (XrPath)(i + 1); return XR_SUCCESS; }
    if (g_pathCount >= 64) return XR_ERROR_PATH_COUNT_EXCEEDED;
    snprintf(g_paths[g_pathCount], sizeof g_paths[0], "%s", s);
    *out = (XrPath)(++g_pathCount);
    return XR_SUCCESS;
}

/* ---- actions ---- */

static XrResult XRAPI_CALL fCreateActionSet(XrInstance, const XrActionSetCreateInfo*, XrActionSet* out) { *out = (XrActionSet)(uintptr_t)1; return XR_SUCCESS; }
static XrResult XRAPI_CALL fDestroyActionSet(XrActionSet) { return XR_SUCCESS; }
static XrResult XRAPI_CALL fCreateAction(XrActionSet, const XrActionCreateInfo* info, XrAction* out)
{
    if (g_actionCount >= 32) return XR_ERROR_LIMIT_REACHED;
    snprintf(g_actionName[g_actionCount], sizeof g_actionName[0], "%s", info->actionName);
    *out = (XrAction)(uintptr_t)(++g_actionCount);
    return XR_SUCCESS;
}
static XrResult XRAPI_CALL fSuggestInteractionProfileBindings(XrInstance, const XrInteractionProfileSuggestedBinding*) { return XR_SUCCESS; }
static XrResult XRAPI_CALL fAttachSessionActionSets(XrSession, const XrSessionActionSetsAttachInfo*) { return XR_SUCCESS; }
static XrResult XRAPI_CALL fSyncActions(XrSession, const XrActionsSyncInfo*) { Sample(); return XR_SUCCESS; }
static const char* ActionName(XrAction a)
{
    uintptr_t i = (uintptr_t)a;
    return i >= 1 && i <= (uintptr_t)g_actionCount ? g_actionName[i - 1] : "";
}
static XrResult XRAPI_CALL fGetActionStateFloat(XrSession, const XrActionStateGetInfo* info, XrActionStateFloat* s)
{
    int h = HandOfPath(info->subactionPath);
    InputState in = Input();
    const char* n = ActionName(info->action);
    s->isActive = h >= 0;
    s->currentState = h < 0 ? 0 : !strcmp(n, "trigger") ? in.hand[h].trigger : !strcmp(n, "squeeze") ? in.hand[h].squeeze : 0;
    s->changedSinceLastSync = XR_FALSE;
    s->lastChangeTime = 0;
    return XR_SUCCESS;
}
static XrResult XRAPI_CALL fGetActionStateBoolean(XrSession, const XrActionStateGetInfo* info, XrActionStateBoolean* s)
{
    int h = HandOfPath(info->subactionPath);
    InputState in = Input();
    const char* n = ActionName(info->action);
    bool v = false;
    if (h >= 0)
    {
        const HandState& hs = in.hand[h];
        v = !strcmp(n, "thumbstick_click") ? hs.stickClick : !strcmp(n, "button_lower") ? hs.button1 : !strcmp(n, "button_upper") ? hs.button2 :
            !strcmp(n, "menu") ? hs.menu : false;
    }
    s->isActive = h >= 0;
    s->currentState = v ? XR_TRUE : XR_FALSE;
    s->changedSinceLastSync = XR_FALSE;
    s->lastChangeTime = 0;
    return XR_SUCCESS;
}
static XrResult XRAPI_CALL fGetActionStateVector2f(XrSession, const XrActionStateGetInfo* info, XrActionStateVector2f* s)
{
    int h = HandOfPath(info->subactionPath);
    InputState in = Input();
    s->isActive = h >= 0;
    s->currentState = h >= 0 ? in.hand[h].stick : XrVector2f{0, 0};
    s->changedSinceLastSync = XR_FALSE;
    s->lastChangeTime = 0;
    return XR_SUCCESS;
}
static XrResult XRAPI_CALL fGetActionStatePose(XrSession, const XrActionStateGetInfo*, XrActionStatePose* s) { s->isActive = XR_TRUE; return XR_SUCCESS; }
static XrResult XRAPI_CALL fApplyHapticFeedback(XrSession, const XrHapticActionInfo*, const XrHapticBaseHeader*) { return XR_SUCCESS; }

/* ---- session and spaces ---- */

static void Queue(XrSessionState s)
{
    AcquireSRWLockExclusive(&g_lock);
    if (g_queuedCount < 8) g_queued[g_queuedCount++] = s;
    ReleaseSRWLockExclusive(&g_lock);
}
static XrResult XRAPI_CALL fCreateSession(XrInstance, const XrSessionCreateInfo* info, XrSession* out)
{
    for (const XrBaseInStructure* n = (const XrBaseInStructure*)info->next; n; n = n->next)
        if (n->type == XR_TYPE_GRAPHICS_BINDING_D3D12_KHR)
        {
            const XrGraphicsBindingD3D12KHR* b = (const XrGraphicsBindingD3D12KHR*)n;
            g_dev = b->device;
            g_q = b->queue;
            g_dev->AddRef();
            g_q->AddRef();
        }
    if (!g_dev) return XR_ERROR_GRAPHICS_DEVICE_INVALID;
    g_lost = false;
    *out = (XrSession)(uintptr_t)1;
    Queue(XR_SESSION_STATE_IDLE);
    Queue(XR_SESSION_STATE_READY);
    return XR_SUCCESS;
}
static XrResult XRAPI_CALL fDestroySession(XrSession)
{
    for (auto& c : g_chains)
        if (c.used) { for (auto& i : c.img) if (i) i->Release(); c = FakeChain(); }
    if (g_q) g_q->Release();
    if (g_dev) g_dev->Release();
    g_q = NULL;
    g_dev = NULL;
    g_spaceCount = 0;
    return XR_SUCCESS;
}
void XrFakeHeadset(bool there)
{
    if (there == g_there) return;
    g_there = there;
    if (!there) g_lost = true;
    if (g_dev) Queue(there ? XR_SESSION_STATE_FOCUSED : XR_SESSION_STATE_VISIBLE);
}
static XrResult XRAPI_CALL fBeginSession(XrSession, const XrSessionBeginInfo*)
{
    Queue(XR_SESSION_STATE_SYNCHRONIZED);
    Queue(XR_SESSION_STATE_VISIBLE);
    Queue(XR_SESSION_STATE_FOCUSED);
    return XR_SUCCESS;
}
static XrResult XRAPI_CALL fEndSession(XrSession) { return XR_SUCCESS; }
static XrResult XRAPI_CALL fPollEvent(XrInstance, XrEventDataBuffer* e)
{
    AcquireSRWLockExclusive(&g_lock);
    bool have = g_queuedCount > 0;
    XrSessionState s = have ? g_queued[0] : XR_SESSION_STATE_UNKNOWN;
    if (have) { for (int i = 1; i < g_queuedCount; i++) g_queued[i - 1] = g_queued[i]; g_queuedCount--; }
    ReleaseSRWLockExclusive(&g_lock);
    if (!have) return XR_EVENT_UNAVAILABLE;
    XrEventDataSessionStateChanged* c = (XrEventDataSessionStateChanged*)e;
    c->type = XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED;
    c->next = NULL;
    c->session = (XrSession)(uintptr_t)1;
    c->state = s;
    c->time = NowNs();
    return XR_SUCCESS;
}
static float g_fakeFloor = 1.74f; /* lab "floor": how far the floor is under the middle of the room's space */
void XrFakeFloor(float m) { g_fakeFloor = m; LOG("lab: the floor %.2f m down", (double)m); }
static XrResult XRAPI_CALL fCreateReferenceSpace(XrSession, const XrReferenceSpaceCreateInfo* info, XrSpace* out)
{
    if (g_spaceCount >= 32) return XR_ERROR_LIMIT_REACHED;
    g_spaces[g_spaceCount] = {info->referenceSpaceType == XR_REFERENCE_SPACE_TYPE_VIEW ? 1 : info->referenceSpaceType == XR_REFERENCE_SPACE_TYPE_STAGE ? 3 : 0, 0, -1};
    *out = (XrSpace)(uintptr_t)(++g_spaceCount);
    return XR_SUCCESS;
}
static XrResult XRAPI_CALL fCreateActionSpace(XrSession, const XrActionSpaceCreateInfo* info, XrSpace* out)
{
    if (g_spaceCount >= 32) return XR_ERROR_LIMIT_REACHED;
    g_spaces[g_spaceCount] = {2, (int)(uintptr_t)info->action, HandOfPath(info->subactionPath)};
    *out = (XrSpace)(uintptr_t)(++g_spaceCount);
    return XR_SUCCESS;
}
static XrResult XRAPI_CALL fDestroySpace(XrSpace) { return XR_SUCCESS; }
static XrResult XRAPI_CALL fLocateSpace(XrSpace space, XrSpace, XrTime, XrSpaceLocation* loc)
{
    uintptr_t i = (uintptr_t)space;
    if (i < 1 || i > (uintptr_t)g_spaceCount) return XR_ERROR_HANDLE_INVALID;
    const FakeSpace& s = g_spaces[i - 1];
    InputState in = Input();
    XrPosef pose = {{0, 0, 0, 1}, {0, 0, 0}};
    V3 vel = {0, 0, 0};
    if (s.kind == 1) pose = in.head;
    else if (s.kind == 3) pose.position.y = -g_fakeFloor;
    else if (s.kind == 2 && s.hand >= 0)
    {
        const char* n = ActionName((XrAction)(uintptr_t)s.action);
        pose = !strcmp(n, "aim_pose") ? in.hand[s.hand].aim : in.hand[s.hand].grip;
        vel = in.hand[s.hand].gripVelocity;
    }
    loc->pose = pose;
    loc->locationFlags = XR_SPACE_LOCATION_ORIENTATION_VALID_BIT | XR_SPACE_LOCATION_POSITION_VALID_BIT |
        XR_SPACE_LOCATION_ORIENTATION_TRACKED_BIT | XR_SPACE_LOCATION_POSITION_TRACKED_BIT;
    for (XrBaseOutStructure* n = (XrBaseOutStructure*)loc->next; n; n = n->next)
        if (n->type == XR_TYPE_SPACE_VELOCITY)
        {
            XrSpaceVelocity* v = (XrSpaceVelocity*)n;
            v->velocityFlags = XR_SPACE_VELOCITY_LINEAR_VALID_BIT;
            v->linearVelocity = {vel.x, vel.y, vel.z};
            v->angularVelocity = {0, 0, 0};
        }
    return XR_SUCCESS;
}
static XrResult XRAPI_CALL fLocateViews(XrSession, const XrViewLocateInfo*, XrViewState* state, uint32_t cap, uint32_t* count, XrView* views)
{
    *count = 2;
    InputState in = Input();
    state->viewStateFlags = XR_VIEW_STATE_ORIENTATION_VALID_BIT | XR_VIEW_STATE_POSITION_VALID_BIT | XR_VIEW_STATE_ORIENTATION_TRACKED_BIT |
        XR_VIEW_STATE_POSITION_TRACKED_BIT;
    for (uint32_t e = 0; e < 2 && e < cap && views; e++) { views[e].pose = in.eye[e]; views[e].fov = in.eyeFov[e]; }
    return XR_SUCCESS;
}

/* ---- swapchains ---- */

/* the eye resolution Virtual Desktop recommends for a Quest 3 at "High" */
static XrResult XRAPI_CALL fEnumerateViewConfigurationViews(XrInstance, XrSystemId, XrViewConfigurationType, uint32_t cap, uint32_t* count, XrViewConfigurationView* views)
{
    *count = 2;
    for (uint32_t i = 0; i < 2 && i < cap && views; i++)
    {
        views[i].recommendedImageRectWidth = 2016;
        views[i].recommendedImageRectHeight = 2112;
        views[i].maxImageRectWidth = views[i].maxImageRectHeight = 4096;
        views[i].recommendedSwapchainSampleCount = views[i].maxSwapchainSampleCount = 1;
    }
    return XR_SUCCESS;
}
static XrResult XRAPI_CALL fEnumerateSwapchainFormats(XrSession, uint32_t cap, uint32_t* count, int64_t* formats)
{
    static const int64_t list[] = {DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_B8G8R8A8_UNORM_SRGB, DXGI_FORMAT_B8G8R8A8_UNORM};
    *count = 4;
    for (uint32_t i = 0; i < 4 && i < cap && formats; i++) formats[i] = list[i];
    return XR_SUCCESS;
}
static int g_chainLimit = 16; /* SteamVR's: 16 swapchains a session and no more (lab.ini fake_swapchains) */
void XrFakeChainLimit(int n) { g_chainLimit = n < 1 ? 1 : n > 32 ? 32 : n; }
static XrResult XRAPI_CALL fCreateSwapchain(XrSession, const XrSwapchainCreateInfo* info, XrSwapchain* out)
{
    int slot = -1, used = 0;
    for (int i = 0; i < 32; i++) { if (g_chains[i].used) used++; else if (slot < 0) slot = i; }
    if (slot < 0 || used >= g_chainLimit || !g_dev) return XR_ERROR_LIMIT_REACHED;
    FakeChain& c = g_chains[slot];
    c = FakeChain();
    D3D12_HEAP_PROPERTIES heap = {D3D12_HEAP_TYPE_DEFAULT, D3D12_CPU_PAGE_PROPERTY_UNKNOWN, D3D12_MEMORY_POOL_UNKNOWN, 0, 0};
    D3D12_RESOURCE_DESC d = {};
    d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    d.Width = info->width;
    d.Height = info->height;
    d.DepthOrArraySize = 1;
    d.MipLevels = (UINT16)info->mipCount;
    d.Format = (DXGI_FORMAT)info->format;
    d.SampleDesc.Count = 1;
    d.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    for (auto& img : c.img)
        if (FAILED(g_dev->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &d, D3D12_RESOURCE_STATE_RENDER_TARGET, NULL, __uuidof(ID3D12Resource), (void**)&img)))
        {
            for (auto& i : c.img) if (i) i->Release();
            c = FakeChain();
            return XR_ERROR_RUNTIME_FAILURE;
        }
    c.used = true;
    c.w = info->width;
    c.h = info->height;
    c.format = info->format;
    c.released = -1;
    *out = (XrSwapchain)(uintptr_t)(slot + 1);
    return XR_SUCCESS;
}
static FakeChain* ChainOf(XrSwapchain s)
{
    uintptr_t i = (uintptr_t)s;
    return i >= 1 && i <= 32 && g_chains[i - 1].used ? &g_chains[i - 1] : NULL;
}
static XrResult XRAPI_CALL fDestroySwapchain(XrSwapchain s)
{
    FakeChain* c = ChainOf(s);
    if (!c) return XR_ERROR_HANDLE_INVALID;
    for (auto& i : c->img) if (i) i->Release();
    *c = FakeChain();
    return XR_SUCCESS;
}
static XrResult XRAPI_CALL fEnumerateSwapchainImages(XrSwapchain s, uint32_t cap, uint32_t* count, XrSwapchainImageBaseHeader* images)
{
    FakeChain* c = ChainOf(s);
    if (!c) return XR_ERROR_HANDLE_INVALID;
    *count = 3;
    XrSwapchainImageD3D12KHR* out = (XrSwapchainImageD3D12KHR*)images;
    for (uint32_t i = 0; i < 3 && i < cap && images; i++) out[i].texture = c->img[i];
    return XR_SUCCESS;
}
static XrResult XRAPI_CALL fAcquireSwapchainImage(XrSwapchain s, const XrSwapchainImageAcquireInfo*, uint32_t* index)
{
    FakeChain* c = ChainOf(s);
    if (!c) return XR_ERROR_HANDLE_INVALID;
    c->acquired = c->next;
    c->next = (c->next + 1) % 3;
    *index = c->acquired;
    return XR_SUCCESS;
}
static XrResult XRAPI_CALL fWaitSwapchainImage(XrSwapchain, const XrSwapchainImageWaitInfo*) { return XR_SUCCESS; }
static XrResult XRAPI_CALL fReleaseSwapchainImage(XrSwapchain s, const XrSwapchainImageReleaseInfo*)
{
    FakeChain* c = ChainOf(s);
    if (!c) return XR_ERROR_HANDLE_INVALID;
    c->released = (int)c->acquired;
    c->count++;
    return XR_SUCCESS;
}

/* ---- frames ---- */

static XrResult XRAPI_CALL fWaitFrame(XrSession, const XrFrameWaitInfo*, XrFrameState* state)
{
    XrTime period = (XrTime)(1e9 / (double)g_hz);
    XrTime now = NowNs();
    if (!g_nextVsync || g_nextVsync > now + 4 * period) g_nextVsync = now + period;
    XrTime target = g_nextVsync;
    if (target < now)
    {
        XrTime late = (now - target) / period + 1;
        target += late * period;
        g_missed += (uint32_t)late;
    }
    /* sleep most of the way, then spin */
    for (;;)
    {
        XrTime left = target - NowNs();
        if (left <= 0) break;
        if (left > 2000000) Sleep((DWORD)((left - 1500000) / 1000000));
        else YieldProcessor();
    }
    g_nextVsync = target + period;
    state->predictedDisplayTime = target + period; /* the frame begun now shows one display period later */
    state->predictedDisplayPeriod = period;
    state->shouldRender = g_there && !g_lost ? XR_TRUE : XR_FALSE;
    return XR_SUCCESS;
}
static XrResult XRAPI_CALL fBeginFrame(XrSession, const XrFrameBeginInfo*) { return XR_SUCCESS; }

/* marktest: the middle of each submitted image read back a few frames later, against the mark of its pose */
static ID3D12CommandAllocator* g_alloc[8];
static ID3D12GraphicsCommandList* g_list;
static ID3D12Fence* g_fence;
static ID3D12Resource* g_readback;
static UINT64 g_fenceValue;
struct FakeProbe { bool used; UINT64 fence; LONG tag; uint32_t frame; };
static FakeProbe g_probe[8];
static int g_probeNext;
static FILE* g_markCsv;

static void CheckSubmitted(const XrCompositionLayerProjection* layer)
{
    LONG tag = g_xrSubmitTag;
    if (tag < 0 && !g_markCsv) return;
    if (!g_list)
    {
        for (auto& a : g_alloc) if (FAILED(g_dev->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, __uuidof(ID3D12CommandAllocator), (void**)&a))) return;
        if (FAILED(g_dev->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, g_alloc[0], NULL, __uuidof(ID3D12GraphicsCommandList), (void**)&g_list))) return;
        g_list->Close();
        g_dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, __uuidof(ID3D12Fence), (void**)&g_fence);
        D3D12_HEAP_PROPERTIES heap = {D3D12_HEAP_TYPE_READBACK, D3D12_CPU_PAGE_PROPERTY_UNKNOWN, D3D12_MEMORY_POOL_UNKNOWN, 0, 0};
        D3D12_RESOURCE_DESC buf = {};
        buf.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        buf.Width = 8 * 1024;
        buf.Height = 1; buf.DepthOrArraySize = 1; buf.MipLevels = 1; buf.SampleDesc.Count = 1;
        buf.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        g_dev->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &buf, D3D12_RESOURCE_STATE_COPY_DEST, NULL, __uuidof(ID3D12Resource), (void**)&g_readback);
        wchar_t dir[MAX_PATH];
        extern const wchar_t* LabDir();
        swprintf(dir, MAX_PATH, L"%ls\\fakemark.csv", LabDir());
        g_markCsv = _wfopen(dir, L"w");
        if (g_markCsv) fprintf(g_markCsv, "frame,tag,lum\n");
    }
    if (!g_fence || !g_readback) return;
    /* finished ones first */
    UINT64 done = g_fence->GetCompletedValue();
    uint8_t* mem = NULL;
    D3D12_RANGE all = {0, 8 * 1024};
    for (int i = 0; i < 8; i++)
    {
        FakeProbe& p = g_probe[i];
        if (!p.used || done < p.fence) continue;
        if (!mem && FAILED(g_readback->Map(0, &all, (void**)&mem))) break;
        double sum = 0;
        for (int y = 0; y < 4; y++)
            for (int x = 0; x < 4; x++) { const uint8_t* q = mem + i * 1024 + y * 256 + x * 4; sum += (q[0] + q[1] + q[2]) / 3.0; }
        if (g_markCsv) fprintf(g_markCsv, "%u,%ld,%.1f\n", p.frame, p.tag, sum / 16);
        p.used = false;
    }
    if (mem) { D3D12_RANGE none = {0, 0}; g_readback->Unmap(0, &none); }
    if (tag < 0 || !layer || layer->viewCount < 1) { if (g_markCsv) fflush(g_markCsv); return; }
    FakeChain* c = ChainOf(layer->views[0].subImage.swapchain);
    FakeProbe& p = g_probe[g_probeNext];
    if (!c || c->released < 0 || p.used) return;
    ID3D12Resource* img = c->img[c->released];
    ID3D12CommandAllocator* a = g_alloc[g_probeNext];
    if (g_fence->GetCompletedValue() + 7 < g_fenceValue) return;
    a->Reset();
    g_list->Reset(a, NULL);
    D3D12_RESOURCE_BARRIER b[2] = {};
    for (int k = 0; k < 2; k++)
    {
        b[k].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b[k].Transition.pResource = img;
        b[k].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    }
    b[0].Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
    b[0].Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
    b[1].Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_SOURCE;
    b[1].Transition.StateAfter = D3D12_RESOURCE_STATE_RENDER_TARGET;
    g_list->ResourceBarrier(1, &b[0]);
    D3D12_TEXTURE_COPY_LOCATION dst = {}, src = {};
    dst.pResource = g_readback;
    dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    dst.PlacedFootprint.Offset = (UINT64)g_probeNext * 1024;
    dst.PlacedFootprint.Footprint = {(DXGI_FORMAT)c->format, 4, 4, 1, 256};
    src.pResource = img;
    src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    D3D12_BOX box = {c->w / 2 - 2, c->h / 2 - 2, 0, c->w / 2 + 2, c->h / 2 + 2, 1};
    g_list->CopyTextureRegion(&dst, 0, 0, 0, &src, &box);
    g_list->ResourceBarrier(1, &b[1]);
    g_list->Close();
    ID3D12CommandList* lists[] = {g_list};
    g_q->ExecuteCommandLists(1, lists);
    g_q->Signal(g_fence, ++g_fenceValue);
    p.used = true;
    p.fence = g_fenceValue;
    p.tag = tag;
    p.frame = g_frames;
    g_probeNext = (g_probeNext + 1) % 8;
}

/* lab "view <name>": what each eye would see of the next frame - every layer laid over the last as a runtime does it, the
 * quads in their places - as two BMPs. Worked out here, a ray a pixel: the game's own snapshots hold no quad. */
static volatile LONG g_viewWanted;
static char g_viewPath[MAX_PATH];
static float g_viewReach = 47;  /* degrees to each side of the picture "view" makes */
void XrFakeReach(float deg) { g_viewReach = deg; }
void XrFakeView(const char* path) { snprintf(g_viewPath, sizeof g_viewPath, "%s", path); InterlockedExchange(&g_viewWanted, 1); }

struct Shot { FakeChain* chain; uint32_t* px; uint32_t w, h; bool bgr; };
static bool ReadChain(FakeChain* c, Shot* out)
{
    ID3D12Resource* img = c->img[c->released];
    D3D12_RESOURCE_DESC d = img->GetDesc();
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp;
    UINT64 total = 0;
    g_dev->GetCopyableFootprints(&d, 0, 1, 0, &fp, NULL, NULL, &total);
    D3D12_HEAP_PROPERTIES heap = {D3D12_HEAP_TYPE_READBACK, D3D12_CPU_PAGE_PROPERTY_UNKNOWN, D3D12_MEMORY_POOL_UNKNOWN, 0, 0};
    D3D12_RESOURCE_DESC b = {};
    b.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    b.Width = total; b.Height = 1; b.DepthOrArraySize = 1; b.MipLevels = 1; b.SampleDesc.Count = 1;
    b.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    ID3D12Resource* buf = NULL;
    ID3D12CommandAllocator* alloc = NULL;
    ID3D12GraphicsCommandList* list = NULL;
    ID3D12Fence* fence = NULL;
    uint8_t* m = NULL;
    bool ok = SUCCEEDED(g_dev->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &b, D3D12_RESOURCE_STATE_COPY_DEST, NULL, __uuidof(ID3D12Resource), (void**)&buf)) &&
        SUCCEEDED(g_dev->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, __uuidof(ID3D12CommandAllocator), (void**)&alloc)) &&
        SUCCEEDED(g_dev->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, alloc, NULL, __uuidof(ID3D12GraphicsCommandList), (void**)&list)) &&
        SUCCEEDED(g_dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, __uuidof(ID3D12Fence), (void**)&fence));
    if (ok)
    {
        D3D12_RESOURCE_BARRIER r[2];
        Barrier(img, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_SOURCE, &r[0]);
        Barrier(img, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET, &r[1]);
        D3D12_TEXTURE_COPY_LOCATION to = {}, from = {};
        to.pResource = buf; to.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT; to.PlacedFootprint = fp;
        from.pResource = img; from.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        list->ResourceBarrier(1, &r[0]);
        list->CopyTextureRegion(&to, 0, 0, 0, &from, NULL);
        list->ResourceBarrier(1, &r[1]);
        list->Close();
        ID3D12CommandList* lists[] = {list};
        g_q->ExecuteCommandLists(1, lists);
        g_q->Signal(fence, 1);
        while (fence->GetCompletedValue() < 1) Sleep(1);
        ok = SUCCEEDED(buf->Map(0, NULL, (void**)&m));
    }
    if (ok)
    {
        *out = {c, (uint32_t*)malloc((size_t)c->w * c->h * 4), c->w, c->h, c->format == DXGI_FORMAT_B8G8R8A8_UNORM || c->format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB};
        for (uint32_t y = 0; out->px && y < c->h; y++) memcpy(out->px + (size_t)y * c->w, m + (size_t)y * fp.Footprint.RowPitch, (size_t)c->w * 4);
        buf->Unmap(0, NULL);
    }
    if (fence) fence->Release();
    if (list) list->Release();
    if (alloc) alloc->Release();
    if (buf) buf->Release();
    return ok && out->px;
}
/* a pixel between four, in linear light */
static float g_linear[256];
static void Sample4(const Shot& s, float x, float y, float out[4])
{
    int x0 = (int)floorf(x - 0.5f), y0 = (int)floorf(y - 0.5f);
    float fx = x - 0.5f - (float)x0, fy = y - 0.5f - (float)y0;
    for (int c = 0; c < 4; c++) out[c] = 0;
    for (int k = 0; k < 4; k++)
    {
        int xx = x0 + (k & 1), yy = y0 + (k >> 1);
        xx = xx < 0 ? 0 : xx >= (int)s.w ? (int)s.w - 1 : xx;
        yy = yy < 0 ? 0 : yy >= (int)s.h ? (int)s.h - 1 : yy;
        uint32_t p = s.px[(size_t)yy * s.w + xx];
        float w = ((k & 1) ? fx : 1 - fx) * ((k >> 1) ? fy : 1 - fy);
        for (int c = 0; c < 3; c++) out[s.bgr ? 2 - c : c] += g_linear[(p >> (8 * c)) & 0xFF] * w;
        out[3] += (float)(p >> 24) / 255.0f * w;
    }
}
/* lab "steady <n>": 12 x 12 spots of 16 x 16 pixels of each eye, of the next n pictures one after the other, into steady.bin - does
 * anything flicker from one picture to the next? (n, then n * 2 * 144 * 256 pixels) */
enum { SPOTS = 12, SPOT = 16, SPOT_BYTES = SPOT * 256, STEADY_EYE = SPOTS * SPOTS * SPOT_BYTES };
static int g_steadyWanted, g_steadyDone;
static uint32_t g_steadyLast;
static ID3D12Resource* g_steadyBuf;
static ID3D12CommandAllocator* g_steadyAlloc[256];
static ID3D12GraphicsCommandList* g_steadyList;
static ID3D12Fence* g_steadyFence;
void XrFakeSteady(int n) { if (!g_steadyWanted) { g_steadyDone = 0; g_steadyWanted = n < 2 ? 2 : n > 256 ? 256 : n; } }
static void Steady(const XrCompositionLayerProjection* layer)
{
    if (!g_steadyWanted || !layer || layer->viewCount < 2) return;
    FakeChain* c[2] = {ChainOf(layer->views[0].subImage.swapchain), ChainOf(layer->views[1].subImage.swapchain)};
    if (c[0]->count == g_steadyLast) return; /* the same picture again */
    g_steadyLast = c[0]->count;
    if (!g_steadyBuf)
    {
        D3D12_HEAP_PROPERTIES heap = {D3D12_HEAP_TYPE_READBACK, D3D12_CPU_PAGE_PROPERTY_UNKNOWN, D3D12_MEMORY_POOL_UNKNOWN, 0, 0};
        D3D12_RESOURCE_DESC b = {};
        b.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        b.Width = (UINT64)256 * 2 * STEADY_EYE; b.Height = 1; b.DepthOrArraySize = 1; b.MipLevels = 1; b.SampleDesc.Count = 1;
        b.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        bool ok = SUCCEEDED(g_dev->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &b, D3D12_RESOURCE_STATE_COPY_DEST, NULL, __uuidof(ID3D12Resource), (void**)&g_steadyBuf));
        for (auto& a : g_steadyAlloc) ok = ok && SUCCEEDED(g_dev->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, __uuidof(ID3D12CommandAllocator), (void**)&a));
        ok = ok && SUCCEEDED(g_dev->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, g_steadyAlloc[0], NULL, __uuidof(ID3D12GraphicsCommandList), (void**)&g_steadyList)) &&
            SUCCEEDED(g_steadyList->Close()) && SUCCEEDED(g_dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, __uuidof(ID3D12Fence), (void**)&g_steadyFence));
        if (!ok) { LOG("lab: steady: no room"); g_steadyWanted = 0; return; }
    }
    ID3D12CommandAllocator* a = g_steadyAlloc[g_steadyDone];
    a->Reset();
    g_steadyList->Reset(a, NULL);
    for (int e = 0; e < 2; e++)
    {
        ID3D12Resource* img = c[e]->img[c[e]->released];
        const XrRect2Di& r = layer->views[e].subImage.imageRect;
        D3D12_RESOURCE_BARRIER b = {};
        b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b.Transition = {img, 0, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_SOURCE};
        g_steadyList->ResourceBarrier(1, &b);
        D3D12_TEXTURE_COPY_LOCATION dst = {}, src = {};
        dst.pResource = g_steadyBuf; dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        dst.PlacedFootprint.Footprint = {(DXGI_FORMAT)c[e]->format, SPOT, SPOT, 1, 256};
        src.pResource = img; src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        for (int i = 0; i < SPOTS * SPOTS; i++)
        {
            UINT x = (UINT)(r.offset.x + (r.extent.width * (2 * (i % SPOTS) + 1)) / (2 * SPOTS)) - SPOT / 2, y = (UINT)(r.offset.y + (r.extent.height * (2 * (i / SPOTS) + 1)) / (2 * SPOTS)) - SPOT / 2;
            D3D12_BOX box = {x, y, 0, x + SPOT, y + SPOT, 1};
            dst.PlacedFootprint.Offset = ((UINT64)(g_steadyDone * 2 + e) * SPOTS * SPOTS + (UINT64)i) * SPOT_BYTES;
            g_steadyList->CopyTextureRegion(&dst, 0, 0, 0, &src, &box);
        }
        b.Transition = {img, 0, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET};
        g_steadyList->ResourceBarrier(1, &b);
    }
    g_steadyList->Close();
    ID3D12CommandList* lists[] = {g_steadyList};
    g_q->ExecuteCommandLists(1, lists);
    static UINT64 value;
    g_q->Signal(g_steadyFence, ++value);
    if (++g_steadyDone < g_steadyWanted) return;
    for (int i = 0; i < 2000 && g_steadyFence->GetCompletedValue() < value; i++) Sleep(1);
    uint8_t* m = NULL;
    extern const wchar_t* LabDir();
    wchar_t p[MAX_PATH];
    swprintf(p, MAX_PATH, L"%ls\\steady.bin", LabDir());
    FILE* out = _wfopen(p, L"wb");
    if (out && SUCCEEDED(g_steadyBuf->Map(0, NULL, (void**)&m)))
    {
        int32_t n = g_steadyDone;
        fwrite(&n, 4, 1, out);
        for (size_t row = 0; row < (size_t)n * 2 * SPOTS * SPOTS * SPOT; row++) fwrite(m + row * 256, 4, SPOT, out);
        D3D12_RANGE none = {0, 0};
        g_steadyBuf->Unmap(0, &none);
    }
    if (out) fclose(out);
    LOG("lab: steady: %d pictures written", g_steadyDone);
    g_steadyWanted = 0;
}

static void TakeView(const XrFrameEndInfo* info)
{
    for (int i = 0; i < 256; i++) { float v = (float)i / 255; g_linear[i] = v <= 0.04045f ? v / 12.92f : powf((v + 0.055f) / 1.055f, 2.4f); }
    Shot shots[32];
    int n = 0;
    auto shotOf = [&](XrSwapchain s) -> const Shot* {
        FakeChain* c = ChainOf(s);
        for (int i = 0; i < n; i++) if (shots[i].chain == c) return &shots[i];
        return c && n < 32 && ReadChain(c, &shots[n]) ? &shots[n++] : NULL;
    };
    InputState in = Input();
    const int W = 1200, H = 1200;
    const float reach = tanf(g_viewReach * kDeg);
    uint8_t* img = (uint8_t*)malloc((size_t)W * H * 3);
    for (int eye = 0; eye < 2 && img; eye++)
    {
        Q q = ToQ(in.eye[eye].orientation);
        V3 from = ToV(in.eye[eye].position);
        float* sum = (float*)calloc((size_t)W * H * 3, sizeof(float));
        for (uint32_t i = 0; i < info->layerCount && sum; i++)
        {
            if (info->layers[i]->type == XR_TYPE_COMPOSITION_LAYER_PROJECTION)
            {
                const XrCompositionLayerProjectionView& v = ((const XrCompositionLayerProjection*)info->layers[i])->views[eye];
                const Shot* s = shotOf(v.subImage.swapchain);
                Q back = QConj(ToQ(v.pose.orientation));
                const XrFovf& f = g_asMeta ? in.eyeFov[eye] : v.fov;
                const XrRect2Di& cut = v.subImage.imageRect;
                float l = tanf(f.angleLeft), r = tanf(f.angleRight), u = tanf(f.angleUp), d = tanf(f.angleDown);
                LOG("lab: view: layer %u, the %s eye: %.1f .. %.1f deg across, %.1f .. %.1f, image %d,%d %dx%d of %ux%u", i, eye ? "right" : "left", (double)(v.fov.angleLeft / kDeg), (double)(v.fov.angleRight / kDeg),
                    (double)(v.fov.angleDown / kDeg), (double)(v.fov.angleUp / kDeg), cut.offset.x, cut.offset.y, cut.extent.width, cut.extent.height, s ? s->w : 0, s ? s->h : 0);
                for (int y = 0; s && y < H; y++)
                    for (int x = 0; x < W; x++)
                    {
                        V3 ray = QRot(back, QRot(q, V3{(2 * ((float)x + 0.5f) / W - 1) * reach, (1 - 2 * ((float)y + 0.5f) / H) * reach, -1}));
                        if (ray.z >= -0.01f) continue;
                        float tx = ray.x / -ray.z, ty = ray.y / -ray.z, c[4];
                        if (tx < l || tx > r || ty < d || ty > u) continue;
                        Sample4(*s, (float)cut.offset.x + (tx - l) / (r - l) * (float)cut.extent.width, (float)cut.offset.y + (u - ty) / (u - d) * (float)cut.extent.height, c);
                        for (int k = 0; k < 3; k++) sum[((size_t)y * W + x) * 3 + k] = c[k];
                    }
            }
            else if (info->layers[i]->type == XR_TYPE_COMPOSITION_LAYER_QUAD)
            {
                const XrCompositionLayerQuad* quad = (const XrCompositionLayerQuad*)info->layers[i];
                const Shot* s = shotOf(quad->subImage.swapchain);
                uintptr_t space = (uintptr_t)quad->space;
                Q pq = ToQ(quad->pose.orientation);
                V3 at = ToV(quad->pose.position);
                if (space >= 1 && space <= (uintptr_t)g_spaceCount && g_spaces[space - 1].kind == 1)
                { Q hq = ToQ(in.head.orientation); at = ToV(in.head.position) + QRot(hq, at); pq = QMul(hq, pq); }
                V3 right = QRot(pq, {1, 0, 0}), up = QRot(pq, {0, 1, 0}), facing = QRot(pq, {0, 0, 1});
                bool see = (quad->layerFlags & XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT) != 0;
                LOG("lab: view: layer %u: quad %.3f x %.3f m at %.2f %.2f %.2f, image %d,%d %dx%d of %ux%u", i, (double)quad->size.width, (double)quad->size.height, (double)at.x, (double)at.y,
                    (double)at.z, quad->subImage.imageRect.offset.x, quad->subImage.imageRect.offset.y, quad->subImage.imageRect.extent.width, quad->subImage.imageRect.extent.height,
                    s ? s->w : 0, s ? s->h : 0);
                for (int y = 0; s && y < H; y++)
                    for (int x = 0; x < W; x++)
                    {
                        V3 ray = QRot(q, V3{(2 * ((float)x + 0.5f) / W - 1) * reach, (1 - 2 * ((float)y + 0.5f) / H) * reach, -1});
                        float down = Dot(ray, facing);
                        if (down >= -1e-5f) continue; /* (a quad is seen from its front only) */
                        float t = Dot(at - from, facing) / down;
                        if (t <= 0) continue;
                        V3 p = from + ray * t - at;
                        float px = Dot(p, right) / quad->size.width + 0.5f, py = 0.5f - Dot(p, up) / quad->size.height, c[4];
                        if (px < 0 || px > 1 || py < 0 || py > 1) continue;
                        Sample4(*s, (float)quad->subImage.imageRect.offset.x + px * (float)quad->subImage.imageRect.extent.width,
                            (float)quad->subImage.imageRect.offset.y + py * (float)quad->subImage.imageRect.extent.height, c);
                        float a = see ? c[3] : 1;
                        for (int k = 0; k < 3; k++) { float& o = sum[((size_t)y * W + x) * 3 + k]; o = c[k] + o * (1 - a); }
                    }
            }
        }
        for (size_t i = 0; sum && i < (size_t)W * H * 3; i++)
        {
            float v = Clampf(sum[i], 0, 1);
            img[i] = (uint8_t)lroundf(255 * (v <= 0.0031308f ? v * 12.92f : 1.055f * powf(v, 1 / 2.4f) - 0.055f));
        }
        free(sum);
        char p[MAX_PATH + 8];
        snprintf(p, sizeof p, "%s-%s.bmp", g_viewPath, eye ? "right" : "left");
        FILE* f = fopen(p, "wb");
        if (f)
        {
            uint8_t hdr[54] = {'B', 'M'};
            uint32_t size = 54 + W * H * 3, off = 54, head = 40;
            int32_t w = W, h = H;
            uint16_t planes = 1, bpp = 24;
            memcpy(hdr + 2, &size, 4); memcpy(hdr + 10, &off, 4); memcpy(hdr + 14, &head, 4); memcpy(hdr + 18, &w, 4); memcpy(hdr + 22, &h, 4);
            memcpy(hdr + 26, &planes, 2); memcpy(hdr + 28, &bpp, 2);
            fwrite(hdr, 1, 54, f);
            for (int y = H - 1; y >= 0; y--)
                for (int x = 0; x < W; x++) { const uint8_t* c = img + ((size_t)y * W + x) * 3; uint8_t o[3] = {c[2], c[1], c[0]}; fwrite(o, 1, 3, f); }
            fclose(f);
        }
    }
    free(img);
    for (int i = 0; i < n; i++) free(shots[i].px);
    LOG("lab: view: %u layers as each eye sees them: %s-left.bmp, -right.bmp", info->layerCount, g_viewPath);
}

static XrResult XRAPI_CALL fEndFrame(XrSession, const XrFrameEndInfo* info)
{
    g_frames++;
    const XrCompositionLayerProjection* projection = NULL;
    for (uint32_t i = 0; i < info->layerCount; i++)
    {
        if (!info->layers[i]) return XR_ERROR_LAYER_INVALID;
        if (info->layers[i]->type == XR_TYPE_COMPOSITION_LAYER_PROJECTION) projection = (const XrCompositionLayerProjection*)info->layers[i];
        if (info->layers[i]->type == XR_TYPE_COMPOSITION_LAYER_QUAD)
        {
            const XrCompositionLayerQuad* q = (const XrCompositionLayerQuad*)info->layers[i];
            FakeChain* c = ChainOf(q->subImage.swapchain);
            if (!c || c->released < 0) { static int n; if (n++ < 5) LOG("lab: stand-in: a quad layer without a released image"); return XR_ERROR_LAYER_INVALID; }
        }
    }
    if (projection)
        for (uint32_t v = 0; v < projection->viewCount; v++)
        {
            FakeChain* c = ChainOf(projection->views[v].subImage.swapchain);
            if (!c || c->released < 0) { static int n; if (n++ < 5) LOG("lab: stand-in: a projection view without a released image"); return XR_ERROR_LAYER_INVALID; }
        }
    if (g_viewWanted) { TakeView(info); InterlockedExchange(&g_viewWanted, 0); }
    CheckSubmitted(projection);
    Steady(projection);
    static ULONGLONG nextLog;
    ULONGLONG now = GetTickCount64();
    if (now >= nextLog)
    {
        if (nextLog) LOG("lab: stand-in headset: %u frames ended, %u display frames missed", g_frames, g_missed);
        nextLog = now + 10000;
    }
    return XR_SUCCESS;
}

/* ---- the table ---- */

XrResult XRAPI_CALL XrFakeGetInstanceProcAddr(XrInstance, const char* name, PFN_xrVoidFunction* out)
{
    struct E { const char* name; PFN_xrVoidFunction f; };
#define F(n) {"xr" #n, (PFN_xrVoidFunction)f##n}
    static const E table[] = {
        F(EnumerateInstanceExtensionProperties), F(CreateInstance), F(DestroyInstance), F(GetSystem), F(GetSystemProperties),
        F(ResultToString), F(GetD3D12GraphicsRequirementsKHR), F(StringToPath), F(CreateActionSet), F(DestroyActionSet),
        F(CreateAction), F(SuggestInteractionProfileBindings), F(AttachSessionActionSets), F(SyncActions), F(GetActionStateFloat),
        F(GetActionStateBoolean), F(GetActionStateVector2f), F(GetActionStatePose), F(ApplyHapticFeedback), F(CreateSession),
        F(DestroySession), F(BeginSession), F(EndSession), F(PollEvent), F(CreateReferenceSpace), F(CreateActionSpace),
        F(DestroySpace), F(LocateSpace), F(LocateViews), F(EnumerateSwapchainFormats), F(CreateSwapchain), F(DestroySwapchain),
        F(EnumerateSwapchainImages), F(AcquireSwapchainImage), F(WaitSwapchainImage), F(ReleaseSwapchainImage), F(WaitFrame),
        F(BeginFrame), F(EndFrame), F(EnumerateViewConfigurationViews), F(GetInstanceProperties),
    };
#undef F
    for (const E& e : table)
        if (!strcmp(e.name, name)) { *out = e.f; return XR_SUCCESS; }
    *out = NULL;
    return XR_ERROR_FUNCTION_UNSUPPORTED;
}
